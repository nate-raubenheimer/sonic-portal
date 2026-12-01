// The track's side of the guardrails: which layers it accepts (check_layer) and what it then plays
// (effective). Added with P08, issue #18.
#include <cmath>
#include <limits>
#include <random>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_adapters.hpp>
#include <catch2/generators/catch_generators_random.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "controls.h"

using namespace sp;
using sp::test::Control;
using Catch::Matchers::WithinRel;

namespace {

const GuardrailEngine engine{Limits{}};
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

bool trial(const AgentLayer& next, const sp::test::Case& k) {
    return engine.check_layer(LayerOp::Trial, next, k.committed, k.user);
}

} // namespace

TEST_CASE("a trial passes for every delta inside reach and fails for every delta outside it", "[check_layer]") {
    const auto seed = GENERATE(take(10000, random(0u, 0xFFFFFFFFu)));
    INFO("case seed " << seed);
    const auto k = sp::test::random_case(seed);
    const TrackReach r = engine.reach(k.user, k.committed);
    std::mt19937_64 rng(seed ^ 0x5eedu);
    auto uniform = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };

    CHECK(trial(k.committed, k));   // moving nothing is always allowed

    for (const Control& c : sp::test::all_controls()) {
        const DeltaRange& range = c.range(r);
        const double a = c.a(k.committed);
        auto with = [&](double next_offset) {
            AgentLayer next = k.committed;
            c.offset(next) = next_offset;
            return next;
        };
        INFO(c.name << " a=" << a << " reach=[" << range.lo() << ", " << range.hi() << "]");

        for (double d : {range.lo(), range.hi(), 0.0, uniform(range.lo(), range.hi())}) {
            INFO("inside d=" << d);
            CHECK(trial(with(a + d), k));
            CHECK(trial(with(a + range.clamp(d * 10.0)), k));   // what admit() builds from an oversized ask
        }
        const double m = uniform(1e-9, 2.0 * c.limit.cumulative);
        for (double d : {range.hi() + m, range.lo() - m, range.hi() + 1e-9, range.lo() - 1e-9}) {
            INFO("outside d=" << d);
            CHECK_FALSE(trial(with(a + d), k));
        }
        // Exact at the edge: the next representable layer past either end is refused.
        CHECK_FALSE(trial(with(std::nextafter(a + range.hi(), kInf)), k));
        CHECK_FALSE(trial(with(std::nextafter(a + range.lo(), -kInf)), k));
        for (double bad : {kNaN, kInf, -kInf}) CHECK_FALSE(trial(with(bad), k));
    }
}

TEST_CASE("a trial that moves every control inside reach passes, and one control outside fails it", "[check_layer]") {
    const auto seed = GENERATE(take(10000, random(0u, 0xFFFFFFFFu)));
    INFO("case seed " << seed);
    const auto k = sp::test::random_case(seed);
    const TrackReach r = engine.reach(k.user, k.committed);
    std::mt19937_64 rng(seed ^ 0xa11u);
    auto uniform = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };

    const auto controls = sp::test::all_controls();
    AgentLayer next = k.committed;
    for (const Control& c : controls) c.offset(next) = c.a(k.committed) + uniform(c.range(r).lo(), c.range(r).hi());
    next.makeup = DbDelta{uniform(-3.0, 3.0)};
    CHECK(trial(next, k));

    const Control& c = controls[std::uniform_int_distribution<std::size_t>(0, controls.size() - 1)(rng)];
    INFO(c.name);
    c.offset(next) = c.a(k.committed) + c.range(r).hi() + 1e-6;
    CHECK_FALSE(trial(next, k));
}

TEST_CASE("a trial's makeup has its own 3 dB budget", "[check_layer][table]") {
    const sp::test::Case k{};
    for (double makeup : {-3.0, -1.0, 0.0, 2.5, 3.0}) {
        AgentLayer next;
        next.makeup = DbDelta{makeup};
        CHECK(trial(next, k));
    }
    for (double makeup : {-3.0001, 3.0001, 6.0, kNaN, kInf}) {
        AgentLayer next;
        next.makeup = DbDelta{makeup};
        CHECK_FALSE(trial(next, k));
    }
}

TEST_CASE("after a user edit past a bound, a trial may move back but not further out", "[check_layer]") {
    sp::test::Case k;
    k.user.level = LevelDb::clamp(12.0);
    k.committed.level = DbDelta{3.0};   // user + offset = 15 dB, past the 12 dB top

    AgentLayer back = k.committed;
    back.level = DbDelta{1.0};
    CHECK(trial(back, k));

    AgentLayer out = k.committed;
    out.level = DbDelta{3.25};
    CHECK_FALSE(trial(out, k));

    // The same on a log2 control: Q at its 10 maximum with a committed 0.5 in log2 (x1.41).
    k.user.eq[2].q = EqQ::clamp(10.0);
    k.committed.eq[2].q = Log2Delta{0.5};
    AgentLayer q_back = k.committed;
    q_back.eq[2].q = Log2Delta{0.0};
    CHECK(trial(q_back, k));
    AgentLayer q_out = k.committed;
    q_out.eq[2].q = Log2Delta{0.6};
    CHECK_FALSE(trial(q_out, k));
}

TEST_CASE("a non-finite committed offset refuses every trial until a restore replaces it", "[check_layer]") {
    sp::test::Case k;
    k.committed.width = DbDelta{kNaN};
    AgentLayer zero;
    CHECK_FALSE(trial(zero, k));
    CHECK(engine.check_layer(LayerOp::Restore, zero, k.committed, k.user));
}

