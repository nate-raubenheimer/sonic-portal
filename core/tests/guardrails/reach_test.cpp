// GuardrailEngine::reach against the architecture section 7 formula and limits table, for every control.
// Added with P08, issue #18.
#include <algorithm>
#include <cmath>
#include <limits>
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
constexpr double kEps = 1e-12;   // a few ulps at the largest values here, far below any min_move

// Every claim the design makes about one side of reach, for one control with user value u and
// committed offset a (both in the space the limits are written in).
void check_reach(const Control& c, double u, double a, const DeltaRange& r) {
    INFO(c.name << " u=" << u << " a=" << a << " -> [" << r.lo() << ", " << r.hi() << "]");
    const double s = c.limit.step, cum = c.limit.cumulative, L = c.L(), H = c.H();

    // Contains 0, so it never inverts.
    CHECK(r.lo() <= 0.0);
    CHECK(r.hi() >= 0.0);
    CHECK(r.contains(0.0));

    // Section 7, written out independently.
    const double hi_min = std::min({s, cum - a, H - (u + a)});
    const double lo_max = std::max({-s, -cum - a, L - (u + a)});
    CHECK(r.hi() == std::max(0.0, hi_min));
    CHECK(r.lo() == std::min(0.0, lo_max));

    // The reason names a term that set the side.
    auto hi_term = [&](ClampReason w) {
        return w == ClampReason::Step ? s : w == ClampReason::Cumulative ? cum - a : H - (u + a);
    };
    auto lo_term = [&](ClampReason w) {
        return w == ClampReason::Step ? -s : w == ClampReason::Cumulative ? -cum - a : L - (u + a);
    };
    CHECK(r.hi_why() != ClampReason::None);
    CHECK(r.lo_why() != ClampReason::None);
    CHECK(hi_term(r.hi_why()) == hi_min);
    CHECK(lo_term(r.lo_why()) == lo_max);

    // A user edit that pushed u + a past a bound closes that side and leaves the way back open.
    if (u + a > H) {
        CHECK(r.hi() == 0.0);
        CHECK(r.lo() < 0.0);
    }
    if (u + a < L) {
        CHECK(r.lo() == 0.0);
        CHECK(r.hi() > 0.0);
    }

    // Safe: moving to either end takes no limit further past its bound than it already was.
    CHECK(r.hi() <= s);
    CHECK(a + r.hi() <= std::max(cum, a) + kEps);
    CHECK(u + a + r.hi() <= std::max(H, u + a) + kEps);
    CHECK(r.lo() >= -s);
    CHECK(a + r.lo() >= std::min(-cum, a) - kEps);
    CHECK(u + a + r.lo() >= std::min(L, u + a) - kEps);

    // Maximal: each side stops at a limit, or is shut because a limit is already reached.
    const bool hi_stops = r.hi() == s || std::abs(a + r.hi() - cum) <= kEps || std::abs(u + a + r.hi() - H) <= kEps ||
                          (r.hi() == 0.0 && (a >= cum || u + a >= H));
    const bool lo_stops = r.lo() == -s || std::abs(a + r.lo() + cum) <= kEps || std::abs(u + a + r.lo() - L) <= kEps ||
                          (r.lo() == 0.0 && (a <= -cum || u + a <= L));
    CHECK(hi_stops);
    CHECK(lo_stops);
}

} // namespace

