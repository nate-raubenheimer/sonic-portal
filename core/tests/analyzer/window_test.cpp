// The Analyzer's streaming window: block-size independence, a start offset inside a block through
// rt::SampleRing, settling and reset, whole input, and the Averaging golden rows. Added with P20, issue #30.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <catch2/catch_test_macros.hpp>
#include "golden.h"
#include "sp/rt.h"

namespace {

constexpr double kRate = 48000.0;

// Pushes samples [begin, end) of s in blocks of 15 to 512, or in blocks of `fixed` when it is not 0.
void feed(sp::Analyzer& a, const golden::Stereo& s, std::size_t begin, std::size_t end, unsigned seed,
          std::size_t fixed = 0) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<std::size_t> block(15, 512);
    for (std::size_t i = begin; i < end;) {
        const std::size_t n = std::min(fixed ? fixed : block(rng), end - i);
        a.push(&s.left[i], &s.right[i], n);
        i += n;
    }
}

// Within 1e-6 relative, the P20 bar.
bool close(double a, double b) { return std::fabs(a - b) <= 1e-6 * std::max(std::fabs(a), std::fabs(b)); }

void require_same(const sp::Analyzer& a, const sp::Analyzer& b) {
    const sp::Metrics x = a.metrics(), y = b.metrics();
    CHECK(close(x.lufs, y.lufs));
    CHECK(close(x.true_peak_db, y.true_peak_db));
    CHECK(close(x.crest_factor_db, y.crest_factor_db));
    REQUIRE(x.phase_correlation.has_value() == y.phase_correlation.has_value());
    if (x.phase_correlation) CHECK(close(*x.phase_correlation, *y.phase_correlation));
    CHECK(close(x.stereo_width_db, y.stereo_width_db));
    CHECK(close(x.balance_db, y.balance_db));
    for (int band = 0; band < sp::kBands; ++band) {
        CHECK(close(x.bands_db[band], y.bands_db[band]));
        CHECK(close(x.tonal_db[band], y.tonal_db[band]));
    }
    const sp::CellMatrix p = a.cells(), q = b.cells();
    REQUIRE(p.frames() == q.frames());
    for (std::size_t i = 0; i < p.data().size(); ++i) {
        INFO("cell value " << i);
        CHECK(close(p.data()[i], q.data()[i]));
    }
}

// 2 s of quiet noise, then a 1 kHz sine at -6 dBFS for the rest: the window sees which part it covers.
golden::Stereo step_signal(double seconds) {
    golden::Stereo s = golden::noise(kRate, seconds, 4);
    for (std::size_t i = 0; i < s.left.size(); ++i) {
        if (static_cast<double>(i) < 2.0 * kRate) {
            s.left[i] *= 0.1f;
            s.right[i] *= 0.1f;
        } else {
            const auto x = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / kRate));
            s.left[i] += x;
            s.right[i] += x;
        }
    }
    return s;
}

} // namespace

TEST_CASE("fixed 512-sample blocks and random blocks of 15 to 512 give the same metrics and cells") {
    const golden::Stereo s = golden::noise(kRate, 10.0, 21);
    const std::size_t window = 8 * 48000;
    sp::Analyzer fixed(kRate, window);
    feed(fixed, s, 0, s.left.size(), 1, 512);
    for (unsigned seed : {1u, 2u, 3u}) {
        sp::Analyzer random(kRate, window);
        feed(random, s, 0, s.left.size(), seed);
        require_same(fixed, random);
    }
}

TEST_CASE("a window that starts 37 samples into a block reads as the signal trimmed by those samples") {
    // The audio thread copies a block into the SampleRing from the window's start offset on (P05), and the
    // analysis thread resets its Analyzer on the record that carries that offset. Before it, the Analyzer holds
    // a previous window of different audio.
    const golden::Stereo s = step_signal(12.0);
    const std::size_t window = 4 * 48000;
    std::vector<std::uint32_t> blocks;
    std::mt19937 rng(5);
    std::uniform_int_distribution<std::uint32_t> size(15, 512);
    std::size_t start = 0;
    for (std::size_t at = 0; at < s.left.size(); at += blocks.back()) {
        // The block that crosses 3 s holds the new window's first sample at offset 37.
        const bool crosses = start == 0 && at + 512 > 3 * 48000;
        blocks.push_back(crosses ? 300 : std::min<std::uint32_t>(size(rng), static_cast<std::uint32_t>(s.left.size() - at)));
        if (crosses) start = at + 37;
    }
    REQUIRE(start > 0);

    sp::rt::SampleRing ring;
    ring.prepare(4096);
    std::vector<float> left(512), right(512);
    sp::Analyzer streamed(kRate, window);
    std::size_t at = 0;
    for (std::uint32_t n : blocks) {
        sp::rt::BlockMeta meta{.timeline_start = static_cast<std::int64_t>(at), .num_samples = n, .epoch = 1};
        std::uint32_t first = 0;
        if (at < start && start < at + n) {
            meta.epoch = 2;
            meta.epoch_start_offset = first = static_cast<std::uint32_t>(start - at);
        } else if (at >= start) {
            meta.epoch = 2;
        }
        REQUIRE(ring.push(meta, s.left.data() + at, s.right.data() + at, first, n - first));
        sp::rt::BlockMeta got{};
        const std::optional<std::uint32_t> count = ring.pop(got, left, right);
        REQUIRE(count == n - first);
        if (got.epoch_start_offset != sp::rt::kNoEpochStart) streamed.reset(window);
        streamed.push(left.data(), right.data(), *count);
        at += n;
    }
    REQUIRE(streamed.settled());

    sp::Analyzer trimmed(kRate, window);
    feed(trimmed, s, start, s.left.size(), 9);
    require_same(streamed, trimmed);
    CHECK(trimmed.metrics().bands_db[static_cast<int>(sp::Band::Mid)] > -6.5);
}

