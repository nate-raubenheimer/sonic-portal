// Bands, bands_db and tonal_db (sp/analyzer.h): FFT size per rate, sine levels, gain invariance, short input,
// block size, and the Bands golden rows. Added with P19, issue #29.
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

} // namespace

TEST_CASE("the FFT keeps bins near 2.9 Hz at every common rate") {
    CHECK(sp::analyzer_detail::Bands(8000.0).fft_size() == 2048);
    CHECK(sp::analyzer_detail::Bands(44100.0).fft_size() == 16384);
    CHECK(sp::analyzer_detail::Bands(48000.0).fft_size() == 16384);
    CHECK(sp::analyzer_detail::Bands(88200.0).fft_size() == 32768);
    CHECK(sp::analyzer_detail::Bands(96000.0).fft_size() == 32768);
    CHECK(sp::analyzer_detail::Bands(192000.0).fft_size() == 65536);
}

TEST_CASE("a 1 kHz sine at -12 dBFS reads -12 dB in the mid band and 0 dB tonal at every common rate") {
    for (double fs : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0}) {
        INFO("fs " << fs);
        const sp::Metrics m = golden::analyze(sine(fs, 1000.0, -12.0, 3.0)).metrics();
        CHECK_THAT(m.bands_db[static_cast<int>(sp::Band::Mid)], WithinAbs(-12.0, 0.01));
        CHECK_THAT(m.tonal_db[static_cast<int>(sp::Band::Mid)], WithinAbs(0.0, 0.01));
        CHECK(m.bands_db[static_cast<int>(sp::Band::Sub)] < -100.0);
    }
}

TEST_CASE("tonal_db changes by at most 0.01 dB after a -10 dB gain") {
    golden::Stereo s = golden::noise(48000.0, 4.0, 9);
    const sp::Metrics loud = golden::analyze(s).metrics();
    const auto gain = static_cast<float>(std::pow(10.0, -10.0 / 20.0));
    for (std::size_t i = 0; i < s.left.size(); ++i) {
        s.left[i] *= gain;
        s.right[i] *= gain;
    }
    const sp::Metrics quiet = golden::analyze(s).metrics();
    for (int b = 0; b < sp::kBands; ++b) {
        INFO("band " << sp::kBandNames[b]);
        CHECK_THAT(quiet.tonal_db[b], WithinAbs(loud.tonal_db[b], 0.01));
        CHECK_THAT(quiet.bands_db[b], WithinAbs(loud.bands_db[b] - 10.0, 0.01));
    }
}

TEST_CASE("audio shorter than one FFT frame reads -120 dB in every band") {
    const sp::Metrics m = golden::analyze(sine(48000.0, 1000.0, -12.0, 0.3)).metrics();
    for (int b = 0; b < sp::kBands; ++b) {
        CHECK(m.bands_db[b] == -120.0);
        CHECK(m.tonal_db[b] == -120.0);
    }
}

TEST_CASE("the block size does not change the band metrics") {
    const golden::Stereo s = golden::noise(48000.0, 3.0, 11);
    sp::Analyzer whole(s.fs);
    whole.push(s.left.data(), s.right.data(), s.left.size());
    const sp::Metrics expected = whole.metrics();
    for (unsigned seed : {1u, 2u, 3u}) {
        const sp::Metrics m = golden::analyze(s, seed).metrics();
        CHECK(m.bands_db == expected.bands_db);
        CHECK(m.tonal_db == expected.tonal_db);
    }
}

// Runs as analyzer.golden, after golden.export writes the fixtures (core/tests/analyzer/tests.cmake).
TEST_CASE("every Bands golden entry holds in C++", "[.golden]") {
    const int entries = golden::check_section("Bands", [](const golden::Stereo& s, const golden::json& m) {
        REQUIRE(m["span"].is_null());
        const sp::Metrics x = golden::analyze(s).metrics();
        const std::string metric = m["metric"];
        golden::Value v;
        if (metric == "band_db" && m["params"].contains("band")) {
            v.push_back(x.bands_db.at(m["params"]["band"].get<std::size_t>()));
        } else if (metric == "band_db") {
            v.assign(x.bands_db.begin(), x.bands_db.end());
        } else if (metric == "tonal_db") {
            v.assign(x.tonal_db.begin(), x.tonal_db.end());
        } else {
            REQUIRE(metric == "band_total_db");
            double total = 0;
            for (double db : x.bands_db) total += std::pow(10.0, db / 10.0);
            v.push_back(10.0 * std::log10(total));
        }
        return v;
    });
    CHECK(entries == 6);
}
