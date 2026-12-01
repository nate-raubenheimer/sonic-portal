// Integrated loudness, true peak, crest and short-term loudness through sp::Analyzer: block size, silence,
// short input, EBU 3341 case 1 per rate, and the LUFS, TruePeak and Crest golden rows. Added with P18, issue #28.
// It predates golden.h and keeps its own copies of the helpers there.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <random>
#include <string>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <nlohmann/json.hpp>
#include "sp/analyzer.h"

using Catch::Matchers::WithinAbs;

namespace {

struct Stereo {
    double fs = 48000.0;
    std::vector<float> left, right;
};

// Blocks of 15 to 512 samples, the sizes REAPER delivered in spike #3.
sp::Analyzer analyze(const Stereo& s, unsigned seed = 1) {
    sp::Analyzer a(s.fs);
    std::mt19937 rng(seed);
    std::uniform_int_distribution<std::size_t> block(15, 512);
    for (std::size_t i = 0; i < s.left.size();) {
        const std::size_t n = std::min(block(rng), s.left.size() - i);
        a.push(&s.left[i], &s.right[i], n);
        i += n;
    }
    return a;
}

Stereo sine(double fs, double hz, double peak_db, double seconds) {
    Stereo s{fs, {}, {}};
    const auto n = static_cast<std::size_t>(fs * seconds);
    const double amp = std::pow(10.0, peak_db / 20.0);
    for (std::size_t i = 0; i < n; ++i) {
        const auto x = static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / fs));
        s.left.push_back(x);
        s.right.push_back(x);
    }
    return s;
}

Stereo noise(double seconds) {
    Stereo s{48000.0, {}, {}};
    std::mt19937 rng(7);
    std::normal_distribution<float> g(0.0f, 0.1f);
    for (auto i = static_cast<std::size_t>(s.fs * seconds); i > 0; --i) {
        s.left.push_back(g(rng));
        s.right.push_back(g(rng));
    }
    return s;
}

} // namespace

TEST_CASE("the block size does not change any result") {
    const Stereo s = noise(5.0);
    sp::Analyzer whole(s.fs);
    whole.push(s.left.data(), s.right.data(), s.left.size());
    const sp::Metrics expected = whole.metrics();
    const std::vector<double> expected_st = whole.short_term_lufs();
    for (unsigned seed : {1u, 2u, 3u}) {
        const sp::Analyzer a = analyze(s, seed);
        const sp::Metrics m = a.metrics();
        CHECK_THAT(m.lufs, WithinAbs(expected.lufs, 1e-9));
        CHECK(m.true_peak_db == expected.true_peak_db);
        CHECK_THAT(m.crest_factor_db, WithinAbs(expected.crest_factor_db, 1e-9));
        const std::vector<double> st = a.short_term_lufs();
        REQUIRE(st.size() == expected_st.size());
        for (std::size_t i = 0; i < st.size(); ++i) CHECK_THAT(st[i], WithinAbs(expected_st[i], 1e-9));
    }
}

TEST_CASE("silence reads -120 LUFS and -120 dBTP") {
    Stereo s{48000.0, std::vector<float>(48000 * 2), std::vector<float>(48000 * 2)};
    const sp::Metrics m = analyze(s).metrics();
    CHECK(m.lufs == -120.0);
    CHECK(m.true_peak_db == -120.0);
    CHECK(m.crest_factor_db == 0.0);
}

TEST_CASE("audio shorter than one 400 ms block has a true peak but no loudness") {
    const sp::Metrics m = analyze(sine(48000.0, 1000.0, -6.0, 0.3)).metrics();
    CHECK(m.lufs == -120.0);
    CHECK_THAT(m.true_peak_db, WithinAbs(-6.0, 0.05));
    CHECK(m.crest_factor_db == 0.0);
}

// EBU 3341 case 1 at the common host rates. The K-weighting is designed per rate, and the true-peak taps are
// shared by all rates, so this checks both away from the 48 kHz golden signals.
TEST_CASE("a 1 kHz sine at -23 dBFS reads -23 LUFS, -23 dBTP and 3.01 dB crest at every common rate") {
    for (double fs : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0}) {
        INFO("fs " << fs);
        const sp::Analyzer a = analyze(sine(fs, 1000.0, -23.0, 10.0));
        const sp::Metrics m = a.metrics();
        CHECK_THAT(m.lufs, WithinAbs(-23.0, 0.1));
        CHECK_THAT(m.true_peak_db, WithinAbs(-23.0, 0.05));
        CHECK_THAT(m.crest_factor_db, WithinAbs(3.01, 0.05));
        const std::vector<double> st = a.short_term_lufs();
        CHECK(st.size() == 71);   // one per 100 ms step from 3 s to 10 s
        CHECK_THAT(st.back(), WithinAbs(-23.0, 0.1));
    }
}

