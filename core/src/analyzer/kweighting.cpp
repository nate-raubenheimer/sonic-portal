// Implements k_weighting from sp/analyzer.h.
#include <cmath>
#include <numbers>
#include "sp/analyzer.h"

namespace sp::analyzer_detail {

// The libebur128 analog-prototype design, the same constants as k_filter in tools/dsp-oracle/dsp.py.
KWeighting k_weighting(double fs) {
    KWeighting k;
    {
        const double f0 = 1681.974450955533, gain_db = 3.999843853973347, q = 0.7071752369554196;
        const double K = std::tan(std::numbers::pi * f0 / fs);
        const double vh = std::pow(10.0, gain_db / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + K / q + K * K;
        k.shelf.b0 = (vh + vb * K / q + K * K) / a0;
        k.shelf.b1 = 2.0 * (K * K - vh) / a0;
        k.shelf.b2 = (vh - vb * K / q + K * K) / a0;
        k.shelf.a1 = 2.0 * (K * K - 1.0) / a0;
        k.shelf.a2 = (1.0 - K / q + K * K) / a0;
    }
    {
        const double f0 = 38.13547087602444, q = 0.5003270373238773;
        const double K = std::tan(std::numbers::pi * f0 / fs);
        const double a0 = 1.0 + K / q + K * K;
        k.highpass.b0 = 1.0;
        k.highpass.b1 = -2.0;
        k.highpass.b2 = 1.0;
        k.highpass.a1 = 2.0 * (K * K - 1.0) / a0;
        k.highpass.a2 = (1.0 - K / q + K * K) / a0;
    }
    return k;
}

} // namespace sp::analyzer_detail
