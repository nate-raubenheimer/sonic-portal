#include <array>
#include "tools.h"

namespace sp::hub {
namespace {

// An agent once read a loop given in beats as bars (O1, Bitwig), so every position and level states its unit.
constexpr std::string_view kStatus = R"(Read the current state of the mix. Read-only: it changes nothing, so call it first and whenever you need fresh numbers.

Returns the project (session_id, project_label), the loop state (phase), what to do next (next_action), the DAW transport, the move budget, the guardrail limits and every connected track. If user_prompt is present, relay it to the human as written. warnings lists anything incomplete, such as tracks still starting.

Per track: user is what the human set, as absolute values. agent is the offsets the agent has committed on top of user. effective is what plays now: user plus the agent layer. reach gives, for each control, the delta range {lo, hi} the next move may take, with lo <= 0 <= hi. It already includes the step, cumulative and absolute limits, so pick a delta inside it and do no clamp arithmetic. A track whose role is "master" or whose agent_enabled is false takes no moves.

Units. Every number is in the unit its name ends in, or as listed here:
- *_db: decibels. width_db is the side-channel gain of mid-side processing: 0 leaves the width alone, negative narrows, positive widens. makeup_db is the gain added automatically to keep loudness steady after EQ moves. It has its own limit of 3 dB either way and does not count against level_db.
- pan: -1 to +1. -1 is hard left, 0 is centre, +1 is hard right. Pan offsets, pan reach and pan limits use the same scale, so a pan delta of +0.25 moves a quarter of the way from centre to hard right.
- eq: 5 bands, numbered 1 to 5. freq_hz is hertz. q is the filter's Q, with no unit. freq_oct is octaves: +1 doubles the frequency. q_log2 is log2 of the Q ratio: +1 doubles Q and -1 halves it.
- limits: per control, min_move is the smallest delta accepted, step is the largest delta in one move, and cumulative is the largest total agent offset, each in that control's unit. deadband_db: differences smaller than this many decibels count as balanced.
- budget: iterations_used of iteration_cap moves are spent in this pass.
- transport: tempo_bpm is quarter notes per minute. time_signature is beats per bar over the note value, such as "6/8". loop_start_bar and loop_end_bar are bar numbers, not beats, counted as the DAW's ruler counts them: bar 1 starts at the project start. They are fractional when the loop does not start or end on a bar line: in 4/4, 2.5 is the 3rd beat of bar 2. The loop is loop_end_bar - loop_start_bar bars long. loop_known is false while the transport is stopped, because hosts report loop points only during playback.)";

constexpr std::array kTools{
    ToolDescription{"sp_status", "Sonic Portal status", kStatus,
                    R"({"type":"object","properties":{},"required":[],"additionalProperties":false})", true},
};

} // namespace

std::span<const ToolDescription> served_tools() { return kTools; }

} // namespace sp::hub
