// Phase correlation, stereo width and balance through sp::Analyzer: hard pan, K-weighted balance, silence,
// block size, and the Stereo golden rows. Added with P19, issue #29.
#include <cmath>
#include <numbers>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "golden.h"

using Catch::Matchers::WithinAbs;

namespace {

golden::Stereo hard_left(double seconds) {
    golden::Stereo s = golden::noise(48000.0, seconds, 3);
    std::fill(s.right.begin(), s.right.end(), 0.0f);
    return s;
}

} // namespace

TEST_CASE("a hard-left source reads correlation nullopt, width 0 dB and balance -60 dB") {
    const sp::Metrics m = golden::analyze(hard_left(2.0)).metrics();
    CHECK_FALSE(m.phase_correlation.has_value());
    CHECK_THAT(m.stereo_width_db, WithinAbs(0.0, 1e-9));
    CHECK(m.balance_db == -60.0);
}

// The golden signals have the same spectrum in both channels, so only this case shows the K-weighting.
// Reference: tools/dsp-oracle balance_db on the same signal reads 4.946726 dB.
TEST_CASE("balance is K-weighted: 100 Hz left and 3 kHz right at equal level read +4.95 dB") {
    golden::Stereo s{48000.0, {}, {}};
    const double amp = std::pow(10.0, -12.0 / 20.0);
    for (std::size_t i = 0; i < 96000; ++i) {
        const double t = static_cast<double>(i) / s.fs;
        s.left.push_back(static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * 100.0 * t)));
        s.right.push_back(static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * 3000.0 * t)));
    }
    const sp::Metrics m = golden::analyze(s).metrics();
    CHECK_THAT(m.balance_db, WithinAbs(4.946726, 0.01));
    CHECK_THAT(m.stereo_width_db, WithinAbs(0.0, 0.01));
    REQUIRE(m.phase_correlation.has_value());
    CHECK_THAT(*m.phase_correlation, WithinAbs(0.0, 0.001));
}

TEST_CASE("silence reads correlation nullopt, width 0 dB and balance 0 dB") {
    const golden::Stereo s{48000.0, std::vector<float>(48000), std::vector<float>(48000)};
    const sp::Metrics m = golden::analyze(s).metrics();
    CHECK_FALSE(m.phase_correlation.has_value());
    CHECK(m.stereo_width_db == 0.0);
    CHECK(m.balance_db == 0.0);
}

TEST_CASE("the block size does not change the stereo metrics") {
    golden::Stereo s = golden::noise(48000.0, 3.0, 5);
    for (std::size_t i = 0; i < s.left.size(); ++i) s.right[i] = 0.5f * s.left[i] + 0.3f * s.right[i];
    sp::Analyzer whole(s.fs);
    whole.push(s.left.data(), s.right.data(), s.left.size());
    const sp::Metrics expected = whole.metrics();
    REQUIRE(expected.phase_correlation.has_value());
    for (unsigned seed : {1u, 2u, 3u}) {
        const sp::Metrics m = golden::analyze(s, seed).metrics();
        CHECK(m.phase_correlation == expected.phase_correlation);
        CHECK(m.stereo_width_db == expected.stereo_width_db);
        CHECK(m.balance_db == expected.balance_db);
    }
}

// Runs as analyzer.golden, after golden.export writes the fixtures (core/tests/analyzer/tests.cmake).
TEST_CASE("every Stereo golden entry holds in C++", "[.golden]") {
    const int entries = golden::check_section("Stereo", [](const golden::Stereo& s, const golden::json& m) {
        REQUIRE(m["span"].is_null());
        const sp::Metrics x = golden::analyze(s).metrics();
        const std::string metric = m["metric"];
        if (metric == "phase_correlation") return golden::Value{x.phase_correlation};
        if (metric == "stereo_width_db") return golden::Value{x.stereo_width_db};
        REQUIRE(metric == "balance_db");
        return golden::Value{x.balance_db};
    });
    CHECK(entries == 19);
}
