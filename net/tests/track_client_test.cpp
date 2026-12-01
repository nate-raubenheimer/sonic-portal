// TrackClient against an in-process scripted hub on raw loopback sockets, with a fake clock, a fake token
// file and fake discovery. The hub writes exactly the bytes each test gives it, so torn lines are real.
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>
#include <nlohmann/json.hpp>
#include "socket.h"
#include "sp/net/track_client.h"
#include "sp/wire_codec.h"
#include "test_ports.h"

using namespace sp;
using namespace sp::net;
using sp::net::test::first_test_port;

namespace {

const std::string kToken(64, 'b');

struct FakeClock : ports::Clock {
	Millis t{0};
	Millis now() const override { return t; }
};
struct FakeToken : ports::TokenFile {
	bool corrupt = false;
	std::string read_or_create() override {
		if (corrupt) throw std::system_error(std::make_error_code(std::errc::invalid_argument), "token file holds no token");
		return kToken;
	}
};
struct FakeDiscovery : ports::DiscoveryStore {
	const FakeClock& clock;
	std::vector<ports::HubRecord> live;
	bool unreadable = false;
	std::vector<Millis> reads;   // when list_live ran
	explicit FakeDiscovery(const FakeClock& c) : clock(c) {}
	void publish(const ports::HubRecord&) override {}
	void withdraw(const std::string&) override {}
	std::vector<ports::HubRecord> list_live() override {
		reads.push_back(clock.now());
		if (unreadable) throw std::filesystem::filesystem_error("unreadable", std::error_code{});
		return live;
	}
};
// Records what the client hands the track, and acks each layer_set with what `answer` holds.
struct FakeInbox : AgentInbox {
	std::vector<wire::LayerSet> sets;
	std::vector<bool> enables;
	std::vector<std::pair<bool, Millis>> links;
	wire::LayerAck answer{TrialId{0}, LayerOp::Trial, true, std::nullopt, 0};
	wire::LayerAck layer_set(const wire::LayerSet& set) override {
		sets.push_back(set);
		return answer;
	}
	void agent_enable(bool enabled) override { enables.push_back(enabled); }
	void hub_link(bool registered, Millis now) override { links.emplace_back(registered, now); }
	std::vector<WindowSpec> arms;
	std::vector<WindowId> cancels;
	std::vector<WindowReport> ready;   // handed over, and emptied, on the next window_reports()
	int report_calls = 0;
	void window_arm(const WindowSpec& spec) override { arms.push_back(spec); }
	void window_cancel(WindowId window) override { cancels.push_back(window); }
	std::vector<WindowReport> window_reports() override {
		++report_calls;
		return std::exchange(ready, {});
	}
};
struct Audit : ports::AuditLog {
	std::vector<nlohmann::json> lines;
	void append(const std::string& line) override { lines.push_back(nlohmann::json::parse(line)); }
	std::size_t count(const std::string& ev) const {
		return static_cast<std::size_t>(std::count_if(lines.begin(), lines.end(), [&](const auto& l) { return l["ev"] == ev; }));
	}
};

SessionId hub_session() { SessionId s; s.u.bytes.fill(7); return s; }

ports::HubRecord record(std::string instance, int port) {
	ports::HubRecord r;
	r.session = hub_session();
	r.instance = std::move(instance);
	r.pid = 4242;
	r.listening = ports::Listening{port, "http://127.0.0.1:" + std::to_string(port) + "/mcp"};
	return r;
}

// One listening socket and at most one accepted connection. Every complete line it reads is parsed.
class ScriptedHub {
public:
	explicit ScriptedHub(int port) : port_(port), listener_(os::open_socket(SOCK_STREAM)) {
		REQUIRE(listener_ != kNoSocket);
#ifndef _WIN32
		os::set_int_option(listener_, SOL_SOCKET, SO_REUSEADDR, 1);   // the last test's connections may be in TIME_WAIT
#endif
		REQUIRE(os::bind_loopback(listener_, port));
		REQUIRE(::listen(os::native(listener_), 4) == 0);
		REQUIRE(os::set_nonblocking(listener_));
	}
	ScriptedHub(const ScriptedHub&) = delete;
	ScriptedHub& operator=(const ScriptedHub&) = delete;
	~ScriptedHub() {
		drop();
		os::close_socket(listener_);
	}

