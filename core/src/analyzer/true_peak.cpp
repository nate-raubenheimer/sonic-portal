// Implements TruePeak from sp/analyzer.h: 4x oversampling through spike #5's flat4 FIR
// (docs/spikes/05-telemetry-dsp.md, True peak), as true_peak_db in tools/dsp-oracle/dsp.py.
#include <algorithm>
#include <cmath>
#include "sp/analyzer.h"

namespace sp::analyzer_detail {
namespace {

// flat4 from tools/dsp-oracle/dsp.py at 48 kHz: taps 0 to 48 of the symmetric 97-tap filter
//   scipy.signal.remez(97, [0, 20000, 28000, 96000], [1, 0], fs=192000) * 4     (scipy 1.18.1)
// The same taps serve every sample rate, so the passband edge scales with the rate (18.4 kHz at 44.1 kHz).
constexpr std::array<double, 49> kHalf{
    0.00033149085290535814, -0.000777655593519859, -0.0010131161080913103, -0.0008728484840995942,
    -2.298791291881394e-05, 0.0012789349841526828, 0.002225734526114339, 0.0019103486467826794,
    2.367161723161235e-05, -0.0026542906012131965, -0.0044369584737141525, -0.003680316854566698,
    -3.3395311550021385e-05, 0.00486375769772264, 0.007932365572954306, 0.006435321520182297,
    4.4534342303368204e-05, -0.008221262603960606, -0.013181172051937515, -0.010527880108503996,
    -5.656758513050468e-05, 0.01313569855313415, 0.02080998005525553, 0.01644331825255233,
    6.911590665927446e-05, -0.020198087191080377, -0.0317546617643118, -0.02492677181770022,
    -8.147781706516285e-05, 0.030392616131784393, 0.04763548135246608, 0.037330339459690005,
    9.329720300645892e-05, -0.04566226853188403, -0.07181011173933408, -0.05659293007805269,
    -0.0001040538183573684, 0.07073771286113222, 0.11298798153230104, 0.09090203501365006,
    0.0001116804656172275, -0.12125775424346356, -0.20332480973974837, -0.174882378953278,
    -0.0001162690551795956, 0.2968395515543575, 0.6336112957280813, 0.8993342811488848,
    1.0001179044448858,
};
constexpr int kFullTaps = 97;
constexpr int kPhases = 4;
constexpr int kTaps = TruePeak::kTaps;

// phase[j][p] = h[4j + p], zero past the last tap. Output phase p at input n is sum_j phase[j][p] * x[n - j].
struct Polyphase {
    alignas(16) float phase[kTaps][kPhases];
};
constexpr Polyphase make_polyphase() {
    Polyphase t{};
    for (int j = 0; j < kTaps; ++j) {
        for (int p = 0; p < kPhases; ++p) {
            const int k = kPhases * j + p;
            t.phase[j][p] = k < kFullTaps ? static_cast<float>(kHalf[k <= 48 ? k : kFullTaps - 1 - k]) : 0.0f;
        }
    }
    return t;
}
constexpr Polyphase kFilter = make_polyphase();

} // namespace

float TruePeak::Channel::push(float x) noexcept {
    // pos moves down, so w[j] below is the input j samples ago.
    pos = pos == 0 ? kTaps - 1 : pos - 1;
    history[pos] = history[pos + kTaps] = x;
    const float* w = &history[pos];
    float acc[kPhases] = {};
    for (int j = 0; j < kTaps; ++j) {
        for (int p = 0; p < kPhases; ++p) acc[p] += kFilter.phase[j][p] * w[j];
    }
    return std::max(std::max(std::fabs(acc[0]), std::fabs(acc[1])), std::max(std::fabs(acc[2]), std::fabs(acc[3])));
}

void TruePeak::push(const float* left, const float* right, std::size_t n) noexcept {
    float peak = peak_;
    for (std::size_t i = 0; i < n; ++i) {
        const float l = left[i], r = right[i];
        // The sample peak counts too, so the reading is never below it (spike #5).
        peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
        peak = std::max(peak, std::max(channels_[0].push(l), channels_[1].push(r)));
    }
    peak_ = peak;
}

float TruePeak::peak() const noexcept {
    float peak = peak_;
    // Flushes copies with zeros, so peak() stays const and a later push continues from the real history.
    for (Channel c : channels_) {
        for (int i = 0; i < kTaps - 1; ++i) peak = std::max(peak, c.push(0.0f));
    }
    return peak;
}

} // namespace sp::analyzer_detail
