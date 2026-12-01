// Implements StripProcessor from sp/strip.h.
#include "sp/strip.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sp {

namespace {

// Below -400 dBFS a delay register is flushed to zero, so a decaying filter never reaches the
// subnormal range, where arithmetic is slow on many CPUs.
constexpr double kFlushBelow = 1e-20;

} // namespace

StripProcessor::StripProcessor(std::uint32_t control_block) noexcept
    : control_block_(std::max<std::uint32_t>(control_block, 1)) {
    prepare(sample_rate_);
}

void StripProcessor::prepare(double sample_rate, InputLayout layout) noexcept {
    sample_rate_ = sample_rate;
    layout_ = layout;
    reset(rt::RtParams{});
}

void StripProcessor::reset(const rt::RtParams& params) noexcept {
    target_ = params;
    gains_ = gain_target_ = gains_of(params);
    gain_step_ = {};
    gains_left_ = 0;
    eq_from_ = eq_to_ = eq_of(params);
    eq_t_ = 0;
    eq_len_ = 0;
    eq_ramping_ = false;
    coef_ = coef_end_ = coefs_at(eq_to_);
    coef_step_ = {};
    interpolating_ = false;
    segment_left_ = 0;
    grid_phase_ = 0;
    state_ = {};
}

std::array<double, 2> StripProcessor::pan_gains(InputLayout layout, double pan) noexcept {
    // Written as sines so the far side is exactly 0 at hard pan: cos(pi / 2) is 6e-17 in double.
    if (layout == InputLayout::Mono) {
        return {std::numbers::sqrt2 * std::sin((1.0 - pan) * std::numbers::pi / 4.0),
                std::numbers::sqrt2 * std::sin((1.0 + pan) * std::numbers::pi / 4.0)};
    }
    const double far = std::sin((1.0 - std::abs(pan)) * std::numbers::pi / 2.0);
    return pan < 0 ? std::array{1.0, far} : std::array{far, 1.0};
}

StripProcessor::Gains StripProcessor::gains_of(const rt::RtParams& p) const noexcept {
    const auto [pan_l, pan_r] = pan_gains(layout_, p.pan);
    return {p.level_gain, p.side_gain, pan_l, pan_r};
}

StripProcessor::EqPoints StripProcessor::eq_of(const rt::RtParams& p) noexcept {
    EqPoints points{};
    for (int b = 0; b < kEqBands; ++b)
        points[b] = {p.eq[b].gain_db, std::log2(double(p.eq[b].freq_hz)), std::log2(double(p.eq[b].q))};
    return points;
}