	int port() const { return port_; }
	bool connected() const { return conn_ != kNoSocket; }

	void poll() {
		for (SocketHandle s; (s = os::accept_one(listener_)) != kNoSocket;) {
			drop();
			REQUIRE(os::set_nonblocking(s));
			conn_ = s;
			++connections;
		}
		if (conn_ == kNoSocket) return;
		char buf[4096];
		for (;;) {
			std::ptrdiff_t n = os::recv_some(conn_, buf, sizeof buf);
			if (n < 0 && os::would_block(os::error_code())) break;
			if (n <= 0) {
				drop();
				++peer_closes;
				return;
			}
			buf_.append(buf, static_cast<std::size_t>(n));
		}
		for (std::size_t nl; (nl = buf_.find('\n')) != std::string::npos; buf_.erase(0, nl + 1)) {
			auto parsed = wire::parse_to_hub(std::string_view(buf_).substr(0, nl));
			REQUIRE(std::holds_alternative<wire::Envelope<wire::ToHub>>(parsed));
			got.push_back(std::get<wire::Envelope<wire::ToHub>>(std::move(parsed)));
		}
	}

	void send_raw(std::string_view bytes) {
		REQUIRE(connected());
		REQUIRE(os::send_some(conn_, bytes.data(), bytes.size()) == static_cast<std::ptrdiff_t>(bytes.size()));
	}
	// Returns the envelope id it sent.
	Seq send(wire::ToTrack msg) {
		send_raw(wire::serialize(wire::Envelope<wire::ToTrack>{Seq{++seq_}, std::nullopt, std::move(msg)}) + "\n");
		return Seq{seq_};
	}
	void drop() {
		os::close_socket(conn_);
		conn_ = kNoSocket;
		buf_.clear();
	}

	template <class T> std::vector<T> all() const {
		std::vector<T> out;
		for (const auto& e : got)
			if (auto* m = std::get_if<T>(&e.body)) out.push_back(*m);
		return out;
	}

	std::vector<wire::Envelope<wire::ToHub>> got;
	int connections = 0;
	int peer_closes = 0;

private:
	int port_;
	SocketHandle listener_;
	SocketHandle conn_ = kNoSocket;
	std::string buf_;
	std::uint64_t seq_ = 0;
};

wire::Welcome welcome(const wire::Hello& h, bool bind = true) {
	return wire::Welcome{1, wire::HubInfo{hub_session(), "Scripted", 4242, "test"}, TrackId::from_uid(h.uid), bind, 1000};
}

wire::TrackState state_named(std::string name) {
	wire::TrackState s;
	s.info.name = std::move(name);
	s.info.name_source = InfoSource::Host;
	return s;
}

struct Rig {
	FakeClock clock;
	FakeToken token;
	FakeDiscovery discovery{clock};
	FakeInbox inbox;
	Audit audit;
	ScriptedHub hub;
	TrackClient client;

	explicit Rig(int hub_port = first_test_port(), int scan_first = first_test_port(), int scan_last = first_test_port() + 3)
	    : hub(hub_port), client(config(scan_first, scan_last), clock, discovery, token, inbox, audit) {}

	static TrackClientConfig config(int scan_first, int scan_last) {
		TrackClientConfig c;
		c.hello.uid.u.bytes.fill(3);
		c.hello.pid = 100;
		c.hello.parent_pid = 1;
		c.hello.format = wire::HostFamily::Clap;
		c.hello.plugin_version = "0.1.0";
		c.scan_first = scan_first;
		c.scan_last = scan_last;
		c.seed = 12345;
		return c;
	}

	// Turns the client and the hub until `done`, for at most 3 s of real time. The fake clock stands still.
	bool pump(const std::function<bool()>& done) {
		auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (!done()) {
			if (std::chrono::steady_clock::now() > deadline) return false;
			client.turn(Millis{1});
			hub.poll();
		}
		return true;
	}
	// Moves the fake clock forward 1 ms at a time, turning both sides at each step.
	void advance(std::int64_t ms) {
		for (std::int64_t i = 0; i < ms; ++i) {
			++clock.t.v;
			client.turn(Millis{0});
			hub.poll();
		}
	}
	std::size_t hellos() const { return hub.all<wire::Hello>().size(); }
	LinkPhase phase() const { return client.status().phase; }