namespace {

using nlohmann::json;

Stereo load(const std::filesystem::path& dir, const json& ref, double rate) {
    REQUIRE(ref["channels"] == 2);
    const std::size_t frames = ref["frames"];
    std::vector<float> interleaved(frames * 2);
    std::ifstream in(dir / ref["file"].get<std::string>(), std::ios::binary);
    in.read(reinterpret_cast<char*>(interleaved.data()), static_cast<std::streamsize>(interleaved.size() * sizeof(float)));
    REQUIRE(in.gcount() == static_cast<std::streamsize>(interleaved.size() * sizeof(float)));
    Stereo s{rate, std::vector<float>(frames), std::vector<float>(frames)};
    for (std::size_t i = 0; i < frames; ++i) {
        s.left[i] = interleaved[2 * i];
        s.right[i] = interleaved[2 * i + 1];
    }
    return s;
}

// What the oracle's METRICS[metric] returns, measured by the C++ Analyzer. See tools/dsp-oracle/export_golden.py.
std::vector<double> measure(const std::filesystem::path& dir, const json& m) {
    REQUIRE(m["signals"].size() == 1);
    REQUIRE(m["span"].is_null());
    const sp::Analyzer a = analyze(load(dir, m["signals"][0], m["fs"]));
    const std::string metric = m["metric"];
    if (metric == "integrated_lufs") return {a.metrics().lufs};
    if (metric == "true_peak_db") return {a.metrics().true_peak_db};
    if (metric == "crest_factor_db") return {a.metrics().crest_factor_db};
    const std::vector<double> series = a.short_term_lufs();
    REQUIRE(!series.empty());
    if (metric == "short_term_lufs") return {series.back()};
    REQUIRE(metric == "short_term_series");
    if (!m["params"].contains("t_end_s")) return series;
    std::vector<double> picked;
    for (double t : m["params"]["t_end_s"]) picked.push_back(series.at(static_cast<std::size_t>(std::lround((t - 3.0) * 10.0))));
    return picked;
}

std::vector<double> numbers(const json& v) {
    return v.is_array() ? v.get<std::vector<double>>() : std::vector<double>{v.get<double>()};
}

} // namespace

// Runs as analyzer.golden, after golden.export writes the fixtures (core/tests/analyzer/tests.cmake).
TEST_CASE("every LUFS, TruePeak and Crest golden entry holds in C++", "[.golden]") {
    const std::filesystem::path dir = SP_GOLDEN_DIR;
    if (!std::filesystem::exists(dir / "expected.json")) SKIP("no " << (dir / "expected.json").string());
    const json doc = json::parse(std::ifstream(dir / "expected.json"));
    int entries = 0;
    for (const json& e : doc["entries"]) {
        const std::string id = e["id"];
        const std::string section = id.substr(0, id.find('/'));
        if (section != "LUFS" && section != "TruePeak" && section != "Crest") continue;
        INFO(id);
        const json& check = e["check"];
        REQUIRE(check["kind"] == "each");
        REQUIRE(e["measurements"].size() == check["reference"].size());
        const double lo = check["lo"], hi = check["hi"];
        double worst_oracle = 0, worst_ref = 0;
        for (std::size_t i = 0; i < e["measurements"].size(); ++i) {
            const json& m = e["measurements"][i];
            const std::vector<double> got = measure(dir, m);
            const std::vector<double> oracle = numbers(m["oracle"]);
            std::vector<double> ref = numbers(check["reference"][i]);
            if (ref.size() == 1) ref.resize(got.size(), ref[0]);
            REQUIRE(got.size() == oracle.size());
            REQUIRE(got.size() == ref.size());
            for (std::size_t k = 0; k < got.size(); ++k) {
                INFO("element " << k << ": C++ " << got[k] << ", oracle " << oracle[k] << ", reference " << ref[k]);
                CHECK(std::fabs(got[k] - oracle[k]) <= 0.01);
                CHECK(got[k] - ref[k] >= lo);
                CHECK(got[k] - ref[k] <= hi);
                worst_oracle = std::max(worst_oracle, std::fabs(got[k] - oracle[k]));
                worst_ref = std::max(worst_ref, std::fabs(got[k] - ref[k]));
            }
        }
        std::printf("%-55s |C++ - oracle| <= %.2e   |C++ - %s| <= %.3f   tol %+.2f/%+.2f\n", id.c_str(), worst_oracle,
                    check["source"].get<std::string>().c_str(), worst_ref, lo, hi);
        ++entries;
    }
    CHECK(entries == 27);
}