TEST_CASE("reach holds every property over a grid of user values and offsets, for every control", "[reach]") {
    for (const Control& c : sp::test::all_controls()) {
        const double L = c.L(), H = c.H(), s = c.limit.step, cum = c.limit.cumulative, mm = c.limit.min_move;
        const double u_grid[] = {L, std::nextafter(L, H), L + 1e-9, L + (H - L) * 0.001, L + (H - L) * 0.25,
                                 (L + H) / 2, L + (H - L) * 0.75, L + (H - L) * 0.999, H - 1e-9,
                                 std::nextafter(H, L), H};
        for (double u_space : u_grid) {
            UserParams user;
            c.set_natural(user, c.log2_space ? std::exp2(u_space) : u_space);
            const double u = c.u(user);
            const double a_grid[] = {0.0, mm, -mm, s / 2, -s / 2, s, -s, cum - s, s - cum, cum - 1e-9, 1e-9 - cum,
                                     cum, -cum, cum + 1e-9, -cum - 1e-9, cum + s, -cum - s, 2 * cum, -2 * cum,
                                     10 * cum, -10 * cum, 1e6, -1e6, H - u, L - u, H - u + 1e-9, H - u - 1e-9,
                                     L - u + 1e-9, L - u - 1e-9, H - u - s, L - u + s, H - u - cum, L - u + cum};
            for (double a : a_grid) {
                AgentLayer committed;
                c.offset(committed) = a;
                check_reach(c, u, a, c.range(engine.reach(user, committed)));
            }
        }
    }
}

TEST_CASE("reach holds every property for random user values and offsets on all controls at once", "[reach]") {
    const auto seed = GENERATE(take(10000, random(0u, 0xFFFFFFFFu)));
    INFO("case seed " << seed);
    const auto k = sp::test::random_case(seed);
    const TrackReach r = engine.reach(k.user, k.committed);
    for (const Control& c : sp::test::all_controls()) check_reach(c, c.u(k.user), c.a(k.committed), c.range(r));
}

TEST_CASE("reach lets the agent reach a bound without effective() having to saturate", "[reach][effective]") {
    const auto seed = GENERATE(take(10000, random(0u, 0xFFFFFFFFu)));
    INFO("case seed " << seed);
    const auto k = sp::test::random_case(seed);
    const TrackReach r = engine.reach(k.user, k.committed);
    for (const Control& c : sp::test::all_controls()) {
        const double u = c.u(k.user), a = c.a(k.committed);
        if (u + a < c.L() || u + a > c.H()) continue;
        for (double d : {c.range(r).lo(), c.range(r).hi()}) {
            INFO(c.name << " u=" << u << " a=" << a << " d=" << d);
            AgentLayer next = k.committed;
            next.makeup = DbDelta{};
            c.offset(next) = a + d;
            const double got = c.natural(effective(k.user, next, true));
            const double unsaturated = c.log2_space ? c.natural(k.user) * std::exp2(a + d) : c.natural(k.user) + (a + d);
            CHECK_THAT(got, WithinRel(unsaturated, 1e-12));
        }
    }
}

TEST_CASE("a non-finite committed offset freezes that control", "[reach]") {
    for (const Control& c : sp::test::all_controls()) {
        for (double a : {kNaN, kInf, -kInf}) {
            INFO(c.name << " a=" << a);
            AgentLayer committed;
            c.offset(committed) = a;
            const DeltaRange r = c.range(engine.reach(UserParams{}, committed));
            CHECK(r.lo() == 0.0);
            CHECK(r.hi() == 0.0);
        }
    }
}

