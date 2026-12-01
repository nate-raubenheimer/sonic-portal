// next_action() (sp/loop.h). Each test is one row of the next_action table in docs/architecture/README.md
// section 6, in order. Added with P12, issue #22.
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../support/snapshots.h"
#include "sp/loop.h"

using namespace sp;

namespace {

struct Case {
	std::string name;
	LoopState state;
	std::optional<Rejection> refused;
};

std::shared_ptr<const Snapshot> baseline() {
	SnapshotBuilder builder;
	return test::build_snapshot(builder, Metrics{}, {test::FixtureTrack{"trk_0000a1"}});
}

Trial trial() {
	Trial t;
	t.id = TrialId{1};
	t.baseline = baseline();
	return t;
}

LoopModel in(LoopState s) {
	LoopModel m;
	m.state = std::move(s);
	return m;
}

void check_row(NextAction expected, const std::vector<Case>& cases) {
	for (const auto& c : cases) {
		INFO(c.name);
		CHECK(next_action(in(c.state), c.refused) == expected);
	}
}

std::vector<Case> every_state() {
	return {
		{"idle", Idle{}, std::nullopt},
		{"waiting_for_playback, not playing", WaitingForPlayback{WaitReason::NotPlaying, std::nullopt, std::nullopt}, std::nullopt},
		{"waiting_for_playback, looping off", WaitingForPlayback{WaitReason::LoopUnknown, std::nullopt, std::nullopt}, std::nullopt},
		{"measuring", MeasuringBaseline{}, std::nullopt},
		{"ready", Ready{baseline()}, std::nullopt},
		{"applying", Applying{trial(), {}, {}}, std::nullopt},
		{"settling", Settling{trial(), {}, {}}, std::nullopt},
		{"awaiting_decision", AwaitingDecision{trial(), baseline(), {}, {}}, std::nullopt},
		{"committing", Committing{trial(), baseline(), {}, {}, {}}, std::nullopt},
		{"rolling_back", RollingBack{trial(), RollbackCause::Verdict, {}, {}, std::nullopt, nullptr}, std::nullopt},
		{"paused", Paused{PauseReason::IterationCap, baseline()}, std::nullopt},
		{"faulted", Faulted{"hub error"}, std::nullopt},
	};
}

} // namespace

TEST_CASE("idle, or refusal no_baseline or stale_snapshot: call_measure") {
	check_row(NextAction::CallMeasure, {
		{"idle", Idle{}, std::nullopt},
		{"no_baseline in idle", Idle{}, Rejection::NoBaseline},
		{"no_baseline while measuring", MeasuringBaseline{}, Rejection::NoBaseline},
		{"no_baseline while waiting for playback",
		 WaitingForPlayback{WaitReason::NotPlaying, std::nullopt, std::nullopt}, Rejection::NoBaseline},
		{"stale_snapshot in ready", Ready{baseline()}, Rejection::StaleSnapshot},
	});
}

namespace {

// A baseline whose two tracks share the upper mids, `gap_db` apart, so it carries one masking alert.
std::shared_ptr<const Snapshot> masked_baseline(double gap_db) {
	test::FixtureTrack a{"trk_0000a1"}, b{"trk_0000b2"};
	a.cells = test::band_cells(Band::UpperMid, -20.0);
	b.cells = test::band_cells(Band::UpperMid, -20.0 - gap_db);
	SnapshotBuilder builder;
	return test::build_snapshot(builder, Metrics{}, {a, b});
}

} // namespace

TEST_CASE("ready with budget left: propose_move, or stop when the baseline has no medium or high masking alert") {
	REQUIRE(baseline()->masking().empty());
	check_row(NextAction::Stop, {
		{"ready, no alerts", Ready{baseline()}, std::nullopt},
		{"ready, no alerts, move refused within_deadband", Ready{baseline()}, Rejection::WithinDeadband},
	});

	const auto high = masked_baseline(0.0), medium = masked_baseline(6.0), low = masked_baseline(12.0);
	REQUIRE(high->masking().size() == 1);
	REQUIRE(high->masking()[0].severity == Severity::High);
	REQUIRE(medium->masking().size() == 1);
	REQUIRE(medium->masking()[0].severity == Severity::Medium);
	REQUIRE(low->masking().size() == 1);
	REQUIRE(low->masking()[0].severity == Severity::Low);
	check_row(NextAction::ProposeMove, {
		{"ready, high alert", Ready{high}, std::nullopt},
		{"ready, medium alert", Ready{medium}, std::nullopt},
		{"ready, medium alert, move refused within_deadband", Ready{medium}, Rejection::WithinDeadband},
	});
	check_row(NextAction::Stop, {{"ready, low alert only", Ready{low}, std::nullopt}});
}

