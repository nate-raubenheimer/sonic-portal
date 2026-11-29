#include <utility>
#include "sp/loop.h"

namespace sp {
namespace {

template <class... F> struct overloaded : F... { using F::operator()...; };

bool loop_off(const TransportView& t) { return std::holds_alternative<LoopOff>(t.loop); }

// Arms a baseline window when plan_window gives one. Otherwise the human has to press play, or set a
// loop when the host plays with its loop switch off.
LoopState start_baseline(LoopModel& m, const LoopConfig& cfg, std::optional<std::int32_t> loops,
                         std::vector<Effect>& fx) {
	const auto spec = plan_window(m.transport, cfg, WindowId{m.next_window}, loops);
	if (!spec) {
		const bool set_loop = m.transport.playing && loop_off(m.transport);
		return WaitingForPlayback{set_loop ? WaitReason::LoopUnknown : WaitReason::NotPlaying, std::nullopt, loops};
	}
	++m.next_window;
	fx.emplace_back(FxArmWindow{*spec});
	MeasureProgress progress{};
	progress.window = spec->id;
	return MeasuringBaseline{*spec, progress};
}

LoopState restart_baseline(LoopModel& m, const LoopConfig& cfg, const MeasuringBaseline& measuring,
                           std::vector<Effect>& fx) {
	fx.emplace_back(FxCancelWindow{measuring.spec.id});
	return start_baseline(m, cfg, measuring.spec.loops, fx);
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

// An sp_measure caller has its answer once the baseline is held or the human must press play.
bool answers_measure(const LoopState& s) {
	return std::holds_alternative<Ready>(s) || std::holds_alternative<WaitingForPlayback>(s);
}

} // namespace

Transition step(LoopModel m, const Event& ev, const LoopConfig& cfg) {
	std::vector<Effect> fx;
	const TransportView before = m.transport;

	if (const auto* e = std::get_if<EvTransport>(&ev)) m.transport = e->view;
	if (const auto* e = std::get_if<EvMeasure>(&ev)) m.parked.push_back({e->call, Tool::Measure, e->deadline});
	if (const auto* e = std::get_if<EvTick>(&ev))
		complete(m, fx, [&](const ParkedCall& p) { return p.deadline <= e->now; });
	if (const auto* e = std::get_if<EvCallDropped>(&ev))
		std::erase_if(m.parked, [&](const ParkedCall& p) { return p.call == e->call; });

	m.state = std::visit(overloaded{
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
			if (w.resume_verify) return w;
			return start_baseline(m, cfg, w.loops, fx);
		},
		[&](MeasuringBaseline measuring, const EvTransport& e) -> LoopState {
			if (e.view.playing && !loop_off(e.view) && e.view.jump_epoch == before.jump_epoch) return measuring;
			return restart_baseline(m, cfg, measuring, fx);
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
			return restart_baseline(m, cfg, measuring, fx);
		},
		[](auto s, const auto&) -> LoopState { return s; },
	}, std::move(m.state), ev);

	if (answers_measure(m.state)) complete(m, fx, [](const ParkedCall& p) { return p.tool == Tool::Measure; });
	return {std::move(m), std::move(fx)};
}

} // namespace sp
