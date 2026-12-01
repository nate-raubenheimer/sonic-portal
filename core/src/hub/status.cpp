// Implements status_of from sp/hub.h.
#include <algorithm>
#include <cmath>
#include <variant>
#include "sp/hub.h"

namespace sp::hub {
namespace {

// Bar numbers as a DAW ruler shows them: bar 1 starts at sample 0, and a loop that starts on the 4th
// quarter note of a 4/4 bar starts at bar x.75. Hosts report loops in quarter notes that need not land
// on a bar line (Bitwig), so the fraction is kept. Rounded to 1/1000 bar, which hides the float error
// of the round trip from quarter notes through samples.
std::optional<mcp::LoopBars> loop_bars(const TransportView& t) {
    const auto* loop = std::get_if<LoopRange>(&t.loop);
    if (!loop || !(t.sample_rate > 0 && t.tempo_bpm > 0 && t.ts_num > 0 && t.ts_den > 0)) return std::nullopt;
    const double quarters_per_sample = t.tempo_bpm / 60.0 / t.sample_rate;
    const double quarters_per_bar = 4.0 * t.ts_num / t.ts_den;
    auto bar = [&](SamplePos p) {
        return std::round((1.0 + static_cast<double>(p.v) * quarters_per_sample / quarters_per_bar) * 1000.0) / 1000.0;
    };
    return mcp::LoopBars{bar(loop->start), bar(loop->end)};
}

mcp::TransportStatus transport_status(const TransportView& t) {
    // looping is true only when loop_bars() gives a range. A stopped transport has LoopUnknown, so it reads
    // as not looping whatever the host's loop switch says.
    std::optional<mcp::LoopBars> bars = loop_bars(t);
    return {t.playing, bars.has_value(), bars, t.tempo_bpm, t.ts_num, t.ts_den};
}

mcp::TrackStatus track_status(const TrackEntry& e, const wire::TrackState& s, const GuardrailEngine& engine) {
    const AgentLayer& committed = s.agent.committed;
    return {e.id,
            s.info.name,
            s.info.role,
            s.info.group,
            true,   // connected: status_of lists registered tracks only
            s.agent.enabled,
            s.user,
            committed,
            effective(s.user, s.agent.active(), s.agent.enabled),
            mcp::Reach::of(engine.reach(s.user, committed))};
}

} // namespace

mcp::StatusResponse status_of(const HubConfig& config, const std::vector<TrackEntry>& tracks, const LoopModel& loop) {
    const Limits& limits = config.loop.limits;
    const GuardrailEngine engine(limits);
    mcp::StatusResponse r;
    r.session = config.info.session;
    r.project_label = config.info.label;
    r.phase = phase_of(loop.state);
    r.next_action = next_action(loop);
    r.user_prompt = user_prompt(loop);
    r.transport = transport_status(loop.transport);
    r.budget = {loop.iterations_used, std::min(limits.iteration_cap, Limits::iteration_cap_ceiling)};
    r.limits = limits;
    std::size_t starting = 0;
    for (const TrackEntry& e : tracks) {
        if (e.state) r.tracks.push_back(track_status(e, *e.state, engine));
        else ++starting;
    }
    const std::string again = " Call sp_status again in a second.";
    if (starting == 1)
        r.warnings.push_back({"tracks_starting", "1 connected track has not reported its settings yet and is not listed." + again});
    else if (starting > 1)
        r.warnings.push_back({"tracks_starting", std::to_string(starting) +
                              " connected tracks have not reported their settings yet and are not listed." + again});
    return r;
}

} // namespace sp::hub
