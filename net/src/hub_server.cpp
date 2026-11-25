#include "sp/net/hub_server.h"
#include <algorithm>
#include <nlohmann/json.hpp>
#include "sp/wire_codec.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

namespace sp::net {
namespace {

double thread_cpu_ms() {
#ifdef _WIN32
	FILETIME created, exited, kernel, user;
	GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user);
	auto ticks = [](FILETIME f) { return (static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
	return static_cast<double>(ticks(kernel) + ticks(user)) / 1e4;
#else
	timespec t{};
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
#endif
}

} // namespace

HubServer::HubServer(Listener listener, hub::HubConfig config, const ports::Clock& clock, ports::TokenFile& token,
                     ports::DiscoveryStore& discovery, ports::AuditLog& audit)
    : clock_(clock), audit_(audit), port_(listener.port()),
      hub_(std::move(config), *this, clock, token, discovery, audit), loop_(*this) {
	loop_.listen(std::move(listener));
}

void HubServer::turn() {
	loop_.run_once(Millis{std::clamp<std::int64_t>(hub_.next_due().v - clock_.now().v, 0, kHubTurn.v)});
	hub_.tick();
}

void HubServer::run(const std::atomic<bool>& stop, Millis cpu_log_every) {
	Millis window_start = clock_.now();
	double cpu_start = thread_cpu_ms();
	while (!stop.load(std::memory_order_relaxed)) {
		turn();
		const Millis now = clock_.now();
		const std::int64_t window_ms = now.v - window_start.v;
		if (window_ms < cpu_log_every.v) continue;
		const double cpu_ms = thread_cpu_ms() - cpu_start;
		audit_.append(nlohmann::json{{"ev", "hub_cpu"}, {"t_ms", now.v}, {"window_ms", window_ms}, {"cpu_ms", cpu_ms},
		                             {"core_pct", 100.0 * cpu_ms / static_cast<double>(window_ms)},
		                             {"tracks", hub_.tracks().size()}}
		                  .dump());
		window_start = now;
		cpu_start = thread_cpu_ms();
	}
}

void HubServer::on_line(PollLoop&, ConnId c, std::string_view line) { hub_.on_line(c, line); }

// The transport has already answered a foreign Host or Origin with 403 and any method but POST with 405.
void HubServer::on_http(PollLoop& loop, ConnId c, HttpRequest request) {
	if (request.target != "/mcp") {
		loop.respond(c, status_response(404));
		return;
	}
	hub::McpReply reply = hub_.on_mcp({request.bearer_token(), request.header("mcp-protocol-version"), request.body});
	if (reply.body.empty()) {
		HttpResponse bare = reply.status == 202 ? HttpResponse{202, "", "", {}} : status_response(reply.status);
		if (reply.status == 401) bare.headers.emplace_back("WWW-Authenticate", "Bearer");
		loop.respond(c, bare);
		return;
	}
	loop.respond(c, HttpResponse{reply.status, "application/json", std::move(reply.body), {}});
}

void HubServer::on_closed(PollLoop&, ConnId c, CloseReason) { hub_.on_closed(c); }

void HubServer::send(ConnId to, const wire::Envelope<wire::ToTrack>& msg) { loop_.send_line(to, wire::serialize(msg)); }

void HubServer::close(ConnId c) { loop_.close(c); }

} // namespace sp::net
