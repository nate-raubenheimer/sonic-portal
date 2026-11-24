// The MCP tool surface as C++ types. JSON <-> these structs lives in sp-core (mcp_codec).
// Four tools. Schemas in schemas/tools/*.json are the contract. These types mirror them.
// Every response carries next_action, computed by next_action() in loop.h from the loop model.
#pragma once
#include <array>
#include <optional>
#include <string>
#include <variant>
#include <vector>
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

struct Warning { std::string code; std::string message; };
struct Budget { int iterations_used = 0; int iteration_cap = 0; };

// The open trial, or the last finished one. One struct, so its fields exist together or not at all.
enum class TrialState : std::uint8_t { Applying, Settling, WaitingForPlayback, AwaitingDecision, Committing, RollingBack, Committed, RolledBack };
struct TrialStatus {
    TrialId id{};
    std::string reason;
    TrialState state{};
    std::optional<Verdict> verdict;            // once a verify window completed
    std::optional<RollbackCause> cause;        // iff state is RollingBack or RolledBack
};

// ---- sp_status -------------------------------------------------------------------------------
struct TrackStatus {
    TrackId id;
    std::string name;
    Role role = Role::Track;
    std::string group;
    bool connected = false;
    bool agent_enabled = true;
    UserParams user{};          // what the human set (absolute)
    AgentLayer agent{};         // committed offsets
    UserParams effective{};     // what you hear
    TrackReach reach{};         // GuardrailEngine::reach(user, agent): the delta the next move may take
};

struct StatusRequest {};
struct StatusResponse {
    SessionId session;
    std::string project_label;
    LoopPhase phase{};
    NextAction next_action{};
    std::optional<std::string> user_prompt;     // relay to the human as written
    TransportView transport{};
    Budget budget{};
    std::vector<TrackStatus> tracks;
    std::vector<Warning> warnings;
    std::optional<SnapshotId> baseline_snapshot; // what the next sp_apply must name as based_on
    std::optional<TrialStatus> trial;
};

// ---- sp_measure ------------------------------------------------------------------------------
struct MeasureRequest {
    std::int32_t wait_s = 20;                   // 0..25. Long-poll. Safe to call again.
    std::optional<std::int32_t> loops;          // 1..4, default from master settings
    bool fresh = false;                         // measure again even if a baseline exists
};
struct MeasureResponse {
    LoopPhase phase{};
    NextAction next_action{};
    std::optional<std::string> user_prompt;
    std::optional<MeasureProgress> progress;
    std::optional<Snapshot> snapshot;           // the baseline when Ready, the verify snapshot when AwaitingDecision
    std::optional<TrialStatus> trial;
    std::optional<VerifyReport> verification;   // the open or last trial's report, once it exists
};

// ---- sp_apply --------------------------------------------------------------------------------
// Blocks for up to wait_s through apply, settle and verify. Improved commits and Regressed or
// Invalid roll back before the reply. Neutral replies AwaitingDecision and waits for sp_resolve.
struct ApplyRequest {
    SnapshotId based_on{};                      // the snapshot the agent reasoned from. Required.
    std::vector<Move> moves;                    // 1..4
    std::vector<Expectation> expect;            // what should get better. Drives the verdict.
    std::string reason;                         // <= 200 chars. Shown in the master UI and logged.
    std::int32_t wait_s = 20;                   // 0..25
    bool dry_run = false;                       // clamp and report, change nothing
};
struct MoveOutcome {
    std::size_t index = 0;
    std::optional<Admitted> admitted;           // engaged xor refused
    std::optional<Rejection> refused;
};
struct ApplyResponse {
    enum class Status : std::uint8_t {
        Rejected, DryRun,                       // nothing changed
        Committed, RolledBack, AwaitingDecision, // the trial finished, or waits for sp_resolve
        Settling, WaitingForPlayback,           // wait_s ran out first. The loop carries on.
    } status = Status::Rejected;
    std::optional<Rejection> rejection;         // whole-call refusal, iff status is Rejected
    std::vector<MoveOutcome> moves;
    std::optional<TrialId> trial;
    std::optional<CheckpointId> checkpoint;
    std::optional<VerifyReport> verification;   // iff the verify window completed
    std::optional<Snapshot> snapshot;           // the verify snapshot, iff verification is set
    std::optional<SnapshotId> baseline_snapshot; // what the next sp_apply must name as based_on
    LoopPhase phase{};
    NextAction next_action{};
    std::optional<std::string> user_prompt;
    Budget budget{};
};

// ---- sp_resolve ------------------------------------------------------------------------------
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
    CheckpointId checkpoint{};
    std::optional<SnapshotId> baseline_snapshot;
    Budget budget{};
};

} // namespace sp::mcp
