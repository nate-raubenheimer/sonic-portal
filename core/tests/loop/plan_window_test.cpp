// plan_window() (sp/loop.h) against the window rule of architecture section 7: whole loops on the
// 1024-sample grid, a start wrapped into the loop, fallback_bars without loop information, and no
// window when stopped or looping off. Added with P12, issue #22.
#include <catch2/catch_test_macros.hpp>
#include "sp/loop.h"

using namespace sp;

namespace {

TransportView playing_at(std::int64_t position, LoopInfo loop = LoopUnknown{}) {
	TransportView t;
	t.playing = true;
	t.position = {position};
	t.loop = loop;
	return t;
}

LoopRange loop_of(std::int64_t start, std::int64_t end) { return *LoopRange::make({start}, {end}); }

constexpr std::int64_t kFourBars = 384'000;   // 4 bars of 4/4 at 120 bpm, 48 kHz: 8 s

} // namespace

TEST_CASE("A 4-bar loop at 120 bpm, 48 kHz gives one 384 000-sample window on the 1024 grid") {
	const auto w = plan_window(playing_at(100'000, loop_of(0, kFourBars)), LoopConfig{}, WindowId{7}, std::nullopt);
	REQUIRE(w);
	CHECK(w->id == WindowId{7});
	CHECK(w->loops == 1);
	CHECK(w->length_samples == 384'000);
	CHECK(w->sample_rate == 48'000.0);
	CHECK(w->start.v % 1024 == 0);
	CHECK(w->start.v == 148'480);   // 100 000 + 48 000 = 148 000, rounded up to 145 x 1024
}

TEST_CASE("loops asks for that many whole loops") {
	const auto w = plan_window(playing_at(100'000, loop_of(0, kFourBars)), LoopConfig{}, WindowId{1}, 2);
	REQUIRE(w);
	CHECK(w->loops == 2);
	CHECK(w->length_samples == 768'000);
}

TEST_CASE("A start past the loop end wraps to the same point in the loop") {
	const auto w = plan_window(playing_at(350'000, loop_of(0, kFourBars)), LoopConfig{}, WindowId{1}, std::nullopt);
	REQUIRE(w);
	CHECK(w->start.v == 14'336);   // 398 000 - 384 000 = 14 000, rounded up to 14 x 1024
}

TEST_CASE("A wrap inside a loop that does not start at 0 keeps the window inside the loop") {
	const auto w = plan_window(playing_at(380'000, loop_of(10'000, 394'000)), LoopConfig{}, WindowId{1}, std::nullopt);
	REQUIRE(w);
	CHECK(w->start.v == 44'032);   // 428 000 wraps to 44 000, rounded up to 43 x 1024
	CHECK(w->length_samples == 384'000);
}

TEST_CASE("Rounding up past the loop end moves the start to the first grid point in the loop") {
	const auto w = plan_window(playing_at(335'500, loop_of(0, kFourBars)), LoopConfig{}, WindowId{1}, std::nullopt);
	REQUIRE(w);
	CHECK(w->start.v == 0);        // 383 500 rounds up to 384 000, the loop end
}

TEST_CASE("A playhead before the loop starts the window at the loop start") {
	const auto w = plan_window(playing_at(0, loop_of(480'000, 864'000)), LoopConfig{}, WindowId{1}, std::nullopt);
	REQUIRE(w);
	CHECK(w->start.v == 480'256);  // first multiple of 1024 at or after 480 000
}

TEST_CASE("A stopped transport gives no window") {
	TransportView t = playing_at(100'000);
	t.playing = false;
	CHECK_FALSE(plan_window(t, LoopConfig{}, WindowId{1}, std::nullopt));
}

TEST_CASE("Looping off while playing gives no window, so baseline and verify never hear different music") {
	CHECK_FALSE(plan_window(playing_at(100'000, LoopOff{}), LoopConfig{}, WindowId{1}, std::nullopt));
}

TEST_CASE("LoopUnknown uses fallback_bars from tempo and time signature") {
	LoopConfig cfg;
	cfg.fallback_bars = 4;
	TransportView t = playing_at(0);

	SECTION("4/4 at 120 bpm is 8 s") {
		const auto w = plan_window(t, cfg, WindowId{1}, std::nullopt);
		REQUIRE(w);
		CHECK(w->length_samples == 384'000);
		CHECK(w->start.v == 48'128);   // 0 + 48 000, rounded up to 47 x 1024
	}
	SECTION("3/4 at 120 bpm is 6 s") {
		t.ts_num = 3;
		const auto w = plan_window(t, cfg, WindowId{1}, std::nullopt);
		REQUIRE(w);
		CHECK(w->length_samples == 288'000);
	}
	SECTION("6/8 at 90 bpm is 8 s") {
		t.ts_num = 6;
		t.ts_den = 8;
		t.tempo_bpm = 90.0;
		const auto w = plan_window(t, cfg, WindowId{1}, std::nullopt);
		REQUIRE(w);
		CHECK(w->length_samples == 384'000);
	}
	SECTION("loops multiplies the fallback length") {
		const auto w = plan_window(t, cfg, WindowId{1}, 2);
		REQUIRE(w);
		CHECK(w->length_samples == 768'000);
	}
}

TEST_CASE("The 1 s margin is counted in audio at the transport's sample rate") {
	TransportView t = playing_at(0);
	t.sample_rate = 44'100.0;
	const auto w = plan_window(t, LoopConfig{}, WindowId{1}, std::nullopt);
	REQUIRE(w);
	CHECK(w->sample_rate == 44'100.0);
	CHECK(w->start.v == 45'056);       // 0 + 44 100, rounded up to 44 x 1024
	CHECK(w->length_samples == 352'800);
}
