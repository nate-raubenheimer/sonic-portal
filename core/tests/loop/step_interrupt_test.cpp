// step() when something cuts a pass short: a lost track, Hold, Continue, a transport change in Ready,
// revert_all and a hub fault. Scripted event sequences with a fake clock (step_rig.h). Added with P16,
// issue #26.
// A test tagged [edge:From->To] covers that edge of the stateDiagram-v2 in docs/architecture/README.md
// section 7. edge_coverage.py checks that every edge has such a test or is listed in pending_edges.txt.
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "step_rig.h"

using namespace sp;
using namespace sp::test;

namespace {

EvTrackLost lost(const char* track) { return EvTrackLost{uid_of(track)}; }

std::vector<std::uint64_t> restored(const std::vector<Effect>& fx) {
	std::vector<std::uint64_t> ids;
	for (const auto& r : effects<FxRestoreCheckpoint>(fx)) ids.push_back(r.id.v);
	return ids;
}

std::vector<std::uint64_t> saved(const std::vector<Effect>& fx) {
	std::vector<std::uint64_t> ids;
	for (const auto& s : effects<FxSaveCheckpoint>(fx)) ids.push_back(s.id.v);
	return ids;
}

// The transport as playing(), but with another loop range or tempo.
TransportView playing_loop(std::int64_t start, std::int64_t end, std::int64_t position = 0) {
	TransportView t = playing(position);
	t.loop = *LoopRange::make({start}, {end});
	return t;
}

TransportView playing_at_tempo(double bpm) {
	TransportView t = playing();
	t.tempo_bpm = bpm;
	return t;
}

// Every MCP event, as the agent could send it in any state.
std::vector<Event> mcp_events(Rig& rig) {
	return {rig.apply(60), measure(61), measure(62, 25'000, std::nullopt, true), resolve(63, EvResolve::Action::Commit),
	        resolve(64, EvResolve::Action::Rollback), resolve(65, EvResolve::Action::RevertAll)};
}

} // namespace

// ---- a lost track ----

TEST_CASE("a lost track rolls back the whole trial, waits for the other tracks, and leaves no baseline",
          "[edge:Applying->RollingBack][edge:Settling->RollingBack][edge:AwaitingDecision->RollingBack][edge:RollingBack->Idle]") {
	Rig rig;
	std::vector<std::uint64_t> window_cancelled;
	bool has_report = false;
	SECTION("applying") {
		rig.hub.send(rig.apply(1));
		rig.hub.send(ack(kBass, 1, LayerOp::Trial));
		rig.hub.send(lost(kGuitar));
	}
	SECTION("settling") {
		rig.settle();
		window_cancelled = {rig.verify_window().id.v};
		rig.hub.send(lost(kGuitar));
	}
	SECTION("awaiting decision") {
		rig.settle();
		rig.verify(0.0);
		REQUIRE(std::holds_alternative<AwaitingDecision>(rig.hub.model.state));
		rig.hub.send(lost(kGuitar));
		has_report = true;
	}

	const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
	REQUIRE(rolling);
	CHECK(rolling->cause == RollbackCause::TrackLost);
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}, {kBass, LayerOp::Rollback, 1, 0.0}}));
	CHECK(rolling->awaiting == std::vector<TrackId>{track_id(kBass)});   // the lost guitar will never ack
	CHECK(cancelled(rig.hub.fx) == window_cancelled);
	CHECK(rolling->report.has_value() == has_report);
	CHECK(next_action(rig.hub.model) == NextAction::Wait);

	rig.hub.send(ack(kBass, 1, LayerOp::Rollback));
	REQUIRE(std::holds_alternative<Idle>(rig.hub.model.state));   // the old baseline heard the lost guitar
	REQUIRE(rig.hub.model.last_trial);
	CHECK(rig.hub.model.last_trial->outcome == TrialOutcome::RolledBack);
	CHECK(rig.hub.model.last_trial->cause == RollbackCause::TrackLost);
	CHECK(rig.hub.model.parked.empty());
	CHECK(next_action(rig.hub.model) == NextAction::CallMeasure);
}

