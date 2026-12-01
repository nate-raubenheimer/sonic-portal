// Implements measure_of and user_prompt from sp/hub.h. The strings here reach the agent verbatim, and
// it relays user_prompt to the human as written.
#include <variant>
#include "sp/hub.h"

namespace sp::hub {
namespace {

constexpr const char* kMaskingUnverified =
    "Masking is off in this DAW: Sonic Portal has not yet confirmed that this host lines up every track's audio in "
    "time, so masking_alerts is empty and next_action cannot point at a masking problem. Every other number is "
    "measured as usual.";

std::string waiting_prompt(WaitReason why) {
    switch (why) {
        case WaitReason::NotPlaying: return "Set a loop on the section to balance and press play.";
        case WaitReason::LoopUnknown: return "Turn on looping in the DAW so the section to balance repeats, and keep it playing.";
        case WaitReason::TransportJumped:
            return "Playback left the loop. Start the loop again and keep it playing until Sonic Portal has measured it.";
        case WaitReason::TrackLostPlayback:
            return "A track stopped playing with the others. Start the loop again and keep it playing until Sonic Portal "
                   "has measured it.";
    }
    return {};
}

std::string paused_prompt(PauseReason why) {
    switch (why) {
        case PauseReason::IterationCap:
            return "Sonic Portal has used its moves for this pass. Listen, then press Continue in the Sonic Portal master "
                   "window to allow more.";
        case PauseReason::UserHold: return "Sonic Portal is on hold. Press Continue in the Sonic Portal master window to carry on.";
    }
    return {};
}

} // namespace

std::optional<std::string> user_prompt(const LoopModel& loop) {
    if (const auto* w = std::get_if<WaitingForPlayback>(&loop.state)) return waiting_prompt(w->reason);
    if (const auto* p = std::get_if<Paused>(&loop.state)) return paused_prompt(p->reason);
    return std::nullopt;
}

mcp::MeasureResponse measure_of(const LoopModel& loop, bool masking_verified) {
    mcp::MeasureResponse r{phase_of(loop.state), next_action(loop), user_prompt(loop), {}, {}, {}, {}, {}};
    if (const auto* m = std::get_if<MeasuringBaseline>(&loop.state)) r.progress = mcp::Progress::of(m->progress);
    if (const auto* ready = std::get_if<Ready>(&loop.state)) r.snapshot = mcp::SnapshotView::of(*ready->baseline);
    if (r.snapshot && !masking_verified) r.warnings.push_back({"masking_unverified_host", kMaskingUnverified});
    return r;
}

} // namespace sp::hub
