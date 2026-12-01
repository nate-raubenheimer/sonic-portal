// FileDiscoveryStore against temp directories: round trips, schema fields, stale records and torn reads.
// Part of test-net (net.unit). The parser rejects a record whose port is outside 47900..47909, so these
// tests bind the production range, not test_ports.h. The sp-ports resource lock in net/CMakeLists.txt
// keeps the other tests on that range from running at the same time.
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include "sp/net/discovery.h"
#include "sp/net/listener.h"

#ifdef _WIN32
#include <process.h>
#else
#include <csignal>
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace sp;
using namespace sp::net;
using ports::HubRecord;
namespace fs = std::filesystem;

namespace {

// A fresh directory under the system temp directory, never the user's real discovery directory.
struct TempDir {
	fs::path path;
	TempDir() {
		std::random_device rd;
		path = fs::temp_directory_path() / ("sp-discovery-test-" + std::to_string(rd()) + std::to_string(rd()));
		fs::create_directories(path);
	}
	TempDir(const TempDir&) = delete;
	TempDir& operator=(const TempDir&) = delete;
	~TempDir() {
		std::error_code ignored;
		fs::remove_all(path, ignored);
	}
};

std::uint32_t own_pid() {
#ifdef _WIN32
	return static_cast<std::uint32_t>(::_getpid());
#else
	return static_cast<std::uint32_t>(::getpid());
#endif
}

SessionId session(std::uint8_t first, std::uint8_t last = 0) {
	SessionId s;
	s.u.bytes[0] = first;
	s.u.bytes[15] = last;
	return s;
}

HubRecord standby_record(std::string instance, std::uint32_t pid) {
	HubRecord r;
	r.session = session(0xab, 0x01);
	r.label = "Song A";
	r.instance = std::move(instance);
	r.pid = pid;
	r.started_unix_ms = 1764000000000;
	r.version = "0.1.0";
	return r;
}

HubRecord listening_record(std::string instance, std::uint32_t pid, int port) {
	HubRecord r = standby_record(std::move(instance), pid);
	r.listening = ports::Listening{port, "http://127.0.0.1:" + std::to_string(port) + "/mcp"};
	return r;
}

std::vector<std::string> instances(const std::vector<HubRecord>& records) {
	std::vector<std::string> out;
	for (const HubRecord& r : records) out.push_back(r.instance);
	return out;
}

nlohmann::json read_json(const fs::path& file) {
	std::ifstream in(file, std::ios::binary);
	return nlohmann::json::parse(std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
}

} // namespace

TEST_CASE("A published record reads back field for field") {
	TempDir dir;
	auto listener = Listener::bind_first_free();
	REQUIRE(listener);
	FileDiscoveryStore store(dir.path);

	HubRecord hub = listening_record("4925-ma2", own_pid(), listener->port());
	hub.forked_from = session(0xcd, 0x02);
	store.publish(hub);

	auto live = store.list_live();
	REQUIRE(live.size() == 1);
	const HubRecord& got = live[0];
	CHECK(got.session == hub.session);
	CHECK(got.label == "Song A");
	CHECK(got.instance == "4925-ma2");
	CHECK(got.pid == own_pid());
	REQUIRE(got.listening);
	CHECK(got.listening->port == listener->port());
	CHECK(got.listening->mcp_url == hub.listening->mcp_url);
	CHECK(got.forked_from == hub.forked_from);
	CHECK(got.started_unix_ms == 1764000000000);
	CHECK(got.version == "0.1.0");
}

TEST_CASE("Record files carry the schema's fields: a standby record has no port and no mcp_url") {
	TempDir dir;
	auto listener = Listener::bind_first_free();
	REQUIRE(listener);
	FileDiscoveryStore store(dir.path);
	store.publish(listening_record("1-listen", own_pid(), listener->port()));
	store.publish(standby_record("1-standby", own_pid()));

	auto listening = read_json(dir.path / "hubs" / "1-listen.json");
	CHECK(listening["session"] == "ab000000-0000-0000-0000-000000000001");
	CHECK(listening["standby"] == false);
	CHECK(listening["port"] == listener->port());
	CHECK(listening["mcp_url"] == "http://127.0.0.1:" + std::to_string(listener->port()) + "/mcp");
	CHECK_FALSE(listening.contains("forked_from"));

	auto standby = read_json(dir.path / "hubs" / "1-standby.json");
	CHECK(standby["standby"] == true);
	CHECK_FALSE(standby.contains("port"));
	CHECK_FALSE(standby.contains("mcp_url"));
	for (const char* key : {"session", "label", "instance", "pid", "started_unix_ms", "version"}) CHECK(standby.contains(key));

	auto live = store.list_live();
	CHECK(instances(live) == std::vector<std::string>{"1-listen", "1-standby"});
	CHECK(live[1].standby());
}

TEST_CASE("Publishing again replaces the record, and withdraw removes it however often it runs") {
	TempDir dir;
	auto listener = Listener::bind_first_free();
	REQUIRE(listener);
	FileDiscoveryStore store(dir.path);

	store.publish(standby_record("7-ma1", own_pid()));
	store.publish(listening_record("7-ma1", own_pid(), listener->port()));
	auto live = store.list_live();
	REQUIRE(live.size() == 1);
	CHECK_FALSE(live[0].standby());

	store.withdraw("7-ma1");
	CHECK(store.list_live().empty());
	store.withdraw("7-ma1");
	CHECK(store.list_live().empty());
}

TEST_CASE("A missing discovery directory lists no hubs") {
	TempDir dir;
	CHECK(FileDiscoveryStore(dir.path / "never-created").list_live().empty());
}

TEST_CASE("publish refuses an instance that is not a plain file name and an mcp_url for another port") {
	TempDir dir;
	FileDiscoveryStore store(dir.path);
	for (const char* bad : {"../escape", "12-UPPER", "nodigits-x", "12-", "-x", "12-a/b", ""})
		CHECK_THROWS_AS(store.publish(standby_record(bad, own_pid())), std::invalid_argument);

	HubRecord wrong_url = listening_record("1-ma1", own_pid(), 47900);
	wrong_url.listening->mcp_url = "http://evil.example/mcp";
	CHECK_THROWS_AS(store.publish(wrong_url), std::invalid_argument);
	CHECK_FALSE(fs::exists(dir.path / "hubs" / "1-ma1.json"));
}

TEST_CASE("Files that are not valid records are skipped") {
	TempDir dir;
	FileDiscoveryStore store(dir.path);
	store.publish(standby_record("1-good", own_pid()));

	auto write = [&](const std::string& name, const std::string& text) { std::ofstream(dir.path / "hubs" / name) << text; };
	nlohmann::json valid = read_json(dir.path / "hubs" / "1-good.json");
	write("2-torn.json", valid.dump().substr(0, 40));
	write("3-renamed.json", valid.dump());   // its instance field says 1-good
	write("4-temp.json.tmp", valid.dump());
	nlohmann::json foreign_url = valid;
	foreign_url["instance"] = "5-url";
	foreign_url["standby"] = false;
	foreign_url["port"] = 47900;
	foreign_url["mcp_url"] = "http://10.0.0.1:47900/mcp";
	write("5-url.json", foreign_url.dump());
	nlohmann::json standby_with_port = valid;
	standby_with_port["instance"] = "6-mixed";
	standby_with_port["port"] = 47900;
	write("6-mixed.json", standby_with_port.dump());

	CHECK(instances(store.list_live()) == std::vector<std::string>{"1-good"});
}

TEST_CASE("A record whose port refuses is dropped, and its file stays while its process lives") {
	TempDir dir;
	FileDiscoveryStore store(dir.path);
	auto listener = Listener::bind_first_free();
	REQUIRE(listener);
	int port = listener->port();
	store.publish(listening_record("1-ma1", own_pid(), port));
	CHECK(store.list_live().size() == 1);

	listener.reset();
	CHECK(store.list_live().empty());
	CHECK(fs::exists(dir.path / "hubs" / "1-ma1.json"));
}

// A reader opens the record by name while a writer replaces it 1 000 times. Each version has a label
// of a different length, so a torn read fails to parse or disagrees with its own length field.
TEST_CASE("A reader racing 1 000 publishes never sees a partial file") {
	TempDir dir;
	FileDiscoveryStore store(dir.path);
	auto version = [](int i) {
		HubRecord r = standby_record("1-race", own_pid());
		r.label = std::string(static_cast<std::size_t>(1 + (i % 7) * 9000), 'x');
		r.version = std::to_string(r.label.size());
		return r;
	};
	store.publish(version(0));

	std::atomic<bool> done{false};
	std::thread writer([&] {
		for (int i = 1; i <= 1000; ++i) store.publish(version(i));
		done = true;
	});
	int reads = 0, listings = 0, bad = 0;
	FileDiscoveryStore reader(dir.path);
	while (!done) {
		std::ifstream in(dir.path / "hubs" / "1-race.json", std::ios::binary);
		auto j = nlohmann::json::parse(std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()},
		                               nullptr, false);
		if (j.is_discarded() || !j.is_object() || std::to_string(j.value("label", "").size()) != j.value("version", ""))
			++bad;
		++reads;
		if (reads % 4 == 0) {
			auto live = reader.list_live();
			if (live.size() != 1 || std::to_string(live[0].label.size()) != live[0].version) ++bad;
			++listings;
		}
	}
	writer.join();
	INFO(reads << " reads and " << listings << " listings during the race");
	CHECK(reads > 100);
	CHECK(bad == 0);
	std::vector<std::string> left;
	for (const auto& entry : fs::directory_iterator(dir.path / "hubs")) left.push_back(entry.path().filename().string());
	CHECK(left == std::vector<std::string>{"1-race.json"});
}

