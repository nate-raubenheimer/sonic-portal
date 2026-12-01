// Implements effective() from sp/domain.h.
#include <cmath>
#include "sp/domain.h"

namespace sp {

UserParams effective(const UserParams& user, const AgentLayer& layer, bool agent_enabled) noexcept {
    if (!agent_enabled) return user;
    UserParams out = user;
    out.level = LevelDb::clamp(user.level.value() + layer.level.v + layer.makeup.v);
    out.pan = Pan::clamp(user.pan.value() + layer.pan.v);
    out.width = SideDb::clamp(user.width.value() + layer.width.v);
    for (std::size_t b = 0; b < out.eq.size(); ++b) {
        const EqBand& u = user.eq[b];
        const EqOffset& a = layer.eq[b];
        out.eq[b].gain = EqGain::clamp(u.gain.value() + a.gain.v);
        out.eq[b].freq = EqFreq::clamp(u.freq.value() * std::exp2(a.freq.v));
        out.eq[b].q = EqQ::clamp(u.q.value() * std::exp2(a.q.v));
    }
    return out;
}

} // namespace sp
