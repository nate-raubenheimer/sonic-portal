// step() from Ready through a trial and back: scripted event sequences with a fake clock (step_hub.h).
// A test tagged [edge:From->To] covers that edge of the stateDiagram-v2 in docs/architecture/README.md
// section 7. edge_coverage.py checks that every edge has such a test or is listed in pending_edges.txt.
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "step_hub.h"

using namespace sp;
using namespace sp::test;

namespace {

const char* const kGuitar = "trk_0000a1";
const char* const kBass = "trk_0000b2";
constexpr auto kUpperMid = static_cast<std::size_t>(Band::UpperMid);

// The uid whose short id is `id`, as the hub would see it on the track's connection.
TrackUid uid_of(const char* id) {
	TrackUid uid;
	const std::string hex = std::string(id).substr(4);
	for (std::size_t i = 0; i < 3; ++i) uid.u.bytes[i] = static_cast<std::uint8_t>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
	return uid;
}

EvLayerAck ack(const char* track, std::uint64_t trial, LayerOp op, bool ok = true) {
	return EvLayerAck{uid_of(track), TrialId{trial}, op, ok};
}

EvResolve resolve(std::uint64_t call, EvResolve::Action action, std::optional<std::uint64_t> trial = 1) {
	std::optional<TrialId> id;
	if (trial) id = TrialId{*trial};
	return EvResolve{CallId{call}, action, id};
}

// Guitar's upper mids are 0 dB in the baseline. The verify window sets them, which drives the verdict of
// the usual expectation, cut(): -3 dB meets it, 0 dB misses it, +3 dB goes the wrong way.
std::vector<FixtureTrack> mix(double guitar_upper_mid = 0.0, std::uint32_t guitar_user_rev = 0) {
	FixtureTrack guitar{kGuitar}, bass{kBass};
	guitar.name = "Guitar";
	guitar.m.lufs = -18.0;
	guitar.m.tonal_db[kUpperMid] = guitar_upper_mid;
	guitar.user_rev = guitar_user_rev;
	bass.name = "Bass";
	bass.m.lufs = -16.0;
	return {guitar, bass};
}

Expectation cut(std::optional<double> target = std::nullopt) {
	return BandExpect{track_id(kGuitar), Band::UpperMid, BandMetric::TonalDb, Direction::Down, target};
}

Expectation guitar_lufs_down(double target) {
	return ScalarExpect{track_id(kGuitar), ScalarMetric::Lufs, Direction::Down, target};
}

std::vector<Move> both_tracks() {
	return {LevelMove{track_id(kGuitar), DbDelta{-2.0}}, LevelMove{track_id(kBass), DbDelta{1.0}}};
}

TrackView view(const char* id, std::uint32_t user_rev = 0) {
	return TrackView{track_id(id), true, true, Role::Track, UserParams{}, AgentLayer{}, user_rev};
}

// A loop in Ready with a baseline of mix(), measured over `loops` loops, at fake time 5 s.
struct Rig {
	Hub hub;
	std::shared_ptr<const Snapshot> baseline;
	std::vector<TrackView> views{view(kGuitar), view(kBass)};

