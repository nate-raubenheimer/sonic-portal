// Implements next_action() from sp/loop.h: the next_action table of architecture section 6 (P12).
#include <algorithm>
#include "sp/loop.h"

namespace sp {
namespace {

template <class... F> struct overloaded : F... { using F::operator()...; };

// The table's "stop when the baseline has no medium or high masking alert".
bool worth_a_move(const Snapshot& baseline) {
	return std::ranges::any_of(baseline.masking(), [](const MaskingAlert& a) { return a.severity >= Severity::Medium; });
}

} // namespace

NextAction next_action(const LoopModel& model, std::optional<Rejection> refused) noexcept {
	// The refusal rows of the table come before the state rows.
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
		// WaitReason::LoopUnknown means the host plays with looping off. Every other reason needs play.
		[](const WaitingForPlayback& w) {
			return w.reason == WaitReason::LoopUnknown ? NextAction::AskUserToSetLoop : NextAction::AskUserToPlayLoop;
		},
		[](const Paused&) { return NextAction::AskUserToApprove; },
		[](const Faulted&) { return NextAction::Stop; },
	}, model.state);
}

} // namespace sp
