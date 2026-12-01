// Guardrails. Every number the agent can change passes through admit(). The limits are
// compile-time constants in the plugin, not prompt text, and the agent cannot raise them.
// One pure function, GuardrailEngine::reach(), defines how far a control may move. admit() clamps
// into it, sp_status shows it to the agent, and each track re-checks every trial layer against it.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "sp/domain.h"
#include "sp/ids.h"
#include "sp/telemetry.h"
#include "sp/units.h"

namespace sp {

// ---- Limits -----------------------------------------------------------------------------------

// One control's limits, in the unit its Limits field names (dB, pan units, octaves, or log2 of Q).
struct ControlLimit {
    double min_move;     // a delta smaller than this after clamping is refused (stops chatter)
    double step;         // max |delta| in one apply
    double cumulative;   // max |agent offset| from what the human set, at any time
};

// Every limit the closed loop enforces. The control rows are the limits table in
// architecture section 7, from the closed-loop guardrails spec (issue #6).
struct Limits {
    ControlLimit level_db{0.25, 3.0, 6.0};
    ControlLimit pan{0.05, 0.25, 0.5};            // pan units, -1..1
    ControlLimit width_db{0.5, 3.0, 6.0};         // side gain
    ControlLimit eq_gain_db{0.5, 3.0, 6.0};       // per band
    ControlLimit eq_freq_oct{0.05, 1.0 / 3.0, 2.0 / 3.0};
    ControlLimit eq_q_log2{0.1, 0.585, 1.0};      // x1.5 per step (log2 1.5), x2 cumulative
    double makeup_db_max = 3.0;                   // auto gain after EQ, own budget
    double deadband_db = 1.5;                     // sp_apply refuses an expectation whose target the baseline already
                                                  // meets within this (WithinDeadband)
    int max_moves_per_apply = 4;                  // an EqMove counts as one move
    int max_tracks_per_apply = 2;                 // distinct tracks named in one call
    int iteration_cap = 4;                        // applies per pass. A human press resets it.
    static constexpr int iteration_cap_ceiling = 5; // user setting cannot exceed this
    Millis trial_lease{10 * 60 * 1000};           // a neutral trial the agent forgets is rolled back after this
    Millis disconnect_dead_man{10 * 1000};        // track drops its trial this long after losing the hub
    // Verdict thresholds, read by verify().
    double min_improvement_db = 0.5;              // the smallest metric move that counts, for an expectation, a true
                                                  // peak rise and a reported change
    double true_peak_ceiling_db = -1.0;           // dBTP. A master peak above it that rose more than
                                                  // min_improvement_db regresses.
    double phase_drop_block = 0.3;                // a fall in master or track phase correlation past this regresses
    double mix_check_suspect_db = 1.5;            // same number as the deadband on purpose. A mix_check shift past this
                                                  // with no track move to explain it makes the verdict invalid.
};

// ---- Reach: the interval the next delta may take --------------------------------------------

// The limit that set one side of a DeltaRange, or None when a request fit inside every limit. The
// order runs from least to most lasting, and admit() takes the max over an EqMove's parts.
enum class ClampReason : std::uint8_t { None, Step, Cumulative, AbsoluteRange };

// For one control with user value u, committed offset a, step s, cumulative c and absolute range
// [L, H] (EQ frequency and Q in log2 space):
//   hi = max(0, min( s,  c - a,  H - (u + a)))
//   lo = min(0, max(-s, -c - a,  L - (u + a)))
// lo <= 0 <= hi by construction, so the interval never inverts. A user edit that pushes u + a past
// a bound closes that side to zero and leaves the way back open. lo_why and hi_why name the term
// that set each side, which is what an apply reply reports as `clamp`. On a tie the more lasting
// term is named (AbsoluteRange, then Cumulative, then Step). A non-finite a gives [0, 0].
class DeltaRange {
public:
    DeltaRange() = default;                       // [0, 0]: the control cannot move
    double lo() const noexcept { return lo_; }
    double hi() const noexcept { return hi_; }
    ClampReason lo_why() const noexcept { return lo_why_; }
    ClampReason hi_why() const noexcept { return hi_why_; }
    double clamp(double d) const noexcept { return d < lo_ ? lo_ : (d > hi_ ? hi_ : d); }
    bool contains(double d) const noexcept { return d >= lo_ && d <= hi_; }
private:
    friend class GuardrailEngine;
    DeltaRange(double lo, ClampReason lw, double hi, ClampReason hw) noexcept
        : lo_(lo <= 0.0 ? lo : 0.0), hi_(hi >= 0.0 ? hi : 0.0), lo_why_(lw), hi_why_(hw) {}  // NaN -> 0
    double lo_ = 0.0, hi_ = 0.0;
    ClampReason lo_why_ = ClampReason::None, hi_why_ = ClampReason::None;
};

// reach() for every control of one track. Each DeltaRange is in its field's unit: dB, pan units, octaves
// for EQ frequency and log2 for Q.
struct EqReach { DeltaRange gain_db, freq_oct, q_log2; };
struct TrackReach {
    DeltaRange level_db, pan, width_db;
    std::array<EqReach, kEqBands> eq{};
};

// ---- Moves (what the agent asks for). Deltas only. -------------------------------------------
// Level and width deltas are dB, pan deltas pan units.

struct LevelMove { TrackId track; DbDelta delta; };
struct PanMove   { TrackId track; PanDelta delta; };
struct WidthMove { TrackId track; DbDelta delta; };

// At least one of the three deltas is set. Only make() constructs it.
class EqMove {
public:
    static std::optional<EqMove> make(TrackId t, BandIndex b, std::optional<DbDelta> gain,
                                      std::optional<OctDelta> freq, std::optional<Log2Delta> q) {
        if (!gain && !freq && !q) return std::nullopt;
        return EqMove{std::move(t), b, gain, freq, q};
    }
    const TrackId& track() const noexcept { return track_; }
    BandIndex band() const noexcept { return band_; }
    const std::optional<DbDelta>& gain() const noexcept { return gain_; }
    const std::optional<OctDelta>& freq() const noexcept { return freq_; }
    const std::optional<Log2Delta>& q() const noexcept { return q_; }
private:
    EqMove(TrackId t, BandIndex b, std::optional<DbDelta> g, std::optional<OctDelta> f, std::optional<Log2Delta> q)
        : track_(std::move(t)), band_(b), gain_(g), freq_(f), q_(q) {}
    TrackId track_;
    BandIndex band_;
    std::optional<DbDelta> gain_;
    std::optional<OctDelta> freq_;
    std::optional<Log2Delta> q_;
};

// One sp_apply move. It names one control, or up to three parts of one EQ band.
using Move = std::variant<LevelMove, PanMove, WidthMove, EqMove>;

// ---- Outcomes --------------------------------------------------------------------------------

// Why a move or a whole sp_apply is refused. mcp_codec.cpp spells each one in snake_case, in this order.
// admit() refuses one move with NonFinite, UnknownTrack, TrackDisconnected, TrackIsMaster,
// AgentDisabledOnTrack, TrackBypassed, DuplicateControl, BelowMinMove or AtLimit, and the whole call with
// TooManyMoves, TooManyTracks, IterationCapReached or StaleSnapshot. The loop (loop/step.cpp) adds
// WithinDeadband, TrialPending while a trial is open, NoBaseline before a baseline snapshot exists,
// WrongLoopState when its state takes no such call, and IterationCapReached in a Paused that the cap reached.
enum class Rejection : std::uint8_t {
    NonFinite, UnknownTrack, TrackDisconnected, TrackIsMaster, AgentDisabledOnTrack, TrackBypassed,
    BelowMinMove, AtLimit, WithinDeadband, TooManyMoves, TooManyTracks, DuplicateControl,
    IterationCapReached, WrongLoopState, TrialPending, NoBaseline, StaleSnapshot, SessionMismatch,
};

// A move that survived admit(). The constructor is private, so a plugin cannot be sent a move
// that skipped the clamps. `applied` is what the track will do, `requested` is what was asked.
class Admitted {
public:
    const Move& requested() const noexcept { return requested_; }
    const Move& applied() const noexcept { return applied_; }
    ClampReason clamp() const noexcept { return clamp_; }   // the most lasting limit that shrank any part
private:
    friend class GuardrailEngine;
    Admitted(Move req, Move app, ClampReason c) : requested_(std::move(req)), applied_(std::move(app)), clamp_(c) {}
    Move requested_;
    Move applied_;
    ClampReason clamp_ = ClampReason::None;
};

// A move admit() refused. index is its position in the moves passed to admit().
struct Refused { std::size_t index; Rejection why; };

// Next trial layer for one track, already inside every limit. The only input to a LayerSet(trial).
class TrackPlan {
public:
    const TrackId& track() const noexcept { return track_; }
    const AgentLayer& layer() const noexcept { return layer_; }
private:
    friend class GuardrailEngine;
    TrackPlan(TrackId t, AgentLayer l) : track_(std::move(t)), layer_(l) {}
    TrackId track_;
    AgentLayer layer_;
};

struct BatchResult {
    std::optional<Rejection> refused_all;   // set: the whole call is refused (StaleSnapshot, TooManyMoves,
                                            // TooManyTracks, IterationCapReached). admitted and plans are empty.
    std::vector<Admitted> admitted;         // in move order
    std::vector<Refused> refused;           // in move order
    std::vector<TrackPlan> plans;           // one per touched track, in order of its first admitted move.
                                            // Empty if nothing was admitted.
};

// What admit() needs to know about one track, as it is at call time.
struct TrackView {
    TrackId id;
    bool connected = false;                 // false refuses every move on the track (TrackDisconnected)
    bool agent_enabled = true;              // false refuses every move on the track (AgentDisabledOnTrack)
    Role role = Role::Track;                // Master refuses every move on the track (TrackIsMaster)
    UserParams user{};                      // the user values reach() starts from
    AgentLayer committed{};                 // the committed layer, compared with the snapshot's stamp
    std::uint32_t user_rev = 0;             // bumped by the track on a user edit (not on automation playback)
};

// Pure. No I/O, no clock. Defined in sp-core. The same code runs on the hub and in every track.
class GuardrailEngine {
public:
    explicit GuardrailEngine(Limits l) : limits_(l) {}
    const Limits& limits() const noexcept { return limits_; }

