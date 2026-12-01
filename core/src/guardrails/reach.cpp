// Implements GuardrailEngine::reach from sp/guardrails.h: the formula in architecture section 7.
#include <cmath>
#include "sp/guardrails.h"

namespace sp {

TrackReach GuardrailEngine::reach(const UserParams& user, const AgentLayer& committed) const noexcept {
    // One control, in the space its limits are written in. On a tie the more lasting limit is named,
    // so the reason an apply reports is the one that will still hold on the next apply.
    auto one = [](double u, double a, const ControlLimit& lim, double L, double H) noexcept {
        // A non-finite committed offset freezes the control. check_layer then refuses every trial until a
        // Restore replaces the layer.
        if (!std::isfinite(a)) return DeltaRange{};
        double hi = lim.step;
        ClampReason hi_why = ClampReason::Step;
        if (lim.cumulative - a <= hi) { hi = lim.cumulative - a; hi_why = ClampReason::Cumulative; }
        if (H - (u + a) <= hi) { hi = H - (u + a); hi_why = ClampReason::AbsoluteRange; }
        double lo = -lim.step;
        ClampReason lo_why = ClampReason::Step;
        if (-lim.cumulative - a >= lo) { lo = -lim.cumulative - a; lo_why = ClampReason::Cumulative; }
        if (L - (u + a) >= lo) { lo = L - (u + a); lo_why = ClampReason::AbsoluteRange; }
        return DeltaRange{lo, lo_why, hi, hi_why};
    };

    TrackReach r;
    r.level_db = one(user.level.value(), committed.level.v, limits_.level_db, LevelDb::lo, LevelDb::hi);
    r.pan = one(user.pan.value(), committed.pan.v, limits_.pan, Pan::lo, Pan::hi);
    r.width_db = one(user.width.value(), committed.width.v, limits_.width_db, SideDb::lo, SideDb::hi);
    for (std::size_t b = 0; b < r.eq.size(); ++b) {
        const EqBand& u = user.eq[b];
        const EqOffset& a = committed.eq[b];
        r.eq[b].gain_db = one(u.gain.value(), a.gain.v, limits_.eq_gain_db, EqGain::lo, EqGain::hi);
        r.eq[b].freq_oct = one(std::log2(u.freq.value()), a.freq.v, limits_.eq_freq_oct,
                               std::log2(EqFreq::lo), std::log2(EqFreq::hi));
        r.eq[b].q_log2 = one(std::log2(u.q.value()), a.q.v, limits_.eq_q_log2,
                             std::log2(EqQ::lo), std::log2(EqQ::hi));
    }
    return r;
}

} // namespace sp
