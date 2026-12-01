// Implements AgentModel from sp/track_model.h.
#include "sp/track_model.h"

namespace sp {

wire::LayerAck AgentModel::apply(const wire::LayerSet& set, const UserParams& user) {
    if (last_ && last_->trial == set.trial && last_->op == set.op && last_->layer_rev == set.layer_rev) return last_->ack;
    auto refuse = [&](const char* why) { return wire::LayerAck{set.trial, set.op, false, std::string(why), layer_rev_}; };
    switch (set.op) {
    case LayerOp::Trial:
        if (!engine_.check_layer(LayerOp::Trial, set.layer, state_.committed, user)) return refuse(kLayerOutsideLimits);
        state_.trial = TrialLayer{set.trial, set.layer};
        break;
    case LayerOp::Commit:
        if (!state_.trial || state_.trial->id != set.trial) return refuse(kNoTrial);
        state_.committed = state_.trial->layer;
        state_.trial.reset();
        break;
    case LayerOp::Rollback:
        state_.trial.reset();
        break;
    case LayerOp::Restore:
        if (!engine_.check_layer(LayerOp::Restore, set.layer, state_.committed, user)) return refuse(kLayerOutsideLimits);
        state_.committed = set.layer;
        state_.trial.reset();
        break;
    }
    layer_rev_ = set.layer_rev;
    const wire::LayerAck ack{set.trial, set.op, true, std::nullopt, layer_rev_};
    last_ = Applied{set.trial, set.op, set.layer_rev, ack};
    return ack;
}

bool AgentModel::link(bool up, Millis now) noexcept {
    if (up) {
        down_since_.reset();
        return false;
    }
    if (!down_since_) down_since_ = now;
    if (!state_.trial || now.v - down_since_->v < engine_.limits().disconnect_dead_man.v) return false;
    state_.trial.reset();
    last_.reset();
    return true;
}

void AgentModel::restore_saved(const AgentLayer& committed, std::uint32_t layer_rev, bool enabled) noexcept {
    // Restore checks only the cumulative limits, so the zero layer and default user values passed here
    // do not change the answer.
    const bool legal = engine_.check_layer(LayerOp::Restore, committed, AgentLayer{}, UserParams{});
    state_ = AgentState{legal ? committed : AgentLayer{}, std::nullopt, enabled};
    layer_rev_ = layer_rev;
    last_.reset();
}

} // namespace sp