// RBJ Audio EQ Cookbook, shelves in their Q form, normalised so a0 = 1.
StripProcessor::Coefs StripProcessor::coefs_at(const EqPoints& points) const noexcept {
    Coefs out{};
    for (int b = 0; b < kEqBands; ++b) {
        // EqFreq reaches 20 kHz, which is above Nyquist at rates below 40 kHz. The cap keeps w0 under pi.
        const double freq = std::min(std::exp2(points[b].log2_freq), 0.49 * sample_rate_);
        const double q = std::exp2(points[b].log2_q);
        const double a = std::pow(10.0, points[b].gain_db / 40.0);
        const double w0 = 2.0 * std::numbers::pi * freq / sample_rate_;
        const double cw = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double k = 2.0 * std::sqrt(a) * alpha;
        double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
        switch (kEqBandKinds[b]) {
        case EqBandKind::Bell:
            b0 = 1 + alpha * a; b1 = -2 * cw; b2 = 1 - alpha * a;
            a0 = 1 + alpha / a; a1 = -2 * cw; a2 = 1 - alpha / a;
            break;
        case EqBandKind::LowShelf:
            b0 = a * ((a + 1) - (a - 1) * cw + k);
            b1 = 2 * a * ((a - 1) - (a + 1) * cw);
            b2 = a * ((a + 1) - (a - 1) * cw - k);
            a0 = (a + 1) + (a - 1) * cw + k;
            a1 = -2 * ((a - 1) + (a + 1) * cw);
            a2 = (a + 1) + (a - 1) * cw - k;
            break;
        case EqBandKind::HighShelf:
            b0 = a * ((a + 1) + (a - 1) * cw + k);
            b1 = -2 * a * ((a - 1) + (a + 1) * cw);
            b2 = a * ((a + 1) + (a - 1) * cw - k);
            a0 = (a + 1) - (a - 1) * cw + k;
            a1 = 2 * ((a - 1) - (a + 1) * cw);
            a2 = (a + 1) - (a - 1) * cw - k;
            break;
        }
        out[b] = {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
    }
    return out;
}

StripProcessor::EqPoints StripProcessor::eq_at(std::uint64_t t) const noexcept {
    const double f = t >= eq_len_ ? 1.0 : double(t) / double(eq_len_);
    EqPoints p{};
    for (int b = 0; b < kEqBands; ++b) {
        p[b].gain_db = eq_from_[b].gain_db + (eq_to_[b].gain_db - eq_from_[b].gain_db) * f;
        p[b].log2_freq = eq_from_[b].log2_freq + (eq_to_[b].log2_freq - eq_from_[b].log2_freq) * f;
        p[b].log2_q = eq_from_[b].log2_q + (eq_to_[b].log2_q - eq_from_[b].log2_q) * f;
    }
    return p;
}

// Aims the coefficients at the EQ ramp's value on the next grid point.
void StripProcessor::start_segment() noexcept {
    segment_left_ = control_block_ - grid_phase_;
    coef_end_ = coefs_at(eq_at(eq_t_ + segment_left_));
    const double inv = 1.0 / segment_left_;
    for (int b = 0; b < kEqBands; ++b) {
        coef_step_[b] = {(coef_end_[b].b0 - coef_[b].b0) * inv, (coef_end_[b].b1 - coef_[b].b1) * inv,
                         (coef_end_[b].b2 - coef_[b].b2) * inv, (coef_end_[b].a1 - coef_[b].a1) * inv,
                         (coef_end_[b].a2 - coef_[b].a2) * inv};
    }
    interpolating_ = true;
}

void StripProcessor::retarget(const rt::RtParams& p) noexcept {
    const std::uint32_t ramp = p.ramp_samples;
    if (p.level_gain != target_.level_gain || p.pan != target_.pan || p.side_gain != target_.side_gain) {
        gain_target_ = gains_of(p);
        if (ramp == 0) {
            gains_ = gain_target_;
            gains_left_ = 0;
        } else {
            for (std::size_t i = 0; i < gains_.size(); ++i) gain_step_[i] = (gain_target_[i] - gains_[i]) / ramp;
            gains_left_ = ramp;
        }
    }
    bool eq_changed = false;
    for (int b = 0; b < kEqBands; ++b) {
        const auto& n = p.eq[b];
        const auto& o = target_.eq[b];
        eq_changed |= n.freq_hz != o.freq_hz || n.gain_db != o.gain_db || n.q != o.q;
    }
    if (eq_changed) {
        // The new ramp starts where the running one is now, so a retarget mid-ramp does not jump.
        eq_from_ = eq_at(eq_t_);
        eq_to_ = eq_of(p);
        eq_t_ = 0;
        eq_len_ = ramp;
        if (ramp == 0) {
            eq_ramping_ = interpolating_ = false;
            coef_ = coefs_at(eq_to_);
        } else {
            eq_ramping_ = true;
            start_segment();
        }
    }
    target_ = p;
}

void StripProcessor::process(const rt::RtParams& params, float* left, float* right, std::uint32_t n) noexcept {
    retarget(params);

    // Locals so the inner loop keeps its state in registers.
    Coefs c = coef_;
    FilterState z = state_;
    Gains g = gains_;
    const bool mono = layout_ == InputLayout::Mono;

    std::uint32_t i = 0;
    while (i < n) {
        const std::uint32_t run = std::min(n - i, control_block_ - grid_phase_);
        for (const std::uint32_t end = i + run; i < end; ++i) {
            if (interpolating_) {
                if (--segment_left_ == 0) {
                    c = coef_end_;
                } else {
                    for (int b = 0; b < kEqBands; ++b) {
                        c[b].b0 += coef_step_[b].b0; c[b].b1 += coef_step_[b].b1; c[b].b2 += coef_step_[b].b2;
                        c[b].a1 += coef_step_[b].a1; c[b].a2 += coef_step_[b].a2;
                    }
                }
            }
            if (gains_left_ > 0) {
                if (--gains_left_ == 0) {
                    g = gain_target_;
                } else {
                    for (std::size_t k = 0; k < g.size(); ++k) g[k] += gain_step_[k];
                }
            }

            // Transposed direct form II, both channels together.
            double l = left[i];
            double r = mono ? l : right[i];
            for (int b = 0; b < kEqBands; ++b) {
                const Biquad& q = c[b];
                auto& zl = z[b][0];
                auto& zr = z[b][1];
                const double yl = q.b0 * l + zl[0];
                const double yr = q.b0 * r + zr[0];
                zl[0] = q.b1 * l - q.a1 * yl + zl[1];
                zr[0] = q.b1 * r - q.a1 * yr + zr[1];
                zl[1] = q.b2 * l - q.a2 * yl;
                zr[1] = q.b2 * r - q.a2 * yr;
                l = yl;
                r = yr;
            }

            const double mid = 0.5 * (l + r);
            const double side = 0.5 * (l - r) * g[1];
            left[i] = static_cast<float>((mid + side) * g[0] * g[2]);
            right[i] = static_cast<float>((mid - side) * g[0] * g[3]);
        }

        grid_phase_ += run;
        if (eq_ramping_) eq_t_ += run;
        if (grid_phase_ == control_block_) {
            // Grid point: the only place state is flushed and EQ segments start, so neither
            // depends on how the host split the blocks.
            grid_phase_ = 0;
            for (auto& band : z)
                for (auto& ch : band)
                    for (double& v : ch)
                        if (std::abs(v) < kFlushBelow) v = 0.0;
            if (eq_ramping_) {
                coef_ = c;
                if (eq_t_ >= eq_len_) {
                    eq_ramping_ = interpolating_ = false;
                } else {
                    start_segment();
                }
            }
        }
    }

    coef_ = c;
    state_ = z;
    gains_ = g;
}

} // namespace sp
