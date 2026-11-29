#include <cmath>
#include "sp/loop.h"

namespace sp {
namespace {

std::int64_t ceil_to_grid(std::int64_t x, std::int64_t grid) {
	const std::int64_t r = x % grid;
	if (r == 0) return x;
	return r > 0 ? x - r + grid : x - r;
}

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
	const std::int64_t earliest = t.position.v + std::llround(static_cast<double>(cfg.settle_margin.v) * t.sample_rate / 1000.0);

	std::int64_t loop_samples = 0;
	if (const auto* range = std::get_if<LoopRange>(&t.loop)) {
		loop_samples = range->end.v - range->start.v;
		w.start = {start_in_loop(earliest, *range, w.cell_hop)};
	} else {
		const double bar_s = t.ts_num * 240.0 / (t.ts_den * t.tempo_bpm);
		loop_samples = std::llround(cfg.fallback_bars * bar_s * t.sample_rate);
		w.start = {ceil_to_grid(earliest, w.cell_hop)};
	}
	w.length_samples = w.loops * loop_samples;
	return w;
}

} // namespace sp
