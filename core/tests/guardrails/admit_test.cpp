// admit(): every agent move is refused, or clamped into reach() and turned into a trial layer.
// Added with P09, issue #19.
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <random>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_adapters.hpp>
#include <catch2/generators/catch_generators_random.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "../support/snapshots.h"
#include "controls.h"

using namespace sp;
using sp::test::track_id;
using Catch::Matchers::WithinAbs;

namespace {

const GuardrailEngine engine{Limits{}};
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr const char* kA = "trk_00000a";
constexpr const char* kB = "trk_00000b";
constexpr const char* kC = "trk_00000c";

Move level(const char* t, double d) { return LevelMove{track_id(t), DbDelta{d}}; }
Move pan(const char* t, double d) { return PanMove{track_id(t), PanDelta{d}}; }
Move width(const char* t, double d) { return WidthMove{track_id(t), DbDelta{d}}; }
Move eq(const char* t, int band, std::optional<double> gain, std::optional<double> freq = {},
        std::optional<double> q = {}) {
    auto opt = [](auto v, auto tag) { return v ? std::optional<decltype(tag)>{decltype(tag){*v}} : std::nullopt; };
    return *EqMove::make(track_id(t), *BandIndex::make(band), opt(gain, DbDelta{}), opt(freq, OctDelta{}),
                         opt(q, Log2Delta{}));
}

TrackView view(const char* id) { return TrackView{track_id(id), true, true, Role::Track, UserParams{}, AgentLayer{}, 0}; }

// A hub's view of three tracks and the snapshots it has taken of them.
struct World {
    SnapshotBuilder builder;
    std::vector<TrackView> tracks{view(kA), view(kB), view(kC)};

    TrackView& track(const char* id) {
        for (TrackView& t : tracks)
            if (t.id == track_id(id)) return t;
        throw std::logic_error("no such track");
    }
    // Stamps every track as it is now. Each track gets its own spectrum, so a plan built from the
    // wrong track's tonal_db shows up.
    std::shared_ptr<const Snapshot> measure() {
        std::vector<sp::test::FixtureTrack> fixtures;
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            sp::test::FixtureTrack f(tracks[i].id.str());
            f.user_rev = tracks[i].user_rev;
            f.layer = tracks[i].committed;
            for (std::size_t k = 0; k < kBands; ++k) f.m.tonal_db[k] = -8.0 - 3.0 * double((k + 2 * i) % kBands);
            fixtures.push_back(f);
        }
        return sp::test::build_snapshot(builder, Metrics{}, fixtures);
    }
    BatchResult admit(const std::vector<Move>& moves, const Snapshot& based_on, int applies = 0) const {
        return engine.admit(moves, tracks, based_on, applies);
    }
};

double delta(const Move& m) {
    if (auto* v = std::get_if<LevelMove>(&m)) return v->delta.v;
    if (auto* v = std::get_if<PanMove>(&m)) return v->delta.v;
    return std::get<WidthMove>(m).delta.v;
}

} // namespace

TEST_CASE("admit refuses the whole call", "[admit]") {
    struct Row {
        const char* name;
        std::vector<Move> moves;
        int applies;
        std::function<void(World&)> after_measure;
        Rejection want;
    };
    const std::vector<Row> rows{
        {"the pass has used its iteration cap", {level(kA, 1)}, 4, [](World&) {}, Rejection::IterationCapReached},
        {"more than 4 moves", {level(kA, 1), pan(kA, 0.1), width(kA, 1), eq(kA, 1, 1), eq(kA, 2, 1)}, 0,
         [](World&) {}, Rejection::TooManyMoves},
        {"more than 2 tracks", {level(kA, 1), level(kB, 1), level(kC, 1)}, 0, [](World&) {}, Rejection::TooManyTracks},
        {"a targeted track was edited by the user", {level(kA, 1), level(kB, 1)}, 0,
         [](World& w) { w.track(kB).user_rev = 1; }, Rejection::StaleSnapshot},
        {"a targeted track's committed layer changed", {level(kA, 1)}, 0,
         [](World& w) { w.track(kA).committed.pan = PanDelta{0.25}; }, Rejection::StaleSnapshot},
        {"a targeted track joined after the snapshot", {level("trk_00000d", 1)}, 0,
         [](World& w) { w.tracks.push_back(view("trk_00000d")); }, Rejection::StaleSnapshot},
    };
    for (const Row& row : rows) {
        DYNAMIC_SECTION(row.name) {
            World w;
            const auto snap = w.measure();
            row.after_measure(w);
            const BatchResult r = w.admit(row.moves, *snap, row.applies);
            REQUIRE(r.refused_all.has_value());
            CHECK(*r.refused_all == row.want);
            CHECK(r.admitted.empty());
            CHECK(r.refused.empty());
            CHECK(r.plans.empty());
        }
    }
}

