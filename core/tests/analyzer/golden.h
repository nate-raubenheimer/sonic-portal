// Shared by the stereo, bands, cells and window tests: test signals, pushing them in random blocks, and the loop over
// one section of the golden fixtures. The fixture format is in tools/dsp-oracle/export_golden.py.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include "sp/analyzer.h"

namespace golden {

// A test signal: fs in Hz and one float per sample per channel.
struct Stereo {
    double fs = 48000.0;
    std::vector<float> left, right;
};

// Blocks of 15 to 512 samples, the sizes REAPER delivered in spike #3.
inline sp::Analyzer analyze(const Stereo& s, unsigned seed = 1) {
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

// Gaussian noise with standard deviation 0.1 in each channel, from a generator seeded with `seed`.
inline Stereo noise(double fs, double seconds, unsigned seed) {
    Stereo s{fs, {}, {}};
    std::mt19937 rng(seed);
    std::normal_distribution<float> g(0.0f, 0.1f);
    for (auto i = static_cast<std::size_t>(fs * seconds); i > 0; --i) {
        s.left.push_back(g(rng));
        s.right.push_back(g(rng));
    }
    return s;
}

using nlohmann::json;

// One measurement's value: a number, a list of numbers, or nullopt where the oracle wrote null.
using Value = std::vector<std::optional<double>>;
// Measures one signal file as `measurement` describes, span included.
using Measure = std::function<Value(const Stereo& signal, const json& measurement)>;

// A JSON number, null or array as a Value.
inline Value value(const json& v) {
    Value out;
    for (const json& e : v.is_array() ? v : json::array({v})) {
        out.push_back(e.is_null() ? std::nullopt : std::optional<double>(e.get<double>()));
    }
    return out;
}

// Reads the interleaved float32 stereo file that `ref` names, as export_golden.py writes it.
inline Stereo load(const std::filesystem::path& dir, const json& ref, double rate) {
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

// Checks every entry of `section` the way export_golden.py's holds() does, for the kinds each, delta and spread:
// each checked quantity is within [lo, hi] of the reference, and every C++ value is within 0.01 of the oracle's.
// Prints one line per entry and returns the number of entries.
inline int check_section(const std::string& section, const Measure& measure) {
    const std::filesystem::path dir = SP_GOLDEN_DIR;
    if (!std::filesystem::exists(dir / "expected.json")) SKIP("no " << (dir / "expected.json").string());
    const json doc = json::parse(std::ifstream(dir / "expected.json"));
    int entries = 0;
    for (const json& e : doc["entries"]) {
        const std::string id = e["id"];
        if (id.substr(0, id.find('/')) != section) continue;
        INFO(id);
        double worst_oracle = 0, worst_ref = 0;
        std::vector<Value> got;
        std::string loaded;
        Stereo signal;
        for (const json& m : e["measurements"]) {
            REQUIRE(m["signals"].size() == 1);
            if (m["signals"][0]["file"] != loaded) {
                signal = load(dir, m["signals"][0], m["fs"]);
                loaded = m["signals"][0]["file"];
            }
            got.push_back(measure(signal, m));
            const Value oracle = value(m["oracle"]);
            REQUIRE(got.back().size() == oracle.size());
            for (std::size_t k = 0; k < oracle.size(); ++k) {
                REQUIRE(got.back()[k].has_value() == oracle[k].has_value());
                if (!oracle[k]) continue;
                INFO(m["metric"] << " element " << k << ": C++ " << *got.back()[k] << ", oracle " << *oracle[k]);
                CHECK(std::fabs(*got.back()[k] - *oracle[k]) <= 0.01);
                worst_oracle = std::max(worst_oracle, std::fabs(*got.back()[k] - *oracle[k]));
            }
        }
        const json& check = e["check"];
        std::vector<Value> quantities;
        if (check["kind"] == "each") {
            quantities = got;
        } else if (check["kind"] == "delta") {
            for (const json& pair : check["pairs"]) {
                const Value& a = got.at(pair[0].get<std::size_t>());
                const Value& b = got.at(pair[1].get<std::size_t>());
                REQUIRE(a.size() == b.size());
                Value d;
                for (std::size_t k = 0; k < a.size(); ++k) d.push_back(*b[k] - *a[k]);
                quantities.push_back(d);
            }
        } else {
            REQUIRE(check["kind"] == "spread");
            Value lo(got[0].size(), 1e300), hi(got[0].size(), -1e300);
            for (const Value& v : got) {
                REQUIRE(v.size() == lo.size());
                for (std::size_t k = 0; k < v.size(); ++k) {
                    lo[k] = std::min(*lo[k], *v[k]);
                    hi[k] = std::max(*hi[k], *v[k]);
                }
            }
            Value d;
            for (std::size_t k = 0; k < lo.size(); ++k) d.push_back(*hi[k] - *lo[k]);
            quantities.push_back(d);
        }
        std::vector<std::size_t> elements;
        if (check.contains("elements")) elements = check["elements"].get<std::vector<std::size_t>>();
        REQUIRE(quantities.size() == check["reference"].size());
        const double lo = check["lo"], hi = check["hi"];
        for (std::size_t i = 0; i < quantities.size(); ++i) {
            Value ref = value(check["reference"][i]);
            if (ref.size() == 1) ref.resize(quantities[i].size(), ref[0]);
            REQUIRE(ref.size() == quantities[i].size());
            for (std::size_t k = 0; k < ref.size(); ++k) {
                if (!elements.empty() && std::find(elements.begin(), elements.end(), k) == elements.end()) continue;
                REQUIRE(quantities[i][k].has_value() == ref[k].has_value());
                if (!ref[k]) continue;
                const double diff = *quantities[i][k] - *ref[k];
                INFO("quantity " << i << " element " << k << ": C++ " << *quantities[i][k] << ", reference " << *ref[k]);
                CHECK(diff >= lo);
                CHECK(diff <= hi);
                worst_ref = std::max(worst_ref, std::fabs(diff));
            }
        }
        std::printf("%-55s |C++ - oracle| <= %.2e   |C++ - %s| <= %.4f   tol %+.3f/%+.3f\n", id.c_str(), worst_oracle,
                    check["source"].get<std::string>().c_str(), worst_ref, lo, hi);
        ++entries;
    }
    return entries;
}

} // namespace golden
