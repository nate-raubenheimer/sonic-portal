// Implements Stereo from sp/analyzer.h, to the spike #5 definitions (docs/spikes/05-telemetry-dsp.md, Stereo)
// and phase_correlation, stereo_width_db and balance_db in tools/dsp-oracle/dsp.py.
#include <algorithm>
#include <cmath>
#include "sp/analyzer.h"

namespace sp::analyzer_detail {
namespace {

constexpr double kClampDb = 60.0;   // CLAMP_DB in tools/dsp-oracle/dsp.py

double db10(double p) { return 10.0 * std::log10(std::max(p, 1e-30)); }
double clamp_db(double v) { return std::clamp(v, -kClampDb, kClampDb); }

} // namespace

Stereo::Stereo(double fs) : filters_{k_weighting(fs), k_weighting(fs)} {}

void Stereo::push(const float* left, const float* right, std::size_t n) noexcept {
    double ll = ll_, rr = rr_, lr = lr_, mm = mm_, ss = ss_, kl = kl_, kr = kr_;
    for (std::size_t i = 0; i < n; ++i) {
        const double l = left[i], r = right[i];
        const double m = (l + r) / 2.0, s = (l - r) / 2.0;
        const double zl = filters_[0].tick(l), zr = filters_[1].tick(r);
        ll += l * l;
        rr += r * r;
        lr += l * r;
        mm += m * m;
        ss += s * s;
        kl += zl * zl;
        kr += zr * zr;
    }
    ll_ = ll, rr_ = rr, lr_ = lr, mm_ = mm, ss_ = ss, kl_ = kl, kr_ = kr;
}

std::optional<double> Stereo::correlation() const {
    const double d = std::sqrt(ll_ * rr_);
    if (d == 0.0) return std::nullopt;
    return lr_ / d;
}

double Stereo::width_db() const { return clamp_db(db10(ss_) - db10(mm_)); }

double Stereo::balance_db() const { return clamp_db(db10(kr_) - db10(kl_)); }

} // namespace sp::analyzer_detail