TEST_CASE("a lost track that was the only one touched ends the rollback at once") {
	Rig rig;
	rig.hub.send(rig.apply(1, {LevelMove{track_id(kGuitar), DbDelta{-2.0}}}));
	rig.hub.send(lost(kGuitar));
	REQUIRE(std::holds_alternative<Idle>(rig.hub.model.state));
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}}));
	CHECK(rig.hub.model.last_trial->cause == RollbackCause::TrackLost);
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});
}

TEST_CASE("an untouched track lost mid-trial rolls the trial back too: the verify window cannot hear every track") {
	Rig rig;
	rig.settle();
	rig.hub.send(lost("trk_0000c3"));
	const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
	REQUIRE(rolling);
	CHECK(rolling->cause == RollbackCause::TrackLost);
	CHECK(rolling->awaiting == std::vector<TrackId>{track_id(kGuitar), track_id(kBass)});
}

TEST_CASE("a lost track with a verify pending, or Hold, rolls back the trial the loop was waiting to verify",
          "[edge:WaitingForPlayback->RollingBack]") {
	Rig rig;
	rig.hub.send(rig.apply(1));
	rig.hub.send(EvTransport{stopped()});
	rig.ack_all(LayerOp::Trial);
	REQUIRE(std::get<WaitingForPlayback>(rig.hub.model.state).resume_verify);

	SECTION("track lost") {
		rig.hub.send(lost(kBass));
		const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
		REQUIRE(rolling);
		CHECK(rolling->cause == RollbackCause::TrackLost);
		CHECK(rolling->awaiting == std::vector<TrackId>{track_id(kGuitar)});
		CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}, {kBass, LayerOp::Rollback, 1, 0.0}}));
		rig.hub.send(ack(kGuitar, 1, LayerOp::Rollback));
		CHECK(std::holds_alternative<Idle>(rig.hub.model.state));
	}
	SECTION("Hold") {
		rig.hub.send(EvUserHold{});
		const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
		REQUIRE(rolling);
		CHECK(rolling->cause == RollbackCause::UserHold);
		CHECK(rolling->awaiting == std::vector<TrackId>{track_id(kGuitar), track_id(kBass)});
		CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}, {kBass, LayerOp::Rollback, 1, 0.0}}));
		rig.ack_all(LayerOp::Rollback);
		const auto* paused = std::get_if<Paused>(&rig.hub.model.state);
		REQUIRE(paused);
		CHECK(paused->reason == PauseReason::UserHold);
		CHECK(paused->baseline == rig.baseline);
	}
	CHECK(armed(rig.hub.fx).empty());
}

TEST_CASE("a track lost while a commit or rollback is out ends the trial at once with no baseline",
          "[edge:Committing->Idle][edge:RollingBack->Idle]") {
	Rig rig;
	rig.settle();
	TrialOutcome outcome{};
	SECTION("committing") {
		rig.verify(-3.0);
		REQUIRE(std::holds_alternative<Committing>(rig.hub.model.state));
		outcome = TrialOutcome::Committed;
	}
	SECTION("rolling back") {
		rig.verify(3.0);
		REQUIRE(std::holds_alternative<RollingBack>(rig.hub.model.state));
		outcome = TrialOutcome::RolledBack;
	}

	rig.hub.send(ack(kBass, 1, outcome == TrialOutcome::Committed ? LayerOp::Commit : LayerOp::Rollback));
	rig.hub.send(lost(kGuitar));
	REQUIRE(std::holds_alternative<Idle>(rig.hub.model.state));
	CHECK(effects<FxSendLayer>(rig.hub.fx).empty());
	CHECK(rig.hub.model.last_trial->outcome == outcome);
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});

	rig.hub.send(ack(kGuitar, 1, LayerOp::Commit));   // late
	CHECK(std::holds_alternative<Idle>(rig.hub.model.state));
	CHECK(rig.hub.fx.empty());
}

