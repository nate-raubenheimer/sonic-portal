// Implements Analyzer from sp/analyzer.h: one window fed to the analyzer_detail parts, with the window and
// settling rules of spike #5 (docs/spikes/05-telemetry-dsp.md, Time averaging and settling).
#include <algorithm>
#include <cmath>
#include "sp/analyzer.h"

namespace sp {
namespace {

constexpr double kTiny = 1e-30;
constexpr double kSilenceDb = -120.0;

double db10(double p) { return 10.0 * std::log10(std::max(p, kTiny)); }

} // namespace

Analyzer::Analyzer(double sample_rate, std::size_t window)
    : sample_rate_(sample_rate), window_(window), loudness_(sample_rate), stereo_(sample_rate),
      bands_(sample_rate, window),
      // 4096 points at 48 kHz, the spike #5 masking FFT.
      cells_(sample_rate, analyzer_detail::fft_points(sample_rate, 4096), analyzer_detail::cell_edges_hz(), window) {}

void Analyzer::reset(std::size_t window) { *this = Analyzer(sample_rate_, window); }

void Analyzer::push(const float* left, const float* right, std::size_t n) {
    const std::size_t timed = std::min(n, window_ - std::min(pushed_, window_));
    loudness_.push(left, right, timed);
    true_peak_.push(left, right, timed);
    stereo_.push(left, right, timed);
    bands_.push(left, right, n);
    cells_.push(left, right, n);
    pushed_ += n;
}

bool Analyzer::settled() const noexcept {
    const std::size_t frame = bands_.fft_size();
    // Subtracts rather than adds, because window_ + frame overflows for kWholeInput.
    return pushed_ >= frame && pushed_ - frame >= window_;
}

std::size_t Analyzer::settle_samples(double sample_rate) {
    return analyzer_detail::fft_points(sample_rate, analyzer_detail::kBandPointsAt48k);
}

Metrics Analyzer::metrics() const {
    Metrics m;
    m.lufs = loudness_.integrated_lufs();
    const double tp = 20.0 * std::log10(std::max(static_cast<double>(true_peak_.peak()), kTiny));
    m.true_peak_db = std::max(tp, kSilenceDb);
    if (const auto ms = loudness_.gated_ms()) m.crest_factor_db = tp - db10(*ms);
    m.phase_correlation = stereo_.correlation();
    m.stereo_width_db = stereo_.width_db();
    m.balance_db = stereo_.balance_db();
    m.bands_db = bands_.bands_db();
    m.tonal_db = bands_.tonal_db();
    return m;
}

std::vector<double> Analyzer::short_term_lufs() const { return loudness_.short_term_lufs(); }

} // namespace sp
