// Implements GuardrailEngine::check_layer from sp/guardrails.h, on top of reach().
#include <cmath>
#include "sp/guardrails.h"

namespace sp {

bool GuardrailEngine::check_layer(LayerOp op, const AgentLayer& next, const AgentLayer& committed,
                                  const UserParams& user) const noexcept {
    const Limits& l = limits_;
    switch (op) {
    case LayerOp::Commit:
    case LayerOp::Rollback:
        return true;
    case LayerOp::Trial: {
        // Bounds are committed + lo and committed + hi, not next - committed, so a layer the hub built
        // as committed + clamp(delta) passes here bit for bit: rounding is monotonic.
        auto in = [](double n, double a, const DeltaRange& r) { return n >= a + r.lo() && n <= a + r.hi(); };
        const TrackReach r = reach(user, committed);
        bool ok = in(next.level.v, committed.level.v, r.level_db) && in(next.pan.v, committed.pan.v, r.pan) &&
                  in(next.width.v, committed.width.v, r.width_db) && std::abs(next.makeup.v) <= l.makeup_db_max;
        for (std::size_t b = 0; b < next.eq.size(); ++b) {
            const EqOffset& n = next.eq[b];
            const EqOffset& a = committed.eq[b];
            ok = ok && in(n.gain.v, a.gain.v, r.eq[b].gain_db) && in(n.freq.v, a.freq.v, r.eq[b].freq_oct) &&
                 in(n.q.v, a.q.v, r.eq[b].q_log2);
        }
        return ok;
    }
    case LayerOp::Restore: {
        auto in = [](double x, const ControlLimit& c) { return std::abs(x) <= c.cumulative; };
        bool ok = in(next.level.v, l.level_db) && in(next.pan.v, l.pan) && in(next.width.v, l.width_db) &&
                  std::abs(next.makeup.v) <= l.makeup_db_max;
        for (const EqOffset& n : next.eq)
            ok = ok && in(n.gain.v, l.eq_gain_db) && in(n.freq.v, l.eq_freq_oct) && in(n.q.v, l.eq_q_log2);
        return ok;
    }
    }
    return false;
}

} // namespace sp