	explicit Rig(std::int32_t loops = 1) {
		hub.send(EvTick{Millis{5'000}});
		hub.send(EvTransport{playing()});
		hub.send(measure(100, 25'000, loops));
		baseline = hub.snapshot_of(hub.window(), mix());
		hub.send(EvSnapshot{baseline});
		REQUIRE(std::holds_alternative<Ready>(hub.model.state));
	}

	EvApply apply(std::uint64_t call, std::vector<Move> moves = both_tracks(), std::vector<Expectation> expect = {cut()},
	              bool dry_run = false, std::int64_t deadline_ms = 25'000) {
		const GuardrailEngine engine{hub.cfg.limits};
		const auto* ready = std::get_if<Ready>(&hub.model.state);
		const auto& held = ready ? ready->baseline : baseline;
		return EvApply{CallId{call}, held->id(), engine.admit(moves, views, *held, hub.model.iterations_used),
		               std::move(expect), "cut the guitar's upper mids", dry_run, Millis{deadline_ms}};
	}

	// sp_apply admitted and every trial layer acked: Settling.
	void settle(std::uint64_t call = 1) {
		hub.send(apply(call));
		REQUIRE(std::holds_alternative<Applying>(hub.model.state));
		const auto id = std::get<Applying>(hub.model.state).trial.id.v;
		hub.send(ack(kGuitar, id, LayerOp::Trial));
		hub.send(ack(kBass, id, LayerOp::Trial));
		REQUIRE(std::holds_alternative<Settling>(hub.model.state));
	}

	const WindowSpec& verify_window() const { return std::get<Settling>(hub.model.state).spec; }

	// The verify window completes with the guitar's upper mids at `upper_mid`.
	std::shared_ptr<const Snapshot> verify(double upper_mid, std::uint32_t guitar_user_rev = 0) {
		auto after = hub.snapshot_of(verify_window(), mix(upper_mid, guitar_user_rev));
		hub.send(EvSnapshot{after});
		return after;
	}

	std::uint64_t trial_id() const {
		return std::visit([](const auto& s) -> std::uint64_t {
			if constexpr (requires { s.trial; }) return s.trial.id.v;
			else return 0;
		}, hub.model.state);
	}

	void ack_all(LayerOp op) {
		const auto id = trial_id();
		hub.send(ack(kGuitar, id, op));
		hub.send(ack(kBass, id, op));
	}
};

struct Sent { std::string track; LayerOp op; std::uint64_t trial; double level; };

std::vector<Sent> sent(const std::vector<Effect>& fx) {
	std::vector<Sent> out;
	for (const auto& s : effects<FxSendLayer>(fx)) out.push_back({s.track.str(), s.op, s.trial.v, s.layer.level.v});
	return out;
}

bool same(const std::vector<Sent>& a, const std::vector<Sent>& b) {
	if (a.size() != b.size()) return false;
	for (std::size_t i = 0; i < a.size(); ++i)
		if (a[i].track != b[i].track || a[i].op != b[i].op || a[i].trial != b[i].trial || a[i].level != b[i].level) return false;
	return true;
}

std::vector<Rejection> refused(const std::vector<Effect>& fx) {
	std::vector<Rejection> out;
	for (const auto& r : effects<FxRefuseCall>(fx)) out.push_back(r.why);
	return out;
}

} // namespace

TEST_CASE("sp_apply admitted saves a checkpoint, sends each trial layer and parks the call", "[edge:Ready->Applying]") {
	Rig rig;
	rig.hub.send(rig.apply(1));

	const auto* applying = std::get_if<Applying>(&rig.hub.model.state);
	REQUIRE(applying);
	CHECK(applying->trial.id == TrialId{1});
	CHECK(applying->trial.checkpoint == CheckpointId{1});
	CHECK(applying->trial.baseline == rig.baseline);
	CHECK(applying->awaiting == std::vector<TrackId>{track_id(kGuitar), track_id(kBass)});
	CHECK(applying->deadline == Millis{5'000 + 1'500});
	CHECK(rig.hub.model.iterations_used == 1);

	REQUIRE(rig.hub.fx.size() == 3);
	REQUIRE(std::holds_alternative<FxSaveCheckpoint>(rig.hub.fx[0]));     // before any layer moves
	CHECK(std::get<FxSaveCheckpoint>(rig.hub.fx[0]).id == CheckpointId{1});
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Trial, 1, -2.0}, {kBass, LayerOp::Trial, 1, 1.0}}));
	for (const auto& s : effects<FxSendLayer>(rig.hub.fx)) CHECK(s.ramp == Millis{50});
	CHECK(completed(rig.hub.fx).empty());
	CHECK(parked(rig.hub.model) == std::vector<std::uint64_t>{1});
	CHECK(next_action(rig.hub.model) == NextAction::Wait);
}

TEST_CASE("every trial ack arms a verify window as long as the baseline's, and stray acks change nothing",
          "[edge:Applying->Settling]") {
	Rig rig(2);
	rig.hub.send(rig.apply(1));
	rig.hub.send(EvTransport{playing(96'000)});
	rig.hub.send(ack(kGuitar, 1, LayerOp::Trial));
	REQUIRE(std::holds_alternative<Applying>(rig.hub.model.state));
	CHECK(rig.hub.fx.empty());

	const std::string before = describe(rig.hub.model);
	for (const auto& stray : {ack(kBass, 2, LayerOp::Trial), ack(kBass, 1, LayerOp::Commit), ack("trk_00ffff", 1, LayerOp::Trial),
	                          ack(kGuitar, 1, LayerOp::Trial), ack(kGuitar, 1, LayerOp::Trial, false)}) {
		rig.hub.send(stray);
		CHECK(rig.hub.fx.empty());
		CHECK(describe(rig.hub.model) == before);
	}

	rig.hub.send(ack(kBass, 1, LayerOp::Trial));
	REQUIRE(std::holds_alternative<Settling>(rig.hub.model.state));
	CHECK(armed(rig.hub.fx) == std::vector<std::uint64_t>{2});
	const WindowSpec& spec = rig.verify_window();
	CHECK(spec.loops == 2);
	CHECK(spec.length_samples == 2 * kLoopSamples);
	CHECK(spec.start.v >= 96'000 + 48'000);          // 1 s of audio after the ack
	CHECK(spec.start.v % 1024 == 0);
	CHECK(completed(rig.hub.fx).empty());
	CHECK(parked(rig.hub.model) == std::vector<std::uint64_t>{1});
	CHECK(next_action(rig.hub.model) == NextAction::Wait);
}

TEST_CASE("a refused or missing trial ack rolls back every touched track", "[edge:Applying->RollingBack]") {
	Rig rig;
	rig.hub.send(rig.apply(1));
	rig.hub.send(ack(kGuitar, 1, LayerOp::Trial));

	SECTION("refused") {
		rig.hub.send(ack(kBass, 1, LayerOp::Trial, false));
		const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
		REQUIRE(rolling);
		CHECK(rolling->cause == RollbackCause::AckRefused);
	}
	SECTION("timed out") {
		rig.hub.send(EvTick{Millis{6'499}});
		REQUIRE(std::holds_alternative<Applying>(rig.hub.model.state));
		CHECK(rig.hub.fx.empty());
		rig.hub.send(EvTick{Millis{6'500}});
		const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
		REQUIRE(rolling);
		CHECK(rolling->cause == RollbackCause::AckTimeout);
	}

	const auto& rolling = std::get<RollingBack>(rig.hub.model.state);
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}, {kBass, LayerOp::Rollback, 1, 0.0}}));
	CHECK(rolling.awaiting == std::vector<TrackId>{track_id(kGuitar), track_id(kBass)});
	CHECK_FALSE(rolling.report);
	CHECK(armed(rig.hub.fx).empty());
	CHECK(parked(rig.hub.model) == std::vector<std::uint64_t>{1});
	CHECK(next_action(rig.hub.model) == NextAction::Wait);
}

TEST_CASE("an improved verdict commits, waits for every commit ack, and the verify snapshot becomes the baseline",
          "[edge:Settling->Committing][edge:Committing->Ready]") {
	Rig rig;
	rig.settle();
	MeasureProgress progress{};
	progress.window = rig.verify_window().id;
	progress.samples_done = 100'000;
	rig.hub.send(EvProgress{progress});
	CHECK(std::get<Settling>(rig.hub.model.state).progress.samples_done == 100'000);

	const auto after = rig.verify(-3.0);
	const auto* committing = std::get_if<Committing>(&rig.hub.model.state);
	REQUIRE(committing);
	CHECK(committing->report.verdict == Verdict::Improved);
	CHECK(committing->after == after);
	CHECK(committing->deadline == Millis{5'000 + 1'500});
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Commit, 1, 0.0}, {kBass, LayerOp::Commit, 1, 0.0}}));
	CHECK(completed(rig.hub.fx).empty());
	CHECK(next_action(rig.hub.model) == NextAction::Wait);

	SECTION("every ack") {
		rig.hub.send(ack(kBass, 1, LayerOp::Commit));
		REQUIRE(std::holds_alternative<Committing>(rig.hub.model.state));
		CHECK(completed(rig.hub.fx).empty());
		rig.hub.send(ack(kGuitar, 1, LayerOp::Commit));
	}
	SECTION("the ack timeout") {
		rig.hub.send(ack(kBass, 1, LayerOp::Commit));
		rig.hub.send(EvTick{Millis{6'499}});
		REQUIRE(std::holds_alternative<Committing>(rig.hub.model.state));
		rig.hub.send(EvTick{Millis{6'500}});
	}

	const auto* ready = std::get_if<Ready>(&rig.hub.model.state);
	REQUIRE(ready);
	CHECK(ready->baseline == after);
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});
	REQUIRE(rig.hub.model.last_trial);
	const TrialSummary& last = *rig.hub.model.last_trial;
	CHECK(last.id == TrialId{1});
	CHECK(last.outcome == TrialOutcome::Committed);
	CHECK_FALSE(last.cause);
	REQUIRE(last.report);
	CHECK(last.report->verdict == Verdict::Improved);
	CHECK(last.after == after);
	CHECK(last.reason == "cut the guitar's upper mids");
}

TEST_CASE("a neutral verdict waits for sp_resolve under the lease and answers every parked call",
          "[edge:Settling->AwaitingDecision]") {
	Rig rig;
	rig.settle();
	rig.hub.send(measure(2));
	CHECK(completed(rig.hub.fx).empty());

	const auto after = rig.verify(0.0);
	const auto* deciding = std::get_if<AwaitingDecision>(&rig.hub.model.state);
	REQUIRE(deciding);
	CHECK(deciding->report.verdict == Verdict::Neutral);
	CHECK(deciding->after == after);
	CHECK(deciding->lease_expires == Millis{5'000 + 10 * 60 * 1000});
	CHECK(effects<FxSendLayer>(rig.hub.fx).empty());
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1, 2});
	CHECK(rig.hub.model.parked.empty());
	CHECK(next_action(rig.hub.model) == NextAction::ResolveTrial);
}

TEST_CASE("a regressed or invalid verdict rolls back, and every rollback ack restores the old baseline",
          "[edge:Settling->RollingBack][edge:RollingBack->Ready]") {
	Rig rig;
	rig.settle();
	std::shared_ptr<const Snapshot> after;
	Verdict verdict{};
	SECTION("regressed") {
		after = rig.verify(3.0);
		verdict = Verdict::Regressed;
	}
	SECTION("invalid: the guitar was edited by hand mid-trial") {
		after = rig.verify(-3.0, 1);
		verdict = Verdict::Invalid;
	}

	const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
	REQUIRE(rolling);
	CHECK(rolling->cause == RollbackCause::Verdict);
	REQUIRE(rolling->report);
	CHECK(rolling->report->verdict == verdict);
	CHECK(rolling->after == after);
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}, {kBass, LayerOp::Rollback, 1, 0.0}}));
	CHECK(completed(rig.hub.fx).empty());

	rig.hub.send(ack(kGuitar, 1, LayerOp::Rollback, false));   // a rollback carries no layer: any answer counts
	REQUIRE(std::holds_alternative<RollingBack>(rig.hub.model.state));
	rig.hub.send(ack(kBass, 1, LayerOp::Rollback));

	const auto* ready = std::get_if<Ready>(&rig.hub.model.state);
	REQUIRE(ready);
	CHECK(ready->baseline == rig.baseline);
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});
	REQUIRE(rig.hub.model.last_trial);
	const TrialSummary& last = *rig.hub.model.last_trial;
	CHECK(last.outcome == TrialOutcome::RolledBack);
	CHECK(last.cause == RollbackCause::Verdict);
	REQUIRE(last.report);
	CHECK(last.report->verdict == verdict);
	CHECK(last.after == after);
}

TEST_CASE("rollback acks that never come end the rollback at the ack timeout") {
	Rig rig;
	rig.settle();
	rig.verify(3.0);
	rig.hub.send(EvTick{Millis{6'499}});
	REQUIRE(std::holds_alternative<RollingBack>(rig.hub.model.state));
	rig.hub.send(EvTick{Millis{6'500}});
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
	CHECK(std::get<Ready>(rig.hub.model.state).baseline == rig.baseline);
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});
}

TEST_CASE("sp_resolve commit commits a neutral trial and is answered at once", "[edge:AwaitingDecision->Committing]") {
	Rig rig;
	rig.settle();
	const auto after = rig.verify(0.0);
	REQUIRE(std::holds_alternative<AwaitingDecision>(rig.hub.model.state));
	const std::string before = describe(rig.hub.model);

	for (const auto& wrong : {resolve(2, EvResolve::Action::Commit, 9), resolve(3, EvResolve::Action::Commit, std::nullopt),
	                          resolve(4, EvResolve::Action::RevertAll)}) {
		rig.hub.send(wrong);
		CHECK(refused(rig.hub.fx) == std::vector<Rejection>{Rejection::WrongLoopState});
		CHECK(completed(rig.hub.fx).empty());
		CHECK(describe(rig.hub.model) == before);
	}

	rig.hub.send(resolve(5, EvResolve::Action::Commit));
	const auto* committing = std::get_if<Committing>(&rig.hub.model.state);
	REQUIRE(committing);
	CHECK(committing->after == after);
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Commit, 1, 0.0}, {kBass, LayerOp::Commit, 1, 0.0}}));
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{5});

