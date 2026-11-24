#include <algorithm>
#include "sp/loop.h"

namespace sp {
namespace {

template <class... F> struct overloaded : F... { using F::operator()...; };

bool worth_a_move(const Snapshot& baseline) {
	return std::ranges::any_of(baseline.masking(), [](const MaskingAlert& a) { return a.severity >= Severity::Medium; });
}

} // namespace

NextAction next_action(const LoopModel& model, std::optional<Rejection> refused) noexcept {
	if (refused == Rejection::NoBaseline || refused == Rejection::StaleSnapshot) return NextAction::CallMeasure;
	if (refused == Rejection::TrialPending && !std::holds_alternative<AwaitingDecision>(model.state)) return NextAction::Wait;

	return std::visit(overloaded{
		[](const Idle&) { return NextAction::CallMeasure; },
		[](const Ready& r) { return worth_a_move(*r.baseline) ? NextAction::ProposeMove : NextAction::Stop; },
		[](const MeasuringBaseline&) { return NextAction::Wait; },
		[](const Applying&) { return NextAction::Wait; },
		[](const Settling&) { return NextAction::Wait; },
		[](const Committing&) { return NextAction::Wait; },
		[](const RollingBack&) { return NextAction::Wait; },
		[](const AwaitingDecision&) { return NextAction::ResolveTrial; },
		[](const WaitingForPlayback& w) {
			return w.reason == WaitReason::LoopUnknown ? NextAction::AskUserToSetLoop : NextAction::AskUserToPlayLoop;
		},
		[](const Paused&) { return NextAction::AskUserToApprove; },
		[](const Faulted&) { return NextAction::Stop; },
	}, model.state);
}

} // namespace sp
