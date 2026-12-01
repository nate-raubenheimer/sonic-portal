// sp-hubd: the same Hub the master plugin hosts, in its own process.
//
// usage: sp-hubd [--dir <discovery dir>] [--token <token file>] [--label <label>] [--cpu-log-s <seconds>]
//               [--transport stopped|playing] [--tempo <bpm>] [--loop-bars <bars>] [--host <name>] [--masking host|on]
//
// Binds the first free port in 47900..47909, publishes a discovery record in --dir (default: the user's
// discovery directory), and serves tracks until SIGINT or SIGTERM, then withdraws the record. --token
// defaults to the user's token file. Every hub event is one JSON line on stdout, keyed by "ev": sent,
// track_lost, skipped, window_armed, window_aborted, snapshot, mcp and the others the hub logs, plus
// hub_cpu every --cpu-log-s seconds (default 60). sp-hubd adds listening at start and stopped at exit.
// The scenarios in verify/ read these lines.
//
// No DAW feeds this hub, so its transport is a fake set by flags. --transport playing (default stopped)
// plays a 4/4 loop of --loop-bars bars (default 4) from the project start at --tempo bpm (default 120)
// and 48 kHz, looping from the moment sp-hubd starts. --host names the DAW for host_support.cpp, which
// decides whether snapshots carry masking. Default: sp-hubd, which is not a verified host. --masking on
// keeps masking whatever the host, for tests that need alerts (perf, trials). Default: host.
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <random>
#include <string>
#include <nlohmann/json.hpp>
#include "sp/net/clock.h"
#include "sp/net/discovery.h"
#include "sp/net/hub_server.h"
#include "sp/net/token.h"

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

namespace {

// A signal handler may only touch a lock-free atomic. run() polls it every turn.
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

struct StdoutLog final : sp::ports::AuditLog {
	void append(const std::string& line) override {
		std::fputs(line.c_str(), stdout);
		std::fputc('\n', stdout);
		std::fflush(stdout);
	}
};

int usage() {
	std::fputs("usage: sp-hubd [--dir <discovery dir>] [--token <token file>] [--label <label>] [--cpu-log-s <seconds>]\n"
	           "              [--transport stopped|playing] [--tempo <bpm>] [--loop-bars <bars>] [--host <name>]\n"
	           "              [--masking host|on]\n",
	           stderr);
	return 2;
}

// Stopped reports no loop, as hosts do while stopped (docs/spikes/03-track-info-transport.md). Playing
// loops [0, bars) for ever.
class FakeTransport final : public sp::ports::TransportSource {
public:
	FakeTransport(const sp::ports::Clock& clock, bool playing, double bpm, int bars)
	    : clock_(clock), start_(clock.now()), playing_(playing), bpm_(bpm),
	      loop_samples_(std::llround(bars * 4 * 60.0 / bpm * kRate)) {}

	sp::TransportView read() const override {
		sp::TransportView t;
		t.tempo_bpm = bpm_;
		t.sample_rate = kRate;
		if (!playing_) return t;
		t.playing = true;
		const auto played = static_cast<std::int64_t>(static_cast<double>(clock_.now().v - start_.v) * kRate / 1000.0);
		t.position = {played % loop_samples_};
		t.loop = *sp::LoopRange::make({0}, {loop_samples_});
		return t;
	}

private:
	static constexpr double kRate = 48000.0;
	const sp::ports::Clock& clock_;
	sp::Millis start_;
	bool playing_;
	double bpm_;
	std::int64_t loop_samples_;
};

} // namespace

int main(int argc, char** argv) {
	std::filesystem::path dir, token_path;
	std::string label = "sp-hubd", host = "sp-hubd";
	long cpu_log_s = 60;
	bool playing = false, masking_on = false;
	double tempo = 120.0;
	int loop_bars = 4;
	try {
		for (int i = 1; i < argc; ++i) {
			const std::string arg = argv[i];
			if (i + 1 >= argc) return usage();
			const char* value = argv[++i];
			if (arg == "--dir") dir = value;
			else if (arg == "--token") token_path = value;
			else if (arg == "--label") label = value;
			else if (arg == "--cpu-log-s") cpu_log_s = std::stol(value);
			else if (arg == "--transport" && (std::string(value) == "playing" || std::string(value) == "stopped"))
				playing = std::string(value) == "playing";
			else if (arg == "--tempo") tempo = std::stod(value);
			else if (arg == "--loop-bars") loop_bars = std::stoi(value);
			else if (arg == "--host") host = value;
			else if (arg == "--masking" && (std::string(value) == "host" || std::string(value) == "on"))
				masking_on = std::string(value) == "on";
			else return usage();
		}
		if (!(tempo > 0) || loop_bars < 1) return usage();
		if (dir.empty()) dir = sp::net::user_discovery_dir();
		if (token_path.empty()) token_path = sp::net::user_token_path();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "sp-hubd: %s\n", e.what());
		return usage();
	}

	auto listener = sp::net::Listener::bind_first_free();
	if (!listener) {
		std::fputs("sp-hubd: every port in 47900..47909 is taken\n", stderr);
		return 1;
	}
	const int port = listener->port();

	sp::hub::HubConfig config;
	std::random_device rd;
	for (auto& b : config.info.session.u.bytes) b = static_cast<std::uint8_t>(rd());
	config.info.label = label;
	config.info.pid = static_cast<std::uint32_t>(getpid());
	config.info.version = "0.0.0-hubd";
	config.instance = std::to_string(config.info.pid) + "-hubd";
	config.masking_verified = masking_on || sp::hub::masking_verified(host);

	sp::ports::HubRecord record;
	record.session = config.info.session;
	record.label = label;
	record.instance = config.instance;
	record.pid = config.info.pid;
	record.listening = sp::ports::Listening{port, "http://127.0.0.1:" + std::to_string(port) + "/mcp"};
	record.started_unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
	                             std::chrono::system_clock::now().time_since_epoch()).count();
	record.version = config.info.version;

	sp::net::SteadyClock clock;
	sp::net::FileToken token(token_path);
	sp::net::FileDiscoveryStore discovery(dir);
	StdoutLog log;
	try {
		discovery.publish(record);
	} catch (const std::exception& e) {
		std::fprintf(stderr, "sp-hubd: cannot publish the discovery record: %s\n", e.what());
		return 1;
	}
	std::signal(SIGINT, on_signal);
	std::signal(SIGTERM, on_signal);

	FakeTransport transport(clock, playing, tempo, loop_bars);
	sp::net::HubServer server(std::move(*listener), config, transport, clock, token, discovery, log);
	log.append(nlohmann::json{{"ev", "listening"}, {"port", port}, {"instance", config.instance}, {"t_ms", clock.now().v},
	                          {"transport", playing ? "playing" : "stopped"}, {"tempo_bpm", tempo}, {"loop_bars", loop_bars},
	                          {"host", host}, {"masking_verified", config.masking_verified}}
	               .dump());
	server.run(g_stop, sp::Millis{cpu_log_s * 1000});
	discovery.withdraw(config.instance);
	log.append(nlohmann::json{{"ev", "stopped"}, {"t_ms", clock.now().v}}.dump());
	return 0;
}
