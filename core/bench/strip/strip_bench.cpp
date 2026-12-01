// Times StripProcessor::process on 64-sample stereo blocks at 48 kHz with every ramp active: level,
// pan, width and all 15 EQ parameters move on every block. Exits 1 if the mean exceeds 2.5 us
// (plan P06, issue #16: the whole track plugin must stay under 4 us), or if any block ends with no
// ramp active.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>
#include "sp/strip.h"

int main() {
    constexpr std::uint32_t kBlock = 64, kWarmup = 1000, kTimed = 20000;
    constexpr double kCeilingUs = 2.5;
    using Clock = std::chrono::steady_clock;

    sp::rt::RtParams a, b;
    a.eq = {{{100, -3, 0.71f}, {400, 3, 1}, {1000, -3, 2}, {3000, 3, 1}, {8000, -3, 0.71f}}};
    b.level_gain = 0.7f;
    b.pan = 0.4f;
    b.side_gain = 1.5f;
    b.eq = {{{126, 3, 1.06f}, {317, -3, 1.5f}, {1260, 3, 3}, {2380, -3, 1.5f}, {10080, 3, 1.06f}}};
    // Each retarget restarts every ramp. Targets flip every 256 blocks and a ramp lasts 512 blocks,
    // so no ramp ever finishes.
    a.ramp_samples = b.ramp_samples = 512 * kBlock;

    std::mt19937 rng(1);
    std::uniform_real_distribution<float> u(-0.5f, 0.5f);
    std::vector<float> noise(2 * 48000);
    for (float& v : noise) v = u(rng);

    sp::StripProcessor strip;
    strip.prepare(48000.0);
    strip.reset(a);
    std::vector<double> us;
    us.reserve(kTimed);
    float left[kBlock], right[kBlock];
    double checksum = 0;
    std::uint32_t idle_blocks = 0;
    std::size_t pos = 0;

    for (std::uint32_t i = 0; i < kWarmup + kTimed; ++i) {
        const auto& p = (i / 256) % 2 ? a : b;
        for (std::uint32_t k = 0; k < kBlock; ++k) {
            left[k] = noise[pos];
            right[k] = noise[pos + 1];
            pos = (pos + 2) % noise.size();
        }
        const auto t0 = Clock::now();
        strip.process(p, left, right, kBlock);
        const auto t1 = Clock::now();
        checksum += left[kBlock - 1] + right[0];
        if (!strip.ramp_active()) ++idle_blocks;
        if (i >= kWarmup) us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
    }

    // The cost of the two clock reads alone, reported so it can be subtracted by eye.
    std::vector<double> overhead;
    for (std::uint32_t i = 0; i < kTimed; ++i) {
        const auto t0 = Clock::now();
        const auto t1 = Clock::now();
        overhead.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
    }

    auto pct = [](std::vector<double> v, double q) {
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, std::size_t(q * double(v.size())))];
    };
    double mean = 0;
    for (double v : us) mean += v;
    mean /= double(us.size());
    double clock_mean = 0;
    for (double v : overhead) clock_mean += v;
    clock_mean /= double(overhead.size());

    std::printf("strip, 48 kHz, %u-sample stereo blocks, every ramp active, %u timed blocks after %u warm-up\n",
                kBlock, kTimed, kWarmup);
    std::printf("us/block  mean %.3f  p50 %.3f  p99 %.3f  p99.9 %.3f  max %.3f\n", mean, pct(us, 0.5),
                pct(us, 0.99), pct(us, 0.999), *std::max_element(us.begin(), us.end()));
    std::printf("clock read pair  mean %.3f us\n", clock_mean);
    std::printf("blocks with no ramp active: %u (must be 0)  checksum %.6g\n", idle_blocks, checksum);
    const bool pass = mean <= kCeilingUs && idle_blocks == 0;
    std::printf("%s  mean %.3f us vs ceiling %.1f us\n", pass ? "PASS" : "FAIL", mean, kCeilingUs);
    return pass ? 0 : 1;
}