TEST_CASE("the iteration cap never exceeds its compile-time ceiling", "[admit]") {
    Limits lim;
    lim.iteration_cap = 9;
    const GuardrailEngine lenient{lim};
    World w;
    const auto snap = w.measure();
    CHECK_FALSE(lenient.admit({level(kA, 1)}, w.tracks, *snap, 4).refused_all);
    CHECK(lenient.admit({level(kA, 1)}, w.tracks, *snap, 5).refused_all == Rejection::IterationCapReached);
}

TEST_CASE("staleness counts only tracks a move could reach", "[admit]") {
    World w;
    const auto snap = w.measure();
    w.track(kB).user_rev = 7;          // an untargeted edit does not matter
    w.track(kC).user_rev = 7;          // a refused track reports its own reason, not a stale call
    w.track(kC).connected = false;
    const BatchResult r = w.admit({level(kA, 1), level(kC, 1)}, *snap);
    CHECK_FALSE(r.refused_all);
    REQUIRE(r.admitted.size() == 1);
    REQUIRE(r.refused.size() == 1);
    CHECK(r.refused[0].index == 1);
    CHECK(r.refused[0].why == Rejection::TrackDisconnected);
}

TEST_CASE("admit refuses a single move", "[admit]") {
    struct Row {
        const char* name;
        std::vector<Move> moves;
        std::function<void(World&)> before_measure;
        std::size_t index;
        Rejection want;
    };
    const auto none = [](World&) {};
    const std::vector<Row> rows{
        {"a NaN delta", {level(kA, kNaN), level(kB, 1)}, none, 0, Rejection::NonFinite},
        {"an infinite EQ part", {level(kA, 1), eq(kA, 3, 1.0, kInf)}, none, 1, Rejection::NonFinite},
        {"a track the hub does not know", {level(kA, 1), level("trk_ffffff", 1)}, none, 1, Rejection::UnknownTrack},
        {"the master", {level(kA, 1), level(kB, 1)}, [](World& w) { w.track(kB).role = Role::Master; }, 1,
         Rejection::TrackIsMaster},
        {"a disconnected track", {level(kA, 1), pan(kB, 0.1)}, [](World& w) { w.track(kB).connected = false; }, 1,
         Rejection::TrackDisconnected},
        {"a track with the agent switched off", {level(kA, 1), width(kB, 1)},
         [](World& w) { w.track(kB).agent_enabled = false; }, 1, Rejection::AgentDisabledOnTrack},
        {"a bypassed track", {level(kA, 1), level(kB, 1)}, [](World& w) { w.track(kB).user.bypass = true; }, 1,
         Rejection::TrackBypassed},
        {"a second move on the same control", {level(kA, 1), level(kA, 2)}, none, 1, Rejection::DuplicateControl},
        {"a second EQ move sharing one part", {eq(kA, 2, 1.0, 0.1), eq(kA, 2, std::nullopt, 0.2, 0.2)}, none, 1,
         Rejection::DuplicateControl},
        {"a request below the minimum move", {level(kA, 0.1), level(kB, 1)}, none, 0, Rejection::BelowMinMove},
        {"one EQ part below the minimum move", {eq(kA, 4, 1.0, 0.01)}, none, 0, Rejection::BelowMinMove},
        {"no budget left", {level(kA, 1), pan(kB, 0.1)}, [](World& w) { w.track(kA).committed.level = DbDelta{6.0}; },
         0, Rejection::AtLimit},
        {"a user value at the top of its range", {pan(kA, 0.1)}, [](World& w) { w.track(kA).user.pan = Pan::clamp(1.0); },
         0, Rejection::AtLimit},
        {"a limit shrinking an ask below the minimum move", {level(kA, 2)},
         [](World& w) { w.track(kA).user.level = LevelDb::clamp(11.9); }, 0, Rejection::AtLimit},
    };
    for (const Row& row : rows) {
        DYNAMIC_SECTION(row.name) {
            World w;
            row.before_measure(w);
            const auto snap = w.measure();
            const BatchResult r = w.admit(row.moves, *snap);
            CHECK_FALSE(r.refused_all);
            REQUIRE(r.refused.size() == 1);
            CHECK(r.refused[0].index == row.index);
            CHECK(r.refused[0].why == row.want);
            CHECK(r.admitted.size() == row.moves.size() - 1);
        }
    }
}

