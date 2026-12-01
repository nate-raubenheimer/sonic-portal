// The measure path through the Hub: sp_measure parks, the hub arms a window on every track, collects
// window_result and window_abort lines from fake links, builds the snapshot and answers the call. The
// replies are written to hub_out/ for tests.cmake to check against schemas/tools/sp_measure.output.json.
// Added with P26, issue #36.
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "../support/snapshots.h"
#include "fakes.h"
#include "sp/analyzer.h"
#include "sp/mcp_codec.h"

using namespace sp;
using json = nlohmann::json;

namespace {

constexpr std::int64_t kLoop = 384'000;   // 4 bars of 4/4 at 120 bpm and 48 kHz

struct Link : ports::TrackLink {
    std::map<std::uint64_t, std::vector<wire::Envelope<wire::ToTrack>>> sent;
    void send(ConnId to, const wire::Envelope<wire::ToTrack>& msg) override { sent[to.v].push_back(msg); }
    void close(ConnId) override {}

    template <class T> std::vector<T> of(std::uint64_t conn) {
        std::vector<T> out;
        for (const auto& e : sent[conn])
            if (const auto* m = std::get_if<T>(&e.body)) out.push_back(*m);
        return out;
    }
};
struct SetClock : ports::Clock {
    Millis t{1000};
    Millis now() const override { return t; }
};
struct SetTransport : ports::TransportSource {
    TransportView view;
    TransportView read() const override { return view; }
};

TransportView playing(std::int64_t position = 0) {
    TransportView t;
    t.playing = true;
    t.position = {position};
    t.loop = *LoopRange::make({0}, {kLoop});
    return t;
}

void write_out(const std::string& name, const json& structured) {
    std::filesystem::create_directories(SP_HUB_OUT_DIR);
    std::ofstream(std::string(SP_HUB_OUT_DIR) + "/" + name) << structured.dump(2);
}

struct Rig {
    Link link;
    test::Replies replies;
    SetTransport transport;
    SetClock clock;
    test::FixedToken token;
    test::NoDiscovery discovery;
    test::Lines audit;
    hub::Hub hub;
    std::uint64_t next_conn = 1000;

    explicit Rig(bool masking_verified = false) : hub(config(masking_verified), link, replies, transport, clock, token, discovery, audit) {
        transport.view = playing();
    }