TEST_CASE("a restore passes any layer inside the cumulative limits, however far from committed", "[check_layer]") {
    const auto seed = GENERATE(take(10000, random(0u, 0xFFFFFFFFu)));
    INFO("case seed " << seed);
    const auto k = sp::test::random_case(seed);
    std::mt19937_64 rng(seed ^ 0xbacu);
    auto uniform = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    auto restore = [&](const AgentLayer& next) { return engine.check_layer(LayerOp::Restore, next, k.committed, k.user); };

    const auto controls = sp::test::all_controls();
    AgentLayer next;
    for (const Control& c : controls) {
        const double cum = c.limit.cumulative;
        c.offset(next) = std::uniform_int_distribution<int>(0, 3)(rng) == 0 ? (uniform(0, 1) < 0.5 ? cum : -cum)
                                                                            : uniform(-cum, cum);
    }
    next.makeup = DbDelta{uniform(-3.0, 3.0)};
    CHECK(restore(next));

    for (const Control& c : controls) {
        INFO(c.name);
        AgentLayer bad = next;
        const double cum = c.limit.cumulative;
        for (double v : {std::nextafter(cum, kInf), -std::nextafter(cum, kInf), cum + uniform(1e-9, cum), kNaN, kInf, -kInf}) {
            c.offset(bad) = v;
            CHECK_FALSE(restore(bad));
        }
    }
    AgentLayer bad_makeup = next;
    bad_makeup.makeup = DbDelta{3.0001};
    CHECK_FALSE(restore(bad_makeup));
}

TEST_CASE("commit and rollback carry no layer and always pass", "[check_layer]") {
    AgentLayer garbage;
    garbage.level = DbDelta{kNaN};
    garbage.eq[0].freq = OctDelta{1e9};
    garbage.makeup = DbDelta{-kInf};
    for (LayerOp op : {LayerOp::Commit, LayerOp::Rollback}) CHECK(engine.check_layer(op, garbage, garbage, UserParams{}));
}

TEST_CASE("effective() stays inside every absolute range for any layer", "[effective]") {
    const auto seed = GENERATE(take(10000, random(0u, 0xFFFFFFFFu)));
    INFO("case seed " << seed);
    const auto k = sp::test::random_case(seed);
    std::mt19937_64 rng(seed ^ 0xeffu);
    auto uniform = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    const double wild[] = {1e6, -1e6, 1e300, -1e300, kInf, -kInf, kNaN};

    const auto controls = sp::test::all_controls();
    AgentLayer layer = k.committed;
    for (const Control& c : controls)
        if (uniform(0, 1) < 0.1) c.offset(layer) = wild[std::uniform_int_distribution<std::size_t>(0, 6)(rng)];
    layer.makeup = DbDelta{uniform(0, 1) < 0.1 ? wild[std::uniform_int_distribution<std::size_t>(0, 6)(rng)] : uniform(-6, 6)};

    const UserParams out = effective(k.user, layer, true);
    for (const Control& c : controls) {
        const double got = c.natural(out);
        const double off = c.a(layer) + (c.takes_makeup ? layer.makeup.v : 0.0);
        const double t = c.takes_makeup ? c.u(k.user) + c.a(layer) + layer.makeup.v : c.u(k.user) + off;
        INFO(c.name << " u=" << c.u(k.user) << " offset=" << off << " got=" << got);
        CHECK(got >= c.nat_lo);
        CHECK(got <= c.nat_hi);
        if (!std::isfinite(off)) continue;
        if (t > c.H() + 1e-9) CHECK(got == c.nat_hi);
        else if (t < c.L() - 1e-9) CHECK(got == c.nat_lo);
        else if (t >= c.L() + 1e-9 && t <= c.H() - 1e-9)
            CHECK_THAT(got, WithinRel(c.log2_space ? std::exp2(t) : t, 1e-12));
    }
    CHECK(out.bypass == k.user.bypass);
}

TEST_CASE("effective() with the agent switched off is exactly the user's values", "[effective]") {
    const auto k = sp::test::random_case(7);
    UserParams user = k.user;
    user.bypass = true;
    const UserParams out = effective(user, k.committed, false);
    for (const Control& c : sp::test::all_controls()) CHECK(c.natural(out) == c.natural(user));
    CHECK(out.bypass);
}

TEST_CASE("effective() adds offsets, folds makeup into level and saturates at the bounds", "[effective]") {
    UserParams user;
    user.level = LevelDb::clamp(-10.0);
    user.pan = Pan::clamp(-1.0);
    user.eq[0].freq = EqFreq::clamp(1000.0);
    user.eq[1].freq = EqFreq::clamp(20000.0);
    user.eq[4].q = EqQ::clamp(0.2);
    AgentLayer layer;
    layer.level = DbDelta{2.0};
    layer.makeup = DbDelta{-1.5};
    layer.pan = PanDelta{-0.5};
    layer.eq[0].freq = OctDelta{1.0};
    layer.eq[1].freq = OctDelta{2.0 / 3.0};
    layer.eq[4].q = Log2Delta{-1.0};

    const UserParams out = effective(user, layer, true);
    CHECK(out.level.value() == -9.5);
    CHECK(out.pan.value() == -1.0);
    CHECK_THAT(out.eq[0].freq.value(), WithinRel(2000.0, 1e-12));   // one octave up
    CHECK(out.eq[1].freq.value() == 20000.0);
    CHECK(out.eq[4].q.value() == 0.2);
}