TEST_CASE("a lost track in Ready drops the baseline, and in MeasuringBaseline re-arms the window", "[edge:Ready->Idle]") {
	SECTION("ready") {
		Rig rig;
		rig.hub.send(lost(kBass));
		REQUIRE(std::holds_alternative<Idle>(rig.hub.model.state));
		CHECK(rig.hub.fx.empty());
		CHECK(next_action(rig.hub.model) == NextAction::CallMeasure);
	}
	SECTION("measuring") {
		Hub hub;
		hub.send(EvTransport{playing()});
		hub.send(measure(1));
		const WindowId first = hub.window().id;
		hub.send(lost(kBass));
		REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
		CHECK(cancelled(hub.fx) == std::vector<std::uint64_t>{first.v});
		CHECK(armed(hub.fx) == std::vector<std::uint64_t>{first.v + 1});
		CHECK(parked(hub.model) == std::vector<std::uint64_t>{1});
	}
	SECTION("idle, or waiting for playback with no trial") {
		Hub hub;
		hub.send(lost(kBass));
		CHECK(std::holds_alternative<Idle>(hub.model.state));
		hub.send(measure(1));
		REQUIRE(std::holds_alternative<WaitingForPlayback>(hub.model.state));
		const std::string before = describe(hub.model);
		hub.send(lost(kBass));
		CHECK(describe(hub.model) == before);
		CHECK(hub.fx.empty());
	}
}

// ---- Hold and Continue ----

TEST_CASE("Hold during a trial rolls it back, then pauses with the old baseline and answers the parked call",
          "[edge:Applying->RollingBack][edge:Settling->RollingBack][edge:AwaitingDecision->RollingBack][edge:Ready->Paused]") {
	Rig rig;
	std::vector<std::uint64_t> window_cancelled;
	SECTION("applying") {
		rig.hub.send(rig.apply(1));
		rig.hub.send(EvUserHold{});
	}
	SECTION("settling") {
		rig.settle();
		window_cancelled = {rig.verify_window().id.v};
		rig.hub.send(EvUserHold{});
	}
	SECTION("awaiting decision") {
		rig.settle();
		rig.verify(0.0);
		rig.hub.send(measure(2));
		rig.hub.send(EvUserHold{});
	}

	const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
	REQUIRE(rolling);
	CHECK(rolling->cause == RollbackCause::UserHold);
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}, {kBass, LayerOp::Rollback, 1, 0.0}}));
	CHECK(cancelled(rig.hub.fx) == window_cancelled);

	rig.ack_all(LayerOp::Rollback);
	const auto* paused = std::get_if<Paused>(&rig.hub.model.state);
	REQUIRE(paused);
	CHECK(paused->reason == PauseReason::UserHold);
	CHECK(paused->baseline == rig.baseline);
	CHECK(rig.hub.model.last_trial->cause == RollbackCause::UserHold);
	CHECK(rig.hub.model.parked.empty());
	CHECK(next_action(rig.hub.model) == NextAction::AskUserToApprove);
}

