// Hub registry and track link, driven through serialized wire lines with a fake TrackLink and a fake clock.
// One case per reject code, protocol negotiation, binding, ping and link loss, and next_due. Added with
// P24, issue #34.
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "sp/hub.h"
#include "sp/wire_codec.h"

using namespace sp;
using namespace sp::wire;

namespace {

const std::string kToken(64, 'a');

struct FakeLink : ports::TrackLink {
    std::map<std::uint64_t, std::vector<Envelope<ToTrack>>> sent;
    std::vector<ConnId> closed;
    void send(ConnId to, const Envelope<ToTrack>& msg) override { sent[to.v].push_back(msg); }
    void close(ConnId c) override { closed.push_back(c); }
};
struct FakeClock : ports::Clock {
    Millis t{0};
    Millis now() const override { return t; }
};
struct FakeToken : ports::TokenFile {
    std::string token = kToken;
    std::string read_or_create() override { return token; }
};
struct FakeDiscovery : ports::DiscoveryStore {
    std::vector<ports::HubRecord> live;
    bool unreadable = false;
    void publish(const ports::HubRecord&) override {}
    void withdraw(const std::string&) override {}
    std::vector<ports::HubRecord> list_live() override {
        if (unreadable) throw std::filesystem::filesystem_error("unreadable", std::error_code{});
        return live;
    }
};
struct FakeAudit : ports::AuditLog {
    std::vector<std::string> lines;
    void append(const std::string& line) override { lines.push_back(line); }
};
struct NoMcp : ports::McpLink {
    void respond(ConnId, ports::McpReply) override {}
};
struct StoppedTransport : ports::TransportSource {
    TransportView read() const override { return {}; }
};

SessionId session(std::uint8_t b) { SessionId s; s.u.bytes.fill(b); return s; }
TrackUid uid(std::uint8_t b) { TrackUid u; u.u.bytes.fill(b); return u; }

ports::HubRecord record(std::string instance, SessionId s, std::uint32_t pid) {
    ports::HubRecord r;
    r.session = s;
    r.instance = std::move(instance);
    r.pid = pid;
    r.listening = ports::Listening{47900, "http://127.0.0.1:47900/mcp"};
    return r;
}

Hello hello(TrackUid u) {
    Hello h;
    h.token = kToken;
    h.uid = u;
    h.pid = 500;
    h.parent_pid = 1;
    return h;
}

std::string line(ToHub body, std::uint64_t id = 1) { return serialize(Envelope<ToHub>{Seq{id}, std::nullopt, std::move(body)}); }

struct Rig {
    FakeLink link;
    FakeClock clock;
    FakeToken token;
    FakeDiscovery discovery;
    FakeAudit audit;
    NoMcp mcp;
    StoppedTransport transport;
    hub::Hub hub;
    std::size_t audit_read = 0;

    explicit Rig(hub::HubConfig cfg = config())
        : hub(std::move(cfg), link, mcp, transport, clock, token, discovery, audit) {
        discovery.live = {record("100-ma1", session(1), 100)};
    }

    static hub::HubConfig config() {
        hub::HubConfig c;
        c.info = HubInfo{session(1), "Chorus pass", 100, "0.1.0"};
        c.instance = "100-ma1";
        return c;
    }

