// The MCP tool surface as C++ types. JSON <-> these structs lives in sp-core (mcp_codec.h).
// Four tools. Schemas in schemas/tools/*.json are the contract. These types mirror them, so each
// field holds what the agent reads, already projected from the hub's own types.
// Every response carries next_action, computed by next_action() in loop.h from the loop model.
// Architecture section 6 describes the tools.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "sp/domain.h"
#include "sp/guardrails.h"
#include "sp/ids.h"
#include "sp/loop.h"
#include "sp/telemetry.h"

namespace sp::mcp {

inline constexpr const char* kToolStatus  = "sp_status";
inline constexpr const char* kToolMeasure = "sp_measure";
inline constexpr const char* kToolApply   = "sp_apply";
inline constexpr const char* kToolResolve = "sp_resolve";
inline constexpr int kMaxWaitS = 25;           // longest a call holds its POST open
inline constexpr int kMaxReasonChars = 200;    // Unicode code points, as JSON Schema's maxLength counts

// Anything that limits what a reply can be trusted for. code names it, such as masking_unverified_host.
struct Warning { std::string code; std::string message; };
// Applies spent this pass and the cap on them. The schema bounds iteration_cap to 1..5
// (Limits::iteration_cap_ceiling).
struct Budget { int iterations_used = 0; int iteration_cap = 0; };

// The open trial, or the last finished one. One struct, so its fields exist together or not at all.
enum class TrialState : std::uint8_t { Applying, Settling, WaitingForPlayback, AwaitingDecision, Committing, RollingBack, Committed, RolledBack };
struct TrialStatus {
    TrialId id{};
    std::string reason;                        // the reason the agent gave in sp_apply
    TrialState state{};
    std::optional<Verdict> verdict;            // once a verify window completed
    std::optional<RollbackCause> cause;        // iff state is RollingBack or RolledBack
};

// A Snapshot as the agent sees it: no stamps, and the window in samples and seconds.
struct SnapshotWindow {
    std::int32_t loops = 1;                    // 1..4
    std::int64_t samples = 0;                  // window length in samples. seconds = samples / sample_rate.
    double sample_rate = 48000.0;              // Hz
    std::int64_t start_sample = 0;             // first sample on the host timeline
};
// The JSON also carries window.seconds, window.settled (always true) and measurement_point (always
// "insert_pre_daw_fader"). The codec writes and checks them but does not store them.
struct SnapshotView {
    SnapshotId id{};
    SnapshotWindow window{};
    Metrics master{};
    std::vector<TrackReading> tracks;          // role is Track or Group
    std::vector<MaskingAlert> masking;         // at most 10
    MixCheck mix_check{};
    static SnapshotView of(const Snapshot& s);
};

// ---- sp_status -------------------------------------------------------------------------------

// GuardrailEngine::reach as the agent reads it. lo <= 0 <= hi, as for DeltaRange.
class Range {
public:
    Range() = default;                         // [0, 0]: the control cannot move
    // nullopt unless lo <= 0 <= hi. A NaN bound fails too.
    static std::optional<Range> make(double lo, double hi) noexcept {
        if (!(lo <= 0.0 && hi >= 0.0)) return std::nullopt;
        return Range{lo, hi};
    }
    static Range of(const DeltaRange& r) noexcept { return Range{r.lo(), r.hi()}; }
    double lo() const noexcept { return lo_; }
    double hi() const noexcept { return hi_; }
private:
    Range(double lo, double hi) noexcept : lo_(lo), hi_(hi) {}
    double lo_ = 0.0, hi_ = 0.0;
};
// Units follow each name: dB, octaves, log2 of Q. pan is on the -1 to +1 pan scale.
struct EqRange { Range gain_db, freq_oct, q_log2; };
struct Reach {
    Range level_db, pan, width_db;
    std::array<EqRange, kEqBands> eq;
    static Reach of(const TrackReach& r) noexcept;
};

struct TrackStatus {
    TrackId id;
    std::string name;
    Role role = Role::Track;
    std::string group;          // free text from the track, e.g. "Drums"
    bool connected = false;
    bool agent_enabled = true;  // the track's A/B switch for the agent layer
    UserParams user{};          // what the human set (absolute)
    AgentLayer agent{};         // committed offsets
    UserParams effective{};     // what plays: effective() of user and the active layer, trial included
    Reach reach{};              // Reach::of(GuardrailEngine::reach(user, agent)): the delta the next move may take
};

// The transport in musical units, converted from TransportView by the hub.
// Bar numbers as a DAW ruler shows them: bar 1 starts at sample 0, and a fraction is kept.
struct LoopBars { double start_bar = 0, end_bar = 0; };
struct TransportStatus {
    bool playing = false;
    bool looping = false;                      // the host's loop switch
    std::optional<LoopBars> loop;              // loop_known: set iff the host reported the range
    double tempo_bpm = 120.0;
    std::int32_t ts_num = 4, ts_den = 4;       // time_signature "num/den" on the wire, e.g. "4/4"
};

struct StatusRequest {};
struct StatusResponse {
    SessionId session;
    std::string project_label;
    LoopPhase phase{};
    NextAction next_action{};
    std::optional<std::string> user_prompt;     // relay to the human as written
    TransportStatus transport{};
    Budget budget{};
    // Only deadband_db and the six ControlLimits travel. A parsed response holds Limits defaults for
    // the other fields.
    Limits limits{};
    std::vector<TrackStatus> tracks;
    std::vector<Warning> warnings;
    std::optional<SnapshotId> baseline_snapshot; // what the next sp_apply must name as based_on
    std::optional<TrialStatus> trial;
};

// ---- sp_measure ------------------------------------------------------------------------------
struct MeasureRequest {
    std::int32_t wait_s = 20;                   // seconds, 0..25. Long-poll. Safe to call again.
    std::optional<std::int32_t> loops;          // 1..4, default from the master UI
    bool fresh = false;                         // measure again even if a baseline exists
};
struct Progress {
    double fraction = 0.0;                      // samples_done / samples_needed of MeasureProgress, clamped to 0..1
    std::int32_t tracks_reported = 0;
    std::int32_t tracks_expected = 0;
    static Progress of(const MeasureProgress& p) noexcept;
};
struct MeasureResponse {
    LoopPhase phase{};
    NextAction next_action{};
    std::optional<std::string> user_prompt;
    std::optional<Progress> progress;
    std::optional<SnapshotView> snapshot;       // a complete window only. A partial one shows as progress.
    std::optional<TrialStatus> trial;
    std::optional<VerifyReport> verification;   // the open or last trial's report, once it exists
    std::vector<Warning> warnings;              // e.g. masking_unverified_host beside a snapshot taken with masking off
};

// ---- sp_apply --------------------------------------------------------------------------------
// Blocks for up to wait_s through apply, settle and verify. Improved commits and Regressed or
// Invalid roll back before the reply. Neutral replies AwaitingDecision and waits for sp_resolve.
struct ApplyRequest {
    SnapshotId based_on{};                      // the snapshot the agent reasoned from. Required.
    std::vector<Move> moves;                    // 1..4
    std::vector<Expectation> expect;            // 1..6. What should get better. Drives the verdict.
    std::string reason;                         // <= kMaxReasonChars. Shown in the master UI and logged.
    std::int32_t wait_s = 20;                   // seconds, 0..25
    bool dry_run = false;                       // clamp and report, change nothing, cost no iteration
};

// What admit() did with one move. A clamp of None is "accepted", any other clamp is "clamped".
struct MoveApplied { Move applied; ClampReason clamp = ClampReason::None; };
struct MoveOutcome {
    std::size_t index = 0;                      // position in ApplyRequest::moves
    Move requested;
    std::variant<MoveApplied, Rejection> result;   // a Rejection is "rejected", with no applied move
};

struct Verified { VerifyReport report; SnapshotView snapshot; };   // the verify window's report and snapshot
struct TrialRef {
    TrialId id{};
    SnapshotId baseline{};                      // what the next sp_apply must name as based_on
    std::optional<CheckpointId> checkpoint;
};

struct ApplyResponse {
    // One alternative per status, in the schema's order. Each carries what the schema requires with it.
    struct Rejected { Rejection why{}; std::optional<SnapshotId> baseline; };   // whole call refused, nothing changed
    struct DryRun { std::optional<SnapshotId> baseline; };                      // clamped and reported, nothing changed
    struct Committed { TrialRef trial; Verified verified; };
    struct RolledBack { TrialRef trial; std::optional<Verified> verified; };    // verified iff a verdict caused it
    struct AwaitingDecision { TrialRef trial; Verified verified; };             // neutral: call sp_resolve
    // Settling and WaitingForPlayback: wait_s ran out first. The loop carries on.
    struct Settling { TrialRef trial; };
    struct WaitingForPlayback { TrialRef trial; };
    using Outcome = std::variant<Rejected, DryRun, Committed, RolledBack, AwaitingDecision, Settling, WaitingForPlayback>;