TEST_CASE("the window settles after its length plus one band frame, and later samples change nothing") {
    const golden::Stereo s = step_signal(10.0);
    const std::size_t window = 2 * 48000;
    sp::Analyzer a(kRate, window);
    const std::size_t frame = 16384;
    feed(a, s, 0, window + frame - 1, 1);
    CHECK_FALSE(a.settled());
    feed(a, s, window + frame - 1, window + frame, 1);
    CHECK(a.settled());
    const sp::Metrics at_settle = a.metrics();
    const sp::CellMatrix cells_at_settle = a.cells();
    CHECK(cells_at_settle.frames() == (window + 1023) / 1024);

    feed(a, s, window + frame, s.left.size(), 2);
    const sp::Metrics later = a.metrics();
    CHECK(later.lufs == at_settle.lufs);
    CHECK(later.true_peak_db == at_settle.true_peak_db);
    CHECK(later.stereo_width_db == at_settle.stereo_width_db);
    CHECK(later.bands_db == at_settle.bands_db);
    CHECK(a.cells().data() == cells_at_settle.data());

    // Loudness, true peak and stereo take exactly the window's samples, not the extra frame.
    sp::Analyzer only_window(kRate);
    feed(only_window, s, 0, window, 3);
    CHECK(close(later.lufs, only_window.metrics().lufs));
    CHECK(later.true_peak_db == only_window.metrics().true_peak_db);
    CHECK(close(later.stereo_width_db, only_window.metrics().stereo_width_db));

    a.reset(window);
    CHECK_FALSE(a.settled());
    CHECK(a.cells().frames() == 0);
    CHECK(a.metrics().lufs == -120.0);
}

TEST_CASE("a whole-input Analyzer never settles and keeps every complete frame") {
    const golden::Stereo s = golden::noise(kRate, 3.0, 2);
    sp::Analyzer a(kRate);
    feed(a, s, 0, s.left.size(), 1);
    CHECK_FALSE(a.settled());
    CHECK(a.cells().frames() == 1 + (s.left.size() - 4096) / 1024);
}

namespace {

// The oracle's band_db_window: frames on the grid that starts at sample 0, hop N/4, whose centre lies in
// [start, end). That is a window opened on the first such frame's start, as long as the frames that start in it.
golden::Value band_db_window(const golden::Stereo& s, std::size_t n_fft, double start, double end) {
    const std::size_t hop = n_fft / 4;
    const double half = static_cast<double>(n_fft / 2);
    const auto first = static_cast<std::size_t>(std::max(0.0, std::ceil((start - half) / static_cast<double>(hop)))) * hop;
    const auto window = static_cast<std::size_t>(std::ceil(end - half - static_cast<double>(first)));
    sp::Analyzer a(s.fs, window);
    const std::size_t stop = std::min(s.left.size(), first + window + 16384);
    feed(a, s, first, stop, 1);
    REQUIRE(a.settled() == (stop == first + window + 16384));
    if (n_fft == 16384) {
        const sp::BandArray<double> db = a.metrics().bands_db;
        return {db.begin(), db.end()};
    }
    // N = 4096 is the cell FFT, and each band's cells hold exactly its bins.
    REQUIRE(n_fft == a.cell_fft_size());
    const sp::CellMatrix cells = a.cells();
    constexpr std::array<int, sp::kBands> per_band{5, 6, 3, 6, 3, 3, 4};
    golden::Value db;
    int cell = 0;
    for (int b = 0; b < sp::kBands; ++b) {
        double sum = 0;
        for (std::size_t f = 0; f < cells.frames(); ++f) {
            for (int c = cell; c < cell + per_band[b]; ++c) sum += cells.data()[f * sp::kCells + c];
        }
        cell += per_band[b];
        db.push_back(10.0 * std::log10(2.0 * sum / static_cast<double>(cells.frames())));
    }
    return db;
}

} // namespace

// Runs as analyzer.golden, after golden.export writes the fixtures (core/tests/analyzer/tests.cmake). The
// Averaging section holds the power-mean, window and settling rows of results.txt.
TEST_CASE("every Averaging golden entry holds in C++", "[.golden]") {
    const int entries = golden::check_section("Averaging", [](const golden::Stereo& s, const golden::json& m) {
        const std::string metric = m["metric"];
        if (metric == "integrated_lufs") {
            // A window as long as the span, opened on its first sample and fed past its end.
            const auto begin = m["span"][0].get<std::size_t>(), end = m["span"][1].get<std::size_t>();
            sp::Analyzer a(s.fs, end - begin);
            feed(a, s, begin, std::min(s.left.size(), end + 16384), 1);
            return golden::Value{a.metrics().lufs};
        }
        REQUIRE(metric == "band_db_window");
        REQUIRE(m["span"].is_null());
        const golden::json& p = m["params"];
        return band_db_window(s, p["n_fft"], p["start"], p["end"]);
    });
    CHECK(entries == 7);
}
