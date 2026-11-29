// Closed-loop state machine: listen -> propose -> apply -> settle -> verify -> commit | ask | rollback.
// step() is a pure reducer. It owns no sockets and reads no clock. The hub feeds it Events and
// executes the Effects it returns, on the single hub thread. That makes every rule testable offline.
#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "sp/guardrails.h"
#include "sp/ids.h"
#include "sp/telemetry.h"
#include "sp/units.h"

namespace sp {

// ---- Transport as the master sees it ---------------------------------------------------------

struct LoopUnknown {};                                   // host gives no loop information, or transport is stopped
struct LoopOff {};                                       // host reports its loop switch off while playing
struct LoopRange {
    SamplePos start{};
    SamplePos end{};
    static constexpr std::optional<LoopRange> make(SamplePos s, SamplePos e) noexcept {
        if (!(s.v >= 0 && e.v > s.v)) return std::nullopt;   // (0,0) means "unknown", never "empty loop"
        return LoopRange{s, e};
    }
private:
    constexpr LoopRange(SamplePos s, SamplePos e) noexcept : start(s), end(e) {}
};

// LoopOff and LoopUnknown differ on purpose. With the loop switch off the playhead runs on, so a baseline
// and its verify window would hear different music: no window is planned and step() asks for a loop.
// With no loop information a window falls back to LoopConfig::fallback_bars.
using LoopInfo = std::variant<LoopUnknown, LoopOff, LoopRange>;

// Loop points are trusted only while playing (spike 03), so `loop` is LoopUnknown whenever !playing.
struct TransportView {
    bool playing = false;
    bool non_realtime = false;          // offline render: windows still count samples, nothing else changes
    double tempo_bpm = 120.0;
    std::int32_t ts_num = 4, ts_den = 4;
    double sample_rate = 48000.0;
    SamplePos position{};
    LoopInfo loop{};
    std::uint64_t jump_epoch = 0;       // bumps on a seek that is not a loop wrap, a tempo change, or a rate change
};

// ---- Expectations: what the agent says should get better. The verdict is computed from these. ----

enum class Direction : std::uint8_t { Up, Down };
enum class BandMetric : std::uint8_t { TonalDb, BandsDb };
enum class ScalarMetric : std::uint8_t { Lufs, StereoWidthDb, BalanceDb, CrestFactorDb, PhaseCorrelation };

struct BandExpect   { TrackId track; Band band; BandMetric metric; Direction dir; std::optional<double> target; };
struct ScalarExpect { TrackId track; ScalarMetric metric; Direction dir; std::optional<double> target; };
struct OverlapExpect{ TrackId a; TrackId b; Band band; Direction dir = Direction::Down; }; // overlap_db is <= 0
using Expectation = std::variant<BandExpect, ScalarExpect, OverlapExpect>;

// ---- Verification report ---------------------------------------------------------------------

enum class Verdict : std::uint8_t { Improved, Neutral, Regressed, Invalid };

struct ExpectationResult { std::size_t index = 0; double before = 0, after = 0; bool met = false; };
struct Collateral {
    std::string code;     // "true_peak", "phase_drop", "new_masking", "track_lost", "mix_check_changed", "user_edit"
    bool blocks = false;  // true: this item alone made the verdict Regressed (or Invalid for a measurement fault)
    std::string message;
    std::optional<TrackId> track;
};
struct MetricChange { TrackId track; std::string metric; std::optional<Band> band; double before = 0, after = 0; };

struct VerifyReport {
    TrialId trial{};
    SnapshotId baseline{};
    SnapshotId after{};
    Verdict verdict = Verdict::Neutral;
    std::vector<ExpectationResult> expectations;
    std::vector<Collateral> collateral;
    std::vector<MetricChange> changes;     // sparse: only |change| >= 0.5 dB
};

// What the hub does with a verdict. Derived, never stored, so it cannot disagree with the report.
// verify() folds blocking collateral into Regressed or Invalid, so Improved and Neutral are always
// safe to keep. Only Neutral asks the agent.
enum class Disposition : std::uint8_t { Commit, AskAgent, Rollback };
constexpr Disposition disposition(Verdict v) noexcept {
    switch (v) {
        case Verdict::Improved: return Disposition::Commit;
        case Verdict::Neutral:  return Disposition::AskAgent;
        case Verdict::Regressed:
        case Verdict::Invalid:  return Disposition::Rollback;
    }
    return Disposition::Rollback;
}

// ---- States. Each state carries exactly the data that exists in it. ---------------------------

struct Trial {
    TrialId id{};
    CheckpointId checkpoint{};                      // the committed layers to return to
    std::vector<TrackPlan> plans;                   // trial layers per touched track
    std::vector<Expectation> expect;
    std::string reason;
    std::shared_ptr<const Snapshot> baseline;       // never null while a trial exists
};

enum class WaitReason : std::uint8_t { NotPlaying, LoopUnknown, TransportJumped, TrackLostPlayback };
enum class RollbackCause : std::uint8_t { AgentRequested, Verdict, TrackLost, TransportJump, LeaseExpired, UserHold, AckRefused, AckTimeout };

struct Idle {};                                                 // no pass in progress, no baseline
struct WaitingForPlayback {                                     // asks the human to press play
    WaitReason reason{};
    std::optional<Trial> resume_verify;                         // set: re-measure the verify window. unset: take baseline
    std::optional<std::int32_t> loops;
};
struct MeasuringBaseline { WindowSpec spec; MeasureProgress progress; };
struct Ready { std::shared_ptr<const Snapshot> baseline; };     // baseline held, no trial open
struct Applying { Trial trial; std::vector<TrackId> awaiting; Millis deadline{}; };
struct Settling { Trial trial; WindowSpec spec; MeasureProgress progress; }; // fresh window after the move
// Only a Neutral verdict lands here, so sp_resolve commit is always allowed in this state.
struct AwaitingDecision { Trial trial; std::shared_ptr<const Snapshot> after; VerifyReport report; Millis lease_expires{}; };
// Waits for every commit ack (at most ack_timeout) before Ready, because the registry copy of a
// committed layer changes only when the track reports it. The hub never invents a committed layer.
struct Committing { Trial trial; std::shared_ptr<const Snapshot> after; VerifyReport report; std::vector<TrackId> awaiting; Millis deadline{}; };
struct RollingBack {
    Trial trial; RollbackCause cause{}; std::vector<TrackId> awaiting; Millis deadline{};
    std::optional<VerifyReport> report;                         // set when a verify window completed
    std::shared_ptr<const Snapshot> after;                      // the verify snapshot, set iff report is set
};
enum class PauseReason : std::uint8_t { IterationCap, UserHold };
// Only a human can leave, with EvUserContinue: to Ready with the baseline, or to Idle when none is held
// (Hold came before a baseline, or a lost track or another loop made it stale).
struct Paused { PauseReason reason{}; std::shared_ptr<const Snapshot> baseline; };
struct Faulted { std::string what; };

using LoopState = std::variant<Idle, WaitingForPlayback, MeasuringBaseline, Ready, Applying, Settling,
                               AwaitingDecision, Committing, RollingBack, Paused, Faulted>;

// Name of the state, for MCP and the UI. Order matches LoopState.
enum class LoopPhase : std::uint8_t {
    Idle, WaitingForPlayback, Measuring, Ready, Applying, Settling, AwaitingDecision, Committing, RollingBack, Paused, Faulted };
static_assert(std::variant_size_v<LoopState> == 11);
inline LoopPhase phase_of(const LoopState& s) noexcept { return static_cast<LoopPhase>(s.index()); }

// How the last trial ended. Kept after the trial state is gone, so a reply that arrives late
// (sp_apply whose wait ran out, then sp_measure or sp_status) can still report it, and so a
// reconnecting track that missed a commit is sent the commit again instead of a rollback.
enum class TrialOutcome : std::uint8_t { Committed, RolledBack };
struct TrialSummary {
    TrialId id{};
    std::string reason;
    TrialOutcome outcome{};
    std::optional<RollbackCause> cause;              // set iff outcome is RolledBack
    std::optional<VerifyReport> report;              // absent when no verify window completed
    std::shared_ptr<const Snapshot> after;           // the verify snapshot. The new baseline iff Committed.
};

// ---- Model, events, effects ------------------------------------------------------------------

struct LoopConfig {
    Limits limits{};
    std::int32_t default_loops = 1;        // window = this many loops
    std::int32_t fallback_bars = 4;        // used only when the host gives no loop information
    Millis ramp{50};                       // track parameter ramp
    Millis ack_timeout{1500};
    Millis settle_margin{1000};            // of audio. A window starts this far after now, covering message jitter.
};

using CallId = IntId<struct CallTag>;     // a parked MCP request (long-poll)
enum class Tool : std::uint8_t { Measure, Apply };

// A blocking MCP call. step() answers it (FxCompleteCall) when the loop reaches a state the caller
// is waiting for, or when `deadline` passes, whichever comes first. A dropped HTTP connection only
// removes the parked call. The loop carries on without it.
struct ParkedCall { CallId call; Tool tool{}; Millis deadline{}; };

struct LoopModel {
    LoopState state{Idle{}};
    TransportView transport{};
    int iterations_used = 0;               // applies since the last human "Continue"
    std::optional<TrialSummary> last_trial;
    std::vector<ParkedCall> parked;
    Millis now{};                          // time of the latest EvTick. Deadlines and the lease count from it.
    std::uint64_t next_trial = 1, next_window = 1, next_checkpoint = 1;
};

struct EvTransport      { TransportView view; };
struct EvMeasure        { CallId call; std::optional<std::int32_t> loops; bool fresh = false; Millis deadline{}; };
struct EvApply          { CallId call; SnapshotId based_on{}; BatchResult admitted; std::vector<Expectation> expect;
                          std::string reason; bool dry_run = false; Millis deadline{}; };
struct EvResolve        { CallId call; enum class Action : std::uint8_t { Commit, Rollback, RevertAll } action; std::optional<TrialId> trial; };
struct EvLayerAck       { TrackUid track; TrialId trial; LayerOp op{}; bool ok = true; };
struct EvProgress       { MeasureProgress progress; };
struct EvSnapshot       { std::shared_ptr<const Snapshot> snapshot; };   // complete window: every expected reporter answered
struct EvWindowAborted  { WindowId window; };
struct EvTrackLost      { TrackUid track; };
struct EvUserContinue   {};                // master UI button: clears Paused and the iteration counter
struct EvUserHold       {};                // master UI button: roll back any trial and pause
struct EvTick           { Millis now; };   // drives ack timeouts, the lease and parked-call deadlines
struct EvCallDropped    { CallId call; };  // the MCP client hung up: forget the parked call, change nothing else
struct EvFault          { std::string what; };   // the hub cannot serve: Idle becomes Faulted
using Event = std::variant<EvTransport, EvMeasure, EvApply, EvResolve, EvLayerAck, EvProgress, EvSnapshot,
                           EvWindowAborted, EvTrackLost, EvUserContinue, EvUserHold, EvTick, EvCallDropped, EvFault>;

struct FxSendLayer   { TrackId track; LayerOp op{}; TrialId trial{}; AgentLayer layer{}; Millis ramp{}; };
struct FxArmWindow   { WindowSpec spec; };
struct FxCancelWindow{ WindowId id{}; };
struct FxSaveCheckpoint { CheckpointId id{}; };         // hub copies every track's committed layer
struct FxRestoreCheckpoint { CheckpointId id{}; };      // hub sends each track layer_set restore with its copy
struct FxPrompt      { std::string text; };             // shown in the master UI. Agents read it as user_prompt.
struct FxCompleteCall{ CallId call; };                  // answer the parked MCP call from current state
struct FxRefuseCall  { CallId call; Rejection why{}; };
struct FxAudit       { std::string line; };
using Effect = std::variant<FxSendLayer, FxArmWindow, FxCancelWindow, FxSaveCheckpoint, FxRestoreCheckpoint, FxPrompt,
                            FxCompleteCall, FxRefuseCall, FxAudit>;

struct Transition { LoopModel next; std::vector<Effect> effects; };

// Pure. Declared here, defined in sp-core. Idempotent for repeated Ack, Tick and Transport events.
// EvApply in Ready, admitted and outside the deadband, saves a checkpoint, sends layer_set trial and
// enters Applying. Once every ack is in, the verify window is armed (Settling), or the loop waits for
// playback with the trial kept. On EvSnapshot in Settling it calls verify() and follows disposition():
// Commit sends layer_set commit and enters Committing (then Ready with baseline = after); Rollback
// enters RollingBack; AskAgent enters AwaitingDecision with a lease. Committing and RollingBack wait
// for every ack, or ack_timeout, then enter Ready, or Paused once the iteration cap is reached.
// A parked call, Apply or Measure, is completed when the loop reaches Idle, Ready, AwaitingDecision,
// WaitingForPlayback, Paused or Faulted, or at its deadline.
//
// Interruptions. A lost track rolls back an open trial (Applying, Settling, AwaitingDecision, or
// WaitingForPlayback with a verify pending) and the rollback waits for the other tracks only. Every
// baseline held then heard that track, so none is kept: Ready and a finished trial go to Idle, a
// commit or rollback already sent ends at once in Idle, Paused drops its baseline, and a baseline
// window is re-armed. Hold rolls back an open trial and pauses once the rollback acks are in; in
// Committing or RollingBack the trial ends at once and the loop pauses; anywhere else it pauses at
// once. Only EvUserContinue leaves Paused, and it zeroes the iteration counter. In Ready, another tempo
// or a loop that no longer fits the baseline's window returns the loop to Idle. sp_resolve revert_all,
// in Idle or Ready, restores checkpoint 0 (saved by the pass's first apply) and returns to Idle.
// EvFault faults Idle.
Transition step(LoopModel model, const Event& ev, const LoopConfig& cfg);

// Compares the trial's baseline with the post-move snapshot. Pure.
VerifyReport verify(const Trial& trial, const Snapshot& after, const Limits& limits);

// True when `e` has a target that the baseline already meets within limits.deadband_db. sp_apply
// refuses such an expectation as within_deadband, so the agent does not chase a balanced mix. Pure.
bool within_deadband(const Expectation& e, const Snapshot& baseline, const Limits& limits);

// Chooses the window for a baseline or verify measurement. Pure: whole loops, grid aligned,
// start = now + settle_margin, moved into the loop range and rounded up to the cell hop.
// With LoopUnknown, one loop is fallback_bars at the transport's tempo and time signature.
// Returns nullopt when the transport is stopped or its loop is off.
std::optional<WindowSpec> plan_window(const TransportView& t, const LoopConfig& cfg, WindowId id,
                                      std::optional<std::int32_t> loops);

// ---- What the agent should do next. On every tool reply. ---------------------------------------

enum class NextAction : std::uint8_t {
    CallMeasure,        // no usable baseline, or the view is stale: call sp_measure (fresh after stale_snapshot)
    ProposeMove,        // baseline held, budget left: call sp_apply based_on baseline_snapshot_id
    ResolveTrial,       // a neutral trial waits: call sp_resolve commit or rollback
    Wait,               // the loop is working: call sp_measure again, it long-polls
    AskUserToPlayLoop,  // relay user_prompt: start playback of the loop
    AskUserToSetLoop,   // relay user_prompt: set a loop range in the DAW
    AskUserToApprove,   // relay user_prompt: the human must press Continue in the master window
    SelectProject,      // bridge only: more than one project is open, call sp_projects
    Stop,               // nothing worth doing: no medium or high masking alert, or the hub faulted
};

// Pure function of the model and, for a refused call, the refusal. Never stored.
NextAction next_action(const LoopModel& model, std::optional<Rejection> refused = std::nullopt) noexcept;

} // namespace sp