    // How far each control's next delta may go from `committed`, by the DeltaRange formula above.
    TrackReach reach(const UserParams& user, const AgentLayer& committed) const noexcept;

    // Whole-call refusals, first match wins: IterationCapReached when applies_used_this_pass has reached
    // min(iteration_cap, iteration_cap_ceiling), TooManyMoves, TooManyTracks (distinct tracks named),
    // then StaleSnapshot if any targeted track that could take a move has no stamp in `based_on`, or a
    // user_rev or committed layer that differs from its stamp. The comparison is by value, so a commit
    // keeps the verify snapshot current and a rollback makes the old baseline current again.
    // Per move, first match wins: NonFinite, UnknownTrack, TrackIsMaster, TrackDisconnected,
    // AgentDisabledOnTrack, TrackBypassed, DuplicateControl (an earlier move in the call named the same control),
    // then each delta is clamped into reach() and a move whose clamped delta is below min_move is
    // refused (AtLimit when a limit did the shrinking, BelowMinMove when the request itself was too
    // small). An EqMove is admitted or refused whole, and its clamp is the most lasting of its parts.
    // Each touched track gets one TrackPlan: committed + every clamped delta, with makeup from
    // predict_makeup() on the track's tonal_db in `based_on`.
    BatchResult admit(const std::vector<Move>& moves, const std::vector<TrackView>& tracks,
                      const Snapshot& based_on, int applies_used_this_pass) const;

    // Track-side re-validation of a layer_set before it touches the audio path. A track never trusts
    // the hub for safety.
    //   Trial:   every control's next lies in [committed + lo, committed + hi] of reach(user, committed),
    //            and |next.makeup| <= makeup_db_max. A layer built as committed + clamp(delta) passes.
    //   Restore: every offset lies inside its cumulative limit (a checkpoint may be many steps away).
    //   Commit, Rollback: carry no layer, always pass.
    bool check_layer(LayerOp op, const AgentLayer& next, const AgentLayer& committed,
                     const UserParams& user) const noexcept;

    // Auto gain after EQ: the makeup offset `next` should carry so predicted LUFS stays where it was
    // under `committed`, clamped to +-makeup_db_max. tonal_db was measured with `committed` playing, so
    // only the EQ change from committed to next is predicted: each band's power share is spread evenly
    // in log frequency, K-weighted (BS.1770 analog prototype) and scaled by the change in the EQ's
    // power response (RBJ analog prototypes). Returns committed.makeup, clamped, when no EQ changes.
    DbDelta predict_makeup(const AgentLayer& next, const AgentLayer& committed, const UserParams& user,
                           const BandArray<double>& tonal_db) const noexcept;

private:
    Limits limits_;
};

} // namespace sp