TEST_CASE("Hold while a commit or rollback is out ends the trial at once and pauses", "[edge:Ready->Paused]") {
	Rig rig;
	rig.settle();
	std::shared_ptr<const Snapshot> baseline;
	SECTION("committing: the improved trial stands") {
		baseline = rig.verify(-3.0);
		rig.hub.send(EvUserHold{});
		CHECK(rig.hub.model.last_trial->outcome == TrialOutcome::Committed);
	}
	SECTION("rolling back: the cause stays the verdict") {
		rig.verify(3.0);
		baseline = rig.baseline;
		rig.hub.send(EvUserHold{});
		CHECK(rig.hub.model.last_trial->cause == RollbackCause::Verdict);
	}

	const auto* paused = std::get_if<Paused>(&rig.hub.model.state);
	REQUIRE(paused);
	CHECK(paused->reason == PauseReason::UserHold);
	CHECK(paused->baseline == baseline);
	CHECK(effects<FxSendLayer>(rig.hub.fx).empty());
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});

	const std::string before = describe(rig.hub.model);
	rig.hub.send(ack(kGuitar, 1, LayerOp::Commit));   // late
	rig.hub.send(ack(kBass, 1, LayerOp::Rollback));
	CHECK(describe(rig.hub.model) == before);
	rig.hub.send(EvTick{Millis{60'000}});
	CHECK(std::holds_alternative<Paused>(rig.hub.model.state));
	CHECK(rig.hub.fx.empty());
}

TEST_CASE("only Continue leaves Paused: no MCP event does, and Continue zeroes the iteration counter",
          "[edge:Ready->Paused][edge:Paused->Ready]") {
	Rig rig;
	rig.settle();
	const auto after = rig.verify(-3.0);
	rig.ack_all(LayerOp::Commit);
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
	REQUIRE(rig.hub.model.iterations_used == 1);

	Rejection apply_refused{};
	SECTION("Hold") {
		rig.hub.send(EvUserHold{});
		CHECK(rig.hub.fx.empty());
		apply_refused = Rejection::WrongLoopState;
	}
	SECTION("the iteration cap") {
		rig.hub.cfg.limits.iteration_cap = 2;
		rig.settle(2);
		rig.verify(3.0);
		rig.ack_all(LayerOp::Rollback);
		apply_refused = Rejection::IterationCapReached;
	}
	const auto* paused = std::get_if<Paused>(&rig.hub.model.state);
	REQUIRE(paused);
	CHECK(paused->baseline == after);

	const std::string before = describe(rig.hub.model);
	for (const auto& ev : mcp_events(rig)) {
		rig.hub.send(ev);
		CHECK(describe(rig.hub.model) == before);
		CHECK(effects<FxSendLayer>(rig.hub.fx).empty());
		CHECK(effects<FxArmWindow>(rig.hub.fx).empty());
		CHECK(effects<FxRestoreCheckpoint>(rig.hub.fx).empty());
	}
	rig.hub.send(rig.apply(70));
	CHECK(refused(rig.hub.fx) == std::vector<Rejection>{apply_refused});
	rig.hub.send(resolve(71, EvResolve::Action::RevertAll));
	CHECK(refused(rig.hub.fx) == std::vector<Rejection>{Rejection::WrongLoopState});
	rig.hub.send(measure(72));
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{72});
	for (const Event& ev : {Event{EvUserHold{}}, Event{EvTick{Millis{60'000}}}, Event{EvTransport{playing(96'000, 1)}}})
		rig.hub.send(ev);
	CHECK(std::holds_alternative<Paused>(rig.hub.model.state));

	rig.hub.send(EvUserContinue{});
	const auto* ready = std::get_if<Ready>(&rig.hub.model.state);
	REQUIRE(ready);
	CHECK(ready->baseline == after);
	CHECK(rig.hub.model.iterations_used == 0);
	CHECK(rig.hub.fx.empty());

	rig.hub.send(rig.apply(73));
	CHECK(std::holds_alternative<Applying>(rig.hub.model.state));
	CHECK(rig.hub.model.iterations_used == 1);
}

TEST_CASE("Continue outside Paused changes nothing") {
	Rig rig;
	rig.settle();
	const std::string before = describe(rig.hub.model);
	rig.hub.send(EvUserContinue{});
	CHECK(describe(rig.hub.model) == before);
	CHECK(rig.hub.fx.empty());
}

TEST_CASE("Hold before any baseline pauses with none, and Continue returns to Idle",
          "[edge:Idle->Paused][edge:WaitingForPlayback->Paused][edge:MeasuringBaseline->Paused][edge:Paused->Idle]") {
	Hub hub;
	std::vector<std::uint64_t> window_cancelled;
	std::vector<std::uint64_t> answered;
	SECTION("idle") { hub.send(EvUserHold{}); }
	SECTION("waiting for playback") {
		hub.send(measure(1));
		REQUIRE(std::holds_alternative<WaitingForPlayback>(hub.model.state));
		hub.send(EvUserHold{});
	}
	SECTION("measuring") {
		hub.send(EvTransport{playing()});
		hub.send(measure(1));
		window_cancelled = {hub.window().id.v};
		hub.send(EvUserHold{});
		answered = {1};
	}

	const auto* paused = std::get_if<Paused>(&hub.model.state);
	REQUIRE(paused);
	CHECK(paused->reason == PauseReason::UserHold);
	CHECK_FALSE(paused->baseline);
	CHECK(cancelled(hub.fx) == window_cancelled);
	CHECK(completed(hub.fx) == answered);
	CHECK(next_action(hub.model) == NextAction::AskUserToApprove);

	hub.send(EvTransport{playing()});
	hub.send(measure(2));
	CHECK(std::holds_alternative<Paused>(hub.model.state));
	CHECK(armed(hub.fx).empty());

	hub.send(EvUserContinue{});
	CHECK(std::holds_alternative<Idle>(hub.model.state));
	CHECK(next_action(hub.model) == NextAction::CallMeasure);
}

TEST_CASE("a lost track, another loop or another tempo while paused drops the baseline, so Continue returns to Idle",
          "[edge:Paused->Idle]") {
	Rig rig;
	rig.hub.send(EvUserHold{});
	REQUIRE(std::get<Paused>(rig.hub.model.state).baseline);
	SECTION("track lost") { rig.hub.send(lost(kBass)); }
	SECTION("loop moved while stopped") {
		rig.hub.send(EvTransport{stopped()});
		REQUIRE(std::get<Paused>(rig.hub.model.state).baseline);
		rig.hub.send(EvTransport{playing_loop(kLoopSamples, 2 * kLoopSamples, kLoopSamples)});
	}
	SECTION("tempo") { rig.hub.send(EvTransport{playing_at_tempo(100.0)}); }

	const auto* paused = std::get_if<Paused>(&rig.hub.model.state);
	REQUIRE(paused);
	CHECK_FALSE(paused->baseline);
	CHECK(rig.hub.fx.empty());
	rig.hub.send(EvUserContinue{});
	CHECK(std::holds_alternative<Idle>(rig.hub.model.state));
}

// ---- the loop or tempo changes under an open trial ----

namespace {

// Feeds each event in turn and returns every effect they produced, in order.
std::vector<Effect> send_all(Rig& rig, const std::vector<Event>& events) {
	std::vector<Effect> all;
	for (const auto& ev : events) {
		rig.hub.send(ev);
		all.insert(all.end(), rig.hub.fx.begin(), rig.hub.fx.end());
	}
	return all;
}

// The trial rolls back, as transport_jump, with no verify window armed. The baseline heard other music,
// so the loop ends in Idle and asks for a fresh measurement.
void rolls_back_to_idle(Rig& rig, const std::vector<Effect>& fx) {
	const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
	REQUIRE(rolling);
	CHECK(rolling->cause == RollbackCause::TransportJump);
	CHECK(rolling->awaiting == std::vector<TrackId>{track_id(kGuitar), track_id(kBass)});
	CHECK(same(sent(fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}, {kBass, LayerOp::Rollback, 1, 0.0}}));
	CHECK(armed(fx).empty());

	rig.ack_all(LayerOp::Rollback);
	REQUIRE(std::holds_alternative<Idle>(rig.hub.model.state));
	REQUIRE(rig.hub.model.last_trial);
	CHECK(rig.hub.model.last_trial->outcome == TrialOutcome::RolledBack);
	CHECK(rig.hub.model.last_trial->cause == RollbackCause::TransportJump);
	CHECK(next_action(rig.hub.model) == NextAction::CallMeasure);
}

} // namespace

