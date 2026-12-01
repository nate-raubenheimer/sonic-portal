// SP Track's own state machines (architecture sections 4, 6 and 8): the agent layer the hub may change,
// and the counter of user edits. Pure: no clock, no I/O, no threads. The plugin serialises the calls and
// hands the result to the audio thread.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>
#include "sp/domain.h"
#include "sp/guardrails.h"
#include "sp/units.h"
#include "sp/wire.h"

namespace sp {

// layer_ack errors.
inline constexpr const char* kLayerOutsideLimits = "layer_outside_limits";   // check_layer refused the layer
inline constexpr const char* kNoTrial = "no_trial";                          // commit names a trial the track does not hold

// The track's agent state and the layer_rev it reports. Every change to either goes through here.
class AgentModel {
public:
    explicit AgentModel(Limits limits = {}) : engine_(limits) {}

    // Applies one layer_set and returns the ack to send. A (trial, op, layer_rev) equal to the last one
    // applied changes nothing and returns the same ack again. A refusal changes nothing and acks ok=false
    // with the current layer_rev. Otherwise the layer_rev becomes the message's.
    //   trial:    check_layer(Trial) against the committed layer and `user`, else layer_outside_limits.
    //             The trial becomes {set.trial, set.layer}, replacing any open trial.
    //   commit:   the open trial named set.trial becomes the committed layer, else no_trial.
    //   rollback: drops the open trial, if any. With none it still succeeds: the end state is the same.
    //   restore:  check_layer(Restore), else layer_outside_limits. The committed layer becomes
    //             set.layer and any open trial is dropped.
    wire::LayerAck apply(const wire::LayerSet& set, const UserParams& user);

    // The dead-man timer. Called with whether the hub link is registered now. Once it has been down for
    // Limits::disconnect_dead_man, the trial is dropped. layer_rev stays, because the committed layer did
    // not change. Nothing is left to repeat, so a layer_set sent again after the drop is applied afresh
    // rather than acked as if the trial still played. Returns true when this call dropped a trial.
    bool link(bool up, Millis now) noexcept;

    // The user's A/B switch for the whole agent layer (agent_enable).
    void set_enabled(bool enabled) noexcept { state_.enabled = enabled; }

    // A saved project: no trial and nothing to repeat. A committed layer outside its cumulative limits,
    // or not finite, cannot have been saved by a track, so it loads as zero offsets.
    void restore_saved(const AgentLayer& committed, std::uint32_t layer_rev, bool enabled) noexcept;

    const AgentState& state() const noexcept { return state_; }
    // The layer_rev of the last layer_set applied, or the one restore_saved() loaded.
    std::uint32_t layer_rev() const noexcept { return layer_rev_; }

private:
    // The last layer_set applied and its ack, so a repeat of it is acked again unchanged.
    struct Applied {
        TrialId trial;
        LayerOp op;
        std::uint32_t layer_rev;
        wire::LayerAck ack;
    };

    GuardrailEngine engine_;
    AgentState state_;
    std::uint32_t layer_rev_ = 0;
    std::optional<Applied> last_;
    std::optional<Millis> down_since_;   // when the hub link went down. Empty while it is up.
};

// user_rev (architecture section 6) counts user edits, not automation playback. While playing, a control
// whose value changes in two or more blocks within one loop pass is automated, and those changes do not
// bump. Any other change bumps once that is known: at once while stopped, and when the pass ends while
// playing. A pass starts when playback starts or the playhead moves back (a loop wrap or a seek), and
// ends at the next start or when playback stops. One bump per block at most, since only a change of
// value matters to a snapshot stamp. Audio thread safe: no allocation, no lock.
class UserRev {
public:
    // `start` should be random per instance, so a restarted counter cannot repeat an old stamp.
    explicit UserRev(std::uint32_t start) noexcept : rev_(start) {}

    // One block. `position` is the playhead on the timeline in samples, when the host gives one. The
    // first call only records the values.
    void observe(const UserParams& user, bool playing, std::optional<std::int64_t> position) noexcept;

    std::uint32_t rev() const noexcept { return rev_; }   // `start` plus every bump so far

    // level, pan, width, then each band's freq, gain and q, then bypass.
    static constexpr std::size_t kControls = 3 + 3 * kEqBands + 1;

private:
    std::array<double, kControls> last_{};
    std::array<std::uint8_t, kControls> changes_{};   // blocks this pass in which the control changed, capped at 2
    bool seen_ = false;
    bool playing_ = false;
    std::optional<std::int64_t> position_;
    std::uint32_t rev_;
};

// What a track says about a window it was armed with: its metrics and cells, or why it gave up.
using WindowReport = std::variant<wire::WindowResult, wire::WindowAbort>;

// The hub's commands as the track's net thread delivers them. TrackClient calls these inside turn(), on
// the net thread, never on the audio thread.
struct AgentInbox {
    virtual ~AgentInbox() = default;
    // Returns the layer_ack TrackClient sends back.
    virtual wire::LayerAck layer_set(const wire::LayerSet& set) = 0;
    // The master's A/B switch for this track's agent layer.
    virtual void agent_enable(bool enabled) = 0;
    // Every turn: whether the link is registered now, for the dead-man timer.
    virtual void hub_link(bool registered, Millis now) = 0;
    // A window replaces any window still armed or running. A cancel names the window it ends.
    virtual void window_arm(const WindowSpec& spec) = 0;
    virtual void window_cancel(WindowId window) = 0;
    // Every turn while registered: the reports ready to send, oldest first.
    virtual std::vector<WindowReport> window_reports() = 0;
};

} // namespace sp