TEST_CASE("two EQ moves on different parts of one band are both admitted", "[admit]") {
    World w;
    const auto snap = w.measure();
    const BatchResult r = w.admit({eq(kA, 2, 1.0), eq(kA, 2, std::nullopt, 0.2)}, *snap);
    CHECK(r.refused.empty());
    REQUIRE(r.plans.size() == 1);
    CHECK(r.plans[0].layer().eq[1].gain.v == 1.0);
    CHECK(r.plans[0].layer().eq[1].freq.v == 0.2);
}

TEST_CASE("admit clamps a move into reach and names the limit", "[admit]") {
    struct Row {
        const char* name;
        Move move;
        std::function<void(TrackView&)> setup;
        double want;
        ClampReason why;
    };
    const auto none = [](TrackView&) {};
    const std::vector<Row> rows{
        {"inside every limit", level(kA, 1.5), none, 1.5, ClampReason::None},
        {"past the step up", level(kA, 10), none, 3.0, ClampReason::Step},
        {"past the step down", pan(kA, -0.4), none, -0.25, ClampReason::Step},
        {"past the cumulative limit", level(kA, 3), [](TrackView& t) { t.committed.level = DbDelta{5.0}; }, 1.0,
         ClampReason::Cumulative},
        {"past the cumulative limit down", width(kA, -3), [](TrackView& t) { t.committed.width = DbDelta{-4.0}; }, -2.0,
         ClampReason::Cumulative},
        {"past the absolute range", level(kA, 3), [](TrackView& t) { t.user.level = LevelDb::clamp(11.0); }, 1.0,
         ClampReason::AbsoluteRange},
    };
    for (const Row& row : rows) {
        DYNAMIC_SECTION(row.name) {
            World w;
            row.setup(w.track(kA));
            const auto snap = w.measure();
            const BatchResult r = w.admit({row.move}, *snap);
            REQUIRE(r.admitted.size() == 1);
            const Admitted& a = r.admitted[0];
            CHECK(delta(a.requested()) == delta(row.move));
            CHECK_THAT(delta(a.applied()), WithinAbs(row.want, 1e-12));
            CHECK(a.clamp() == row.why);
            REQUIRE(r.plans.size() == 1);
            CHECK(engine.check_layer(LayerOp::Trial, r.plans[0].layer(), w.track(kA).committed, w.track(kA).user));
        }
    }
}

TEST_CASE("an EQ move clamps each part and reports the most lasting limit", "[admit]") {
    World w;
    w.track(kA).committed.eq[1].gain = DbDelta{5.0};
    const auto snap = w.measure();
    const BatchResult r = w.admit({eq(kA, 2, 3.0, 1.0, 0.2)}, *snap);
    REQUIRE(r.admitted.size() == 1);
    const auto& applied = std::get<EqMove>(r.admitted[0].applied());
    CHECK_THAT(applied.gain()->v, WithinAbs(1.0, 1e-12));     // cumulative
    CHECK_THAT(applied.freq()->v, WithinAbs(1.0 / 3.0, 1e-12)); // step
    CHECK(applied.q()->v == 0.2);                               // inside
    CHECK(r.admitted[0].clamp() == ClampReason::Cumulative);
}

TEST_CASE("admit builds one trial layer per touched track, with makeup from its own spectrum", "[admit]") {
    World w;
    w.track(kA).committed.level = DbDelta{1.0};
    w.track(kA).committed.makeup = DbDelta{-0.5};
    const auto snap = w.measure();
    const BatchResult r = w.admit({eq(kA, 3, 2.0), level(kB, -1), level(kA, 10), pan(kB, 0.1)}, *snap);
    REQUIRE(r.admitted.size() == 4);
    REQUIRE(r.plans.size() == 2);

    const TrackPlan& a = r.plans[0];
    CHECK(a.track() == track_id(kA));
    CHECK(a.layer().level.v == 4.0);      // committed 1, plus a step-clamped +3
    CHECK(a.layer().eq[2].gain.v == 2.0);
    const auto& tonal_a = snap->tracks()[0].m.tonal_db;
    CHECK(a.layer().makeup == engine.predict_makeup(a.layer(), w.track(kA).committed, w.track(kA).user, tonal_a));
    CHECK(a.layer().makeup.v < -0.5);     // a boost is paid for with less gain

    const TrackPlan& b = r.plans[1];
    CHECK(b.track() == track_id(kB));
    CHECK(b.layer().level.v == -1.0);
    CHECK(b.layer().pan.v == 0.1);
    CHECK(b.layer().makeup.v == 0.0);     // no EQ move, no makeup

    for (const TrackPlan& p : r.plans) {
        const TrackView& t = w.track(p.track().str().c_str());
        CHECK(engine.check_layer(LayerOp::Trial, p.layer(), t.committed, t.user));
    }
}