	void register_track() {
		discovery.live = {record("100-hub", hub.port())};
		REQUIRE(pump([&] { return hellos() == 1; }));
		hub.send(welcome(hub.all<wire::Hello>()[0]));
		REQUIRE(pump([&] { return phase() == LinkPhase::Registered; }));
	}
};

} // namespace

TEST_CASE("a track finds its hub through discovery, says hello, and reports its state", "[track_client]") {
	Rig rig;
	rig.client.set_state(state_named("Lead Vocal"));
	rig.discovery.live = {record("100-hub", rig.hub.port())};
	REQUIRE(rig.pump([&] { return rig.hellos() == 1; }));
	const wire::Hello hello = rig.hub.all<wire::Hello>()[0];
	CHECK(hello.token == kToken);
	CHECK(hello.uid == Rig::config(0, 0).hello.uid);
	CHECK((hello.proto.min == 1 && hello.proto.max == 1));
	CHECK(hello.format == wire::HostFamily::Clap);
	CHECK(!hello.resume.bound_session);
	CHECK(rig.phase() == LinkPhase::Connecting);
	CHECK(rig.hub.all<wire::TrackState>().empty());   // nothing but hello before the welcome

	rig.hub.send(welcome(hello));
	REQUIRE(rig.pump([&] { return rig.hub.all<wire::TrackState>().size() == 1; }));
	CHECK(rig.phase() == LinkPhase::Registered);
	CHECK(rig.client.status().track_id == TrackId::from_uid(hello.uid));
	CHECK(rig.hub.all<wire::TrackState>()[0].info.name == "Lead Vocal");

	SECTION("a ping gets a pong with the same n") {
		rig.hub.send(wire::Heartbeat{false, 41});
		REQUIRE(rig.pump([&] { return rig.hub.all<wire::Heartbeat>().size() == 1; }));
		const auto& env = rig.hub.got.back();
		CHECK(std::get<wire::Heartbeat>(env.body).is_pong);
		CHECK(std::get<wire::Heartbeat>(env.body).n == 41);
		CHECK(!env.re);
	}
	SECTION("track_state goes out on every change, and only then") {
		rig.client.set_state(state_named("Lead Vocal"));
		rig.client.set_state(state_named("Lead Vox"));
		rig.client.set_state(state_named("Lead Vox"));
		REQUIRE(rig.pump([&] { return rig.hub.all<wire::TrackState>().size() == 2; }));
		rig.advance(50);
		REQUIRE(rig.hub.all<wire::TrackState>().size() == 2);
		CHECK(rig.hub.all<wire::TrackState>()[1].info.name == "Lead Vox");
	}
}

TEST_CASE("backoff starts at 250 ms, doubles to 2 s, and only ever shortens with jitter", "[track_client]") {
	Rig rig;   // discovery lists no hub, so every attempt ends in Searching
	rig.client.turn(Millis{0});   // the first attempt starts at once
	rig.advance(8000);
	const auto& at = rig.discovery.reads;
	REQUIRE(at.size() >= 6);
	CHECK(at[0].v == 0);
	const std::int64_t full[] = {250, 500, 1000, 2000, 2000};
	for (std::size_t i = 0; i < 5; ++i) {
		const std::int64_t gap = at[i + 1].v - at[i].v;
		INFO("attempt " << i + 1 << " came " << gap << " ms after the one before");
		CHECK(gap <= full[i]);
		CHECK(gap >= full[i] - full[i] / 4);
	}
	CHECK(rig.phase() == LinkPhase::Searching);
	CHECK(rig.audit.count("net_link") == 1);   // the same status again is not logged again
}

TEST_CASE("after losing the hub, a bound track reconnects after the first backoff step and resumes its binding", "[track_client]") {
	Rig rig;
	rig.register_track();
	rig.hub.drop();
	REQUIRE(rig.pump([&] { return rig.phase() == LinkPhase::Searching; }));
	rig.advance(187);
	CHECK(rig.hellos() == 1);
	rig.advance(63);
	REQUIRE(rig.pump([&] { return rig.hellos() == 2; }));
	CHECK(rig.hub.all<wire::Hello>()[1].resume.bound_session == hub_session());
}

