// bench-analyzer: analysis-thread CPU per second of 48 kHz stereo audio, pushed in random blocks of 15 to
// 512 samples. Times the full Analyzer and each of its parts, interleaved, 5 runs each, as thread CPU time.
// Exits 1 when the full Analyzer's median is above the limit (P20: 2% of one core).
//
// bench-analyzer masking: the hub's masking pass, masking_alerts() over 32 tracks' cells for an 8 s window,
// 21 runs, as thread CPU time. Exits 1 when the median is above 20 ms (P21), because the pass runs on the hub
// thread before each sp_measure reply.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <vector>
#include "sp/analyzer.h"
#include "sp/snapshot_builder.h"
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <time.h>
#endif

namespace {

constexpr double kRate = 48000.0;
constexpr double kSeconds = 60.0;
constexpr int kRuns = 5;
constexpr double kLimitPercent = 2.0;   // P20

double thread_cpu_seconds() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user);
    auto ticks = [](FILETIME t) { return (static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    return static_cast<double>(ticks(kernel) + ticks(user)) * 1e-7;
#else
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) * 1e-9;
#endif
}

struct Signal {
    std::vector<float> left, right;
    std::vector<std::size_t> blocks;
};

Signal make_signal() {
    Signal s;
    std::mt19937 rng(1);
    std::normal_distribution<float> g(0.0f, 0.1f);
    const auto n = static_cast<std::size_t>(kRate * kSeconds);
    for (std::size_t i = 0; i < n; ++i) {
        s.left.push_back(g(rng));
        s.right.push_back(g(rng));
    }
    std::uniform_int_distribution<std::size_t> block(15, 512);
    for (std::size_t done = 0; done < n;) {
        s.blocks.push_back(std::min(block(rng), n - done));
        done += s.blocks.back();
    }
    return s;
}

// Pushes the whole signal into a fresh meter and reads its result once, as the analysis thread does per window.
// Returns percent of one core. sink keeps the optimizer from dropping the read.
template <class Meter, class Read>
double run(const Signal& s, Meter meter, Read read, double& sink) {
    const double t0 = thread_cpu_seconds();
    std::size_t at = 0;
    for (std::size_t n : s.blocks) {
        meter.push(&s.left[at], &s.right[at], n);
        at += n;
    }
    sink += read(meter);
    return (thread_cpu_seconds() - t0) / kSeconds * 100.0;
}

struct Case {
    std::string name;
    std::function<double(const Signal&, double&)> run;
    std::vector<double> percent;
};

// 32 tracks, each with the 375 cell frames that start inside an 8 s window at 48 kHz (hop 1024). The powers are
// random, and each track sits 3 dB under the one before, so the loudest pairs raise alerts.
int bench_masking() {
    constexpr std::size_t kTracks = 32, kFrames = 384000 / 1024;
    constexpr int kMaskingRuns = 21;
    constexpr double kLimitMs = 20.0;
    std::mt19937 rng(1);
    std::exponential_distribution<float> power(1e4f);
    std::vector<sp::CellMatrix> cells;
    std::vector<sp::MaskingTrack> tracks;
    for (std::size_t i = 0; i < kTracks; ++i) {
        std::vector<float> data(kFrames * sp::kCells);
        const float level = std::pow(10.0f, -0.3f * static_cast<float>(i));
        for (float& p : data) p = level * power(rng);
        cells.push_back(*sp::CellMatrix::make(kFrames, std::move(data)));
    }
    for (std::size_t i = 0; i < kTracks; ++i) {
        char id[32];
        std::snprintf(id, sizeof id, "trk_%06zx", i + 1);
        tracks.push_back({*sp::TrackId::parse(id), &cells[i]});
    }
    std::vector<double> ms;
    std::size_t sink = 0;
    for (int r = 0; r < kMaskingRuns; ++r) {
        const double t0 = thread_cpu_seconds();
        sink += sp::masking_alerts(tracks).size();
        ms.push_back((thread_cpu_seconds() - t0) * 1e3);
    }
    std::sort(ms.begin(), ms.end());
    const double median = ms[kMaskingRuns / 2];
    std::printf("masking_alerts over %zu tracks x %zu frames (%zu pairs), %d runs, thread CPU time (sink %zu)\n", kTracks,
                kFrames, kTracks * (kTracks - 1) / 2, kMaskingRuns, sink);
    std::printf("median %.3f ms, min %.3f, max %.3f\n", median, ms.front(), ms.back());
    std::printf("%s: masking median %.3f ms against the %.0f ms limit\n", median > kLimitMs ? "FAIL" : "ok", median, kLimitMs);
    return median > kLimitMs ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "masking") == 0) return bench_masking();
    namespace d = sp::analyzer_detail;
    const Signal s = make_signal();
    std::vector<Case> cases{
        {"Analyzer", [](const Signal& sig, double& sink) {
             return run(sig, sp::Analyzer(kRate), [](const sp::Analyzer& a) {
                 return a.metrics().crest_factor_db + static_cast<double>(a.cells().data().back());
             }, sink);
         }, {}},
        {"Loudness", [](const Signal& sig, double& sink) {
             return run(sig, d::Loudness(kRate), [](const d::Loudness& l) { return l.integrated_lufs(); }, sink);
         }, {}},
        {"TruePeak", [](const Signal& sig, double& sink) {
             return run(sig, d::TruePeak{}, [](const d::TruePeak& t) { return static_cast<double>(t.peak()); }, sink);
         }, {}},
        {"Stereo", [](const Signal& sig, double& sink) {
             return run(sig, d::Stereo(kRate), [](const d::Stereo& st) { return st.width_db() + st.balance_db(); }, sink);
         }, {}},
        {"Bands", [](const Signal& sig, double& sink) {
             return run(sig, d::Bands(kRate), [](const d::Bands& b) { return b.tonal_db()[0]; }, sink);
         }, {}},
        {"Cells", [](const Signal& sig, double& sink) {
             return run(sig, d::Spectrum(kRate, d::fft_points(kRate, 4096), d::cell_edges_hz(), sp::kWholeInput),
                        [](const d::Spectrum& c) { return c.rows().back(); }, sink);
         }, {}},
    };
    double sink = 0;
    for (int r = 0; r < kRuns; ++r) {
        for (Case& c : cases) c.percent.push_back(c.run(s, sink));
    }
    std::printf("%.0f s of 48 kHz stereo noise in %zu blocks of 15 to 512, %d runs each, interleaved (sink %.3f)\n",
                kSeconds, s.blocks.size(), kRuns, sink);
    std::printf("%-10s %10s %10s %10s   %% of one core, thread CPU time\n", "", "median", "min", "max");
    for (Case& c : cases) {
        std::sort(c.percent.begin(), c.percent.end());
        std::printf("%-10s %10.4f %10.4f %10.4f\n", c.name.c_str(), c.percent[kRuns / 2], c.percent.front(), c.percent.back());
    }
    const double median = cases[0].percent[kRuns / 2];
    std::printf("%s: Analyzer median %.4f%% against the %.1f%% limit\n", median > kLimitPercent ? "FAIL" : "ok", median,
                kLimitPercent);
    return median > kLimitPercent ? 1 : 0;
}