TEST_CASE("a call that admits nothing builds no plan", "[admit]") {
    World w;
    const auto snap = w.measure();
    const BatchResult r = w.admit({level(kA, 0.1), level("trk_ffffff", 1)}, *snap);
    CHECK(r.admitted.empty());
    CHECK(r.refused.size() == 2);
    CHECK(r.plans.empty());
}

TEST_CASE("a retried apply is stale after a commit and admitted again after a rollback", "[admit]") {
    // Architecture section 6: based_on compares by value, so deltas are safe to retry.
    World w;
    const auto baseline = w.measure();
    const std::vector<Move> moves{level(kA, 2), eq(kB, 2, -2.0)};
    const BatchResult first = w.admit(moves, *baseline);
    REQUIRE(first.plans.size() == 2);

    // The trial plays. The verify window stamps the trial layers.
    const std::vector<TrackView> before_trial = w.tracks;
    for (const TrackPlan& p : first.plans) w.track(p.track().str().c_str()).committed = p.layer();
    const auto verify = w.measure();

    SECTION("commit: the trial layers become committed") {
        CHECK(w.admit(moves, *baseline, 1).refused_all == Rejection::StaleSnapshot);
        const BatchResult next = w.admit({level(kA, 1)}, *verify, 1);   // the verify snapshot is current
        CHECK_FALSE(next.refused_all);
        CHECK(next.admitted.size() == 1);
    }
    SECTION("rollback: the committed layers are what they were") {
        w.tracks = before_trial;
        CHECK(w.admit(moves, *verify, 1).refused_all == Rejection::StaleSnapshot);
        const BatchResult retry = w.admit(moves, *baseline, 1);
        CHECK_FALSE(retry.refused_all);
        REQUIRE(retry.plans.size() == first.plans.size());
        for (std::size_t i = 0; i < retry.plans.size(); ++i) CHECK(retry.plans[i].layer() == first.plans[i].layer());
    }
}

TEST_CASE("every admitted move lies inside reach and every plan passes the track's check", "[admit]") {
    const auto seed = GENERATE(take(2000, random(0u, 0xFFFFFFFFu)));
    INFO("case seed " << seed);
    const auto k = sp::test::random_case(seed);
    const auto controls = sp::test::all_controls();
    std::mt19937_64 rng(seed ^ 0xad417u);
    auto uniform = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };

    World w;
    w.track(kA).user = k.user;
    w.track(kA).committed = k.committed;
    const auto snap = w.measure();

    // 4 distinct controls, indexed in table order: level, pan, width, then gain, freq, q per band.
    std::vector<std::size_t> picked;
    while (picked.size() < 4) {
        const auto c = std::uniform_int_distribution<std::size_t>(0, controls.size() - 1)(rng);
        if (std::find(picked.begin(), picked.end(), c) == picked.end()) picked.push_back(c);
    }
    std::vector<Move> moves;
    for (std::size_t c : picked) {
        const double d = uniform(-2.0, 2.0) * controls[c].limit.step;
        if (c == 0) moves.push_back(level(kA, d));
        else if (c == 1) moves.push_back(pan(kA, d));
        else if (c == 2) moves.push_back(width(kA, d));
        else {
            const int band = int((c - 3) / 3) + 1;
            const auto part = (c - 3) % 3;
            moves.push_back(eq(kA, band, part == 0 ? std::optional{d} : std::nullopt,
                               part == 1 ? std::optional{d} : std::nullopt, part == 2 ? std::optional{d} : std::nullopt));
        }
    }

    const BatchResult r = w.admit(moves, *snap);
    REQUIRE_FALSE(r.refused_all);
    CHECK(r.admitted.size() + r.refused.size() == moves.size());
    for (const Refused& f : r.refused) CHECK((f.why == Rejection::AtLimit || f.why == Rejection::BelowMinMove));
    REQUIRE(r.plans.size() == (r.admitted.empty() ? 0u : 1u));
    if (r.plans.empty()) return;

    const TrackReach reach = engine.reach(k.user, k.committed);
    std::size_t next_admitted = 0;
    for (std::size_t i = 0; i < moves.size(); ++i) {
        if (std::any_of(r.refused.begin(), r.refused.end(), [&](const Refused& f) { return f.index == i; })) continue;
        const Move& applied = r.admitted[next_admitted++].applied();
        double d = 0;
        if (const auto* e = std::get_if<EqMove>(&applied)) d = e->gain() ? e->gain()->v : e->freq() ? e->freq()->v : e->q()->v;
        else d = delta(applied);
        const auto& c = controls[picked[i]];
        INFO(c.name << " applied " << d);
        CHECK(c.range(reach).contains(d));
        CHECK(std::abs(d) >= c.limit.min_move);
    }
    CHECK(engine.check_layer(LayerOp::Trial, r.plans[0].layer(), k.committed, k.user));
}
