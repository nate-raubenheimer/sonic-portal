// Analyzer: per-track metrics and masking cells over one window of stereo audio, to the spike #5 definitions
// in docs/spikes/05-telemetry-dsp.md. Audio arrives in blocks of any size, and the block size never changes a
// result. Runs on the analysis thread (or inline in offline render), never in a real-time callback.
#pragma once
#include <array>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include "sp/telemetry.h"

namespace sp {

// A window length that never ends, so every pushed sample counts, as when sp-analyze reads a whole file.
inline constexpr std::size_t kWholeInput = std::numeric_limits<std::size_t>::max();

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

// Phase correlation, width and balance, each from sums over the whole window. Balance K-weights each channel.
class Stereo {
public:
    explicit Stereo(double sample_rate);
    void push(const float* left, const float* right, std::size_t n) noexcept;
    std::optional<double> correlation() const;  // nullopt when a channel is silent
    double width_db() const;                    // 10 log10(sum S^2 / sum M^2), M = (L+R)/2, S = (L-R)/2
    double balance_db() const;                  // R minus L K-weighted energy

private:
    std::array<KWeighting, 2> filters_;
    double ll_ = 0, rr_ = 0, lr_ = 0;           // sums of L^2, R^2 and L*R
    double mm_ = 0, ss_ = 0;                    // sums of M^2 and S^2
    double kl_ = 0, kr_ = 0;                    // sums of K-weighted L^2 and R^2
};

inline constexpr std::array<std::pair<double, double>, kBands> kBandEdgesHz{
    {{20, 60}, {60, 250}, {250, 500}, {500, 2000}, {2000, 4000}, {4000, 8000}, {8000, 20000}}};

// FFT points for a frame of `points_at_48k` at 48 kHz: the nearest power of two that keeps the bin width.
std::size_t fft_points(double sample_rate, std::size_t points_at_48k);
inline constexpr std::size_t kBandPointsAt48k = 16384;

// Power per group of bins, frame by frame. A periodic Hann window of size() points, hop size()/4, and only
// complete frames. Frames start at the first pushed sample, and a frame counts only when it starts before
// `window` samples. A frame's one-sided bin powers are scaled so that they sum to the frame's mean square,
// averaged over both channels. Each bin belongs to the one group that holds its centre frequency, lo <= f < hi,
// so a group too narrow to hold a bin reads 0.
class Spectrum {
public:
    Spectrum(double sample_rate, std::size_t points, const std::vector<std::pair<double, double>>& groups_hz,
             std::size_t window);
    Spectrum(Spectrum&&) noexcept;
    Spectrum& operator=(Spectrum&&) noexcept;
    ~Spectrum();
    void push(const float* left, const float* right, std::size_t n);
    std::size_t size() const noexcept { return n_; }
    std::size_t groups() const noexcept { return bins_.size(); }
    std::size_t frames() const noexcept { return rows_.size() / bins_.size(); }
    const std::vector<double>& rows() const noexcept { return rows_; } // frames() x groups(), row major

private:
    struct Fft;
    void frame();
    std::size_t n_, hop_;
    std::vector<double> hann_;
    double scale_;                              // bin power to mean square, for one channel of two
    std::vector<std::pair<std::size_t, std::size_t>> bins_; // [first, last) per group
    std::array<std::vector<float>, 2> history_; // the last n_ samples, oldest at pos_
    std::size_t pos_ = 0;
    std::size_t until_frame_;
    std::size_t frames_left_;                   // frames that still start inside the window
    std::vector<double> work_;
    std::unique_ptr<Fft> fft_;
    std::vector<double> rows_;
};

// The 7 bands from a Spectrum of fft_size() points (16384 at 48 kHz, scaled with the rate to keep bins near
// 2.9 Hz), each the power mean over the frames.
class Bands {
public:
    explicit Bands(double sample_rate, std::size_t window = kWholeInput);
    void push(const float* left, const float* right, std::size_t n) { spectrum_.push(left, right, n); }
    // dBFS on the AES17 scale (a full-scale sine reads 0) of each band's power mean over frames.
    BandArray<double> bands_db() const;
    // Each band's power over the total power of the 7 bands, in dB, so a gain change leaves it unchanged.
    BandArray<double> tonal_db() const;
    std::size_t fft_size() const noexcept { return spectrum_.size(); }

private:
    BandArray<double> powers() const;           // all zero before the first frame
    Spectrum spectrum_;
};

// The masking cells: each band split into round(3 log2(hi/lo)) log-spaced parts of about 1/3 octave, which
// gives 5, 6, 3, 6, 3, 3 and 4. A band's edges are lo * (hi/lo)^(i/n) for i = 0..n.
std::vector<std::pair<double, double>> cell_edges_hz();

} // namespace analyzer_detail

// One window of `window` samples that opens on the first sample pushed. Loudness, true peak and the stereo
// metrics take exactly the window's samples. FFT frames start on the window's first sample and count when they
// start inside it, so each frame's centre lies in the window delayed by half a frame and no frame holds audio
// from before the window opened. The window settles once it holds the window plus one band frame. By then the
// last band frame is complete, and samples pushed after that change nothing.
class Analyzer {
public:
    explicit Analyzer(double sample_rate, std::size_t window = kWholeInput); // sample_rate >= 8000
    // Opens a new window on the next pushed sample, exactly as a newly constructed Analyzer would. For a window
    // that starts inside a block, push the block's samples before the start, reset(), then push the rest.
    void reset(std::size_t window);
    void push(const float* left, const float* right, std::size_t n);
    // The window plus one band frame has been pushed. Never true for kWholeInput.
    bool settled() const noexcept;
    // The samples past the window that settled() waits for at this rate: one band frame.
    static std::size_t settle_samples(double sample_rate);
    // Fills every field. bands_db and tonal_db are floored at -120, so they read -120 before the first FFT frame.
    Metrics metrics() const;
    // One row of kCells channel-averaged mean squares per frame of cell_fft_size() points, hop a quarter of that:
    // WindowSpec's cell_n and cell_hop, 4096 and 1024 at 44.1 and 48 kHz. Frame i starts i hops into the window.
    CellMatrix cells() const;
    std::size_t cell_fft_size() const noexcept { return cells_.size(); }
    // Short-term loudness (3 s, ungated) of the window ending at each 100 ms step, from 3 s on.
    std::vector<double> short_term_lufs() const;

private:
    double sample_rate_;
    std::size_t window_;
    std::size_t pushed_ = 0;
    analyzer_detail::Loudness loudness_;
    analyzer_detail::TruePeak true_peak_;
    analyzer_detail::Stereo stereo_;
    analyzer_detail::Bands bands_;
    analyzer_detail::Spectrum cells_;
};

} // namespace sp