    // Sends a hello on connection c, runs one tick, and returns the hub's answer.
    const Envelope<ToTrack>& say_hello(std::uint64_t c, const Hello& h) {
        hub.on_line(ConnId{c}, line(h, 7));
        hub.tick();
        REQUIRE(!link.sent[c].empty());
        return link.sent[c].back();
    }
    bool closed(std::uint64_t c) const {
        return std::any_of(link.closed.begin(), link.closed.end(), [&](ConnId x) { return x.v == c; });
    }
    std::vector<std::uint64_t> pings_to(std::uint64_t c) {
        std::vector<std::uint64_t> n;
        for (const auto& e : link.sent[c])
            if (auto* b = std::get_if<Heartbeat>(&e.body); b && !b->is_pong) n.push_back(b->n);
        return n;
    }
};

RejectCode reject_code(const Envelope<ToTrack>& e) {
    REQUIRE(std::holds_alternative<Reject>(e.body));
    return std::get<Reject>(e.body).code;
}

// The tracks the audit log reports lost since the last call.
std::vector<TrackId> lost(Rig& r) {
    std::vector<TrackId> out;
    for (; r.audit_read < r.audit.lines.size(); ++r.audit_read) {
        const nlohmann::json line = nlohmann::json::parse(r.audit.lines[r.audit_read]);
        if (line["ev"] == "track_lost") out.push_back(*TrackId::parse(line["track"].get<std::string>()));
    }
    return out;
}

std::vector<TrackId> ids(std::initializer_list<std::uint8_t> uid_bytes) {
    std::vector<TrackId> out;
    for (std::uint8_t b : uid_bytes) out.push_back(TrackId::from_uid(uid(b)));
    return out;
}

} // namespace

TEST_CASE("Four hellos from four processes in one turn are all welcomed, each answering its hello") {
    Rig r;
    for (std::uint8_t i = 1; i <= 4; ++i) {
        Hello h = hello(uid(i));
        h.pid = 600 + i;   // Bitwig "Individually": every plugin in its own process
        r.hub.on_line(ConnId{i}, line(h, 7));
    }
    r.hub.tick();
    REQUIRE(r.hub.tracks().size() == 4);
    for (std::uint8_t i = 1; i <= 4; ++i) {
        const auto& e = r.link.sent[i].back();
        REQUIRE(std::holds_alternative<Welcome>(e.body));
        const Welcome& w = std::get<Welcome>(e.body);
        CHECK(e.re == Seq{7});
        CHECK(w.proto == 1);
        CHECK(w.hub.session == session(1));
        CHECK(w.heartbeat_ms == 1000);
        CHECK(w.track_id == TrackId::from_uid(uid(i)));
        CHECK(w.bind_to_hub);   // the only live hub
    }
    CHECK(r.link.closed.empty());
}

TEST_CASE("A wrong token gets bad_token and the connection is closed") {
    Rig r;
    Hello h = hello(uid(1));
    h.token = std::string(64, 'b');
    const Envelope<ToTrack> answer = r.say_hello(1, h);
    CHECK(reject_code(answer) == RejectCode::BadToken);
    CHECK(answer.re == Seq{7});
    CHECK(r.closed(1));
    CHECK(r.hub.tracks().empty());
}

TEST_CASE("The token file is read on every hello, so a replaced token takes effect at once") {
    Rig r;
    r.token.token = std::string(64, 'c');
    CHECK(reject_code(r.say_hello(1, hello(uid(1)))) == RejectCode::BadToken);
    r.token.token = kToken;
    CHECK(std::holds_alternative<Welcome>(r.say_hello(2, hello(uid(1))).body));
}

TEST_CASE("Protocol negotiation picks the highest shared major or refuses with proto_unsupported") {
    hub::HubConfig cfg = Rig::config();
    cfg.proto = {1, 3};
    Rig r(cfg);

    Hello h = hello(uid(1));
    h.proto = {2, 5};
    CHECK(std::get<Welcome>(r.say_hello(1, h).body).proto == 3);

    h = hello(uid(2));
    h.proto = {1, 2};
    CHECK(std::get<Welcome>(r.say_hello(2, h).body).proto == 2);

    h = hello(uid(3));
    h.proto = {4, 6};
    CHECK(reject_code(r.say_hello(3, h)) == RejectCode::ProtoUnsupported);
    CHECK(r.closed(3));
    CHECK(r.hub.tracks().size() == 2);
}

