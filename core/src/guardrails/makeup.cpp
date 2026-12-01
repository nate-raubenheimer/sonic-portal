// Implements GuardrailEngine::predict_makeup from sp/guardrails.h. makeup_test.cpp checks it against the
// loudness change of pink noise through the digital filters the track plays.
#include <algorithm>
#include <array>
#include <cmath>
#include "sp/guardrails.h"

namespace sp {
namespace {

// Band edges of the 7 telemetry bands (kBandNames), in Hz.
constexpr std::array<double, kBands + 1> kEdgesHz{20, 60, 250, 500, 2000, 4000, 8000, 20000};
constexpr int kPointsPerBand = 64;

// An analog second-order section (n2 s^2 + n1 s + n0) / (d2 s^2 + d1 s + d0), with s = j f / f0.
struct Section {
    double f0;
    double n2, n1, n0, d2, d1, d0;

    double power(double f) const noexcept {
        const double w = f / f0;
        auto mag2 = [w](double c2, double c1, double c0) {
            const double re = c0 - c2 * w * w, im = c1 * w;
            return re * re + im * im;
        };
        return mag2(n2, n1, n0) / mag2(d2, d1, d0);
    }
};

// BS.1770 K-weighting from its analog prototype (the libebur128 design the telemetry oracle uses).
double k_weight(double f) noexcept {
    constexpr double q1 = 0.7071752369554196, q2 = 0.5003270373238773;
    static const double vh = std::pow(10.0, 3.999843853973347 / 20.0);
    static const double vb = std::pow(vh, 0.4996667741545416);
    static const Section shelf{1681.974450955533, vh, vb / q1, 1, 1, 1 / q1, 1};
    static constexpr Section highpass{38.13547087602444, 1, 0, 0, 1, 1 / q2, 1};
    return shelf.power(f) * highpass.power(f);
}

// RBJ cookbook analog prototypes, shelves in their Q form, as the strip plays them.
Section band_section(EqBandKind kind, const EqBand& b) noexcept {
    const double a = std::pow(10.0, b.gain.value() / 40.0);
    const double q = b.q.value();
    const double k = std::sqrt(a) / q;
    switch (kind) {
    case EqBandKind::LowShelf:  return {b.freq.value(), a, a * k, a * a, a, k, 1};
    case EqBandKind::HighShelf: return {b.freq.value(), a * a, a * k, a, 1, k, a};
    case EqBandKind::Bell:      break;
    }
    return {b.freq.value(), 1, a / q, 1, 1, 1 / (a * q), 1};
}

double eq_power(const std::array<Section, kEqBands>& eq, double f) noexcept {
    double p = 1.0;
    for (const Section& s : eq) p *= s.power(f);
    return p;
}

std::array<Section, kEqBands> sections(const UserParams& p) noexcept {
    std::array<Section, kEqBands> out{};
    for (std::size_t b = 0; b < out.size(); ++b) out[b] = band_section(kEqBandKinds[b], p.eq[b]);
    return out;
}

} // namespace

DbDelta GuardrailEngine::predict_makeup(const AgentLayer& next, const AgentLayer& committed, const UserParams& user,
                                        const BandArray<double>& tonal_db) const noexcept {
    const double max = limits_.makeup_db_max;
    const auto before = sections(effective(user, committed, true));
    const auto after = sections(effective(user, next, true));
    double weighted_before = 0.0, weighted_after = 0.0;
    for (std::size_t k = 0; k < tonal_db.size(); ++k) {
        const double share = std::pow(10.0, tonal_db[k] / 10.0);
        const double lo = std::log2(kEdgesHz[k]), width = std::log2(kEdgesHz[k + 1]) - lo;
        double kw = 0.0, kw_change = 0.0;
        for (int i = 0; i < kPointsPerBand; ++i) {
            const double f = std::exp2(lo + width * (i + 0.5) / kPointsPerBand);
            const double w = k_weight(f);
            kw += w;
            kw_change += w * eq_power(after, f) / eq_power(before, f);
        }
        weighted_before += share * kw;
        weighted_after += share * kw_change;
    }
    const double loudness_change_db = 10.0 * std::log10(weighted_after / weighted_before);
    return DbDelta{std::clamp(committed.makeup.v - loudness_change_db, -max, max)};
}

} // namespace sp