    static hub::HubConfig config(bool masking_verified) {
        hub::HubConfig c = test::hub_config();
        c.link_timeout = Millis{600'000};   // the fake tracks answer no pings
        c.masking_verified = masking_verified;
        return c;
    }

    static TrackUid uid(std::uint64_t conn) {
        TrackUid u;
        u.u.bytes.fill(static_cast<std::uint8_t>(conn));
        return u;
    }

    // Welcomes a track on connection `conn` and sends its track_state.
    void add(std::uint64_t conn, const std::string& name, Role role = Role::Track, std::int32_t latency = 0) {
        wire::Hello h;
        h.token = test::kToken;
        h.uid = uid(conn);
        h.resume.bound_session = test::hub_config().info.session;
        line(conn, h);
        hub.tick();
        wire::TrackState s = test::track_state(name);
        s.info.role = role;
        s.latency_samples = latency;
        line(conn, s);
    }

    void line(std::uint64_t conn, wire::ToHub body) {
        hub.on_line(ConnId{conn}, wire::serialize(wire::Envelope<wire::ToHub>{Seq{7}, std::nullopt, std::move(body)}));
    }

    // Calls sp_measure on a connection of its own and returns the connection.
    ConnId measure(const json& arguments = json::object()) {
        const ConnId c{next_conn++};
        hub.on_mcp(c, {test::kToken, std::nullopt,
                       json{{"jsonrpc", "2.0"}, {"id", c.v}, {"method", "tools/call"},
                            {"params", {{"name", "sp_measure"}, {"arguments", arguments}}}}.dump()});
        return c;
    }

    // The structuredContent of the reply on `c`, or null while the call is parked.
    json reply(ConnId c) const {
        const auto it = replies.by_conn.find(c.v);
        if (it == replies.by_conn.end()) return nullptr;
        const json r = json::parse(it->second.body);
        CHECK(r["id"] == c.v);
        return r["result"]["structuredContent"];
    }

    void advance_to(std::int64_t ms) {
        clock.t = Millis{ms};
        hub.tick();
    }

    WindowSpec armed(std::uint64_t conn) {
        const auto arms = link.of<wire::WindowArm>(conn);
        REQUIRE(!arms.empty());
        return arms.back().spec;
    }

    void report(std::uint64_t conn, WindowId window, double lufs, CellMatrix cells = *CellMatrix::make(0, {})) {
        Metrics m;
        m.lufs = lufs;
        line(conn, wire::WindowResult{window, m, std::move(cells), false});
    }
};

// Kick and Bass on connections 1 and 2, and the master bus on 3.
void add_mix(Rig& r) {
    r.add(1, "Kick");
    r.add(2, "Bass");
    r.add(3, "Master", Role::Master);
}

} // namespace

TEST_CASE("sp_measure arms one window on every track at the same start and answers with the snapshot they report") {
    Rig r;
    add_mix(r);
    r.transport.view = playing(100'000);
    const ConnId call = r.measure({{"wait_s", 20}});
    CHECK(r.reply(call).is_null());

    const WindowSpec spec = r.armed(1);
    CHECK(r.armed(2).start == spec.start);
    CHECK(r.armed(3).start == spec.start);
    CHECK(spec.start.v >= 100'000 + 48'000);   // the 1 s settle margin, at 48 kHz
    CHECK(spec.start.v % spec.cell_hop == 0);
    CHECK(spec.length_samples == kLoop);

    r.report(1, spec.id, -14.0);
    r.report(3, spec.id, -9.0);
    CHECK(r.reply(call).is_null());
    r.report(2, spec.id, -18.5);
    const json got = r.reply(call);
    REQUIRE_FALSE(got.is_null());
    CHECK(got["phase"] == "ready");
    CHECK(got["next_action"] == "stop");
    CHECK(got["snapshot"]["snapshot_id"] == "snap_001");
    CHECK(got["snapshot"]["master"]["lufs"] == -9.0);
    REQUIRE(got["snapshot"]["tracks"].size() == 2);   // the master bus is not a track
    CHECK(got["snapshot"]["tracks"][0]["name"] == "Kick");
    CHECK(got["snapshot"]["tracks"][0]["metrics"]["lufs"] == -14.0);
    CHECK(got["snapshot"]["tracks"][1]["metrics"]["lufs"] == -18.5);
    CHECK(r.audit.last()["reply_after_snapshot_ms"] == 0);
    write_out("tools.sp_measure.output+ready.json", got);

    const ConnId again = r.measure();
    CHECK(r.reply(again)["snapshot"]["snapshot_id"] == "snap_001");   // the held baseline, at once
    CHECK(r.link.of<wire::WindowArm>(1).size() == 1);
}

TEST_CASE("A missing reporter keeps the window open until the call's deadline, and the next call collects the snapshot") {
    Rig r;
    add_mix(r);
    const ConnId call = r.measure({{"wait_s", 5}});
    const WindowSpec spec = r.armed(1);
    r.report(1, spec.id, -14.0);
    r.report(3, spec.id, -9.0);

    r.advance_to(5999);
    CHECK(r.reply(call).is_null());
    r.advance_to(6000);
    const json waited = r.reply(call);
    REQUIRE_FALSE(waited.is_null());
    CHECK(waited["phase"] == "measuring");
    CHECK(waited["next_action"] == "wait");
    CHECK(waited["progress"]["tracks_reported"] == 2);
    CHECK(waited["progress"]["tracks_expected"] == 3);
    CHECK(waited["progress"]["fraction"].get<double>() > 0.0);
    CHECK_FALSE(waited.contains("snapshot"));
    write_out("tools.sp_measure.output+measuring.json", waited);

    r.advance_to(60'000);
    CHECK(r.link.of<wire::WindowCancel>(2).empty());   // still open, long after the call gave up
    const ConnId next = r.measure();
    r.report(2, spec.id, -18.5);
    CHECK(r.reply(next)["snapshot"]["snapshot_id"] == "snap_001");
}

TEST_CASE("Progress reaches 1 only once the analyzer has settled, which takes longer above 48 kHz") {
    for (const double rate : {48'000.0, 96'000.0, 192'000.0}) {
        DYNAMIC_SECTION(rate << " Hz") {
            Rig r;
            r.transport.view.sample_rate = rate;
            add_mix(r);
            r.measure();
            const WindowSpec spec = r.armed(1);
            const std::int64_t settle = static_cast<std::int64_t>(Analyzer::settle_samples(rate));
            const std::int64_t lead_in = spec.start.v - r.transport.view.position.v;
            const auto progress_at = [&](std::int64_t heard) {
                const auto per_s = static_cast<std::int64_t>(rate);   // rounded up, so the clock has heard `heard` samples
                r.advance_to(1000 + ((lead_in + heard) * 1000 + per_s - 1) / per_s);
                const auto* m = std::get_if<MeasuringBaseline>(&r.hub.loop().state);
                REQUIRE(m);
                return m->progress;
            };
            const MeasureProgress early = progress_at(spec.length_samples + settle - 4096);
            CHECK(early.samples_done < early.samples_needed);
            const MeasureProgress done = progress_at(spec.length_samples + settle);
            CHECK(done.samples_needed == spec.length_samples + settle);
            CHECK(done.samples_done == done.samples_needed);
        }
    }
}

TEST_CASE("A window_abort after the host stops returns to WaitingForPlayback and asks the human to play the loop") {
    Rig r;
    add_mix(r);
    const ConnId call = r.measure();
    const WindowSpec spec = r.armed(1);

    r.transport.view = TransportView{};
    r.line(2, wire::WindowAbort{spec.id, wire::AbortReason::TransportStopped});
    const json got = r.reply(call);
    REQUIRE_FALSE(got.is_null());
    CHECK(got["phase"] == "waiting_for_playback");
    CHECK(got["next_action"] == "ask_user_to_play_loop");
    CHECK(got["user_prompt"] == "Set a loop on the section to balance and press play.");
    CHECK(r.link.of<wire::WindowArm>(1).size() == 1);   // no window for a stopped host
    CHECK(r.link.of<wire::WindowCancel>(1).size() == 1);
    write_out("tools.sp_measure.output+waiting.json", got);

    // Play again: the loop arms a fresh window by itself, and the next call parks on it.
    r.transport.view = playing();
    r.advance_to(1050);
    CHECK(r.link.of<wire::WindowArm>(1).size() == 2);
    CHECK(r.reply(r.measure()).is_null());
}

TEST_CASE("Stopped or looping off, sp_measure answers at once with the prompt and arms nothing") {
    Rig r;
    add_mix(r);
    r.transport.view = TransportView{};
    json got = r.reply(r.measure());
    CHECK(got["next_action"] == "ask_user_to_play_loop");
    CHECK(got["user_prompt"] == "Set a loop on the section to balance and press play.");

    r.transport.view = playing();
    r.transport.view.loop = LoopOff{};
    got = r.reply(r.measure());
    CHECK(got["next_action"] == "ask_user_to_set_loop");
    CHECK(got["user_prompt"] == "Turn on looping in the DAW so the section to balance repeats, and keep it playing.");
    CHECK(r.link.of<wire::WindowArm>(1).empty());
}

TEST_CASE("Tracks whose latencies differ by more than one hop abort the window, and the loop arms another") {
    Rig r;
    r.add(1, "Kick", Role::Track, 0);
    r.add(2, "Bass", Role::Track, 2048);
    r.add(3, "Master", Role::Master);
    const ConnId call = r.measure();
    const WindowSpec first = r.armed(1);
    r.report(1, first.id, -14.0);
    CHECK(r.link.of<wire::WindowCancel>(2).size() == 1);
    CHECK(r.armed(2).id.v == first.id.v + 1);
    CHECK(r.reply(call).is_null());   // still measuring

    // Within one hop the window completes.
    Rig ok;
    ok.add(1, "Kick", Role::Track, 0);
    ok.add(2, "Bass", Role::Track, 1024);
    ok.add(3, "Master", Role::Master);
    const ConnId c = ok.measure();
    const WindowSpec spec = ok.armed(1);
    for (std::uint64_t conn : {1, 2, 3}) ok.report(conn, spec.id, -14.0);
    CHECK(ok.reply(c)["phase"] == "ready");
}

TEST_CASE("Masking is left out with a warning for an unverified host, and kept for a verified one") {
    for (const bool verified : {false, true}) {
        Rig r(verified);
        add_mix(r);
        const ConnId call = r.measure();
        const WindowSpec spec = r.armed(1);
        r.report(1, spec.id, -14.0, test::band_cells(Band::UpperMid, -20.0));
        r.report(2, spec.id, -14.0, test::band_cells(Band::UpperMid, -20.0));
        r.report(3, spec.id, -11.0);
        const json got = r.reply(call);
        REQUIRE(got["phase"] == "ready");
        if (verified) {
            REQUIRE(got["snapshot"]["masking_alerts"].size() == 1);
            CHECK(got["snapshot"]["masking_alerts"][0]["severity"] == "high");
            CHECK(got["next_action"] == "propose_move");
            CHECK_FALSE(got.contains("warnings"));
        } else {
            CHECK(got["snapshot"]["masking_alerts"].empty());
            CHECK(got["next_action"] == "stop");
            REQUIRE(got["warnings"].size() == 1);
            CHECK(got["warnings"][0]["code"] == "masking_unverified_host");
        }
    }
}

TEST_CASE("A client that hangs up drops its parked call, and the measurement carries on") {
    Rig r;
    add_mix(r);
    const ConnId call = r.measure();
    const WindowSpec spec = r.armed(1);
    r.hub.on_closed(call);
    CHECK(r.hub.loop().parked.empty());
    CHECK(phase_of(r.hub.loop().state) == LoopPhase::Measuring);
    for (std::uint64_t conn : {1, 2, 3}) r.report(conn, spec.id, -14.0);
    CHECK(r.reply(call).is_null());
    CHECK(phase_of(r.hub.loop().state) == LoopPhase::Ready);
}

TEST_CASE("A lost track cancels the window and the loop re-arms on the tracks still connected") {
    Rig r;
    add_mix(r);
    const ConnId call = r.measure();
    const WindowSpec first = r.armed(1);
    r.hub.on_closed(ConnId{2});
    CHECK(r.link.of<wire::WindowCancel>(1).size() == 1);
    const WindowSpec second = r.armed(1);
    CHECK(second.id.v == first.id.v + 1);
    CHECK(r.link.of<wire::WindowArm>(2).size() == 1);
    r.report(1, second.id, -14.0);
    r.report(3, second.id, -9.0);
    const json got = r.reply(call);
    REQUIRE(got["phase"] == "ready");
    CHECK(got["snapshot"]["tracks"].size() == 1);
}

TEST_CASE("fresh: true measures again while a baseline is held") {
    Rig r;
    add_mix(r);
    ConnId call = r.measure();
    WindowSpec spec = r.armed(1);
    for (std::uint64_t conn : {1, 2, 3}) r.report(conn, spec.id, -14.0);
    REQUIRE(r.reply(call)["snapshot"]["snapshot_id"] == "snap_001");

    call = r.measure({{"fresh", true}});
    CHECK(r.reply(call).is_null());
    spec = r.armed(1);
    for (std::uint64_t conn : {1, 2, 3}) r.report(conn, spec.id, -13.0);
    CHECK(r.reply(call)["snapshot"]["snapshot_id"] == "snap_002");
}

TEST_CASE("sp_status relays the same user_prompt as sp_measure") {
    Rig r;
    add_mix(r);
    r.transport.view = TransportView{};
    r.measure();
    const ConnId c{r.next_conn++};
    r.hub.on_mcp(c, {test::kToken, std::nullopt,
                     R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"sp_status","arguments":{}}})"});
    const json status = json::parse(r.replies.by_conn.at(c.v).body)["result"]["structuredContent"];
    CHECK(status["phase"] == "waiting_for_playback");
    CHECK(status["user_prompt"] == "Set a loop on the section to balance and press play.");
}
