// HubServer over real loopback sockets, with the real token file and discovery store in a temp directory.
// Part of test-net (net.unit). The hub's discovery record must name a port in 47900..47909, so the
// server binds that range, not the test_ports.h block.
#include <catch2/catch_test_macros.hpp>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include <nlohmann/json.hpp>
#include "sp/net/clock.h"
#include "sp/net/discovery.h"
#include "sp/net/hub_server.h"
#include "sp/net/token.h"
#include "sp/wire_codec.h"
#include "test_support.h"

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

using namespace sp;
using namespace sp::net;
using sp::net::test::RawClient;
namespace fs = std::filesystem;

namespace {

struct Audit : ports::AuditLog {
	std::vector<nlohmann::json> lines;
	void append(const std::string& line) override { lines.push_back(nlohmann::json::parse(line)); }
	std::size_t count(const std::string& ev) const {
		return static_cast<std::size_t>(std::count_if(lines.begin(), lines.end(), [&](const auto& l) { return l["ev"] == ev; }));
	}
};

struct StoppedTransport : ports::TransportSource {
	TransportView read() const override { return {}; }
};

struct Rig {
	fs::path dir;
	SteadyClock clock;
	StoppedTransport transport;
	FileToken token;
	FileDiscoveryStore discovery;
	Audit audit;
	HubServer server;
	test::Recorder idle;
	PollLoop client_loop{idle};   // RawClient::write runs a loop while its socket is full. Ours never is.

	Rig()
	    : dir(fresh_dir()), token(dir / "token"), discovery(dir),
	      server(*Listener::bind_first_free(), config(), transport, clock, token, discovery, audit) {
		ports::HubRecord r;
		r.session = config().info.session;
		r.instance = config().instance;
		r.pid = config().info.pid;
		r.listening = ports::Listening{server.port(), "http://127.0.0.1:" + std::to_string(server.port()) + "/mcp"};
		discovery.publish(r);
	}
	~Rig() { fs::remove_all(dir); }

	static fs::path fresh_dir() {
		std::random_device rd;
		fs::path p = fs::temp_directory_path() / ("sp-hub-server-test-" + std::to_string(rd()) + std::to_string(rd()));
		fs::create_directories(p);
		return p;
	}
	static hub::HubConfig config() {
		hub::HubConfig c;
		c.info.session.u.bytes.fill(1);
		c.info.label = "Test";
		c.info.pid = static_cast<std::uint32_t>(getpid());   // discovery drops a record whose pid is dead
		c.instance = std::to_string(c.info.pid) + "-test";
		return c;
	}
	std::string hello_line(std::string tok, std::uint8_t uid_byte) {
		wire::Hello h;
		h.token = std::move(tok);
		h.uid.u.bytes.fill(uid_byte);
		h.pid = 1;
		return wire::serialize(wire::Envelope<wire::ToHub>{Seq{1}, std::nullopt, h}) + "\n";
	}
	bool pump(const std::function<bool()>& done, int max_ms = 3000) {
		auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
		while (!done()) {
			if (std::chrono::steady_clock::now() > deadline) return false;
			server.turn();
		}
		return true;
	}
	bool say(RawClient& c, const std::string& line) { return c.write(client_loop, line); }
	// Reads one line from `c`, turning the server meanwhile.
	std::optional<wire::Envelope<wire::ToTrack>> read_message(RawClient& c) {
		std::string got;
		pump([&] {
			got += c.drain();
			return got.find('\n') != std::string::npos || c.eof();
		});
		auto parsed = wire::parse_to_track(got.substr(0, got.find('\n')));
		auto* env = std::get_if<wire::Envelope<wire::ToTrack>>(&parsed);
		if (!env) return std::nullopt;
		return *env;
	}
};

} // namespace

TEST_CASE("A track with the install token is welcomed over the socket and bound to the only live hub") {
	Rig r;
	RawClient track(r.server.port());
	REQUIRE(r.say(track, r.hello_line(r.token.read_or_create(), 1)));
	auto answer = r.read_message(track);
	REQUIRE(answer);
	REQUIRE(std::holds_alternative<wire::Welcome>(answer->body));
	CHECK(std::get<wire::Welcome>(answer->body).bind_to_hub);
	CHECK(answer->re == Seq{1});
	CHECK(r.server.hub().tracks().size() == 1);
	CHECK(r.audit.count("sent") == 1);
}

TEST_CASE("A wrong token gets reject bad_token on the socket, then end of stream") {
	Rig r;
	RawClient track(r.server.port());
	REQUIRE(r.say(track, r.hello_line(std::string(64, 'f'), 1)));
	auto answer = r.read_message(track);
	REQUIRE(answer);
	REQUIRE(std::holds_alternative<wire::Reject>(answer->body));
	CHECK(std::get<wire::Reject>(answer->body).code == wire::RejectCode::BadToken);
	r.pump([&] { track.drain(); return track.eof(); });
	CHECK(track.eof());
	CHECK(r.server.hub().tracks().empty());
}

TEST_CASE("A track that disconnects is lost, and a ping reaches a registered track within a second") {
	Rig r;
	auto track = std::make_unique<RawClient>(r.server.port());
	REQUIRE(r.say(*track, r.hello_line(r.token.read_or_create(), 1)));
	REQUIRE(r.read_message(*track));
	auto ping = r.read_message(*track);
	REQUIRE(ping);
	REQUIRE(std::holds_alternative<wire::Heartbeat>(ping->body));
	CHECK_FALSE(std::get<wire::Heartbeat>(ping->body).is_pong);

	track.reset();
	CHECK(r.pump([&] { return r.server.hub().tracks().empty(); }));
	CHECK(r.audit.count("track_lost") == 1);
}

TEST_CASE("POST /mcp on the hub port reaches the hub with the token, and other paths get 404") {
	Rig r;
	auto post = [&](const std::string& path, const std::string& auth) {
		const std::string body = R"({"jsonrpc":"2.0","id":1,"method":"ping"})";
		RawClient http(r.server.port());
		REQUIRE(r.say(http, "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" + auth + "Content-Length: " +
		                        std::to_string(body.size()) + "\r\n\r\n" + body));
		std::string got;
		r.pump([&] { got += http.drain(); return http.eof(); });
		return got;
	};
	const std::string bearer = "Authorization: Bearer " + r.token.read_or_create() + "\r\n";
	CHECK(post("/mcp", "").starts_with("HTTP/1.1 401"));
	const std::string ok = post("/mcp", bearer);
	CHECK(ok.starts_with("HTTP/1.1 200"));
	CHECK(ok.ends_with(R"({"jsonrpc":"2.0","id":1,"result":{}})"));
	CHECK(post("/other", bearer).starts_with("HTTP/1.1 404"));
}

TEST_CASE("run() logs the hub thread's CPU share once per period and stops when asked") {
	Rig r;
	std::atomic<bool> stop{false};
	std::thread hub([&] { r.server.run(stop, Millis{200}); });
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	stop = true;
	r.server.wake();
	hub.join();
	REQUIRE(r.audit.count("hub_cpu") >= 2);
	for (const auto& l : r.audit.lines) {
		if (l["ev"] != "hub_cpu") continue;
		CHECK(l["window_ms"].get<std::int64_t>() >= 200);
		CHECK(l["core_pct"].get<double>() >= 0.0);
		CHECK(l["tracks"] == 0);
	}
}