	rig.ack_all(LayerOp::Commit);
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
	CHECK(std::get<Ready>(rig.hub.model.state).baseline == after);
	CHECK(rig.hub.model.last_trial->outcome == TrialOutcome::Committed);
}

TEST_CASE("sp_resolve rollback, or the lease running out, rolls a neutral trial back",
          "[edge:AwaitingDecision->RollingBack]") {
	Rig rig;
	rig.settle();
	const auto after = rig.verify(0.0);
	RollbackCause cause{};
	SECTION("sp_resolve rollback") {
		rig.hub.send(resolve(2, EvResolve::Action::Rollback));
		CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{2});
		cause = RollbackCause::AgentRequested;
	}
	SECTION("the lease") {
		rig.hub.send(EvTick{Millis{5'000 + 10 * 60 * 1000 - 1}});
		REQUIRE(std::holds_alternative<AwaitingDecision>(rig.hub.model.state));
		CHECK(rig.hub.fx.empty());
		rig.hub.send(EvTick{Millis{5'000 + 10 * 60 * 1000}});
		cause = RollbackCause::LeaseExpired;
	}

	const auto* rolling = std::get_if<RollingBack>(&rig.hub.model.state);
	REQUIRE(rolling);
	CHECK(rolling->cause == cause);
	REQUIRE(rolling->report);
	CHECK(rolling->report->verdict == Verdict::Neutral);
	CHECK(rolling->after == after);
	CHECK(same(sent(rig.hub.fx), {{kGuitar, LayerOp::Rollback, 1, 0.0}, {kBass, LayerOp::Rollback, 1, 0.0}}));

	rig.ack_all(LayerOp::Rollback);
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
	CHECK(std::get<Ready>(rig.hub.model.state).baseline == rig.baseline);
	CHECK(rig.hub.model.last_trial->cause == cause);
}

TEST_CASE("sp_resolve outside AwaitingDecision is refused and changes nothing") {
	Rig rig;
	const auto check_refused = [&](const char* where) {
		INFO(where);
		const std::string before = describe(rig.hub.model);
		for (auto action : {EvResolve::Action::Commit, EvResolve::Action::Rollback}) {
			rig.hub.send(resolve(50, action));
			CHECK(refused(rig.hub.fx) == std::vector<Rejection>{Rejection::WrongLoopState});
			CHECK(effects<FxSendLayer>(rig.hub.fx).empty());
			CHECK(describe(rig.hub.model) == before);
		}
	};

	check_refused("ready");
	rig.hub.send(rig.apply(1));
	check_refused("applying");
	rig.ack_all(LayerOp::Trial);
	check_refused("settling");
	rig.verify(-3.0);
	REQUIRE(std::holds_alternative<Committing>(rig.hub.model.state));
	check_refused("committing");
	rig.ack_all(LayerOp::Commit);

	rig.settle(2);
	rig.verify(3.0);
	REQUIRE(std::holds_alternative<RollingBack>(rig.hub.model.state));
	check_refused("rolling back");

	Hub idle;
	idle.send(resolve(1, EvResolve::Action::Commit));
	CHECK(refused(idle.fx) == std::vector<Rejection>{Rejection::WrongLoopState});
	REQUIRE(std::holds_alternative<Idle>(idle.model.state));
}

TEST_CASE("the iteration counter counts rolled-back applies") {
	Rig rig;
	rig.settle(1);
	rig.verify(3.0);
	rig.ack_all(LayerOp::Rollback);
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
	CHECK(rig.hub.model.iterations_used == 1);

	rig.settle(2);
	CHECK(std::get<Settling>(rig.hub.model.state).trial.id == TrialId{2});
	CHECK(std::get<Settling>(rig.hub.model.state).trial.checkpoint == CheckpointId{2});
	rig.verify(-3.0);
	rig.ack_all(LayerOp::Commit);
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));
	CHECK(rig.hub.model.iterations_used == 2);
}

TEST_CASE("the trial that uses the last iteration pauses the loop and answers its parked call", "[edge:Ready->Paused]") {
	Rig rig;
	rig.hub.cfg.limits.iteration_cap = 2;
	rig.settle(1);
	rig.verify(3.0);
	rig.ack_all(LayerOp::Rollback);
	REQUIRE(std::holds_alternative<Ready>(rig.hub.model.state));

	rig.settle(2);
	const auto after = rig.verify(-3.0);
	rig.ack_all(LayerOp::Commit);
	const auto* paused = std::get_if<Paused>(&rig.hub.model.state);
	REQUIRE(paused);
	CHECK(paused->reason == PauseReason::IterationCap);
	CHECK(paused->baseline == after);
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(rig.hub.model.last_trial->outcome == TrialOutcome::Committed);
	CHECK(next_action(rig.hub.model) == NextAction::AskUserToApprove);

	rig.hub.send(rig.apply(3));
	CHECK(refused(rig.hub.fx) == std::vector<Rejection>{Rejection::WrongLoopState});
	CHECK(std::holds_alternative<Paused>(rig.hub.model.state));
}

TEST_CASE("a trial acked while the host cannot give a window waits for playback, then settles",
          "[edge:Applying->WaitingForPlayback][edge:WaitingForPlayback->Settling]") {
	Rig rig(2);
	rig.hub.send(rig.apply(1));
	WaitReason reason{};
	NextAction asks{};
	SECTION("stopped") {
		rig.hub.send(EvTransport{stopped()});
		reason = WaitReason::NotPlaying;
		asks = NextAction::AskUserToPlayLoop;
	}
	SECTION("playing with looping off") {
		rig.hub.send(EvTransport{loop_off()});
		reason = WaitReason::LoopUnknown;
		asks = NextAction::AskUserToSetLoop;
	}
	REQUIRE(std::holds_alternative<Applying>(rig.hub.model.state));
	CHECK(rig.hub.fx.empty());

	rig.ack_all(LayerOp::Trial);
	const auto* waiting = std::get_if<WaitingForPlayback>(&rig.hub.model.state);
	REQUIRE(waiting);
	CHECK(waiting->reason == reason);
	REQUIRE(waiting->resume_verify);
	CHECK(waiting->resume_verify->id == TrialId{1});
	CHECK(armed(rig.hub.fx).empty());
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(next_action(rig.hub.model) == asks);

	rig.hub.send(rig.apply(2));
	CHECK(refused(rig.hub.fx) == std::vector<Rejection>{Rejection::TrialPending});
	rig.hub.send(measure(3));
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{3});
	rig.hub.send(EvTransport{rig.hub.model.transport});
	CHECK(rig.hub.fx.empty());

	rig.hub.send(EvTransport{playing(48'000)});
	const auto* settling = std::get_if<Settling>(&rig.hub.model.state);
	REQUIRE(settling);
	CHECK(settling->trial.id == TrialId{1});
	CHECK(armed(rig.hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(settling->spec.loops == 2);
	CHECK(settling->spec.start.v >= 48'000 + 48'000);

	rig.verify(-3.0);
	CHECK(std::holds_alternative<Committing>(rig.hub.model.state));
}

TEST_CASE("a stop or looping off mid-verify cancels the window and waits with the trial kept",
          "[edge:Settling->WaitingForPlayback]") {
	Rig rig;
	rig.settle();
	const WindowId window = rig.verify_window().id;
	WaitReason reason{};
	SECTION("stopped") {
		rig.hub.send(EvTransport{stopped()});
		reason = WaitReason::NotPlaying;
	}
	SECTION("playing with looping off") {
		rig.hub.send(EvTransport{loop_off(4'800)});
		reason = WaitReason::LoopUnknown;
	}

	const auto* waiting = std::get_if<WaitingForPlayback>(&rig.hub.model.state);
	REQUIRE(waiting);
	CHECK(waiting->reason == reason);
	REQUIRE(waiting->resume_verify);
	CHECK(waiting->resume_verify->id == TrialId{1});
	CHECK(cancelled(rig.hub.fx) == std::vector<std::uint64_t>{window.v});
	CHECK(armed(rig.hub.fx).empty());
	CHECK(effects<FxSendLayer>(rig.hub.fx).empty());      // the trial layers stay on
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});

	rig.hub.send(EvSnapshot{rig.hub.snapshot_of(WindowSpec{window}, mix(-3.0))});   // the cancelled window, late
	CHECK(std::holds_alternative<WaitingForPlayback>(rig.hub.model.state));
	CHECK(rig.hub.fx.empty());
}

TEST_CASE("a seek or tempo change mid-verify while playing re-arms a fresh window and keeps the call parked") {
	Rig rig;
	rig.settle();
	const WindowSpec first = rig.verify_window();

	rig.hub.send(EvTransport{playing(200'000, 1)});
	REQUIRE(std::holds_alternative<Settling>(rig.hub.model.state));
	CHECK(cancelled(rig.hub.fx) == std::vector<std::uint64_t>{first.id.v});
	CHECK(armed(rig.hub.fx) == std::vector<std::uint64_t>{first.id.v + 1});
	CHECK(rig.verify_window().start.v >= 200'000 + 48'000);
	CHECK(parked(rig.hub.model) == std::vector<std::uint64_t>{1});

	rig.hub.send(EvSnapshot{rig.hub.snapshot_of(first, mix(3.0))});   // the aborted window completing late
	REQUIRE(std::holds_alternative<Settling>(rig.hub.model.state));
	CHECK(rig.hub.fx.empty());

	rig.verify(-3.0);
	CHECK(std::holds_alternative<Committing>(rig.hub.model.state));
}

TEST_CASE("a track aborting the verify window re-arms it, and an abort of another window is ignored") {
	Rig rig;
	rig.settle();
	const WindowId window = rig.verify_window().id;
	const std::string before = describe(rig.hub.model);

	rig.hub.send(EvWindowAborted{WindowId{77}});
	CHECK(rig.hub.fx.empty());
	CHECK(describe(rig.hub.model) == before);

	rig.hub.send(EvWindowAborted{window});
	REQUIRE(std::holds_alternative<Settling>(rig.hub.model.state));
	CHECK(cancelled(rig.hub.fx) == std::vector<std::uint64_t>{window.v});
	CHECK(armed(rig.hub.fx) == std::vector<std::uint64_t>{window.v + 1});
	CHECK(parked(rig.hub.model) == std::vector<std::uint64_t>{1});
}

TEST_CASE("a parked apply is answered at its deadline and the trial carries on") {
	Rig rig;
	rig.hub.send(rig.apply(1, both_tracks(), {cut()}, false, 6'000));
	rig.ack_all(LayerOp::Trial);
	const std::uint64_t window = rig.verify_window().id.v;

	rig.hub.send(EvTick{Millis{5'999}});
	CHECK(rig.hub.fx.empty());
	rig.hub.send(EvTick{Millis{6'000}});
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(rig.hub.model.parked.empty());
	REQUIRE(std::holds_alternative<Settling>(rig.hub.model.state));
	CHECK(rig.verify_window().id.v == window);
	CHECK(next_action(rig.hub.model) == NextAction::Wait);

	rig.hub.send(measure(2));                // one sp_measure collects the result
	rig.verify(0.0);
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{2});
}

TEST_CASE("sp_apply outside Ready is refused with the refusal that tells the agent what to do") {
	Hub idle;
	idle.send(EvApply{CallId{1}, SnapshotId{1}, BatchResult{}, {cut()}, "", false, Millis{25'000}});
	CHECK(refused(idle.fx) == std::vector<Rejection>{Rejection::NoBaseline});
	CHECK(std::holds_alternative<Idle>(idle.model.state));
	CHECK(next_action(idle.model, Rejection::NoBaseline) == NextAction::CallMeasure);

	Rig rig;
	rig.hub.send(rig.apply(1));
	const EvApply again = EvApply{CallId{2}, rig.baseline->id(), BatchResult{}, {cut()}, "", false, Millis{25'000}};
	const std::string before = describe(rig.hub.model);
	rig.hub.send(again);
	CHECK(refused(rig.hub.fx) == std::vector<Rejection>{Rejection::TrialPending});
	CHECK(describe(rig.hub.model) == before);
	CHECK(rig.hub.model.iterations_used == 1);
}

TEST_CASE("sp_apply in Ready is refused on admit's whole-call refusal, the deadband, or every move refused") {
	Rig rig;
	const std::string before = describe(rig.hub.model);
	const auto check_refused = [&](const EvApply& ev, Rejection why) {
		rig.hub.send(ev);
		CHECK(refused(rig.hub.fx) == std::vector<Rejection>{why});
		CHECK(rig.hub.fx.size() == 1);
		CHECK(describe(rig.hub.model) == before);
	};

	SECTION("stale snapshot") {
		rig.views[0].user_rev = 1;
		check_refused(rig.apply(1), Rejection::StaleSnapshot);
	}
	SECTION("within the deadband: a target the baseline already meets within 1.5 dB") {
		check_refused(rig.apply(1, both_tracks(), {cut(), guitar_lufs_down(-19.0)}), Rejection::WithinDeadband);
		check_refused(rig.apply(2, both_tracks(), {guitar_lufs_down(-16.5)}), Rejection::WithinDeadband);
		check_refused(rig.apply(3, both_tracks(), {cut(-1.0)}), Rejection::WithinDeadband);
		check_refused(rig.apply(4, both_tracks(), {cut(-1.0)}, true), Rejection::WithinDeadband);
		rig.hub.send(rig.apply(5, both_tracks(), {guitar_lufs_down(-20.0), cut(-2.0)}));
		CHECK(std::holds_alternative<Applying>(rig.hub.model.state));
	}
	SECTION("every move refused") {
		check_refused(rig.apply(1, {LevelMove{track_id("trk_00ffff"), DbDelta{-2.0}}}), Rejection::UnknownTrack);
	}
}

TEST_CASE("sp_apply dry run is answered at once and changes nothing") {
	Rig rig;
	const std::string before = describe(rig.hub.model);
	rig.hub.send(rig.apply(1, both_tracks(), {cut()}, true));
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(rig.hub.fx.size() == 1);
	CHECK(describe(rig.hub.model) == before);

	rig.hub.send(rig.apply(2, {LevelMove{track_id("trk_00ffff"), DbDelta{-2.0}}}, {cut()}, true));
	CHECK(completed(rig.hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(describe(rig.hub.model) == before);
}

TEST_CASE("repeated acks, ticks and transport events during a trial give the same model") {
	Rig rig;
	const auto repeat = [&](const Event& ev) {
		rig.hub.send(ev);
		const std::string once = describe(rig.hub.model);
		rig.hub.send(ev);
		CHECK(rig.hub.fx.empty());
		CHECK(describe(rig.hub.model) == once);
	};

	SECTION("applying") {
		rig.hub.send(rig.apply(1));
		repeat(ack(kGuitar, 1, LayerOp::Trial));
		repeat(EvTick{Millis{6'000}});
		repeat(EvTransport{playing(4'800)});
		CHECK(std::holds_alternative<Applying>(rig.hub.model.state));
	}
	SECTION("settling") {
		rig.settle();
		repeat(EvTransport{playing(4'800)});
		repeat(EvTick{Millis{9'000}});
		CHECK(std::holds_alternative<Settling>(rig.hub.model.state));
	}
	SECTION("awaiting decision") {
		rig.settle();
		rig.verify(0.0);
		repeat(EvTick{Millis{9'000}});
		repeat(EvTransport{playing(4'800)});
		CHECK(std::holds_alternative<AwaitingDecision>(rig.hub.model.state));
	}
	SECTION("committing") {
		rig.settle();
		rig.verify(-3.0);
		repeat(ack(kGuitar, 1, LayerOp::Commit));
		CHECK(std::holds_alternative<Committing>(rig.hub.model.state));
	}
	SECTION("rolling back") {
		rig.settle();
		rig.verify(3.0);
		repeat(ack(kGuitar, 1, LayerOp::Rollback));
		CHECK(std::holds_alternative<RollingBack>(rig.hub.model.state));
	}
}