TEST_CASE("a hub that goes silent for 5 s is dropped", "[track_client]") {
	Rig rig;
	rig.register_track();
	rig.advance(4999);
	CHECK(rig.phase() == LinkPhase::Registered);
	rig.advance(1);
	CHECK(rig.phase() == LinkPhase::Searching);
	REQUIRE(rig.pump([&] { return rig.hub.peer_closes == 1; }));
}

TEST_CASE("a reject stops retries until discovery changes", "[track_client]") {
	Rig rig;
	rig.discovery.live = {record("100-hub", rig.hub.port())};
	REQUIRE(rig.pump([&] { return rig.hellos() == 1; }));
	rig.hub.send(wire::Reject{wire::RejectCode::BadToken, "The token does not match."});
	REQUIRE(rig.pump([&] { return rig.phase() == LinkPhase::Rejected; }));
	CHECK(rig.client.status().reject == wire::RejectCode::BadToken);
	CHECK(rig.audit.lines.back()["code"] == "bad_token");

	rig.advance(10000);
	CHECK(rig.hellos() == 1);
	CHECK(rig.hub.connections == 1);
	CHECK(rig.phase() == LinkPhase::Rejected);

	rig.discovery.live = {record("101-hub", rig.hub.port())};   // a new hub instance on the same port
	rig.advance(kRejectedRecheck.v);
	REQUIRE(rig.pump([&] { return rig.hellos() == 2; }));
	CHECK(rig.phase() == LinkPhase::Connecting);
}

TEST_CASE("a torn line is buffered, not parsed", "[track_client]") {
	Rig rig;
	rig.discovery.live = {record("100-hub", rig.hub.port())};
	REQUIRE(rig.pump([&] { return rig.hellos() == 1; }));
	const std::string line = wire::serialize(wire::Envelope<wire::ToTrack>{Seq{1}, Seq{1}, welcome(rig.hub.all<wire::Hello>()[0])}) + "\n";
	rig.hub.send_raw(line.substr(0, line.size() / 2));
	rig.advance(100);
	CHECK(rig.phase() == LinkPhase::Connecting);
	CHECK(rig.audit.count("net_skipped") == 0);
	rig.hub.send_raw(line.substr(line.size() / 2));
	REQUIRE(rig.pump([&] { return rig.phase() == LinkPhase::Registered; }));
	CHECK(rig.audit.count("net_skipped") == 0);
}

TEST_CASE("a corrupt token file becomes the status and the log, never an exception", "[track_client]") {
	Rig rig;
	rig.token.corrupt = true;
	rig.discovery.live = {record("100-hub", rig.hub.port())};
	REQUIRE_NOTHROW(rig.advance(5000));
	CHECK(rig.phase() == LinkPhase::NoToken);
	CHECK(rig.client.status().detail.find("token file holds no token") != std::string::npos);
	CHECK(rig.audit.count("token_error") == 1);   // logged once, though every attempt fails
	CHECK(rig.hub.connections == 0);

	rig.token.corrupt = false;
	rig.advance(2000);
	REQUIRE(rig.pump([&] { return rig.hellos() == 1; }));
}

TEST_CASE("when discovery cannot be read, the track scans the ports for a hub", "[track_client]") {
	Rig rig(first_test_port() + 2);
	rig.discovery.unreadable = true;
	REQUIRE(rig.pump([&] { return rig.hellos() == 1; }));
	rig.hub.send(welcome(rig.hub.all<wire::Hello>()[0]));
	REQUIRE(rig.pump([&] { return rig.phase() == LinkPhase::Registered; }));
	CHECK(rig.client.status().port == first_test_port() + 2);
}

TEST_CASE("two open projects make the track ask instead of connect", "[track_client]") {
	Rig rig;
	auto other = record("200-hub", rig.hub.port() + 1);
	other.session.u.bytes.fill(9);
	rig.discovery.live = {record("100-hub", rig.hub.port()), other};
	rig.advance(1000);
	CHECK(rig.phase() == LinkPhase::PickHub);
	CHECK(rig.hub.connections == 0);
}

