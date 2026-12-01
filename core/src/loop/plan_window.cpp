// Implements plan_window() from sp/loop.h: the window rule of architecture section 7 (spike 05, P12).
#include <cmath>
#include "sp/loop.h"

namespace sp {
namespace {

// The first multiple of grid at or after x. C++ % keeps the sign of x, so a negative x takes the other branch.
std::int64_t ceil_to_grid(std::int64_t x, std::int64_t grid) {
	const std::int64_t r = x % grid;
	if (r == 0) return x;
	return r > 0 ? x - r + grid : x - r;
}

// Wraps `earliest` into [loop.start, loop.end) and rounds it up to the grid. A playhead before the loop
// starts at the loop start. A start that rounds up to or past the loop end wraps to the loop's first grid point.
std::int64_t start_in_loop(std::int64_t earliest, const LoopRange& loop, std::int64_t grid) {
	const std::int64_t a = loop.start.v, e = loop.end.v;
	const std::int64_t s = earliest < a ? a : a + (earliest - a) % (e - a);
	const std::int64_t aligned = ceil_to_grid(s, grid);
	return aligned < e ? aligned : ceil_to_grid(a, grid);
}

} // namespace

std::optional<WindowSpec> plan_window(const TransportView& t, const LoopConfig& cfg, WindowId id,
                                      std::optional<std::int32_t> loops) {
	if (!t.playing || std::holds_alternative<LoopOff>(t.loop)) return std::nullopt;

	WindowSpec w{};
	w.id = id;
	w.loops = loops.value_or(cfg.default_loops);
	w.sample_rate = t.sample_rate;
	w.tempo_bpm = t.tempo_bpm;
	const std::int64_t earliest = t.position.v + std::llround(static_cast<double>(cfg.settle_margin.v) * t.sample_rate / 1000.0);

	std::int64_t loop_samples = 0;
	if (const auto* range = std::get_if<LoopRange>(&t.loop)) {
		loop_samples = range->end.v - range->start.v;
		w.start = {start_in_loop(earliest, *range, w.cell_hop)};
	} else {
		// One bar is ts_num beats of a 1/ts_den note. A quarter note lasts 60 / tempo_bpm seconds.
		// No loop is known, so the start is not wrapped.
		const double bar_s = t.ts_num * 240.0 / (t.ts_den * t.tempo_bpm);
		loop_samples = std::llround(cfg.fallback_bars * bar_s * t.sample_rate);
		w.start = {ceil_to_grid(earliest, w.cell_hop)};
	}
	w.length_samples = w.loops * loop_samples;
	return w;
}

} // namespace sp