TEST_CASE("A track bound to another session gets session_mismatch, one bound here or to the fork's origin is welcomed") {
    hub::HubConfig cfg = Rig::config();
    cfg.forked_from = session(9);
    Rig r(cfg);
    r.discovery.live.push_back(record("200-ma2", session(2), 200));   // two hubs: an unbound track would be asked

    Hello other = hello(uid(1));
    other.resume.bound_session = session(2);
    CHECK(reject_code(r.say_hello(1, other)) == RejectCode::SessionMismatch);
    CHECK(r.closed(1));

    Hello mine = hello(uid(2));
    mine.resume.bound_session = session(1);
    CHECK(std::get<Welcome>(r.say_hello(2, mine).body).bind_to_hub);

    Hello forked = hello(uid(3));   // a duplicated project's track, following "Make this a separate project"
    forked.resume.bound_session = session(9);
    CHECK(std::get<Welcome>(r.say_hello(3, forked).body).bind_to_hub);
}

TEST_CASE("An unbound track binds only when choose_hub picks this hub") {
    Rig r;
    SECTION("two live hubs and no pid match: the track window asks") {
        r.discovery.live.push_back(record("200-ma2", session(2), 200));
        CHECK_FALSE(std::get<Welcome>(r.say_hello(1, hello(uid(1))).body).bind_to_hub);
    }
    SECTION("two live hubs, this one in the track's process") {
        r.discovery.live.push_back(record("200-ma2", session(2), 200));
        Hello h = hello(uid(1));
        h.pid = 100;
        CHECK(std::get<Welcome>(r.say_hello(1, h).body).bind_to_hub);
    }
    SECTION("an unreadable discovery directory: the track window asks") {
        r.discovery.unreadable = true;
        CHECK_FALSE(std::get<Welcome>(r.say_hello(1, hello(uid(1))).body).bind_to_hub);
    }
    CHECK(r.hub.tracks().size() == 1);
}

TEST_CASE("A second hello with a live uid gets duplicate_track and the first track keeps its link") {
    Rig r;
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    CHECK(reject_code(r.say_hello(2, hello(uid(1)))) == RejectCode::DuplicateTrack);
    CHECK(r.closed(2));
    CHECK_FALSE(r.closed(1));
    REQUIRE(r.hub.tracks().size() == 1);
    CHECK(r.hub.tracks()[0].conn == ConnId{1});
}

TEST_CASE("A hello whose uid differs but whose track_id is taken is refused, so every registered track_id names one track") {
    Rig r;
    TrackUid first = uid(1), second = uid(1);
    second.u.bytes[15] = 2;   // same first 3 bytes, so the same TrackId::from_uid
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(first)).body));
    CHECK(reject_code(r.say_hello(2, hello(second))) == RejectCode::TrackIdTaken);
    CHECK(r.closed(2));
    CHECK_FALSE(r.closed(1));
    REQUIRE(r.hub.tracks().size() == 1);
    CHECK(r.hub.tracks()[0].hello.uid == first);
}

TEST_CASE("Two hellos with one uid in the same turn: the first is welcomed, the second is a duplicate") {
    Rig r;
    r.hub.on_line(ConnId{1}, line(hello(uid(1))));
    r.hub.on_line(ConnId{2}, line(hello(uid(1))));
    r.hub.tick();
    CHECK(std::holds_alternative<Welcome>(r.link.sent[1].back().body));
    CHECK(reject_code(r.link.sent[2].back()) == RejectCode::DuplicateTrack);
}

TEST_CASE("A track that closes and reconnects within one turn is welcomed, not refused as its own duplicate") {
    Rig r;
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    // A project reload: the new instance's hello is read before the old connection's end of stream.
    r.hub.on_line(ConnId{2}, line(hello(uid(1))));
    r.hub.on_closed(ConnId{1});
    r.hub.tick();
    CHECK(std::holds_alternative<Welcome>(r.link.sent[2].back().body));
    REQUIRE(r.hub.tracks().size() == 1);
    CHECK(r.hub.tracks()[0].conn == ConnId{2});
    CHECK(lost(r) == ids({1}));
}