TEST_CASE("reach matches every row of the section 7 limits table", "[reach][table]") {
    struct Row { std::string control; double min_move, step, cumulative, lo, hi; };
    const Row rows[] = {
        {"level", 0.25, 3.0, 6.0, -60.0, 12.0},
        {"pan", 0.05, 0.25, 0.5, -1.0, 1.0},
        {"width", 0.5, 3.0, 6.0, -24.0, 6.0},
        {"gain", 0.5, 3.0, 6.0, -15.0, 15.0},
        {"freq", 0.05, 1.0 / 3.0, 2.0 / 3.0, 20.0, 20000.0},
        {"q", 0.1, std::log2(1.5), 1.0, 0.2, 10.0},   // x1.5 per step, x2 cumulative
    };
    for (const Row& row : rows) {
        int matched = 0;
        for (const Control& c : sp::test::all_controls()) {
            const bool eq = row.control == "gain" || row.control == "freq" || row.control == "q";
            if (eq ? !c.name.ends_with("." + row.control) : c.name != row.control) continue;
            ++matched;
            INFO(c.name);
            CHECK(c.limit.min_move == row.min_move);
            CHECK_THAT(c.limit.step, WithinRel(row.step, 1e-3));   // Limits holds 0.585 for log2(1.5)
            CHECK(c.limit.cumulative == row.cumulative);
            CHECK(c.nat_lo == row.lo);
            CHECK(c.nat_hi == row.hi);

            const double s = c.limit.step, cum = c.limit.cumulative;
            auto reach_at = [&](double u_natural, double a) {
                UserParams user;
                c.set_natural(user, u_natural);
                AgentLayer committed;
                c.offset(committed) = a;
                return c.range(engine.reach(user, committed));
            };
            const double mid = c.log2_space ? std::exp2((c.L() + c.H()) / 2) : (c.L() + c.H()) / 2;

            const DeltaRange fresh = reach_at(mid, 0.0);
            CHECK(fresh.lo() == -s);
            CHECK(fresh.hi() == s);
            CHECK(fresh.lo_why() == ClampReason::Step);
            CHECK(fresh.hi_why() == ClampReason::Step);

            const DeltaRange spent = reach_at(mid, cum);
            CHECK(spent.hi() == 0.0);
            CHECK(spent.hi_why() == ClampReason::Cumulative);
            CHECK(spent.lo() == -s);

            // Step and remaining budget are equal: the budget is named, since it still binds next time.
            const DeltaRange tie_up = reach_at(mid, cum - s);
            CHECK(tie_up.hi() == s);
            CHECK(tie_up.hi_why() == ClampReason::Cumulative);
            const DeltaRange tie_down = reach_at(mid, -(cum - s));
            CHECK(tie_down.lo() == -s);
            CHECK(tie_down.lo_why() == ClampReason::Cumulative);

            const DeltaRange at_top = reach_at(c.nat_hi, 0.0);
            CHECK(at_top.hi() == 0.0);
            CHECK(at_top.hi_why() == ClampReason::AbsoluteRange);
            CHECK(at_top.lo() == -s);
        }
        INFO(row.control);
        CHECK(matched == (row.control == "gain" || row.control == "freq" || row.control == "q" ? kEqBands : 1));
    }
    CHECK(Limits{}.makeup_db_max == 3.0);   // auto gain row; check_layer_test covers its behaviour
}

TEST_CASE("a range bound outranks the budget on a tie, and both outrank the step", "[reach]") {
    UserParams user;
    user.level = LevelDb::clamp(6.0);
    AgentLayer committed;
    committed.level = DbDelta{4.0};   // budget left 2 dB, range left 12 - 10 = 2 dB, step 3 dB
    const DeltaRange r = engine.reach(user, committed).level_db;
    CHECK(r.hi() == 2.0);
    CHECK(r.hi_why() == ClampReason::AbsoluteRange);
    CHECK(r.lo() == -3.0);
    CHECK(r.lo_why() == ClampReason::Step);

    user.level = LevelDb::clamp(-54.0);
    committed.level = DbDelta{-4.0};  // budget left 2 dB, range left -58 - -60 = 2 dB, step 3 dB
    const DeltaRange down = engine.reach(user, committed).level_db;
    CHECK(down.lo() == -2.0);
    CHECK(down.lo_why() == ClampReason::AbsoluteRange);
}

TEST_CASE("a user edit past the top closes the way up and keeps the way down open", "[reach]") {
    UserParams user;
    user.level = LevelDb::clamp(12.0);   // the human pushed the fader to the top
    AgentLayer committed;
    committed.level = DbDelta{3.0};      // the agent had already earned +3 dB
    const DeltaRange r = engine.reach(user, committed).level_db;
    CHECK(r.hi() == 0.0);
    CHECK(r.hi_why() == ClampReason::AbsoluteRange);
    CHECK(r.lo() == -3.0);
    CHECK(effective(user, committed, true).level.value() == 12.0);
}