TEST_CASE("measuring, applying, settling, committing, rolling_back, or refusal trial_pending outside awaiting_decision: wait") {
	check_row(NextAction::Wait, {
		{"measuring", MeasuringBaseline{}, std::nullopt},
		{"applying", Applying{trial(), {}, {}}, std::nullopt},
		{"settling", Settling{trial(), {}, {}}, std::nullopt},
		{"committing", Committing{trial(), baseline(), {}, {}, {}}, std::nullopt},
		{"rolling_back", RollingBack{trial(), RollbackCause::Verdict, {}, {}, std::nullopt, nullptr}, std::nullopt},
		{"trial_pending while applying", Applying{trial(), {}, {}}, Rejection::TrialPending},
		{"trial_pending while settling", Settling{trial(), {}, {}}, Rejection::TrialPending},
		{"trial_pending while committing", Committing{trial(), baseline(), {}, {}, {}}, Rejection::TrialPending},
		{"trial_pending while rolling back",
		 RollingBack{trial(), RollbackCause::AgentRequested, {}, {}, std::nullopt, nullptr}, Rejection::TrialPending},
		{"trial_pending while verify waits for playback",
		 WaitingForPlayback{WaitReason::TransportJumped, trial(), std::nullopt}, Rejection::TrialPending},
	});
}

TEST_CASE("awaiting_decision: resolve_trial") {
	check_row(NextAction::ResolveTrial, {
		{"awaiting_decision", AwaitingDecision{trial(), baseline(), {}, {}}, std::nullopt},
		{"trial_pending in awaiting_decision", AwaitingDecision{trial(), baseline(), {}, {}}, Rejection::TrialPending},
	});
}

TEST_CASE("waiting_for_playback because the transport stopped or jumped: ask_user_to_play_loop") {
	check_row(NextAction::AskUserToPlayLoop, {
		{"stopped, before a baseline", WaitingForPlayback{WaitReason::NotPlaying, std::nullopt, std::nullopt}, std::nullopt},
		{"stopped, verify to resume", WaitingForPlayback{WaitReason::NotPlaying, trial(), std::nullopt}, std::nullopt},
		{"jumped", WaitingForPlayback{WaitReason::TransportJumped, std::nullopt, 2}, std::nullopt},
		{"a track lost playback", WaitingForPlayback{WaitReason::TrackLostPlayback, trial(), std::nullopt}, std::nullopt},
	});
}

TEST_CASE("waiting_for_playback because the host plays with looping off: ask_user_to_set_loop") {
	check_row(NextAction::AskUserToSetLoop, {
		{"before a baseline", WaitingForPlayback{WaitReason::LoopUnknown, std::nullopt, std::nullopt}, std::nullopt},
		{"verify to resume", WaitingForPlayback{WaitReason::LoopUnknown, trial(), std::nullopt}, std::nullopt},
	});
}

TEST_CASE("paused (iteration cap or Hold): ask_user_to_approve") {
	check_row(NextAction::AskUserToApprove, {
		{"iteration cap", Paused{PauseReason::IterationCap, baseline()}, std::nullopt},
		{"Hold", Paused{PauseReason::UserHold, baseline()}, std::nullopt},
		{"iteration_cap_reached refusal", Paused{PauseReason::IterationCap, baseline()}, Rejection::IterationCapReached},
	});
}

TEST_CASE("bridge, more than one project and none selected: select_project comes from the bridge, not next_action") {
	for (const auto& c : every_state()) {
		for (int r = -1; r <= static_cast<int>(Rejection::SessionMismatch); ++r) {
			const auto refused = r < 0 ? std::nullopt : std::optional{static_cast<Rejection>(r)};
			INFO(c.name << ", refusal " << r);
			CHECK(next_action(in(c.state), refused) != NextAction::SelectProject);
		}
	}
}

TEST_CASE("faulted: stop") {
	check_row(NextAction::Stop, {
		{"faulted", Faulted{"hub error"}, std::nullopt},
		{"faulted, move refused", Faulted{"hub error"}, Rejection::WrongLoopState},
	});
}
