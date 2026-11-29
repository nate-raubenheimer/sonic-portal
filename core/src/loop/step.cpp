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

MeasureProgress progress_of(const WindowSpec& spec) {
	MeasureProgress progress{};
	progress.window = spec.id;
	return progress;
}

LoopState start_baseline(LoopModel& m, const LoopConfig& cfg, std::optional<std::int32_t> loops,
                         std::vector<Effect>& fx) {
	const auto spec = arm_window(m, cfg, loops, fx);
	if (!spec) return WaitingForPlayback{no_window(m.transport), std::nullopt, loops};
	return MeasuringBaseline{*spec, progress_of(*spec)};
}

// The verify window measures as many loops as the baseline did, so both hear the same music. With no
// window the trial waits for playback and resumes here.
LoopState start_verify(LoopModel& m, const LoopConfig& cfg, Trial trial, std::vector<Effect>& fx) {
	const auto spec = arm_window(m, cfg, trial.baseline->window().loops, fx);
	if (!spec) return WaitingForPlayback{no_window(m.transport), std::move(trial), std::nullopt};
	return Settling{std::move(trial), *spec, progress_of(*spec)};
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

LoopState open_trial(LoopModel& m, const LoopConfig& cfg, Ready r, const EvApply& e, std::vector<Effect>& fx) {
	Trial t;
	t.id = TrialId{m.next_trial++};
	t.checkpoint = CheckpointId{m.next_checkpoint++};
	t.plans = e.admitted.plans;
	t.expect = e.expect;
	t.reason = e.reason;
	t.baseline = std::move(r.baseline);
	++m.iterations_used;
	m.parked.push_back({e.call, Tool::Apply, e.deadline});
	fx.emplace_back(FxSaveCheckpoint{t.checkpoint});
	send_layers(t, LayerOp::Trial, cfg, fx);
	auto awaiting = tracks_of(t);
	return Applying{std::move(t), std::move(awaiting), later(m.now, cfg.ack_timeout)};
}

LoopState commit(LoopModel& m, const LoopConfig& cfg, Trial trial, std::shared_ptr<const Snapshot> after,
                 VerifyReport report, std::vector<Effect>& fx) {
	send_layers(trial, LayerOp::Commit, cfg, fx);
	auto awaiting = tracks_of(trial);
	return Committing{std::move(trial), std::move(after), std::move(report), std::move(awaiting),
	                  later(m.now, cfg.ack_timeout)};
}

LoopState roll_back(LoopModel& m, const LoopConfig& cfg, Trial trial, RollbackCause cause, std::vector<Effect>& fx,
                    std::optional<VerifyReport> report = std::nullopt, std::shared_ptr<const Snapshot> after = nullptr) {
	send_layers(trial, LayerOp::Rollback, cfg, fx);
	auto awaiting = tracks_of(trial);
	return RollingBack{std::move(trial), cause, std::move(awaiting), later(m.now, cfg.ack_timeout), std::move(report),
	                   std::move(after)};
}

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

// The trial is over. The loop holds `baseline`, or pauses once the pass has used its iteration cap.
LoopState end_trial(LoopModel& m, const LoopConfig& cfg, TrialSummary summary, std::shared_ptr<const Snapshot> baseline) {
	m.last_trial = std::move(summary);
	if (m.iterations_used >= std::min(cfg.limits.iteration_cap, Limits::iteration_cap_ceiling))
		return Paused{PauseReason::IterationCap, std::move(baseline)};
	return Ready{std::move(baseline)};
}

LoopState committed(LoopModel& m, const LoopConfig& cfg, Committing c) {
	auto after = c.after;
	return end_trial(m, cfg, {c.trial.id, std::move(c.trial.reason), TrialOutcome::Committed, std::nullopt,
	                          std::move(c.report), std::move(c.after)}, std::move(after));
}

LoopState rolled_back(LoopModel& m, const LoopConfig& cfg, RollingBack r) {
	return end_trial(m, cfg, {r.trial.id, std::move(r.trial.reason), TrialOutcome::RolledBack, r.cause,
	                          std::move(r.report), std::move(r.after)}, std::move(r.trial.baseline));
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

// Why sp_apply is refused outside Ready.
template <class S> Rejection refusal_outside_ready(const S& s) {
	if constexpr (requires { s.trial; }) return Rejection::TrialPending;
	else if constexpr (std::is_same_v<S, WaitingForPlayback>) return s.resume_verify ? Rejection::TrialPending : Rejection::NoBaseline;
	else if constexpr (std::is_same_v<S, Paused> || std::is_same_v<S, Faulted>) return Rejection::WrongLoopState;
	else return Rejection::NoBaseline;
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

// A parked caller has its answer once the agent or the human has to act.
bool at_rest(const LoopState& s) {
	return std::holds_alternative<Ready>(s) || std::holds_alternative<AwaitingDecision>(s) ||
	       std::holds_alternative<WaitingForPlayback>(s) || std::holds_alternative<Paused>(s);
}

} // namespace

Transition step(LoopModel m, const Event& ev, const LoopConfig& cfg) {
	std::vector<Effect> fx;
	const TransportView before = m.transport;

	if (const auto* e = std::get_if<EvTransport>(&ev)) m.transport = e->view;
	if (const auto* e = std::get_if<EvMeasure>(&ev)) m.parked.push_back({e->call, Tool::Measure, e->deadline});
	if (const auto* e = std::get_if<EvTick>(&ev)) {
		m.now = e->now;
		complete(m, fx, [&](const ParkedCall& p) { return p.deadline <= e->now; });
	}
	if (const auto* e = std::get_if<EvCallDropped>(&ev))
		std::erase_if(m.parked, [&](const ParkedCall& p) { return p.call == e->call; });

	m.state = std::visit(overloaded{
		// ---- measure path ----
		[&](Idle, const EvMeasure& e) -> LoopState { return start_baseline(m, cfg, e.loops, fx); },
		[&](WaitingForPlayback w, const EvMeasure& e) -> LoopState {
			if (e.loops && !w.resume_verify) w.loops = e.loops;
			return w;
		},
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
			fx.emplace_back(FxCancelWindow{measuring.spec.id});
			return start_baseline(m, cfg, measuring.spec.loops, fx);
		},
		[&](MeasuringBaseline measuring, const EvProgress& e) -> LoopState {
			if (e.progress.window == measuring.spec.id) measuring.progress = e.progress;
			return measuring;
		},
		[&](MeasuringBaseline measuring, const EvSnapshot& e) -> LoopState {
			if (!e.snapshot || e.snapshot->window().id != measuring.spec.id) return measuring;
			return Ready{e.snapshot};
		},
		[&](MeasuringBaseline measuring, const EvWindowAborted& e) -> LoopState {
			if (e.window != measuring.spec.id) return measuring;
			fx.emplace_back(FxCancelWindow{measuring.spec.id});
			return start_baseline(m, cfg, measuring.spec.loops, fx);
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
			if (!take_ack(a.awaiting, a.trial, LayerOp::Trial, e)) return a;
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
			if (e.action == EvResolve::Action::RevertAll || e.trial != d.trial.id) {
				fx.emplace_back(FxRefuseCall{e.call, Rejection::WrongLoopState});
				return d;
			}
			LoopState next = e.action == EvResolve::Action::Commit
				? commit(m, cfg, std::move(d.trial), std::move(d.after), std::move(d.report), fx)
				: roll_back(m, cfg, std::move(d.trial), RollbackCause::AgentRequested, fx, std::move(d.report), std::move(d.after));
			fx.emplace_back(FxCompleteCall{e.call});
			return next;
		},
		[&](auto s, const EvResolve& e) -> LoopState {
			fx.emplace_back(FxRefuseCall{e.call, Rejection::WrongLoopState});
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

		[](auto s, const auto&) -> LoopState { return s; },
	}, std::move(m.state), ev);

	if (at_rest(m.state)) complete(m, fx, [](const ParkedCall&) { return true; });
	return {std::move(m), std::move(fx)};
}

} // namespace sp
