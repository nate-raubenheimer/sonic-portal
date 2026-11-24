#include <algorithm>
#include <cmath>
#include <numbers>
#include "sp/analyzer.h"

#define POCKETFFT_NO_MULTITHREADING
#include "../../third_party/pocketfft/pocketfft_hdronly.h"

namespace sp::analyzer_detail {
namespace {

constexpr double kSilenceDb = -120.0;
constexpr std::array<std::pair<double, double>, kBands> kEdges{
    {{20, 60}, {60, 250}, {250, 500}, {500, 2000}, {2000, 4000}, {4000, 8000}, {8000, 20000}}};

double db10(double p) { return 10.0 * std::log10(std::max(p, 1e-30)); }

// 16384 points at 48 kHz, the nearest power of two at other rates, as fft_size in tools/dsp-oracle/dsp.py.
std::size_t fft_points(double fs) { return std::size_t{1} << std::lround(std::log2(16384.0 * fs / 48000.0)); }

} // namespace

struct Bands::Fft {
    pocketfft::detail::pocketfft_r<double> plan;
};

Bands::Bands(double fs)
    : n_(fft_points(fs)), hop_(n_ / 4), window_(n_), history_{std::vector<float>(n_), std::vector<float>(n_)},
      until_frame_(n_), work_(n_), fft_(std::make_unique<Fft>(Fft{pocketfft::detail::pocketfft_r<double>(n_)})) {
    double energy = 0;
    for (std::size_t k = 0; k < n_; ++k) {
        window_[k] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n_));
        energy += window_[k] * window_[k];
    }
    scale_ = 1.0 / (2.0 * static_cast<double>(n_) * energy);
    // Bin k is centred on k * hz Hz, computed as numpy's rfftfreq does, so edge bins land in the same band.
    const double hz = 1.0 / (static_cast<double>(n_) * (1.0 / fs));
    for (int b = 0; b < kBands; ++b) {
        auto& [first, last] = bins_[b];
        first = 0;
        while (first <= n_ / 2 && static_cast<double>(first) * hz < kEdges[b].first) ++first;
        last = first;
        while (last <= n_ / 2 && static_cast<double>(last) * hz < kEdges[b].second) ++last;
    }
}

Bands::Bands(Bands&&) noexcept = default;
Bands& Bands::operator=(Bands&&) noexcept = default;
Bands::~Bands() = default;

void Bands::push(const float* left, const float* right, std::size_t n) {
    std::size_t i = 0;
    while (i < n) {
        const std::size_t m = std::min({n - i, until_frame_, n_ - pos_});
        std::copy_n(left + i, m, history_[0].begin() + static_cast<std::ptrdiff_t>(pos_));
        std::copy_n(right + i, m, history_[1].begin() + static_cast<std::ptrdiff_t>(pos_));
        i += m;
        pos_ = pos_ + m == n_ ? 0 : pos_ + m;
        until_frame_ -= m;
        if (until_frame_ == 0) {
            frame();
            until_frame_ = hop_;
        }
    }
}

// The ring is full here, so its oldest sample is at pos_.
void Bands::frame() {
    BandArray<double> band{};
    const std::size_t head = n_ - pos_;
    for (const std::vector<float>& h : history_) {
        for (std::size_t k = 0; k < head; ++k) work_[k] = window_[k] * h[pos_ + k];
        for (std::size_t k = head; k < n_; ++k) work_[k] = window_[k] * h[k - head];
        // In place, FFTPACK order: re 0, then re k and im k for 0 < k < n/2, then re n/2.
        fft_->plan.exec(work_.data(), 1.0, true);
        for (int b = 0; b < kBands; ++b) {
            for (std::size_t k = bins_[b].first; k < bins_[b].second; ++k) {
                if (k == 0) band[b] += work_[0] * work_[0];
                else if (k == n_ / 2) band[b] += work_[n_ - 1] * work_[n_ - 1];
                else band[b] += 2.0 * (work_[2 * k - 1] * work_[2 * k - 1] + work_[2 * k] * work_[2 * k]);
            }
        }
    }
    for (int b = 0; b < kBands; ++b) sum_[b] += band[b] * scale_;
    ++frames_;
}

BandArray<double> Bands::powers() const {
    BandArray<double> p{};
    if (frames_ == 0) return p;
    for (int b = 0; b < kBands; ++b) p[b] = sum_[b] / static_cast<double>(frames_);
    return p;
}

BandArray<double> Bands::bands_db() const {
    BandArray<double> db = powers();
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
