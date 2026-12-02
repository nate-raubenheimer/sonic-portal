// Implements cell_edges_hz and Analyzer::cells from sp/analyzer.h: the 30 masking cells of spike #5
// (docs/spikes/05-telemetry-dsp.md, Masking).
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>
#include "sp/analyzer.h"

namespace sp {
namespace analyzer_detail {
namespace {

// round(3 log2(hi/lo)) per band, as fine_edges in tools/dsp-oracle/dsp.py.
constexpr std::array<int, kBands> kCellsPerBand{5, 6, 3, 6, 3, 3, 4};
static_assert([] {
    int n = 0;
    for (int c : kCellsPerBand) n += c;
    return n;
}() == kCells);

} // namespace

std::vector<std::pair<double, double>> cell_edges_hz() {
    std::vector<std::pair<double, double>> edges;
    for (int b = 0; b < kBands; ++b) {
        const auto [lo, hi] = kBandEdgesHz[b];
        const int n = kCellsPerBand[b];
        auto edge = [&](int i) { return lo * std::pow(hi / lo, static_cast<double>(i) / static_cast<double>(n)); };
        for (int i = 0; i < n; ++i) edges.emplace_back(edge(i), edge(i + 1));
    }
    return edges;
}

} // namespace analyzer_detail

CellMatrix Analyzer::cells() const {
    const std::vector<double>& rows = cells_.rows();
    // cells_ has one group per cell_edges_hz() entry, kCells in all, so make() cannot fail.
    // CellMatrix stores float. The cast is explicit because MSVC's C4244 is an error under /WX.
    std::vector<float> values(rows.size());
    std::ranges::transform(rows, values.begin(), [](double v) { return static_cast<float>(v); });
    return *CellMatrix::make(cells_.frames(), std::move(values));
}

} // namespace sp
