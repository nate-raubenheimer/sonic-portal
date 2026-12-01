// status_of: reach per track, the transport in bars, and the replies that tests.cmake checks against
// schemas/tools/sp_status.output.json with ajv. Added with P25, issue #35.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <filesystem>
#include <fstream>
#include "fakes.h"
#include "sp/mcp_codec.h"

using namespace sp;
using Catch::Matchers::WithinAbs;

namespace {

void write_out(const std::string& name, const std::string& json_text) {
    std::filesystem::create_directories(SP_HUB_OUT_DIR);
    std::ofstream(std::string(SP_HUB_OUT_DIR) + "/" + name) << json_text;
}

void check_range(const mcp::Range& got, const DeltaRange& want) {
    CHECK(got.lo() == want.lo());
    CHECK(got.hi() == want.hi());
}

// A transport playing a loop from `start_q` to `end_q` quarter notes, as Bitwig reports it, in samples.
TransportView playing_loop(double start_q, double end_q, double bpm, int num, int den) {
    TransportView t;
    t.playing = true;
    t.tempo_bpm = bpm;
    t.ts_num = num;
    t.ts_den = den;
    const double samples_per_quarter = t.sample_rate * 60.0 / bpm;
    t.loop = *LoopRange::make(SamplePos{static_cast<std::int64_t>(start_q * samples_per_quarter)},
                              SamplePos{static_cast<std::int64_t>(end_q * samples_per_quarter)});
    return t;
}

LoopModel looping(TransportView t) {
    LoopModel m;
    m.transport = t;
    return m;
}

std::vector<hub::TrackEntry> entries(const std::vector<wire::TrackState>& states) {
    std::vector<hub::TrackEntry> out;
    for (std::size_t i = 0; i < states.size(); ++i) {
        TrackUid uid;
        uid.u.bytes.fill(static_cast<std::uint8_t>(i + 1));
        out.push_back({ConnId{i + 1}, TrackId::from_uid(uid), {}, states[i], std::nullopt});
    }
    return out;
}

} // namespace

TEST_CASE("Each track's reach is GuardrailEngine::reach of its user values and committed layer") {
    wire::TrackState near_limits = test::track_state("Lead");
    near_limits.user.level = *LevelDb::make(10.0);
    near_limits.user.pan = *Pan::make(-0.9);
    near_limits.agent.committed.level = DbDelta{1.5};
    near_limits.agent.committed.pan = PanDelta{-0.4};
    near_limits.agent.committed.width = DbDelta{-5.0};
    near_limits.agent.committed.eq[2] = {DbDelta{4.0}, OctDelta{0.5}, Log2Delta{-0.9}};
    AgentLayer trial;
    trial.level = DbDelta{1.0};
    near_limits.agent.trial = TrialLayer{TrialId{3}, trial};   // reach is from committed, not the trial
    const auto tracks = entries({test::track_state("Kick"), near_limits});

    const hub::HubConfig config = test::hub_config();
    const mcp::StatusResponse s = hub::status_of(config, tracks, LoopModel{});
    const GuardrailEngine engine(config.loop.limits);
    REQUIRE(s.tracks.size() == 2);
    for (std::size_t i = 0; i < 2; ++i) {
        const wire::TrackState& st = *tracks[i].state;
        const TrackReach want = engine.reach(st.user, st.agent.committed);
        const mcp::Reach& got = s.tracks[i].reach;
        check_range(got.level_db, want.level_db);
        check_range(got.pan, want.pan);
        check_range(got.width_db, want.width_db);
        for (std::size_t b = 0; b < kEqBands; ++b) {
            check_range(got.eq[b].gain_db, want.eq[b].gain_db);
            check_range(got.eq[b].freq_oct, want.eq[b].freq_oct);
            check_range(got.eq[b].q_log2, want.eq[b].q_log2);
        }
        CHECK(s.tracks[i].id == tracks[i].id);
        CHECK(s.tracks[i].connected);
    }
    CHECK(s.tracks[1].reach.level_db.hi() == 0.5);   // 12 dB ceiling minus (10 + 1.5)
    CHECK(s.tracks[1].effective.level.value() == 11.0);   // what plays: user plus the trial layer
    CHECK(s.tracks[1].agent.level.v == 1.5);              // agent shows the committed layer
}

