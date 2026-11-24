// sp-hubd: the same Hub the master plugin hosts, in its own process.
//
// usage: sp-hubd [--dir <discovery dir>] [--token <token file>] [--label <label>] [--cpu-log-s <seconds>]
//
// Binds the first free port in 47900..47909, publishes a discovery record in --dir (default: the user's
// discovery directory), and serves tracks until SIGINT or SIGTERM, then withdraws the record. --token
// defaults to the user's token file. Every hub event is one JSON line on stdout: listening, sent
// (welcome and reject), track_lost, skipped, and hub_cpu every --cpu-log-s seconds (default 60).
#include <atomic>
#include <chrono>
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
	std::fputs("usage: sp-hubd [--dir <discovery dir>] [--token <token file>] [--label <label>] [--cpu-log-s <seconds>]\n", stderr);
	return 2;
}

} // namespace

int main(int argc, char** argv) {
	std::filesystem::path dir, token_path;
	std::string label = "sp-hubd";
	long cpu_log_s = 60;
	try {
		for (int i = 1; i < argc; ++i) {
			const std::string arg = argv[i];
			if (i + 1 >= argc) return usage();
			const char* value = argv[++i];
			if (arg == "--dir") dir = value;
			else if (arg == "--token") token_path = value;
			else if (arg == "--label") label = value;
			else if (arg == "--cpu-log-s") cpu_log_s = std::stol(value);
			else return usage();
		}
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

	sp::net::HubServer server(std::move(*listener), config, clock, token, discovery, log);
	log.append(nlohmann::json{{"ev", "listening"}, {"port", port}, {"instance", config.instance}, {"t_ms", clock.now().v}}.dump());
	server.run(g_stop, sp::Millis{cpu_log_s * 1000});
	discovery.withdraw(config.instance);
	log.append(nlohmann::json{{"ev", "stopped"}, {"t_ms", clock.now().v}}.dump());
	return 0;
}
