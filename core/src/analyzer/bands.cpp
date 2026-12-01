// Implements Spectrum, Bands and fft_points from sp/analyzer.h: the Hann FFT bands of spike #5
// (docs/spikes/05-telemetry-dsp.md, Bands), ported from stft_power and fft_band_frames in tools/dsp-oracle/dsp.py.
#include <algorithm>
#include <cmath>
#include <numbers>
#include "sp/analyzer.h"

#define POCKETFFT_NO_MULTITHREADING
#include "../../third_party/pocketfft/pocketfft_hdronly.h"

namespace sp::analyzer_detail {
namespace {

constexpr double kSilenceDb = -120.0;

double db10(double p) { return 10.0 * std::log10(std::max(p, 1e-30)); }

} // namespace

// As fft_size in tools/dsp-oracle/dsp.py.
std::size_t fft_points(double fs, std::size_t points_at_48k) {
    return std::size_t{1} << std::lround(std::log2(static_cast<double>(points_at_48k) * fs / 48000.0));
}

// Defined here so only this file includes pocketfft.
struct Spectrum::Fft {
    pocketfft::detail::pocketfft_r<double> plan;
};

Spectrum::Spectrum(double fs, std::size_t points, const std::vector<std::pair<double, double>>& groups_hz,
                   std::size_t window)
    : n_(points), hop_(n_ / 4), hann_(n_), bins_(groups_hz.size()), history_{std::vector<float>(n_), std::vector<float>(n_)},
      until_frame_(n_), frames_left_(window / hop_ + (window % hop_ != 0)), work_(n_),
      fft_(std::make_unique<Fft>(Fft{pocketfft::detail::pocketfft_r<double>(n_)})) {
    double energy = 0;
    for (std::size_t k = 0; k < n_; ++k) {
        hann_[k] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n_));
        energy += hann_[k] * hann_[k];
    }
    // Parseval with the Hann window's energy, as the oracle's stft_power. The 2 averages the two channels.
    scale_ = 1.0 / (2.0 * static_cast<double>(n_) * energy);
    // Bin k is centred on k * hz Hz, computed as numpy's rfftfreq does, so edge bins land in the same group.
    const double hz = 1.0 / (static_cast<double>(n_) * (1.0 / fs));
    for (std::size_t g = 0; g < bins_.size(); ++g) {
        auto& [first, last] = bins_[g];
        first = 0;
        while (first <= n_ / 2 && static_cast<double>(first) * hz < groups_hz[g].first) ++first;
        last = first;
        while (last <= n_ / 2 && static_cast<double>(last) * hz < groups_hz[g].second) ++last;
    }
}

Spectrum::Spectrum(Spectrum&&) noexcept = default;
Spectrum& Spectrum::operator=(Spectrum&&) noexcept = default;
Spectrum::~Spectrum() = default;

void Spectrum::push(const float* left, const float* right, std::size_t n) {
    std::size_t i = 0;
    while (i < n && frames_left_ > 0) {
        const std::size_t m = std::min({n - i, until_frame_, n_ - pos_});
        std::copy_n(left + i, m, history_[0].begin() + static_cast<std::ptrdiff_t>(pos_));
        std::copy_n(right + i, m, history_[1].begin() + static_cast<std::ptrdiff_t>(pos_));
        i += m;
        pos_ = pos_ + m == n_ ? 0 : pos_ + m;
        until_frame_ -= m;
        if (until_frame_ == 0) {
            frame();
            --frames_left_;
            until_frame_ = hop_;
        }
    }
}

// The ring is full here, so its oldest sample is at pos_.
void Spectrum::frame() {
    const std::size_t at = rows_.size();
    rows_.resize(at + bins_.size(), 0.0);
    double* row = rows_.data() + at;
    const std::size_t head = n_ - pos_;
    for (const std::vector<float>& h : history_) {
        for (std::size_t k = 0; k < head; ++k) work_[k] = hann_[k] * h[pos_ + k];
        for (std::size_t k = head; k < n_; ++k) work_[k] = hann_[k] * h[k - head];
        // In place, FFTPACK order: re 0, then re k and im k for 0 < k < n/2, then re n/2.
        fft_->plan.exec(work_.data(), 1.0, true);
        for (std::size_t g = 0; g < bins_.size(); ++g) {
            for (std::size_t k = bins_[g].first; k < bins_[g].second; ++k) {
                if (k == 0) row[g] += work_[0] * work_[0];
                else if (k == n_ / 2) row[g] += work_[n_ - 1] * work_[n_ - 1];
                else row[g] += 2.0 * (work_[2 * k - 1] * work_[2 * k - 1] + work_[2 * k] * work_[2 * k]);
            }
        }
    }
    for (std::size_t g = 0; g < bins_.size(); ++g) row[g] *= scale_;
}

Bands::Bands(double fs, std::size_t window)
    : spectrum_(fs, fft_points(fs, kBandPointsAt48k), {kBandEdgesHz.begin(), kBandEdgesHz.end()}, window) {}

// The power mean over frames, not the dB mean. Spike #5 (Time averaging) shows the dB mean moves 11.4 dB
// with frame size.
BandArray<double> Bands::powers() const {
    BandArray<double> p{};
    const std::size_t frames = spectrum_.frames();
    if (frames == 0) return p;
    const std::vector<double>& rows = spectrum_.rows();
    for (std::size_t f = 0; f < frames; ++f) {
        for (int b = 0; b < kBands; ++b) p[b] += rows[f * kBands + b];
    }
    for (double& v : p) v /= static_cast<double>(frames);
    return p;
}

BandArray<double> Bands::bands_db() const {
    BandArray<double> db = powers();
    // A full-scale sine has mean square 0.5, so doubling puts it at 0 dB, the AES17 scale.
    for (double& v : db) v = std::max(db10(2.0 * v), kSilenceDb);
    return db;
}

BandArray<double> Bands::tonal_db() const {
    BandArray<double> db = powers();
    double total = 0;
    for (double v : db) total += v;
    for (double& v : db) v = std::max(db10(v / std::max(total, 1e-30)), kSilenceDb);
    return db;
}

} // namespace sp::analyzer_detail