TEST_CASE("a verify waiting for playback rolls back when the loop or tempo no longer fits the baseline",
          "[edge:WaitingForPlayback->RollingBack][edge:RollingBack->Idle]") {
	Rig rig;
	rig.hub.send(rig.apply(1));
	rig.hub.send(EvTransport{stopped()});
	rig.ack_all(LayerOp::Trial);
	REQUIRE(std::get<WaitingForPlayback>(rig.hub.model.state).resume_verify);

	std::vector<Effect> fx;
	SECTION("loop moved while stopped") {
		fx = send_all(rig, {EvTransport{playing_loop(kLoopSamples, 2 * kLoopSamples, kLoopSamples)}});
	}
	SECTION("loop resized while stopped") { fx = send_all(rig, {EvTransport{playing_loop(0, 2 * kLoopSamples)}}); }
	SECTION("tempo changed while stopped, then play") {
		TransportView t = stopped();
		t.tempo_bpm = 100.0;
		fx = send_all(rig, {EvTransport{t}, EvTransport{playing_at_tempo(100.0)}});
	}
	SECTION("tempo changed as playback resumes") { fx = send_all(rig, {EvTransport{playing_at_tempo(100.0)}}); }

	rolls_back_to_idle(rig, fx);
}

TEST_CASE("a verify waiting for playback resumes on the same loop and tempo, wherever the playhead restarts",
          "[edge:WaitingForPlayback->Settling]") {
	Rig rig;
	rig.hub.send(rig.apply(1));
	rig.hub.send(EvTransport{stopped()});
	rig.ack_all(LayerOp::Trial);
	REQUIRE(std::get<WaitingForPlayback>(rig.hub.model.state).resume_verify);

	rig.hub.send(EvTransport{loop_off(500'000)});
	REQUIRE(std::holds_alternative<WaitingForPlayback>(rig.hub.model.state));
	rig.hub.send(EvTransport{playing(200'000, 1)});
	REQUIRE(std::holds_alternative<Settling>(rig.hub.model.state));
	CHECK(armed(rig.hub.fx) == std::vector<std::uint64_t>{2});
	rig.verify(-3.0);
	CHECK(std::holds_alternative<Committing>(rig.hub.model.state));
}

TEST_CASE("a baseline measured at 90 bpm survives a stop and verifies at 90 bpm", "[edge:Applying->Settling]") {
	Rig rig(1, playing_at_tempo(90.0));
	TransportView stopped_at_90 = stopped();
	stopped_at_90.tempo_bpm = 90.0;
	rig.hub.send(EvTransport{stopped_at_90});
	rig.hub.send(EvTransport{playing_at_tempo(90.0)});
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
	rig.settle();
	rig.verify(-3.0);
	CHECK(std::holds_alternative<Committing>(rig.hub.model.state));
}

TEST_CASE("a trial whose loop or tempo changed before its acks came in rolls back instead of verifying",
          "[edge:Applying->RollingBack]") {
	Rig rig;
	rig.hub.send(rig.apply(1));
	SECTION("tempo") { rig.hub.send(EvTransport{playing_at_tempo(100.0)}); }
	SECTION("loop moved") { rig.hub.send(EvTransport{playing_loop(kLoopSamples, 2 * kLoopSamples, kLoopSamples)}); }
	REQUIRE(std::holds_alternative<Applying>(rig.hub.model.state));

	rig.hub.send(ack(kGuitar, 1, LayerOp::Trial));
	rolls_back_to_idle(rig, send_all(rig, {ack(kBass, 1, LayerOp::Trial)}));
}

TEST_CASE("a tempo change or a jump into another loop mid-verify rolls back instead of re-arming",
          "[edge:Settling->RollingBack]") {
	Rig rig;
	rig.settle();
	const WindowId window = rig.verify_window().id;
	TransportView t;
	SECTION("tempo") { t = playing_at_tempo(100.0); }
	SECTION("loop moved") { t = playing_loop(kLoopSamples, 2 * kLoopSamples, kLoopSamples); }
	t.jump_epoch = 1;

	const auto fx = send_all(rig, {EvTransport{t}});
	CHECK(cancelled(fx) == std::vector<std::uint64_t>{window.v});
	rolls_back_to_idle(rig, fx);
}

// ---- a transport change in Ready ----

TEST_CASE("another tempo or another loop in Ready returns to Idle", "[edge:Ready->Idle]") {
	Rig rig;
	SECTION("tempo") { rig.hub.send(EvTransport{playing_at_tempo(100.0)}); }
	SECTION("tempo changed while stopped") {
		TransportView t = stopped();
		t.tempo_bpm = 100.0;
		rig.hub.send(EvTransport{t});
	}
	SECTION("loop resized") { rig.hub.send(EvTransport{playing_loop(0, 2 * kLoopSamples)}); }
	SECTION("loop moved while stopped") {
		rig.hub.send(EvTransport{stopped()});
		REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
		rig.hub.send(EvTransport{playing_loop(kLoopSamples, 2 * kLoopSamples, kLoopSamples)});
	}
	SECTION("a host that reports a loop no longer") {
		rig.hub.cfg.fallback_bars = 2;
		rig.hub.send(EvTransport{no_loop_info()});
	}

	REQUIRE(std::holds_alternative<Idle>(rig.hub.model.state));
	CHECK(rig.hub.fx.empty());
	CHECK(next_action(rig.hub.model) == NextAction::CallMeasure);

	rig.hub.send(measure(1));
	CHECK_FALSE(std::holds_alternative<Idle>(rig.hub.model.state));
}

TEST_CASE("a seek, a stop, looping off or the same loop again keeps the baseline in Ready") {
	Rig rig;
	for (const TransportView& t : {playing(200'000, 1), stopped(), loop_off(4'800), playing(96'000, 2), no_loop_info()}) {
		rig.hub.send(EvTransport{t});
		REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
		CHECK(std::get<Ready>(rig.hub.model.state).baseline == rig.baseline);
		CHECK(rig.hub.fx.empty());
	}
}

// ---- revert_all ----

TEST_CASE("revert_all restores checkpoint 0, the pass's first apply, and returns to Idle", "[edge:Ready->Idle]") {
	Rig rig;
	rig.settle(1);
	rig.verify(-3.0);
	rig.ack_all(LayerOp::Commit);
	rig.hub.send(rig.apply(2));
	CHECK(saved(rig.hub.fx) == std::vector<std::uint64_t>{2});   // checkpoint 0 is saved once per pass
	rig.ack_all(LayerOp::Trial);
	rig.verify(-6.0);
	rig.ack_all(LayerOp::Commit);
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));

	rig.hub.send(resolve(3, EvResolve::Action::RevertAll, std::nullopt));
	REQUIRE(std::holds_alternative<Idle>(rig.hub.model.state));   // the baseline heard the layers revert_all replaced
	CHECK(restored(rig.hub.fx) == std::vector<std::uint64_t>{0});
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{3});
	CHECK(effects<FxSendLayer>(rig.hub.fx).empty());
	CHECK(rig.hub.model.iterations_used == 2);
	CHECK(next_action(rig.hub.model) == NextAction::CallMeasure);

	rig.hub.send(resolve(4, EvResolve::Action::RevertAll, std::nullopt));   // again, from Idle: the same end state
	CHECK(std::holds_alternative<Idle>(rig.hub.model.state));
	CHECK(restored(rig.hub.fx) == std::vector<std::uint64_t>{0});
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{4});
}

TEST_CASE("revert_all before the pass's first apply changes nothing, and a new pass saves a new checkpoint 0") {
	Rig rig;
	const std::string before = describe(rig.hub.model);
	rig.hub.send(resolve(1, EvResolve::Action::RevertAll, std::nullopt));
	CHECK(describe(rig.hub.model) == before);
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(restored(rig.hub.fx).empty());

	Hub idle;
	idle.send(resolve(1, EvResolve::Action::RevertAll, std::nullopt));
	CHECK(std::holds_alternative<Idle>(idle.model.state));
	CHECK(completed(idle.fx) == std::vector<std::uint64_t>{1});
	CHECK(restored(idle.fx).empty());

	rig.hub.cfg.limits.iteration_cap = 1;
	rig.hub.send(rig.apply(2));
	CHECK(saved(rig.hub.fx) == std::vector<std::uint64_t>{0, 1});
	rig.ack_all(LayerOp::Trial);
	rig.verify(-3.0);
	rig.ack_all(LayerOp::Commit);
	REQUIRE(std::holds_alternative<Paused>(rig.hub.model.state));
	rig.hub.send(EvUserContinue{});
	rig.hub.send(rig.apply(3));
	CHECK(saved(rig.hub.fx) == std::vector<std::uint64_t>{0, 2});
}

TEST_CASE("revert_all is refused as trial_pending while a trial is open, and as wrong_loop_state when paused or measuring") {
	const auto check_refused = [](Hub& hub, Rejection why, const char* where) {
		INFO(where);
		const std::string before = describe(hub.model);
		hub.send(resolve(90, EvResolve::Action::RevertAll, std::nullopt));
		CHECK(refused(hub.fx) == std::vector<Rejection>{why});
		CHECK(restored(hub.fx).empty());
		CHECK(describe(hub.model) == before);
	};

	Rig rig;
	rig.hub.send(rig.apply(1));
	check_refused(rig.hub, Rejection::TrialPending, "applying");
	rig.ack_all(LayerOp::Trial);
	check_refused(rig.hub, Rejection::TrialPending, "settling");
	rig.hub.send(EvTransport{stopped()});
	check_refused(rig.hub, Rejection::TrialPending, "waiting for playback with a verify pending");
	rig.hub.send(EvTransport{playing()});
	rig.verify(-3.0);
	check_refused(rig.hub, Rejection::TrialPending, "committing");
	rig.ack_all(LayerOp::Commit);
	rig.settle(2);
	rig.verify(3.0);
	check_refused(rig.hub, Rejection::TrialPending, "rolling back");
	rig.ack_all(LayerOp::Rollback);
	rig.hub.send(EvUserHold{});
	check_refused(rig.hub, Rejection::WrongLoopState, "paused");

	Hub hub;
	hub.send(measure(1));
	check_refused(hub, Rejection::WrongLoopState, "waiting for playback");
	hub.send(EvTransport{playing()});
	check_refused(hub, Rejection::WrongLoopState, "measuring");
}

// ---- faults ----

TEST_CASE("a hub error faults Idle, and the faulted loop answers every call and never leaves", "[edge:Idle->Faulted]") {
	Hub hub;
	hub.send(EvFault{"could not listen on 127.0.0.1"});
	const auto* faulted = std::get_if<Faulted>(&hub.model.state);
	REQUIRE(faulted);
	CHECK(faulted->what == "could not listen on 127.0.0.1");
	CHECK(next_action(hub.model) == NextAction::Stop);

	hub.send(measure(1));
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(hub.model.parked.empty());
	hub.send(EvApply{CallId{2}, SnapshotId{1}, BatchResult{}, {cut()}, "", false, Millis{25'000}});
	CHECK(refused(hub.fx) == std::vector<Rejection>{Rejection::WrongLoopState});
	hub.send(resolve(3, EvResolve::Action::RevertAll, std::nullopt));
	CHECK(refused(hub.fx) == std::vector<Rejection>{Rejection::WrongLoopState});

	for (const Event& ev : {Event{EvTransport{playing()}}, Event{EvUserHold{}}, Event{EvUserContinue{}}, Event{lost(kBass)},
	                        Event{EvFault{"again"}}}) {
		hub.send(ev);
		CHECK(std::holds_alternative<Faulted>(hub.model.state));
		CHECK(hub.fx.empty());
	}
	CHECK(std::get<Faulted>(hub.model.state).what == "could not listen on 127.0.0.1");
}

TEST_CASE("a hub error outside Idle changes nothing: the diagram faults only from Idle") {
	Rig rig;
	const std::string before = describe(rig.hub.model);
	rig.hub.send(EvFault{"late"});
	CHECK(describe(rig.hub.model) == before);
	CHECK(rig.hub.fx.empty());
}
