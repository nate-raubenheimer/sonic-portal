// step() from Idle to Ready: scripted event sequences with a fake clock (step_hub.h). Added with P14,
// issue #24.
// A test tagged [edge:From->To] covers that edge of the stateDiagram-v2 in docs/architecture/README.md
// section 7. edge_coverage.py checks that every edge has such a test or is listed in pending_edges.txt.
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "step_hub.h"

using namespace sp;
using namespace sp::test;

TEST_CASE("sp_measure while playing arms a baseline window and parks the call", "[edge:Idle->MeasuringBaseline]") {
	Hub hub;
	hub.send(EvTransport{playing()});
	CHECK(hub.fx.empty());
	REQUIRE(std::holds_alternative<Idle>(hub.model.state));

	hub.send(measure(1));
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	const auto arms = effects<FxArmWindow>(hub.fx);
	REQUIRE(arms.size() == 1);
	const WindowSpec& spec = arms[0].spec;
	CHECK(spec.id == WindowId{1});
	CHECK(spec.loops == 1);
	CHECK(spec.length_samples == kLoopSamples);
	CHECK(spec.start.v >= 48'000);          // 1 s of audio after now
	CHECK(spec.start.v % 1024 == 0);
	CHECK(hub.window().id == spec.id);
	CHECK(completed(hub.fx).empty());
	CHECK(parked(hub.model) == std::vector<std::uint64_t>{1});
	CHECK(next_action(hub.model) == NextAction::Wait);
}

TEST_CASE("sp_measure while stopped waits for playback and answers at once", "[edge:Idle->WaitingForPlayback]") {
	Hub hub;
	hub.send(EvTransport{stopped()});
	hub.send(measure(1));

	const auto* waiting = std::get_if<WaitingForPlayback>(&hub.model.state);
	REQUIRE(waiting);
	CHECK(waiting->reason == WaitReason::NotPlaying);
	CHECK_FALSE(waiting->resume_verify);
	CHECK(armed(hub.fx).empty());
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(hub.model.parked.empty());
	CHECK(next_action(hub.model) == NextAction::AskUserToPlayLoop);
}

TEST_CASE("sp_measure while the host plays with looping off asks for a loop and arms once one is set",
          "[edge:Idle->WaitingForPlayback][edge:WaitingForPlayback->MeasuringBaseline]") {
	Hub hub;
	hub.send(EvTransport{loop_off()});
	hub.send(measure(1, 25'000, 2));

	const auto* waiting = std::get_if<WaitingForPlayback>(&hub.model.state);
	REQUIRE(waiting);
	CHECK(waiting->reason == WaitReason::LoopUnknown);
	CHECK(armed(hub.fx).empty());
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(next_action(hub.model) == NextAction::AskUserToSetLoop);

	hub.send(EvTransport{loop_off(96'000)});      // still playing with looping off
	CHECK(hub.fx.empty());
	CHECK(next_action(hub.model) == NextAction::AskUserToSetLoop);

	hub.send(EvTransport{stopped()});             // the human stops to set the loop: now press play
	CHECK(hub.fx.empty());
	CHECK(next_action(hub.model) == NextAction::AskUserToPlayLoop);

	hub.send(EvTransport{playing()});
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(armed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(hub.window().loops == 2);
	CHECK(hub.window().length_samples == 2 * kLoopSamples);
}

TEST_CASE("sp_measure while the host plays with no loop information measures fallback_bars",
          "[edge:Idle->MeasuringBaseline]") {
	Hub hub;
	hub.cfg.fallback_bars = 2;
	hub.send(EvTransport{no_loop_info()});
	hub.send(measure(1));

	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(armed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(hub.window().length_samples == kLoopSamples / 2);   // 2 bars of 4/4 at 120 bpm: 4 s
	CHECK(parked(hub.model) == std::vector<std::uint64_t>{1});
	CHECK(next_action(hub.model) == NextAction::Wait);
}

TEST_CASE("playback starting arms the window with the loops the latest call asked for",
          "[edge:WaitingForPlayback->MeasuringBaseline]") {
	Hub hub;
	hub.send(measure(1, 25'000, 2));
	REQUIRE(std::holds_alternative<WaitingForPlayback>(hub.model.state));
	hub.send(measure(2, 25'000, 3));
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{2});
	hub.send(measure(3));                   // no loops given: keeps 3
	REQUIRE(std::holds_alternative<WaitingForPlayback>(hub.model.state));

	hub.send(EvTransport{playing()});
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(armed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(hub.window().loops == 3);
	CHECK(hub.window().length_samples == 3 * kLoopSamples);
	CHECK(completed(hub.fx).empty());
}

TEST_CASE("the baseline snapshot makes the loop ready and answers every parked measure call",
          "[edge:MeasuringBaseline->Ready]") {
	Hub hub;
	hub.send(EvTransport{playing()});
	hub.send(measure(1));
	hub.send(measure(2));
	CHECK(completed(hub.fx).empty());
	CHECK(parked(hub.model) == std::vector<std::uint64_t>{1, 2});
	const WindowSpec spec = hub.window();

	MeasureProgress progress{};
	progress.window = spec.id;
	progress.samples_done = 100'000;
	hub.send(EvProgress{progress});
	CHECK(std::get<MeasuringBaseline>(hub.model.state).progress.samples_done == 100'000);
	progress.window = WindowId{99};
	progress.samples_done = 200'000;
	hub.send(EvProgress{progress});
	CHECK(std::get<MeasuringBaseline>(hub.model.state).progress.samples_done == 100'000);

	WindowSpec other = spec;
	other.id = WindowId{99};
	hub.send(EvSnapshot{hub.snapshot_of(other)});
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(hub.fx.empty());

	const auto snapshot = hub.snapshot_of(spec);
	hub.send(EvSnapshot{snapshot});
	const auto* ready = std::get_if<Ready>(&hub.model.state);
	REQUIRE(ready);
	CHECK(ready->baseline == snapshot);
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{1, 2});
	CHECK(hub.model.parked.empty());
}

TEST_CASE("a stop while measuring cancels the window and answers the parked call",
          "[edge:MeasuringBaseline->WaitingForPlayback]") {
	Hub hub;
	hub.send(EvTransport{playing()});
	hub.send(measure(1, 25'000, 2));
	hub.send(EvTransport{stopped()});

	const auto* waiting = std::get_if<WaitingForPlayback>(&hub.model.state);
	REQUIRE(waiting);
	CHECK(waiting->reason == WaitReason::NotPlaying);
	CHECK(cancelled(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(armed(hub.fx).empty());
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(next_action(hub.model) == NextAction::AskUserToPlayLoop);

	hub.send(EvTransport{playing()});
	CHECK(armed(hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(hub.window().loops == 2);
}

TEST_CASE("looping switched off while measuring cancels the window and asks for a loop",
          "[edge:MeasuringBaseline->WaitingForPlayback]") {
	Hub hub;
	hub.send(EvTransport{playing()});
	hub.send(measure(1));
	hub.send(EvTransport{loop_off(4'800)});

	const auto* waiting = std::get_if<WaitingForPlayback>(&hub.model.state);
	REQUIRE(waiting);
	CHECK(waiting->reason == WaitReason::LoopUnknown);
	CHECK(cancelled(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(armed(hub.fx).empty());
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(next_action(hub.model) == NextAction::AskUserToSetLoop);
}

TEST_CASE("a seek or tempo change while playing re-arms a new window and keeps the call parked") {
	Hub hub;
	hub.send(EvTransport{playing(0, 0)});
	hub.send(measure(1));
	const WindowSpec first = hub.window();

	hub.send(EvTransport{playing(200'000, 1)});
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(cancelled(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(armed(hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(hub.window().start.v >= 200'000 + 48'000);
	CHECK(completed(hub.fx).empty());
	CHECK(parked(hub.model) == std::vector<std::uint64_t>{1});

	hub.send(EvSnapshot{hub.snapshot_of(first)});   // the aborted window completing late
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(hub.fx.empty());

	hub.send(EvSnapshot{hub.snapshot_of(hub.window())});
	REQUIRE(std::holds_alternative<Ready>(hub.model.state));
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{1});
}

TEST_CASE("a track aborting the baseline window re-arms it, and an abort of another window is ignored") {
	Hub hub;
	hub.send(EvTransport{playing()});
	hub.send(measure(1, 25'000, 2));
	const std::string before = describe(hub.model);

	hub.send(EvWindowAborted{WindowId{7}});
	CHECK(hub.fx.empty());
	CHECK(describe(hub.model) == before);

	hub.send(EvWindowAborted{WindowId{1}});
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(cancelled(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(armed(hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(hub.window().loops == 2);
	CHECK(parked(hub.model) == std::vector<std::uint64_t>{1});
}

TEST_CASE("sp_measure in ready returns the held baseline at once") {
	Hub hub;
	hub.send(EvTransport{playing()});
	hub.send(measure(1));
	const auto snapshot = hub.snapshot_of(hub.window());
	hub.send(EvSnapshot{snapshot});
	REQUIRE(std::holds_alternative<Ready>(hub.model.state));

	hub.send(measure(2, 25'000, 4));
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(armed(hub.fx).empty());
	REQUIRE(std::holds_alternative<Ready>(hub.model.state));
	CHECK(std::get<Ready>(hub.model.state).baseline == snapshot);
	CHECK(hub.model.parked.empty());
}

TEST_CASE("sp_measure fresh in ready drops the baseline and measures a new one") {
	Hub hub;
	hub.send(EvTransport{playing()});
	hub.send(measure(1));
	hub.send(EvSnapshot{hub.snapshot_of(hub.window())});
	REQUIRE(std::holds_alternative<Ready>(hub.model.state));

	hub.send(measure(2, 25'000, std::nullopt, true));
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(armed(hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(completed(hub.fx).empty());
	CHECK(parked(hub.model) == std::vector<std::uint64_t>{2});
}

TEST_CASE("a parked measure call is answered at its deadline and the window carries on") {
	Hub hub;
	hub.send(EvTransport{playing()});
	hub.send(measure(1, 25'000));
	hub.send(measure(2, 30'000));
	const WindowSpec spec = hub.window();

	hub.send(EvTick{Millis{24'999}});
	CHECK(hub.fx.empty());
	hub.send(EvTick{Millis{25'000}});
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{1});
	CHECK(parked(hub.model) == std::vector<std::uint64_t>{2});
	REQUIRE(std::holds_alternative<MeasuringBaseline>(hub.model.state));
	CHECK(hub.window().id == spec.id);

	hub.send(EvTick{Millis{31'000}});
	CHECK(completed(hub.fx) == std::vector<std::uint64_t>{2});
	CHECK(hub.model.parked.empty());
	CHECK(hub.window().id == spec.id);
}

TEST_CASE("a dropped call changes no state") {
	Hub dropped, kept;
	for (Hub* hub : {&dropped, &kept}) {
		hub->send(EvTransport{playing()});
		hub->send(measure(1));
	}

	dropped.send(EvCallDropped{CallId{1}});
	CHECK(dropped.fx.empty());
	CHECK(dropped.model.parked.empty());
	REQUIRE(std::holds_alternative<MeasuringBaseline>(dropped.model.state));
	CHECK(dropped.window().id == kept.window().id);

	const std::string before = describe(dropped.model);
	dropped.send(EvCallDropped{CallId{5}});
	CHECK(dropped.fx.empty());
	CHECK(describe(dropped.model) == before);

	const auto snapshot = dropped.snapshot_of(dropped.window());
	dropped.send(EvSnapshot{snapshot});
	kept.send(EvSnapshot{snapshot});
	CHECK(completed(dropped.fx).empty());
	CHECK(completed(kept.fx) == std::vector<std::uint64_t>{1});
	CHECK(describe(dropped.model) == describe(kept.model));
}

TEST_CASE("repeated EvTick and EvTransport events give the same model") {
	Hub hub;
	const auto repeat = [&](const Event& ev) {
		hub.send(ev);
		const std::string once = describe(hub.model);
		hub.send(ev);
		CHECK(hub.fx.empty());
		CHECK(describe(hub.model) == once);
	};

	SECTION("idle") {
		repeat(EvTransport{playing()});
		repeat(EvTick{Millis{1'000}});
	}
	SECTION("waiting for playback") {
		hub.send(measure(1));
		repeat(EvTransport{stopped()});
		repeat(EvTick{Millis{1'000}});
	}
	SECTION("waiting for a loop") {
		hub.send(EvTransport{loop_off()});
		hub.send(measure(1));
		repeat(EvTransport{loop_off(4'800)});
		repeat(EvTick{Millis{1'000}});
	}
	SECTION("measuring, with the playhead moving on") {
		hub.send(EvTransport{playing()});
		hub.send(measure(1, 25'000));
		const WindowId window = hub.window().id;
		repeat(EvTransport{playing(4'800)});
		repeat(EvTransport{playing(9'600)});
		repeat(EvTick{Millis{1'000}});
		repeat(EvTick{Millis{26'000}});      // answers call 1 once, then nothing
		CHECK(hub.window().id == window);
	}
	SECTION("ready") {
		hub.send(EvTransport{playing()});
		hub.send(measure(1));
		hub.send(EvSnapshot{hub.snapshot_of(hub.window())});
		REQUIRE(std::holds_alternative<Ready>(hub.model.state));
		repeat(EvTransport{playing(4'800)});
		repeat(EvTick{Millis{1'000}});
	}
}