#ifndef _WIN32

namespace {

// Forks a child that publishes its own record and then waits to be killed. Returns once the record exists.
pid_t spawn_publisher(const fs::path& dir) {
	int ready[2];
	REQUIRE(::pipe(ready) == 0);
	pid_t child = ::fork();
	REQUIRE(child >= 0);
	if (child == 0) {
		::close(ready[0]);
		try {
			auto me = static_cast<std::uint32_t>(::getpid());
			FileDiscoveryStore(dir).publish(standby_record(std::to_string(me) + "-child", me));
			char ok = 1;
			if (::write(ready[1], &ok, 1) != 1) ::_exit(1);
			for (;;) ::pause();
		} catch (...) {
			::_exit(1);
		}
	}
	::close(ready[1]);
	char ok = 0;
	REQUIRE(::read(ready[0], &ok, 1) == 1);
	::close(ready[0]);
	return child;
}

} // namespace

TEST_CASE("A record whose pid is dead is dropped and its file removed") {
	TempDir dir;
	pid_t child = ::fork();
	REQUIRE(child >= 0);
	if (child == 0) ::_exit(0);
	REQUIRE(::waitpid(child, nullptr, 0) == child);

	FileDiscoveryStore store(dir.path);
	store.publish(standby_record(std::to_string(child) + "-dead", static_cast<std::uint32_t>(child)));
	store.publish(standby_record("1-alive", own_pid()));
	CHECK(instances(store.list_live()) == std::vector<std::string>{"1-alive"});
	CHECK_FALSE(fs::exists(dir.path / "hubs" / (std::to_string(child) + "-dead.json")));
}

