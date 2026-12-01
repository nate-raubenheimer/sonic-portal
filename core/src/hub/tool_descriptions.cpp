// The descriptions and input schemas that tools/list serves (tools.h). mcp_router_test.cpp checks each
// input schema against schemas/tools/<name>.input.json and each description for its units.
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

constexpr std::string_view kMeasure = R"(Measure the mix while the DAW plays its loop, and return a snapshot: loudness, peaks, stereo image and tonal balance of every connected track and of the master bus. It never changes the sound.

Long-poll. The call waits up to wait_s seconds (default 20, at most 25) and returns as soon as there is something to report. A measurement carries on between calls, so calling again is always safe and never starts it over.

What a reply means:
- phase waiting_for_playback: the DAW is stopped (next_action ask_user_to_play_loop) or plays with looping off (ask_user_to_set_loop). Relay user_prompt to the human as written, then call sp_measure again once they have done it.
- phase measuring: every track started measuring on the same sample, about 1 s after the call, and measures loops whole loops (default 1). At 4 bars and 120 bpm the snapshot arrives about 9.3 s after the call. If wait_s runs out first, next_action is wait and progress gives the fraction of the window heard and tracks_reported of tracks_expected. Call sp_measure again to collect the snapshot.
- phase ready: snapshot holds the measurement. Later calls return the same snapshot at once while the loop, the tempo and the tracks stay the same. Pass fresh: true to measure again, for example after the human changed something by hand.

The snapshot. snapshot_id names it. window gives its length (loops, seconds, and samples at sample_rate in hertz) and its first sample on the DAW timeline (start_sample). Everything is measured by the Sonic Portal plugin on each track, before the DAW's fader and pan (measurement_point), so a DAW fader move does not change a track's numbers. master is the master bus. tracks lists every track by track_id and name.

metrics, per track and for master:
- lufs: integrated loudness over the window, in LUFS. -120 means silence.
- true_peak_db: true peak, in dBTP.
- crest_factor_db: true peak minus RMS, in decibels. Higher means more dynamic.
- phase_correlation: -1 to +1. +1 is mono, 0 is unrelated channels, below 0 cancels when summed to mono. null when one channel is silent.
- stereo_width_db: side energy minus mid energy, in decibels. 0 is as much side as mid, -60 is mono. A width_db move changes it by the same number of decibels.
- balance_db: right minus left loudness, in decibels. Positive leans right.
- bands_db: the level in 7 bands, in decibels where a full-scale sine reads 0. The bands are named by their edges in hertz: sub_20_60, bass_60_250, low_mid_250_500, mid_500_2k, upper_mid_2k_4k, presence_4k_8k and air_8k_20k.
- tonal_db: each band's share of the track's power over all 7 bands, in decibels (0 or below). It does not change with the track's level.

masking_alerts lists at most 10 bands where two tracks cover each other, strongest first. tracks names the pair, the louder first. overlap_db says how much of the band they share, from -10 to 0 decibels: 0 is the same sound at the same level. severity is low from -10, medium from -6 and high from -3. level_diff_db is how many decibels louder the first track is in that band. warnings explains an empty list when masking is off in this DAW.

mix_check compares the master with the sum of the tracks. diff_db is master minus that sum per band, in decibels. status ok means they agree within 1.5 dB. suspect means a DAW fader, send or bus effect changes levels that the tracks cannot see. unknown means there is nothing to compare.

next_action propose_move means a medium or high masking alert is worth working on. stop means the snapshot shows none.)";

constexpr std::array kTools{
    ToolDescription{"sp_status", "Sonic Portal status", kStatus,
                    R"({"type":"object","properties":{},"required":[],"additionalProperties":false})", true},
    ToolDescription{"sp_measure", "Sonic Portal measure", kMeasure,
                    R"({"type":"object","properties":{)"
                    R"("wait_s":{"type":"integer","minimum":0,"maximum":25,"default":20,"description":"Long-poll. Safe to call again."},)"
                    R"("loops":{"type":"integer","minimum":1,"maximum":4,"description":"Window length in whole loops. Default from the master UI."},)"
                    R"("fresh":{"type":"boolean","default":false,"description":"Take a new window even if a baseline exists. Use after the human changed something by hand."})"
                    R"(},"required":[],"additionalProperties":false})", true},
};

} // namespace

std::span<const ToolDescription> served_tools() { return kTools; }

} // namespace sp::hub