TEST_CASE("A loop in quarter notes that misses bar lines becomes fractional bar numbers, bar 1 at the start") {
    // O1: Bitwig reported a loop from beat 3 to beat 12 in 4/4, and an agent read it as bars 3 to 12.
    mcp::TransportStatus t = hub::status_of(test::hub_config(), {}, looping(playing_loop(3, 12, 120, 4, 4))).transport;
    REQUIRE(t.loop);
    CHECK(t.looping);
    CHECK(t.loop->start_bar == 1.75);
    CHECK(t.loop->end_bar == 4.0);

    // 6/8 has three quarter notes to the bar. Bars 17 to 21 at 87 bpm, where samples per quarter is not whole.
    t = hub::status_of(test::hub_config(), {}, looping(playing_loop(48, 60, 87, 6, 8))).transport;
    REQUIRE(t.loop);
    CHECK_THAT(t.loop->start_bar, WithinAbs(17.0, 1e-9));
    CHECK_THAT(t.loop->end_bar, WithinAbs(21.0, 1e-9));
    CHECK(t.tempo_bpm == 87);
    CHECK(t.ts_num == 6);
    CHECK(t.ts_den == 8);
}

TEST_CASE("A stopped transport, or one with no usable tempo, has no loop") {
    LoopModel stopped;
    stopped.transport.playing = false;
    mcp::TransportStatus t = hub::status_of(test::hub_config(), {}, stopped).transport;
    CHECK_FALSE(t.playing);
    CHECK_FALSE(t.looping);
    CHECK_FALSE(t.loop);

    LoopModel broken = looping(playing_loop(0, 16, 120, 4, 4));
    broken.transport.ts_den = 0;
    CHECK_FALSE(hub::status_of(test::hub_config(), {}, broken).transport.loop);
}

TEST_CASE("An idle hub says call_measure, shows the config's limits, and warns about tracks still starting") {
    hub::HubConfig config = test::hub_config();
    config.loop.limits.iteration_cap = 9;   // above the ceiling of 5
    std::vector<hub::TrackEntry> tracks = entries({test::track_state("Kick"), test::track_state("Bass")});
    tracks[1].state.reset();
    const mcp::StatusResponse s = hub::status_of(config, tracks, LoopModel{});
    CHECK(s.phase == LoopPhase::Idle);
    CHECK(s.next_action == NextAction::CallMeasure);
    CHECK(s.session == config.info.session);
    CHECK(s.project_label == "Chorus pass");
    CHECK(s.budget.iteration_cap == 5);
    CHECK(s.limits.pan.step == 0.25);
    REQUIRE(s.tracks.size() == 1);
    REQUIRE(s.warnings.size() == 1);
    CHECK(s.warnings[0].code == "tracks_starting");
    CHECK_FALSE(s.user_prompt);
}

TEST_CASE("The sp_status replies tests.cmake validates with ajv") {
    test::HubRig rig;
    for (std::uint64_t c = 1; c <= 4; ++c) rig.add_track(c, test::track_state("Track " + std::to_string(c)));
    rig.add_track(5, std::nullopt);
    nlohmann::json r = rig.call("tools/call", {{"name", "sp_status"}, {"arguments", nlohmann::json::object()}});
    write_out("tools.sp_status.output+idle.json", r["result"]["structuredContent"].dump());

    wire::TrackState lead = test::track_state("Lead");
    lead.agent.committed.level = DbDelta{-2.0};
    lead.agent.committed.pan = PanDelta{0.3};
    write_out("tools.sp_status.output+looping.json",
              mcp::encode(hub::status_of(test::hub_config(), entries({lead}), looping(playing_loop(3, 12, 120, 4, 4)))));
}
