#include <algorithm>
#include <cmath>
#include "sp/analyzer.h"

namespace sp {
namespace analyzer_detail {
namespace {

constexpr double kTiny = 1e-30;
constexpr double kSilenceDb = -120.0;
constexpr std::size_t kStepsPerBlock = 4;      // 400 ms
constexpr std::size_t kStepsPerShortTerm = 30; // 3 s
constexpr double kAbsoluteGate = -70.0;
constexpr double kRelativeGate = -10.0;

double db10(double p) { return 10.0 * std::log10(std::max(p, kTiny)); }

// BS.1770 Table 3 weights L and R by 1.0, so a block's loudness uses the sum of both channels' mean squares.
double loudness(double ms) { return -0.691 + db10(ms); }

} // namespace

Loudness::Loudness(double fs)
    : filters_{k_weighting(fs), k_weighting(fs)},
      step_len_(static_cast<std::size_t>(std::lround(fs / 10.0))) {}

void Loudness::push(const float* left, const float* right, std::size_t n) {
    std::size_t i = 0;
    while (i < n) {
        const std::size_t m = std::min(n - i, step_len_ - filled_);
        double k = 0, u = 0;
        for (std::size_t j = i; j < i + m; ++j) {
            const double l = left[j], r = right[j];
            const double zl = filters_[0].tick(l), zr = filters_[1].tick(r);
            k += zl * zl + zr * zr;
            u += l * l + r * r;
        }
        current_.k += k;
        current_.u += u;
        filled_ += m;
        i += m;
        if (filled_ == step_len_) {
            steps_.push_back(current_);
            current_ = {};
            filled_ = 0;
        }
    }
}

Loudness::Gated Loudness::gate() const {
    if (steps_.size() < kStepsPerBlock) return {};
    const std::size_t blocks = steps_.size() - kStepsPerBlock + 1;
    const double block_len = static_cast<double>(kStepsPerBlock * step_len_);
    auto block = [&](std::size_t b) {
        Step s;
        for (std::size_t i = b; i < b + kStepsPerBlock; ++i) {
            s.k += steps_[i].k;
            s.u += steps_[i].u;
        }
        return Step{s.k / block_len, s.u / block_len};
    };

    double sum = 0;
    std::size_t passed = 0;
    for (std::size_t b = 0; b < blocks; ++b) {
        const double k_ms = block(b).k;
        if (loudness(k_ms) > kAbsoluteGate) {
            sum += k_ms;
            ++passed;
        }
    }
    if (passed == 0) return {};
    const double relative = loudness(sum / static_cast<double>(passed)) + kRelativeGate;

    Gated g;
    for (std::size_t b = 0; b < blocks; ++b) {
        const Step ms = block(b);
        const double lk = loudness(ms.k);
        if (lk > kAbsoluteGate && lk > relative) {
            g.k_ms += ms.k;
            g.u_ms += ms.u / 2.0;
            ++g.blocks;
        }
    }
    g.k_ms /= static_cast<double>(g.blocks);
    g.u_ms /= static_cast<double>(g.blocks);
    return g;
}

double Loudness::integrated_lufs() const {
    const Gated g = gate();
    return g.blocks == 0 ? kSilenceDb : loudness(g.k_ms);
}

std::optional<double> Loudness::gated_ms() const {
    const Gated g = gate();
    if (g.blocks == 0) return std::nullopt;
    return g.u_ms;
}

std::vector<double> Loudness::short_term_lufs() const {
    std::vector<double> out;
    if (steps_.size() < kStepsPerShortTerm) return out;
    const double len = static_cast<double>(kStepsPerShortTerm * step_len_);
    for (std::size_t end = kStepsPerShortTerm; end <= steps_.size(); ++end) {
        double k = 0;
        for (std::size_t i = end - kStepsPerShortTerm; i < end; ++i) k += steps_[i].k;
        out.push_back(loudness(k / len));
    }
    return out;
}

} // namespace analyzer_detail

Analyzer::Analyzer(double sample_rate) : loudness_(sample_rate), stereo_(sample_rate), bands_(sample_rate) {}

void Analyzer::push(const float* left, const float* right, std::size_t n) {
    loudness_.push(left, right, n);
    true_peak_.push(left, right, n);
    stereo_.push(left, right, n);
    bands_.push(left, right, n);
}

Metrics Analyzer::metrics() const {
    Metrics m;
    m.lufs = loudness_.integrated_lufs();
    const double tp = 20.0 * std::log10(std::max(static_cast<double>(true_peak_.peak()), analyzer_detail::kTiny));
    m.true_peak_db = std::max(tp, analyzer_detail::kSilenceDb);
    if (const auto ms = loudness_.gated_ms()) m.crest_factor_db = tp - analyzer_detail::db10(*ms);
    m.phase_correlation = stereo_.correlation();
    m.stereo_width_db = stereo_.width_db();
    m.balance_db = stereo_.balance_db();
    m.bands_db = bands_.bands_db();
    m.tonal_db = bands_.tonal_db();
    return m;
}

std::vector<double> Analyzer::short_term_lufs() const { return loudness_.short_term_lufs(); }

} // namespace sp
