// Analyzer: per-track metrics over one window of stereo audio, to the spike #5 definitions in
// docs/spikes/05-telemetry-dsp.md. Audio arrives in blocks of any size, and the block size never changes a
// result. Runs on the analysis thread (or inline in offline render), never in a real-time callback.
#pragma once
#include <array>
#include <cstddef>
#include <optional>
#include <vector>
#include "sp/telemetry.h"

namespace sp {

namespace analyzer_detail {

// Transposed direct form II, the form scipy's lfilter uses.
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double s1 = 0, s2 = 0;
    double tick(double x) noexcept {
        const double y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }
};

// BS.1770-4 K-weighting: the pre-filter shelf, then the RLB high-pass. Designed from the analog prototype,
// so it works at any sample rate and reproduces the BS.1770 coefficient table at 48 kHz.
struct KWeighting {
    Biquad shelf, highpass;
    double tick(double x) noexcept { return highpass.tick(shelf.tick(x)); }
};
KWeighting k_weighting(double sample_rate);

// Integrated loudness with both gates, the gated RMS that crest needs, and short-term loudness. The window
// is cut into 100 ms steps. A 400 ms gating block is 4 consecutive steps, so blocks overlap by 75%.
class Loudness {
public:
    explicit Loudness(double sample_rate);
    void push(const float* left, const float* right, std::size_t n);
    double integrated_lufs() const;          // -120 when no block passes the gates
    std::optional<double> gated_ms() const;  // unweighted, channel-averaged, over the blocks that pass
    std::vector<double> short_term_lufs() const;

private:
    struct Gated {
        double k_ms = 0, u_ms = 0;           // mean over the blocks that pass both gates
        std::size_t blocks = 0;
    };
    Gated gate() const;
    struct Step {
        double k = 0;                        // sum over samples and channels of K-weighted x^2
        double u = 0;                        // the same, unweighted
    };
    std::array<KWeighting, 2> filters_;
    std::size_t step_len_;
    std::size_t filled_ = 0;
    Step current_{};
    std::vector<Step> steps_;
};

// 4x oversampling with the spike's flat4 filter: 97 taps, one polyphase branch per output phase.
// The peak includes the filter's tail after the last sample, as scipy's upfirdn does.
class TruePeak {
public:
    static constexpr int kTaps = 25;         // per phase. Phase 0 has 25 and the others 24.
    void push(const float* left, const float* right, std::size_t n) noexcept;
    float peak() const noexcept;             // linear, never below the sample peak

private:
    struct Channel {
        std::array<float, 2 * kTaps> history{}; // each sample written twice, so history[pos..pos+25) is contiguous
        int pos = 0;
        float push(float x) noexcept;        // returns the largest |output| of the 4 phases
    };
    std::array<Channel, 2> channels_{};
    float peak_ = 0.0f;
};

} // namespace analyzer_detail

class Analyzer {
public:
    explicit Analyzer(double sample_rate);   // sample_rate >= 8000
    void push(const float* left, const float* right, std::size_t n);
    // Fills lufs, true_peak_db and crest_factor_db. The other fields keep their defaults.
    Metrics metrics() const;
    // Short-term loudness (3 s, ungated) of the window ending at each 100 ms step, from 3 s on.
    std::vector<double> short_term_lufs() const;

private:
    analyzer_detail::Loudness loudness_;
    analyzer_detail::TruePeak true_peak_;
};

} // namespace sp
