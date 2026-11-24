// Test support for the guardrails tests: one row per agent-movable control, so every property runs over
// all 18 of them, and a random case generator that leans on the edges where reach can go wrong.
#pragma once
#include <cmath>
#include <cstdint>
#include <functional>
#include <random>
#include <string>
#include <vector>
#include "sp/guardrails.h"

namespace sp::test {

struct Control {
    std::string name;
    bool log2_space = false;          // EQ frequency and Q: reach works on log2 of the user value
    double nat_lo = 0, nat_hi = 0;    // absolute range in the user's own unit (dB, pan, Hz, Q)
    ControlLimit limit{};
    bool takes_makeup = false;        // effective level also adds the makeup offset
    std::function<double(const UserParams&)> natural;
    std::function<void(UserParams&, double)> set_natural;
    std::function<double&(AgentLayer&)> offset;
    std::function<const DeltaRange&(const TrackReach&)> range;

    double space(double natural_value) const { return log2_space ? std::log2(natural_value) : natural_value; }
    double L() const { return space(nat_lo); }
    double H() const { return space(nat_hi); }
    double u(const UserParams& p) const { return space(natural(p)); }
    double a(AgentLayer l) const { return offset(l); }
};

inline std::vector<Control> all_controls(const Limits& lim = Limits{}) {
    std::vector<Control> cs;
    cs.push_back({"level", false, LevelDb::lo, LevelDb::hi, lim.level_db, true,
                  [](const UserParams& p) { return p.level.value(); },
                  [](UserParams& p, double v) { p.level = LevelDb::clamp(v); },
                  [](AgentLayer& l) -> double& { return l.level.v; },
                  [](const TrackReach& r) -> const DeltaRange& { return r.level_db; }});
    cs.push_back({"pan", false, Pan::lo, Pan::hi, lim.pan, false,
                  [](const UserParams& p) { return p.pan.value(); },
                  [](UserParams& p, double v) { p.pan = Pan::clamp(v); },
                  [](AgentLayer& l) -> double& { return l.pan.v; },
                  [](const TrackReach& r) -> const DeltaRange& { return r.pan; }});
    cs.push_back({"width", false, SideDb::lo, SideDb::hi, lim.width_db, false,
                  [](const UserParams& p) { return p.width.value(); },
                  [](UserParams& p, double v) { p.width = SideDb::clamp(v); },
                  [](AgentLayer& l) -> double& { return l.width.v; },
                  [](const TrackReach& r) -> const DeltaRange& { return r.width_db; }});
    for (std::size_t b = 0; b < kEqBands; ++b) {
        const std::string band = "eq" + std::to_string(b + 1) + ".";
        cs.push_back({band + "gain", false, EqGain::lo, EqGain::hi, lim.eq_gain_db, false,
                      [b](const UserParams& p) { return p.eq[b].gain.value(); },
                      [b](UserParams& p, double v) { p.eq[b].gain = EqGain::clamp(v); },
                      [b](AgentLayer& l) -> double& { return l.eq[b].gain.v; },
                      [b](const TrackReach& r) -> const DeltaRange& { return r.eq[b].gain_db; }});
        cs.push_back({band + "freq", true, EqFreq::lo, EqFreq::hi, lim.eq_freq_oct, false,
                      [b](const UserParams& p) { return p.eq[b].freq.value(); },
                      [b](UserParams& p, double v) { p.eq[b].freq = EqFreq::clamp(v); },
                      [b](AgentLayer& l) -> double& { return l.eq[b].freq.v; },
                      [b](const TrackReach& r) -> const DeltaRange& { return r.eq[b].freq_oct; }});
        cs.push_back({band + "q", true, EqQ::lo, EqQ::hi, lim.eq_q_log2, false,
                      [b](const UserParams& p) { return p.eq[b].q.value(); },
                      [b](UserParams& p, double v) { p.eq[b].q = EqQ::clamp(v); },
                      [b](AgentLayer& l) -> double& { return l.eq[b].q.v; },
                      [b](const TrackReach& r) -> const DeltaRange& { return r.eq[b].q_log2; }});
    }
    return cs;
}

struct Case {
    UserParams user{};
    AgentLayer committed{};
};

// A user value and a committed offset for every control. About a third of each are drawn from the
// edges (range bounds, the cumulative limit, offsets that land exactly on or just past a bound),
// the rest uniformly, with offsets up to 1.5x the cumulative limit so out-of-budget layers occur too.
inline Case random_case(std::uint32_t seed) {
    std::mt19937_64 rng(seed);
    auto uniform = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    auto coin = [&](double p) { return uniform(0.0, 1.0) < p; };
    auto pick = [&](const std::vector<double>& v) { return v[std::uniform_int_distribution<std::size_t>(0, v.size() - 1)(rng)]; };

    Case k;
    for (const Control& c : all_controls()) {
        const double L = c.L(), H = c.H();
        const double u_space = coin(0.3) ? pick({L, H, L + 1e-9, H - 1e-9, (L + H) / 2}) : uniform(L, H);
        c.set_natural(k.user, c.log2_space ? std::exp2(u_space) : u_space);
        const double u = c.u(k.user);
        const double s = c.limit.step, cum = c.limit.cumulative;
        c.offset(k.committed) = coin(0.35)
            ? pick({0.0, s, -s, cum, -cum, cum - s, s - cum, cum + 1e-9, -cum - 1e-9, H - u, L - u,
                    H - u + 1e-9, L - u - 1e-9, H - u - s, L - u + s, 2 * cum, -2 * cum})
            : uniform(-1.5 * cum, 1.5 * cum);
    }
    return k;
}

} // namespace sp::test