TEST_CASE("Two processes publish, and after kill -9 of one the other's next list_live drops it") {
	TempDir dir;
	FileDiscoveryStore store(dir.path);
	store.publish(standby_record(std::to_string(own_pid()) + "-parent", own_pid()));
	pid_t child = spawn_publisher(dir.path);
	std::string child_instance = std::to_string(child) + "-child";

	auto both = instances(store.list_live());
	CHECK(both.size() == 2);
	CHECK(std::find(both.begin(), both.end(), child_instance) != both.end());

	REQUIRE(::kill(child, SIGKILL) == 0);
	REQUIRE(::waitpid(child, nullptr, 0) == child);
	CHECK(instances(store.list_live()) == std::vector<std::string>{std::to_string(own_pid()) + "-parent"});
}

#endif

#ifdef __APPLE__
TEST_CASE("user_discovery_dir takes the account's home, not $HOME") {
	const char* saved = std::getenv("HOME");
	std::string home = saved ? saved : "";
	::setenv("HOME", "/nonexistent-sandbox-container", 1);
	fs::path dir = user_discovery_dir();
	if (saved) ::setenv("HOME", home.c_str(), 1);
	CHECK(dir.string().rfind("/nonexistent-sandbox-container", 0) != 0);
	CHECK(dir.filename() == "SonicPortal");
	CHECK(dir.parent_path().filename() == "Caches");
}
#endif