TEST_CASE("a layer_set goes to the inbox and its ack answers it by id", "[track_client]") {
	Rig rig;
	rig.register_track();
	rig.inbox.answer = wire::LayerAck{TrialId{7}, LayerOp::Trial, false, std::string(kLayerOutsideLimits), 3};
	wire::LayerSet set{TrialId{7}, LayerOp::Trial, {}, 120, 4};
	set.layer.level = DbDelta{4.0};
	const Seq id = rig.hub.send(set);
	REQUIRE(rig.pump([&] { return rig.hub.all<wire::LayerAck>().size() == 1; }));
	REQUIRE(rig.inbox.sets.size() == 1);
	CHECK(rig.inbox.sets[0].trial == TrialId{7});
	CHECK(rig.inbox.sets[0].layer.level == DbDelta{4.0});
	CHECK(rig.inbox.sets[0].ramp_ms == 120);
	CHECK(rig.inbox.sets[0].layer_rev == 4);

	const auto& env = rig.hub.got.back();
	CHECK(env.re == id);
	const auto& ack = std::get<wire::LayerAck>(env.body);
	CHECK(ack.trial == TrialId{7});
	CHECK(!ack.ok);
	CHECK(ack.error == std::string(kLayerOutsideLimits));
	CHECK(ack.layer_rev == 3);
}

TEST_CASE("agent_enable goes to the inbox", "[track_client]") {
	Rig rig;
	rig.register_track();
	rig.hub.send(wire::AgentEnable{false});
	rig.hub.send(wire::AgentEnable{true});
	REQUIRE(rig.pump([&] { return rig.inbox.enables.size() == 2; }));
	CHECK(rig.inbox.enables == std::vector<bool>{false, true});
}

TEST_CASE("window_arm and window_cancel go to the inbox", "[track_client]") {
	Rig rig;
	rig.register_track();
	WindowSpec spec;
	spec.id = WindowId{41};
	spec.start = SamplePos{1024 * 375};
	spec.length_samples = 384000;
	rig.hub.send(wire::WindowArm{spec});
	rig.hub.send(wire::WindowCancel{WindowId{41}});
	REQUIRE(rig.pump([&] { return rig.inbox.cancels.size() == 1; }));
	REQUIRE(rig.inbox.arms.size() == 1);
	CHECK(rig.inbox.arms[0].id == WindowId{41});
	CHECK(rig.inbox.arms[0].start == SamplePos{1024 * 375});
	CHECK(rig.inbox.arms[0].length_samples == 384000);
	CHECK(rig.inbox.cancels[0] == WindowId{41});
}

TEST_CASE("window reports go to the hub in order, and wait in the inbox while unregistered", "[track_client]") {
	Rig rig;
	rig.inbox.ready.push_back(wire::WindowAbort{WindowId{1}, wire::AbortReason::Missed});
	rig.discovery.live = {record("100-hub", rig.hub.port())};
	REQUIRE(rig.pump([&] { return rig.hellos() == 1; }));
	CHECK(rig.phase() == LinkPhase::Connecting);
	CHECK(rig.inbox.report_calls == 0);   // not registered, so the report stays where it is
	CHECK(rig.inbox.ready.size() == 1);

	rig.hub.send(welcome(rig.hub.all<wire::Hello>()[0]));
	REQUIRE(rig.pump([&] { return rig.phase() == LinkPhase::Registered; }));
	Metrics metrics;
	metrics.lufs = -14.5;
	rig.inbox.ready.push_back(wire::WindowResult{WindowId{2}, metrics, *CellMatrix::make(0, {}), false});
	REQUIRE(rig.pump([&] { return rig.hub.all<wire::WindowResult>().size() == 1; }));
	const auto aborts = rig.hub.all<wire::WindowAbort>();
	REQUIRE(aborts.size() == 1);
	CHECK(aborts[0].window == WindowId{1});
	CHECK(aborts[0].reason == wire::AbortReason::Missed);
	CHECK(rig.hub.all<wire::WindowResult>()[0].window == WindowId{2});
	CHECK(rig.hub.all<wire::WindowResult>()[0].metrics.lufs == -14.5);
}

