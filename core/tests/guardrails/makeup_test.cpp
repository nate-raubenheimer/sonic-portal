// Auto gain after EQ. The reference is the loudness change of pink noise through the digital filters
// the track plays, at 48 kHz: the RBJ biquad the strip runs and the BS.1770 K-weighting coefficient
// table, integrated over a fine log grid. predict_makeup sees only the 7 tonal_db values.
// Added with P09, issue #19.
#include <cmath>
#include <complex>
#include <functional>
#include <numbers>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "sp/guardrails.h"

using namespace sp;
using Catch::Matchers::WithinAbs;

namespace {

constexpr double kFs = 48000.0;
const GuardrailEngine engine{Limits{}};

struct Biquad { double b0, b1, b2, a1, a2; };

double power(const Biquad& q, double f) {
    const std::complex<double> z1 = std::polar(1.0, -2.0 * std::numbers::pi * f / kFs);
    return std::norm((q.b0 + q.b1 * z1 + q.b2 * z1 * z1) / (1.0 + q.a1 * z1 + q.a2 * z1 * z1));
}

// ITU-R BS.1770-4, table 1 and table 2 (48 kHz).
double k_weight(double f) {
    const Biquad shelf{1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585};
    const Biquad highpass{1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621};
    return power(shelf, f) * power(highpass, f);
}

// RBJ Audio EQ Cookbook at 48 kHz, shelves in their Q form.
Biquad rbj(EqBandKind kind, double freq, double gain_db, double q) {
    const double a = std::pow(10.0, gain_db / 40.0), w0 = 2.0 * std::numbers::pi * freq / kFs;
    const double cw = std::cos(w0), alpha = std::sin(w0) / (2.0 * q), k = 2.0 * std::sqrt(a) * alpha;
    double b0, b1, b2, a0, a1, a2;
    if (kind == EqBandKind::Bell) {
        b0 = 1 + alpha * a; b1 = -2 * cw; b2 = 1 - alpha * a;
        a0 = 1 + alpha / a; a1 = -2 * cw; a2 = 1 - alpha / a;
    } else if (kind == EqBandKind::LowShelf) {
        b0 = a * ((a + 1) - (a - 1) * cw + k); b1 = 2 * a * ((a - 1) - (a + 1) * cw); b2 = a * ((a + 1) - (a - 1) * cw - k);
        a0 = (a + 1) + (a - 1) * cw + k; a1 = -2 * ((a - 1) + (a + 1) * cw); a2 = (a + 1) + (a - 1) * cw - k;
    } else {
        b0 = a * ((a + 1) + (a - 1) * cw + k); b1 = -2 * a * ((a - 1) + (a + 1) * cw); b2 = a * ((a + 1) + (a - 1) * cw - k);
        a0 = (a + 1) - (a - 1) * cw + k; a1 = 2 * ((a - 1) - (a + 1) * cw); a2 = (a + 1) - (a - 1) * cw - k;
    }
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

constexpr double kEdgesHz[] = {20, 60, 250, 500, 2000, 4000, 8000, 20000};

// Pink noise (equal power per octave, 20 Hz to 20 kHz) through the filter `playing`, on a fine log grid.
struct Spectrum {
    std::function<double(double)> playing = [](double) { return 1.0; };

    template <class F> double integrate(double lo, double hi, F weight) const {
        constexpr int n = 100000;
        double sum = 0;
        for (int i = 0; i < n; ++i) {
            const double f = lo * std::pow(hi / lo, (i + 0.5) / n);
            sum += playing(f) * weight(f) * std::log2(hi / lo);
        }
        return sum / n;
    }
    // Integrated loudness change when the power response changes by `ratio`.
    template <class F> double lufs_change_db(F ratio) const {
        return 10.0 * std::log10(integrate(20, 20000, [&](double f) { return k_weight(f) * ratio(f); }) /
                                 integrate(20, 20000, k_weight));
    }
    BandArray<double> tonal_db() const {
        BandArray<double> t{};
        const double total = integrate(20, 20000, [](double) { return 1.0; });
        for (std::size_t k = 0; k < t.size(); ++k)
            t[k] = 10.0 * std::log10(integrate(kEdgesHz[k], kEdgesHz[k + 1], [](double) { return 1.0; }) / total);
        return t;
    }
};

} // namespace

TEST_CASE("predicted makeup holds the loudness of pink noise through an EQ move within 0.1 dB", "[makeup]") {
    struct Row { const char* name; std::size_t band; double freq, gain_db, q; };
    const Row row = GENERATE(Row{"spike case: +3 dB bell at 3 kHz, Q 1", 2, 3000.0, 3.0, 1.0},
                             Row{"-3 dB bell at 3 kHz, Q 1", 2, 3000.0, -3.0, 1.0},
                             Row{"+6 dB bell at 150 Hz, Q 0.71", 1, 150.0, 6.0, 0.71},
                             Row{"+6 dB low shelf at 120 Hz, Q 0.71", 0, 120.0, 6.0, 0.71},
                             Row{"-6 dB high shelf at 6 kHz, Q 0.71", 4, 6000.0, -6.0, 0.71});
    INFO(row.name);
    UserParams user;
    user.eq[row.band].freq = EqFreq::clamp(row.freq);
    user.eq[row.band].q = EqQ::clamp(row.q);
    AgentLayer next;
    next.eq[row.band].gain = DbDelta{row.gain_db};

    const Spectrum pink;
    const Biquad eq = rbj(kEqBandKinds[row.band], row.freq, row.gain_db, row.q);
    const double change = pink.lufs_change_db([&](double f) { return power(eq, f); });
    const double makeup = engine.predict_makeup(next, AgentLayer{}, user, pink.tonal_db()).v;
    INFO("loudness change " << change << " dB, makeup " << makeup << " dB");
    CHECK(std::abs(change) > 0.3);   // the case moves loudness enough that a zero makeup would fail
    CHECK_THAT(change + makeup, WithinAbs(0.0, 0.1));
}

TEST_CASE("predicted makeup changes only with the EQ, from what was committed", "[makeup]") {
    // The committed layer holds a +3 dB bell at 3 kHz, and tonal_db was measured with it playing.
    UserParams user;
    user.eq[2].freq = EqFreq::clamp(3000.0);
    user.eq[2].q = EqQ::clamp(1.0);
    AgentLayer committed;
    committed.eq[2].gain = DbDelta{3.0};
    committed.makeup = DbDelta{-1.25};
    const Biquad bell = rbj(EqBandKind::Bell, 3000.0, 3.0, 1.0);
    const Spectrum measured{[&](double f) { return power(bell, f); }};

    AgentLayer next = committed;   // level, pan and width moves leave makeup where it was
    next.level = DbDelta{2.0};
    next.pan = PanDelta{0.25};
    next.width = DbDelta{-3.0};
    CHECK(engine.predict_makeup(next, committed, user, measured.tonal_db()).v == -1.25);

    // Taking the bell out again raises the makeup by what the bell's removal costs in loudness.
    const double change = measured.lufs_change_db([&](double f) { return 1.0 / power(bell, f); });
    const double makeup = engine.predict_makeup(AgentLayer{}, committed, user, measured.tonal_db()).v;
    INFO("loudness change " << change << " dB, makeup " << makeup << " dB");
    CHECK(change < -0.3);
    CHECK_THAT(makeup, WithinAbs(-1.25 - change, 0.1));
}

TEST_CASE("predicted makeup stays inside its own budget", "[makeup]") {
    const BandArray<double> tonal = Spectrum{}.tonal_db();
    AgentLayer boost, cut;
    for (std::size_t b = 0; b < kEqBands; ++b) {
        boost.eq[b].gain = DbDelta{6.0};
        cut.eq[b].gain = DbDelta{-6.0};
    }
    CHECK(engine.predict_makeup(boost, AgentLayer{}, UserParams{}, tonal).v == -3.0);
    CHECK(engine.predict_makeup(cut, AgentLayer{}, UserParams{}, tonal).v == 3.0);

    AgentLayer over_budget;
    over_budget.makeup = DbDelta{4.0};
    CHECK(engine.predict_makeup(over_budget, over_budget, UserParams{}, tonal).v == 3.0);
}