    Outcome outcome;
    std::vector<MoveOutcome> moves;             // one per requested move
    LoopPhase phase{};
    NextAction next_action{};
    std::optional<std::string> user_prompt;
    Budget budget{};
};

// ---- sp_resolve ------------------------------------------------------------------------------
// Commit and Rollback decide a neutral trial. RevertAll returns every track to the committed layers
// of checkpoint 0, the start of the pass.
enum class ResolveAction : std::uint8_t { Commit, Rollback, RevertAll };
struct ResolveRequest {
    ResolveAction action = ResolveAction::Rollback;
    std::optional<TrialId> trial;               // required for Commit and Rollback
};
struct ResolveResponse {
    enum class Status : std::uint8_t { Committed, RolledBack, Reverted, Refused } status = Status::Refused;
    std::optional<std::string> refusal;         // e.g. "no trial is awaiting a decision"
    LoopPhase phase{};
    NextAction next_action{};
    std::optional<std::string> user_prompt;
    std::optional<CheckpointId> checkpoint;
    std::optional<SnapshotId> baseline_snapshot;   // what the next sp_apply must name as based_on
    Budget budget{};
};

// ---- projections from the hub's types ---------------------------------------------------------

inline SnapshotView SnapshotView::of(const Snapshot& s) {
    const WindowSpec& w = s.window();
    return {s.id(), {w.loops, w.length_samples, w.sample_rate, w.start.v}, s.master(), s.tracks(), s.masking(), s.mix_check()};
}

inline Reach Reach::of(const TrackReach& r) noexcept {
    Reach out{Range::of(r.level_db), Range::of(r.pan), Range::of(r.width_db), {}};
    for (std::size_t i = 0; i < kEqBands; ++i)
        out.eq[i] = {Range::of(r.eq[i].gain_db), Range::of(r.eq[i].freq_oct), Range::of(r.eq[i].q_log2)};
    return out;
}

inline Progress Progress::of(const MeasureProgress& p) noexcept {
    double f = p.samples_needed > 0 ? static_cast<double>(p.samples_done) / static_cast<double>(p.samples_needed) : 0.0;
    f = f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f);
    return {f, p.tracks_reported, p.tracks_expected};
}

} // namespace sp::mcp