TEST_CASE("A ping unanswered for 5 s ends the link with EvTrackLost") {
    Rig r;
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    r.clock.t = Millis{1000};
    r.hub.tick();
    REQUIRE(r.pings_to(1).size() == 1);   // the track stops answering after this ping
    for (std::int64_t t = 1050; t < 6000; t += 50) {
        r.clock.t = Millis{t};
        r.hub.tick();
    }
    CHECK(r.hub.tracks().size() == 1);
    CHECK(lost(r).empty());
    CHECK(r.pings_to(1).size() == 5);    // still pinged every second while silent

    r.clock.t = Millis{6000};
    r.hub.tick();
    CHECK(r.hub.tracks().empty());
    CHECK(r.closed(1));
    CHECK(lost(r) == ids({1}));
}

TEST_CASE("A track that answers every ping stays registered") {
    Rig r;
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    for (std::int64_t t = 50; t <= 60000; t += 50) {
        r.clock.t = Millis{t};
        r.hub.tick();
        for (std::uint64_t n : r.pings_to(1)) r.hub.on_line(ConnId{1}, line(Heartbeat{true, n}));
        r.link.sent[1].clear();
    }
    CHECK(r.hub.tracks().size() == 1);
    CHECK(lost(r).empty());
}

TEST_CASE("A closed connection loses its track at once") {
    Rig r;
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    r.hub.on_closed(ConnId{1});
    CHECK(r.hub.tracks().empty());
    CHECK(lost(r) == ids({1}));
}

TEST_CASE("track_state lands in the registry under the hello's uid") {
    Rig r;
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    TrackState s;
    s.info.name = "Lead Vocal";
    s.user_rev = 12;
    r.hub.on_line(ConnId{1}, line(s, 2));
    REQUIRE(r.hub.tracks()[0].state);
    CHECK(r.hub.tracks()[0].state->info.name == "Lead Vocal");
    CHECK(r.hub.tracks()[0].state->info.uid == uid(1));
    CHECK(r.hub.tracks()[0].state->user_rev == 12);
}

TEST_CASE("A track's ping gets a pong with the same n") {
    Rig r;
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    r.hub.on_line(ConnId{1}, line(Heartbeat{false, 41}));
    const auto& e = r.link.sent[1].back();
    REQUIRE(std::holds_alternative<Heartbeat>(e.body));
    CHECK(std::get<Heartbeat>(e.body).is_pong);
    CHECK(std::get<Heartbeat>(e.body).n == 41);
}

TEST_CASE("A connection that does not start with hello gets malformed and is closed") {
    Rig r;
    SECTION("a valid message that is not hello") { r.hub.on_line(ConnId{1}, line(TrackState{})); }
    SECTION("a line the codec refuses") { r.hub.on_line(ConnId{1}, R"({"v":1,"id":1,"t":"hello"})"); }
    CHECK(reject_code(r.link.sent[1].back()) == RejectCode::Malformed);
    CHECK(r.closed(1));
    r.hub.tick();
    CHECK(r.hub.tracks().empty());
}

TEST_CASE("A registered track's unknown or malformed line is skipped and the link stays up") {
    Rig r;
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    const std::size_t sent = r.link.sent[1].size();
    r.hub.on_line(ConnId{1}, R"({"v":1,"id":3,"t":"from_the_future"})");
    r.hub.on_line(ConnId{1}, "not json");
    CHECK(r.link.sent[1].size() == sent);
    CHECK(r.link.closed.empty());
    CHECK(r.hub.tracks().size() == 1);
}

TEST_CASE("next_due is the next ping, or a silent link's deadline when that comes first") {
    hub::HubConfig cfg = Rig::config();
    cfg.heartbeat = Millis{10000};
    Rig r(cfg);
    REQUIRE(std::holds_alternative<Welcome>(r.say_hello(1, hello(uid(1))).body));
    CHECK(r.hub.next_due() == Millis{10000});
    r.clock.t = Millis{10000};
    r.hub.tick();                                // first ping, which the track never answers
    CHECK(r.hub.next_due() == Millis{15000});    // the link ends before the next ping is due
    r.hub.on_line(ConnId{1}, line(Heartbeat{true, 1}));
    CHECK(r.hub.next_due() == Millis{20000});
}
