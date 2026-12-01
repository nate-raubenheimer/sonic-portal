// The masking cells (cell_edges_hz and Analyzer::cells in sp/analyzer.h): where a sine lands, empty cells, the
// cell FFT size per rate, and the frame grid of a window. Added with P20, issue #30.
#include <cmath>
#include <numbers>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "golden.h"

using Catch::Matchers::WithinAbs;

namespace {

golden::Stereo sine(double fs, double hz, double peak_db, double seconds) {
    golden::Stereo s{fs, {}, {}};
    const double amp = std::pow(10.0, peak_db / 20.0);
    for (auto i = static_cast<std::size_t>(fs * seconds); i > 0; --i) {
        const double t = static_cast<double>(s.left.size()) / fs;
        const auto x = static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * hz * t));
        s.left.push_back(x);
        s.right.push_back(x);
    }
    return s;
}

// The spike's cells: band b split into n log-spaced parts, n = 5, 6, 3, 6, 3, 3, 4.
struct Cell {
    double lo, hi;
};
std::vector<Cell> expected_cells() {
    constexpr std::array<std::array<double, 2>, sp::kBands> bands{
        {{20, 60}, {60, 250}, {250, 500}, {500, 2000}, {2000, 4000}, {4000, 8000}, {8000, 20000}}};
    constexpr std::array<int, sp::kBands> per_band{5, 6, 3, 6, 3, 3, 4};
    std::vector<Cell> cells;
    for (int b = 0; b < sp::kBands; ++b) {
        const double step = std::pow(bands[b][1] / bands[b][0], 1.0 / per_band[b]);
        for (int i = 0; i < per_band[b]; ++i) cells.push_back({bands[b][0] * std::pow(step, i), bands[b][0] * std::pow(step, i + 1)});
    }
    return cells;
}

// Mean over frames of one cell, and of the whole row.
std::pair<double, double> cell_and_row_power(const sp::CellMatrix& m, int cell) {
    double c = 0, row = 0;
    for (std::size_t f = 0; f < m.frames(); ++f) {
        c += m.data()[f * sp::kCells + cell];
        for (int k = 0; k < sp::kCells; ++k) row += m.data()[f * sp::kCells + k];
    }
    return {c / static_cast<double>(m.frames()), row / static_cast<double>(m.frames())};
}

} // namespace

TEST_CASE("a sine at the centre of a cell puts its power in that cell, and a row sums to the mean square") {
    const std::vector<Cell> cells = expected_cells();
    REQUIRE(cells.size() == sp::kCells);
    const double ms = 0.5 * std::pow(10.0, -12.0 / 10.0);    // -12 dBFS sine, either channel
    const double bin = 48000.0 / 4096.0;
    int tested = 0;
    for (int k = 0; k < sp::kCells; ++k) {
        // The Hann main lobe is 4 bins wide, so a narrower cell cannot hold all of a sine.
        if (cells[k].hi - cells[k].lo < 6 * bin) continue;
        INFO("cell " << k << " " << cells[k].lo << " to " << cells[k].hi << " Hz");
        const double hz = std::sqrt(cells[k].lo * cells[k].hi);
        const sp::CellMatrix m = golden::analyze(sine(48000.0, hz, -12.0, 1.0)).cells();
        const auto [in_cell, row] = cell_and_row_power(m, k);
        CHECK_THAT(10.0 * std::log10(row / ms), WithinAbs(0.0, 0.01));
        CHECK(in_cell / row > 0.999);
        ++tested;
    }
    CHECK(tested == 18);
}

TEST_CASE("a cell narrower than a bin holds nothing, and the band's bins all land in its other cells") {
    // At 11.7 Hz bins, sub cell 1 (24.9 to 31.0 Hz) holds no bin centre.
    const sp::CellMatrix m = golden::analyze(golden::noise(48000.0, 1.0, 3)).cells();
    for (std::size_t f = 0; f < m.frames(); ++f) CHECK(m.data()[f * sp::kCells + 1] == 0.0f);
}

TEST_CASE("the cell FFT keeps 85 ms frames, and a sine lands in the same cell at every common rate") {
    const std::vector<Cell> cells = expected_cells();
    int cell = 0;
    while (!(cells[cell].lo <= 1100.0 && 1100.0 < cells[cell].hi)) ++cell;
    const double hz = std::sqrt(cells[cell].lo * cells[cell].hi);
    for (double fs : {44100.0, 48000.0, 96000.0, 192000.0}) {
        INFO("fs " << fs);
        const sp::Analyzer a = golden::analyze(sine(fs, hz, -12.0, 1.0));
        CHECK(a.cell_fft_size() == (fs < 50000.0 ? 4096u : fs < 100000.0 ? 8192u : 16384u));
        const auto [in_cell, row] = cell_and_row_power(a.cells(), cell);
        CHECK(in_cell / row > 0.999);
    }
}

TEST_CASE("a window of whole hops holds one cell frame per hop, on the grid from its first sample") {
    const golden::Stereo s = golden::noise(48000.0, 3.0, 8);
    sp::Analyzer a(48000.0, 100 * 1024);
    for (std::size_t i = 0; i < s.left.size(); i += 256) a.push(&s.left[i], &s.right[i], std::min<std::size_t>(256, s.left.size() - i));
    REQUIRE(a.settled());
    const sp::CellMatrix windowed = a.cells();
    CHECK(windowed.frames() == 100);
    // The same frames as a whole-input Analyzer's first 100.
    const sp::CellMatrix whole = golden::analyze(s).cells();
    REQUIRE(whole.frames() > 100);
    for (std::size_t i = 0; i < windowed.data().size(); ++i) CHECK(windowed.data()[i] == whole.data()[i]);
}
