// Implements step() from sp/loop.h, the closed-loop reducer of architecture section 7. P14 built the
// measure path, P15 the trial path, P16 the interruptions and human controls.
#include <algorithm>
#include <type_traits>
#include <utility>
#include "sp/loop.h"

namespace sp {
namespace {

template <class... F> struct overloaded : F... { using F::operator()...; };

Millis later(Millis t, Millis d) { return Millis{t.v + d.v}; }

bool loop_off(const TransportView& t) { return std::holds_alternative<LoopOff>(t.loop); }

// A window keeps measuring while the host plays the same loop on. A stop, looping switched off, a seek
// or a tempo change ends it.
bool window_survives(const TransportView& now, const TransportView& before) {
	return now.playing && !loop_off(now) && now.jump_epoch == before.jump_epoch;
}

// A baseline describes the loop the host plays until the tempo changes or the host plays another loop.
// The transport now is compared with the window the baseline heard and its tempo, so a change made while
// stopped, or while a verify waited for playback, counts too.
bool baseline_holds(const Snapshot& baseline, const TransportView& now, const LoopConfig& cfg) {
	const WindowSpec& heard = baseline.window();
	if (now.tempo_bpm != heard.tempo_bpm) return false;
	const auto next = plan_window(now, cfg, heard.id, heard.loops);
	if (!next) return true;   // stopped or looping off: no loop to compare with yet
	const auto* range = std::get_if<LoopRange>(&now.loop);
	return next->length_samples == heard.length_samples && (!range || (range->start <= heard.start && heard.start < range->end));
}

// Arms the next window when plan_window gives one.
std::optional<WindowSpec> arm_window(LoopModel& m, const LoopConfig& cfg, std::optional<std::int32_t> loops,
                                     std::vector<Effect>& fx) {
	auto spec = plan_window(m.transport, cfg, WindowId{m.next_window}, loops);
	if (spec) {
		++m.next_window;
		fx.emplace_back(FxArmWindow{*spec});
	}
	return spec;
}

// No window: the human has to press play, or set a loop when the host plays with its loop switch off.
WaitReason no_window(const TransportView& t) {
	return t.playing && loop_off(t) ? WaitReason::LoopUnknown : WaitReason::NotPlaying;
}

// Progress for a window just armed: nothing measured yet.
MeasureProgress progress_of(const WindowSpec& spec) {
	MeasureProgress progress{};
	progress.window = spec.id;
	return progress;
}

// Arms a baseline window, or waits for playback with the requested loop count kept for later.
LoopState start_baseline(LoopModel& m, const LoopConfig& cfg, std::optional<std::int32_t> loops,
                         std::vector<Effect>& fx) {
	const auto spec = arm_window(m, cfg, loops, fx);
	if (!spec) return WaitingForPlayback{no_window(m.transport), std::nullopt, loops};
	return MeasuringBaseline{*spec, progress_of(*spec)};
}

// Cancels the baseline window on the tracks and arms a fresh one with the same loop count.
LoopState restart_baseline(LoopModel& m, const LoopConfig& cfg, const MeasuringBaseline& measuring, std::vector<Effect>& fx) {
	fx.emplace_back(FxCancelWindow{measuring.spec.id});
	return start_baseline(m, cfg, measuring.spec.loops, fx);
}

std::vector<TrackId> tracks_of(const Trial& t) {
	std::vector<TrackId> ids;
	for (const auto& plan : t.plans) ids.push_back(plan.track());
	return ids;
}

// Sends `op` for this trial to every track it touches. Only a trial layer carries a layer.
void send_layers(const Trial& t, LayerOp op, const LoopConfig& cfg, std::vector<Effect>& fx) {
	for (const auto& plan : t.plans)
		fx.emplace_back(FxSendLayer{plan.track(), op, t.id, op == LayerOp::Trial ? plan.layer() : AgentLayer{}, cfg.ramp});
}

// Opens a trial from an admitted sp_apply and parks the call until the loop comes to rest.
LoopState open_trial(LoopModel& m, const LoopConfig& cfg, Ready r, const EvApply& e, std::vector<Effect>& fx) {
	Trial t;
	t.id = TrialId{m.next_trial++};
	t.checkpoint = CheckpointId{m.next_checkpoint++};
	t.plans = e.admitted.plans;
	t.expect = e.expect;
	t.reason = e.reason;
	t.baseline = std::move(r.baseline);
	if (m.iterations_used++ == 0) fx.emplace_back(FxSaveCheckpoint{CheckpointId{0}});   // the start of the pass
	m.parked.push_back({e.call, Tool::Apply, e.deadline});
	fx.emplace_back(FxSaveCheckpoint{t.checkpoint});
	send_layers(t, LayerOp::Trial, cfg, fx);
	auto awaiting = tracks_of(t);
	return Applying{std::move(t), std::move(awaiting), later(m.now, cfg.ack_timeout)};
}

// Sends layer_set commit and waits for every commit ack.
LoopState commit(LoopModel& m, const LoopConfig& cfg, Trial trial, std::shared_ptr<const Snapshot> after,
                 VerifyReport report, std::vector<Effect>& fx) {
	send_layers(trial, LayerOp::Commit, cfg, fx);
	auto awaiting = tracks_of(trial);
	return Committing{std::move(trial), std::move(after), std::move(report), std::move(awaiting),
	                  later(m.now, cfg.ack_timeout)};
}

// Sends layer_set rollback and waits for every rollback ack. When a verify window completed, the
// rollback keeps its report and snapshot, so last_trial can report them.
RollingBack roll_back(LoopModel& m, const LoopConfig& cfg, Trial trial, RollbackCause cause, std::vector<Effect>& fx,
                      std::optional<VerifyReport> report = std::nullopt, std::shared_ptr<const Snapshot> after = nullptr) {
	send_layers(trial, LayerOp::Rollback, cfg, fx);
	auto awaiting = tracks_of(trial);
	return RollingBack{std::move(trial), cause, std::move(awaiting), later(m.now, cfg.ack_timeout), std::move(report),
	                   std::move(after)};
}

// The verify window measures as many loops as the baseline did, so both hear the same music. A tempo or
// loop the baseline did not hear rolls the trial back, because the verdict would compare other music.
// With no window the trial waits for playback and resumes here.
LoopState start_verify(LoopModel& m, const LoopConfig& cfg, Trial trial, std::vector<Effect>& fx) {
	if (!baseline_holds(*trial.baseline, m.transport, cfg))
		return roll_back(m, cfg, std::move(trial), RollbackCause::TransportJump, fx);
	const auto spec = arm_window(m, cfg, trial.baseline->window().loops, fx);
	if (!spec) return WaitingForPlayback{no_window(m.transport), std::move(trial), std::nullopt};
	return Settling{std::move(trial), *spec, progress_of(*spec)};
}

// verify() decides, and disposition() maps the verdict to commit, ask or roll back.
LoopState follow_verdict(LoopModel& m, const LoopConfig& cfg, Trial trial, std::shared_ptr<const Snapshot> after,
                         std::vector<Effect>& fx) {
	VerifyReport report = verify(trial, *after, cfg.limits);
	switch (disposition(report.verdict)) {
		case Disposition::Commit: return commit(m, cfg, std::move(trial), std::move(after), std::move(report), fx);
		case Disposition::AskAgent:
			return AwaitingDecision{std::move(trial), std::move(after), std::move(report), later(m.now, cfg.limits.trial_lease)};
		default:
			return roll_back(m, cfg, std::move(trial), RollbackCause::Verdict, fx, std::move(report), std::move(after));
	}
}

// The trial is over. The loop pauses on Hold or once the pass has used its iteration cap. Otherwise it
// holds `baseline` in Ready, or returns to Idle when a lost track left no baseline (null) to hold.
LoopState end_trial(LoopModel& m, const LoopConfig& cfg, TrialSummary summary, std::shared_ptr<const Snapshot> baseline,
                    bool hold) {
	m.last_trial = std::move(summary);
	if (hold) return Paused{PauseReason::UserHold, std::move(baseline)};
	if (m.iterations_used >= std::min(cfg.limits.iteration_cap, Limits::iteration_cap_ceiling))
		return Paused{PauseReason::IterationCap, std::move(baseline)};
	if (!baseline) return Idle{};
	return Ready{std::move(baseline)};
}

// Why a commit or rollback ends. Hold, or a lost track, ends it before its acks are in. No apply can
// follow at once: Paused waits for a human and Idle for a fresh baseline, so the late acks are not needed.
enum class TrialEnd : std::uint8_t { Acked, Hold, TrackLost };

// A track lost during the trial was in every baseline the trial holds, so the loop keeps none.
LoopState committed(LoopModel& m, const LoopConfig& cfg, Committing c, TrialEnd end = TrialEnd::Acked) {
	auto baseline = end == TrialEnd::TrackLost ? nullptr : c.after;
	return end_trial(m, cfg, {c.trial.id, std::move(c.trial.reason), TrialOutcome::Committed, std::nullopt,
	                          std::move(c.report), std::move(c.after)}, std::move(baseline), end == TrialEnd::Hold);
}

// A rollback keeps the trial's baseline, because the tracks are back on the layers it heard. A
// rollback caused by a lost track keeps none, like committed(), and neither does one caused by a tempo
// or loop the baseline did not hear.
LoopState rolled_back(LoopModel& m, const LoopConfig& cfg, RollingBack r, TrialEnd end = TrialEnd::Acked) {
	const bool hold = end == TrialEnd::Hold || r.cause == RollbackCause::UserHold;
	const bool stale = end == TrialEnd::TrackLost || r.cause == RollbackCause::TrackLost || r.cause == RollbackCause::TransportJump;
	auto baseline = stale ? nullptr : std::move(r.trial.baseline);
	return end_trial(m, cfg, {r.trial.id, std::move(r.trial.reason), TrialOutcome::RolledBack, r.cause,
	                          std::move(r.report), std::move(r.after)}, std::move(baseline), hold);
}

// A lost track rolls back the open trial and never acks, so the rollback waits for the other tracks only.
LoopState lost_track_rolls_back(LoopModel& m, const LoopConfig& cfg, RollingBack r, TrackUid lost) {
	std::erase(r.awaiting, TrackId::from_uid(lost));
	if (!r.awaiting.empty()) return r;
	return rolled_back(m, cfg, std::move(r));
}

// Takes the acking track off `awaiting` when the ack answers this trial's `op`. A commit or rollback
// carries no layer, so the track's check_layer always passes it: any answer counts.
bool take_ack(std::vector<TrackId>& awaiting, const Trial& t, LayerOp op, const EvLayerAck& e) {
	return e.trial == t.id && e.op == op && std::erase(awaiting, TrackId::from_uid(e.track)) > 0;
}

// Why sp_apply is refused in Ready, if it is. Admit's whole-call refusal first, then the deadband, then
// a call whose every move was refused, which reports its first refusal.
std::optional<Rejection> refusal(const EvApply& e, const Snapshot& baseline, const Limits& limits) {
	if (e.admitted.refused_all) return e.admitted.refused_all;
	if (std::ranges::any_of(e.expect, [&](const Expectation& x) { return within_deadband(x, baseline, limits); }))
		return Rejection::WithinDeadband;
	if (!e.dry_run && e.admitted.plans.empty())
		return e.admitted.refused.empty() ? Rejection::BelowMinMove : e.admitted.refused.front().why;
	return std::nullopt;
}

// True while a trial is open: its layers are on the tracks.
template <class S> bool trial_open(const S& s) {
	if constexpr (requires { s.trial; }) return true;
	else if constexpr (std::is_same_v<S, WaitingForPlayback>) return s.resume_verify.has_value();
	else return false;
}

// Why sp_apply is refused outside Ready.
template <class S> Rejection refusal_outside_ready(const S& s) {
	if (trial_open(s)) return Rejection::TrialPending;
	if constexpr (std::is_same_v<S, Paused>)
		return s.reason == PauseReason::IterationCap ? Rejection::IterationCapReached : Rejection::WrongLoopState;
	else if constexpr (std::is_same_v<S, Faulted>) return Rejection::WrongLoopState;
	else return Rejection::NoBaseline;
}

// sp_resolve revert_all restores checkpoint 0, the committed layers at the start of the pass. Before the
// pass's first apply nothing has moved and no checkpoint 0 is saved: the call changes nothing.
bool revert_all(LoopModel& m, const EvResolve& e, std::vector<Effect>& fx) {
	fx.emplace_back(FxCompleteCall{e.call});
	if (m.iterations_used == 0) return false;
	fx.emplace_back(FxRestoreCheckpoint{CheckpointId{0}});
	return true;
}

// Answers and forgets each parked call that `done` selects, in the order the calls arrived.
template <class Done>
void complete(LoopModel& m, std::vector<Effect>& fx, Done done) {
	std::vector<ParkedCall> kept;
	for (const auto& p : m.parked) {
		if (done(p))
			fx.emplace_back(FxCompleteCall{p.call});
		else
			kept.push_back(p);
	}
	m.parked = std::move(kept);
}

// A parked caller has its answer once the agent or the human has to act, or nothing more will happen.
bool at_rest(const LoopState& s) {
	return std::holds_alternative<Idle>(s) || std::holds_alternative<Ready>(s) || std::holds_alternative<AwaitingDecision>(s) ||
	       std::holds_alternative<WaitingForPlayback>(s) || std::holds_alternative<Paused>(s) ||
	       std::holds_alternative<Faulted>(s);
}

} // namespace

Transition step(LoopModel m, const Event& ev, const LoopConfig& cfg) {
	std::vector<Effect> fx;
	const TransportView before = m.transport;

	// Bookkeeping every state shares, before the state dispatch. A state handler sees the new transport
	// in m.transport and the old one in `before`. EvMeasure parks first, so a call that finds the loop
	// at rest is answered by this same step.
	if (const auto* e = std::get_if<EvTransport>(&ev)) m.transport = e->view;
	if (const auto* e = std::get_if<EvMeasure>(&ev)) m.parked.push_back({e->call, Tool::Measure, e->deadline});
	if (const auto* e = std::get_if<EvTick>(&ev)) {
		m.now = e->now;
		complete(m, fx, [&](const ParkedCall& p) { return p.deadline <= e->now; });
	}
	if (const auto* e = std::get_if<EvCallDropped>(&ev))
		std::erase_if(m.parked, [&](const ParkedCall& p) { return p.call == e->call; });

	// Overload resolution picks a handler that names its state over the `auto s` handlers. A pair with no
	// handler leaves the state as it is, which keeps repeated and stray events harmless.
	m.state = std::visit(overloaded{
		// ---- measure path ----
		[&](Idle, const EvMeasure& e) -> LoopState { return start_baseline(m, cfg, e.loops, fx); },
		[&](WaitingForPlayback w, const EvMeasure& e) -> LoopState {
			// A pending verify window must span the baseline's loops, so `loops` is kept only for a baseline.
			if (e.loops && !w.resume_verify) w.loops = e.loops;
			return w;
		},
		// Not fresh: the call is answered at once with the held baseline.
		[&](Ready r, const EvMeasure& e) -> LoopState {
			if (e.fresh) return start_baseline(m, cfg, e.loops, fx);
			return r;
		},
		[&](WaitingForPlayback w, const EvTransport&) -> LoopState {
			if (w.resume_verify) return start_verify(m, cfg, std::move(*w.resume_verify), fx);
			return start_baseline(m, cfg, w.loops, fx);
		},
		[&](MeasuringBaseline measuring, const EvTransport& e) -> LoopState {
			if (window_survives(e.view, before)) return measuring;
			return restart_baseline(m, cfg, measuring, fx);
		},
		[&](MeasuringBaseline measuring, const EvProgress& e) -> LoopState {
			if (e.progress.window == measuring.spec.id) measuring.progress = e.progress;
			return measuring;
		},
		// A snapshot or abort for another window is a late reply to a cancelled window. It is ignored.
		[&](MeasuringBaseline measuring, const EvSnapshot& e) -> LoopState {
			if (!e.snapshot || e.snapshot->window().id != measuring.spec.id) return measuring;
			return Ready{e.snapshot};
		},
		[&](MeasuringBaseline measuring, const EvWindowAborted& e) -> LoopState {
			if (e.window != measuring.spec.id) return measuring;
			return restart_baseline(m, cfg, measuring, fx);
		},

		// ---- trial path ----
		[&](Ready r, const EvApply& e) -> LoopState {
			if (const auto why = refusal(e, *r.baseline, cfg.limits)) {
				fx.emplace_back(FxRefuseCall{e.call, *why});
				return r;
			}
			if (e.dry_run) {
				fx.emplace_back(FxCompleteCall{e.call});
				return r;
			}
			return open_trial(m, cfg, std::move(r), e, fx);
		},
		[&](auto s, const EvApply& e) -> LoopState {
			fx.emplace_back(FxRefuseCall{e.call, refusal_outside_ready(s)});
			return s;
		},
		[&](Applying a, const EvLayerAck& e) -> LoopState {
			if (!take_ack(a.awaiting, a.trial, LayerOp::Trial, e)) return a;   // an ack for another trial or op, or a repeat
			if (!e.ok) return roll_back(m, cfg, std::move(a.trial), RollbackCause::AckRefused, fx);
			if (!a.awaiting.empty()) return a;
			return start_verify(m, cfg, std::move(a.trial), fx);
		},
		[&](Applying a, const EvTick& e) -> LoopState {
			if (e.now < a.deadline) return a;
			return roll_back(m, cfg, std::move(a.trial), RollbackCause::AckTimeout, fx);
		},
		[&](Settling s, const EvTransport& e) -> LoopState {
			if (window_survives(e.view, before)) return s;
			fx.emplace_back(FxCancelWindow{s.spec.id});
			return start_verify(m, cfg, std::move(s.trial), fx);
		},
		[&](Settling s, const EvProgress& e) -> LoopState {
			if (e.progress.window == s.spec.id) s.progress = e.progress;
			return s;
		},
		[&](Settling s, const EvSnapshot& e) -> LoopState {
			if (!e.snapshot || e.snapshot->window().id != s.spec.id) return s;
			return follow_verdict(m, cfg, std::move(s.trial), e.snapshot, fx);
		},
		[&](Settling s, const EvWindowAborted& e) -> LoopState {
			if (e.window != s.spec.id) return s;
			fx.emplace_back(FxCancelWindow{s.spec.id});
			return start_verify(m, cfg, std::move(s.trial), fx);
		},
		[&](AwaitingDecision d, const EvResolve& e) -> LoopState {
			if (e.action == EvResolve::Action::RevertAll) {
				fx.emplace_back(FxRefuseCall{e.call, Rejection::TrialPending});
				return d;
			}
			if (e.trial != d.trial.id) {   // the agent resolves a trial that is not the one waiting
				fx.emplace_back(FxRefuseCall{e.call, Rejection::WrongLoopState});
				return d;
			}
			LoopState next = e.action == EvResolve::Action::Commit
				? commit(m, cfg, std::move(d.trial), std::move(d.after), std::move(d.report), fx)
				: LoopState{roll_back(m, cfg, std::move(d.trial), RollbackCause::AgentRequested, fx, std::move(d.report),
				                      std::move(d.after))};
			fx.emplace_back(FxCompleteCall{e.call});
			return next;
		},
		[&](Idle i, const EvResolve& e) -> LoopState {
			if (e.action == EvResolve::Action::RevertAll) revert_all(m, e, fx);
			else fx.emplace_back(FxRefuseCall{e.call, Rejection::WrongLoopState});
			return i;
		},
		[&](Ready r, const EvResolve& e) -> LoopState {
			if (e.action != EvResolve::Action::RevertAll) {
				fx.emplace_back(FxRefuseCall{e.call, Rejection::WrongLoopState});
				return r;
			}
			if (revert_all(m, e, fx)) return Idle{};   // the baseline heard the layers revert_all replaced
			return r;
		},
		[&](auto s, const EvResolve& e) -> LoopState {
			const bool revert = e.action == EvResolve::Action::RevertAll;
			fx.emplace_back(FxRefuseCall{e.call, revert && trial_open(s) ? Rejection::TrialPending : Rejection::WrongLoopState});
			return s;
		},
		[&](AwaitingDecision d, const EvTick& e) -> LoopState {
			if (e.now < d.lease_expires) return d;
			return roll_back(m, cfg, std::move(d.trial), RollbackCause::LeaseExpired, fx, std::move(d.report), std::move(d.after));
		},
		[&](Committing c, const EvLayerAck& e) -> LoopState {
			if (!take_ack(c.awaiting, c.trial, LayerOp::Commit, e) || !c.awaiting.empty()) return c;
			return committed(m, cfg, std::move(c));
		},
		[&](Committing c, const EvTick& e) -> LoopState {
			if (e.now < c.deadline) return c;
			return committed(m, cfg, std::move(c));
		},
		[&](RollingBack r, const EvLayerAck& e) -> LoopState {
			if (!take_ack(r.awaiting, r.trial, LayerOp::Rollback, e) || !r.awaiting.empty()) return r;
			return rolled_back(m, cfg, std::move(r));
		},
		[&](RollingBack r, const EvTick& e) -> LoopState {
			if (e.now < r.deadline) return r;
			return rolled_back(m, cfg, std::move(r));
		},

		// ---- interruptions and human controls ----
		[&](Ready r, const EvTransport& e) -> LoopState {
			if (baseline_holds(*r.baseline, e.view, cfg)) return r;
			return Idle{};
		},
		[&](Paused p, const EvTransport& e) -> LoopState {
			if (p.baseline && !baseline_holds(*p.baseline, e.view, cfg)) p.baseline = nullptr;
			return p;
		},

		[&](MeasuringBaseline measuring, const EvTrackLost&) -> LoopState { return restart_baseline(m, cfg, measuring, fx); },
		[&](Ready, const EvTrackLost&) -> LoopState { return Idle{}; },   // the baseline heard the lost track
		[&](WaitingForPlayback w, const EvTrackLost& e) -> LoopState {
			if (!w.resume_verify) return w;
			return lost_track_rolls_back(m, cfg, roll_back(m, cfg, std::move(*w.resume_verify), RollbackCause::TrackLost, fx),
			                             e.track);
		},
		[&](Applying a, const EvTrackLost& e) -> LoopState {
			return lost_track_rolls_back(m, cfg, roll_back(m, cfg, std::move(a.trial), RollbackCause::TrackLost, fx), e.track);
		},
		[&](Settling s, const EvTrackLost& e) -> LoopState {
			fx.emplace_back(FxCancelWindow{s.spec.id});
			return lost_track_rolls_back(m, cfg, roll_back(m, cfg, std::move(s.trial), RollbackCause::TrackLost, fx), e.track);
		},
		[&](AwaitingDecision d, const EvTrackLost& e) -> LoopState {
			return lost_track_rolls_back(m, cfg, roll_back(m, cfg, std::move(d.trial), RollbackCause::TrackLost, fx,
			                                               std::move(d.report), std::move(d.after)), e.track);
		},
		[&](Committing c, const EvTrackLost&) -> LoopState { return committed(m, cfg, std::move(c), TrialEnd::TrackLost); },
		[&](RollingBack r, const EvTrackLost&) -> LoopState { return rolled_back(m, cfg, std::move(r), TrialEnd::TrackLost); },
		[&](Paused p, const EvTrackLost&) -> LoopState {
			p.baseline = nullptr;
			return p;
		},

		[&](Idle, const EvUserHold&) -> LoopState { return Paused{PauseReason::UserHold, nullptr}; },
		[&](WaitingForPlayback w, const EvUserHold&) -> LoopState {
			if (!w.resume_verify) return Paused{PauseReason::UserHold, nullptr};
			return roll_back(m, cfg, std::move(*w.resume_verify), RollbackCause::UserHold, fx);
		},
		[&](MeasuringBaseline measuring, const EvUserHold&) -> LoopState {
			fx.emplace_back(FxCancelWindow{measuring.spec.id});
			return Paused{PauseReason::UserHold, nullptr};
		},
		[&](Ready r, const EvUserHold&) -> LoopState { return Paused{PauseReason::UserHold, std::move(r.baseline)}; },
		[&](Applying a, const EvUserHold&) -> LoopState {
			return roll_back(m, cfg, std::move(a.trial), RollbackCause::UserHold, fx);
		},
		[&](Settling s, const EvUserHold&) -> LoopState {
			fx.emplace_back(FxCancelWindow{s.spec.id});
			return roll_back(m, cfg, std::move(s.trial), RollbackCause::UserHold, fx);
		},
		[&](AwaitingDecision d, const EvUserHold&) -> LoopState {
			return roll_back(m, cfg, std::move(d.trial), RollbackCause::UserHold, fx, std::move(d.report), std::move(d.after));
		},
		// The commit or rollback is already sent, so it stands. The trial ends now.
		[&](Committing c, const EvUserHold&) -> LoopState { return committed(m, cfg, std::move(c), TrialEnd::Hold); },
		[&](RollingBack r, const EvUserHold&) -> LoopState { return rolled_back(m, cfg, std::move(r), TrialEnd::Hold); },

		[&](Paused p, const EvUserContinue&) -> LoopState {
			m.iterations_used = 0;
			if (!p.baseline) return Idle{};
			return Ready{std::move(p.baseline)};
		},

		[&](Idle, const EvFault& e) -> LoopState { return Faulted{e.what}; },

		[](auto s, const auto&) -> LoopState { return s; },
	}, std::move(m.state), ev);

	// After the dispatch, so a call parked by this event, or one waiting for the state just entered, is
	// answered now.
	if (at_rest(m.state)) complete(m, fx, [](const ParkedCall&) { return true; });
	return {std::move(m), std::move(fx)};
}

} // namespace sp