TEST_CASE("every turn tells the inbox whether the link is registered, with the time", "[track_client]") {
	Rig rig;
	rig.register_track();
	REQUIRE(!rig.inbox.links.empty());
	CHECK(!rig.inbox.links.front().first);   // the turns before the welcome
	CHECK(rig.inbox.links.back().first);
	rig.advance(10);
	CHECK(rig.inbox.links.back() == std::pair{true, rig.clock.t});
	rig.hub.drop();
	REQUIRE(rig.pump([&] { return !rig.inbox.links.back().first; }));
	CHECK(rig.phase() == LinkPhase::Searching);
}

TEST_CASE("hello.resume carries the layer_rev and open trial of the latest state", "[track_client]") {
	Rig rig;
	wire::TrackState state = state_named("Bass");
	state.layer_rev = 12;
	state.agent.trial = TrialLayer{TrialId{5}, {}};
	rig.client.set_state(state);
	rig.discovery.live = {record("100-hub", rig.hub.port())};
	REQUIRE(rig.pump([&] { return rig.hellos() == 1; }));
	const auto first = rig.hub.all<wire::Hello>()[0].resume;
	CHECK(first.layer_rev == 12);
	CHECK(first.trial == TrialId{5});

	rig.hub.send(welcome(rig.hub.all<wire::Hello>()[0]));
	REQUIRE(rig.pump([&] { return rig.phase() == LinkPhase::Registered; }));
	state.layer_rev = 13;
	state.agent.trial.reset();
	rig.client.set_state(state);
	rig.hub.drop();
	REQUIRE(rig.pump([&] { return rig.phase() == LinkPhase::Searching; }));
	rig.advance(250);
	REQUIRE(rig.pump([&] { return rig.hellos() == 2; }));
	const auto second = rig.hub.all<wire::Hello>()[1].resume;
	CHECK(second.layer_rev == 13);
	CHECK(!second.trial);
}

TEST_CASE("a binding welcome sets bound_session, for the plugin to save", "[track_client]") {
	Rig rig;
	CHECK(!rig.client.bound_session());
	rig.register_track();
	CHECK(rig.client.bound_session() == hub_session());
}

TEST_CASE("a new identity goes out in the next hello, at once when linked", "[track_client]") {
	Rig rig;
	TrackUid loaded;
	loaded.u.bytes.fill(0x5a);
	SessionId other;
	other.u.bytes.fill(9);

	SECTION("before any attempt, the first hello carries it") {
		rig.client.set_identity(loaded, hub_session());
		rig.discovery.live = {record("100-hub", rig.hub.port())};
		REQUIRE(rig.pump([&] { return rig.hellos() == 1; }));
		CHECK(rig.hub.all<wire::Hello>()[0].uid == loaded);
		CHECK(rig.hub.all<wire::Hello>()[0].resume.bound_session == hub_session());
		CHECK(rig.client.bound_session() == hub_session());
	}
	SECTION("while registered, a change reconnects with it") {
		rig.register_track();
		rig.client.set_identity(loaded, hub_session());
		REQUIRE(rig.pump([&] { return rig.hellos() == 2; }));
		CHECK(rig.hub.all<wire::Hello>()[1].uid == loaded);
		CHECK(rig.hub.connections == 2);
	}
	SECTION("while registered, the same identity changes nothing") {
		rig.register_track();
		rig.client.set_identity(Rig::config(0, 0).hello.uid, hub_session());
		rig.advance(100);
		CHECK(rig.hellos() == 1);
		CHECK(rig.phase() == LinkPhase::Registered);
	}
	SECTION("a session no live hub holds leaves the track waiting for it") {
		rig.register_track();
		rig.client.set_identity(loaded, other);
		REQUIRE(rig.pump([&] { return rig.phase() == LinkPhase::Searching && !rig.hub.connected(); }));
		rig.advance(3000);
		CHECK(rig.hellos() == 1);
		CHECK(rig.client.status().detail == "Waiting for this track's project.");
		CHECK(rig.client.bound_session() == other);
	}
}
