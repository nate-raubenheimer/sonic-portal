// step() from Idle to Ready: scripted event sequences with a fake clock (EvTick carries the time).
// A test tagged [edge:From->To] covers that edge of the stateDiagram-v2 in docs/architecture/README.md
// section 7. edge_coverage.py checks that every edge has such a test or is listed in pending_edges.txt.
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>
#include "../support/snapshots.h"
#include "sp/loop.h"

using namespace sp;

namespace {

// One loop of 4 bars in 4/4 at 120 bpm and 48 kHz: 8 s.
constexpr std::int64_t kLoopSamples = 384'000;

TransportView stopped() { return TransportView{}; }

TransportView playing(std::int64_t position = 0, std::uint64_t jump_epoch = 0) {
	TransportView t;
	t.playing = true;
	t.position = {position};
	t.loop = *LoopRange::make({0}, {kLoopSamples});
	t.jump_epoch = jump_epoch;
	return t;
}

// The host plays with its loop switch off, so the playhead runs on past any loop points.
TransportView loop_off(std::int64_t position = 0) {
	TransportView t = playing(position);
	t.loop = LoopOff{};
	return t;
}

// The host plays and reports nothing about a loop.
TransportView no_loop_info(std::int64_t position = 0) {
	TransportView t = playing(position);
	t.loop = LoopUnknown{};
	return t;
}

EvMeasure measure(std::uint64_t call, std::int64_t deadline_ms = 25'000,
                  std::optional<std::int32_t> loops = std::nullopt, bool fresh = false) {
	return EvMeasure{CallId{call}, loops, fresh, Millis{deadline_ms}};
}

// The hub's side of the reducer: hold the model, feed events, keep the effects of the last one.
struct Hub {
	LoopConfig cfg{};
	LoopModel model{};
	std::vector<Effect> fx;
	SnapshotBuilder builder;

	void send(const Event& ev) {
		auto t = step(model, ev, cfg);
		model = std::move(t.next);
		fx = std::move(t.effects);
	}

	const WindowSpec& window() const { return std::get<MeasuringBaseline>(model.state).spec; }

	std::shared_ptr<const Snapshot> snapshot_of(const WindowSpec& spec) {
		return test::build_snapshot(builder, Metrics{}, {test::FixtureTrack{"trk_0000a1"}}, spec);
	}
};

template <class T> std::vector<T> effects(const std::vector<Effect>& fx) {
	std::vector<T> out;
	for (const auto& e : fx)
		if (const auto* x = std::get_if<T>(&e)) out.push_back(*x);
	return out;
}

std::vector<std::uint64_t> completed(const std::vector<Effect>& fx) {
	std::vector<std::uint64_t> ids;
	for (const auto& c : effects<FxCompleteCall>(fx)) ids.push_back(c.call.v);
	return ids;
}

std::vector<std::uint64_t> armed(const std::vector<Effect>& fx) {
	std::vector<std::uint64_t> ids;
	for (const auto& a : effects<FxArmWindow>(fx)) ids.push_back(a.spec.id.v);
	return ids;
}

std::vector<std::uint64_t> cancelled(const std::vector<Effect>& fx) {
	std::vector<std::uint64_t> ids;
	for (const auto& c : effects<FxCancelWindow>(fx)) ids.push_back(c.id.v);
	return ids;
}

std::vector<std::uint64_t> parked(const LoopModel& m) {
	std::vector<std::uint64_t> ids;
	for (const auto& p : m.parked) ids.push_back(p.call.v);
	return ids;
}

// Everything a reply or the next event can observe in the model, so two models compare as text.
std::string describe(const LoopModel& m) {
	std::ostringstream o;
	o << "phase " << static_cast<int>(phase_of(m.state)) << " next_window " << m.next_window;
	o << " transport " << m.transport.playing << '/' << m.transport.loop.index() << '/' << m.transport.position.v << '/'
	  << m.transport.jump_epoch;
	for (const auto& p : m.parked) o << " parked " << p.call.v << '@' << p.deadline.v;
	if (const auto* w = std::get_if<WaitingForPlayback>(&m.state))
		o << " reason " << static_cast<int>(w->reason) << " loops " << w->loops.value_or(0);
	if (const auto* b = std::get_if<MeasuringBaseline>(&m.state))
		o << " window " << b->spec.id.v << '/' << b->spec.start.v << '/' << b->spec.length_samples
		  << " progress " << b->progress.window.v << '/' << b->progress.samples_done;
	if (const auto* r = std::get_if<Ready>(&m.state)) o << " baseline " << r->baseline->id().v;
	return o.str();
}

} // namespace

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
