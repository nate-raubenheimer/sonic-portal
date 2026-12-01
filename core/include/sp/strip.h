// The track strip (plan P06): level, pan, M/S side gain and 5 biquads (low shelf, 3 bells, high
// shelf, RBJ cookbook). Runs on the audio thread: no allocation, no lock, no I/O.
// src/strip/strip.cpp implements it.
#pragma once
#include <array>
#include <cstdint>
#include "sp/rt.h"

namespace sp {

// What the host feeds the strip. Pan follows a different law for each. Output is always stereo.
enum class InputLayout : std::uint8_t {
    Stereo,  // left and right carry the input
    Mono,    // left carries the input. right's input content is ignored and is overwritten.
};

// Signal order: EQ (same filter on both channels), M/S side gain, pan, level.
//
// Ramps start whenever a target in RtParams changes, from wherever the current value is, and last
// the new RtParams' ramp_samples.
// - Level, side gain and the two pan gains ramp linearly per sample and land on the target on
//   exactly the ramp_samples-th sample.
// - EQ gain (dB), frequency (log2) and Q (log2) ramp linearly in time but are evaluated only on a
//   grid of control_block samples counted from the last reset(). Coefficients are computed at
//   each grid point and interpolated linearly per sample in between, so none ever jumps.
// The grid depends only on the samples processed, so with the same RtParams on every call the
// output is the same for any block split.
//
// Not thread-safe. process() runs on the audio thread. The track plugin calls prepare() and reset()
// from prepareToPlay, and they must never run concurrently with process(). No member allocates,
// locks or throws.
class StripProcessor {
public:
    // The EQ control block in samples (architecture section 3).
    static constexpr std::uint32_t kControlBlock = 64;

    // control_block is the EQ grid in samples. 0 is raised to 1, which evaluates the EQ ramp on
    // every sample. Starts prepared at 48 kHz, stereo.
    explicit StripProcessor(std::uint32_t control_block = kControlBlock) noexcept;

    // Sets the sample rate (Hz) and input layout, and snaps to RtParams{} with silent filters.
    void prepare(double sample_rate, InputLayout layout = InputLayout::Stereo) noexcept;
    // Snaps every value to `params` with no ramp and clears the filter state.
    void reset(const rt::RtParams& params) noexcept;
    // Processes `n` samples in place. Any n, including 0. Starts a ramp first when a level, pan,
    // width or EQ value in `params` differs from the last call's or reset's.
    void process(const rt::RtParams& params, float* left, float* right, std::uint32_t n) noexcept;

    // True while any value is still moving toward its target.
    bool ramp_active() const noexcept { return gains_left_ > 0 || eq_ramping_; }

    // Filter delay registers, per band then channel then register. For tests and diagnostics.
    using FilterState = std::array<std::array<std::array<double, 2>, 2>, kEqBands>;
    const FilterState& filter_state() const noexcept { return state_; }

    // {left, right} gain for pan -1..1. Centre is unity on both channels in either layout.
    // Stereo: balance. Panning toward one side attenuates only the other channel by
    //   cos(|pan| * pi / 2), so no channel is ever boosted and hard pan silences the far side.
    // Mono: constant-power pan of the one input to both outputs, sqrt(2) * {cos, sin} of
    //   (pan + 1) * pi / 4. Each output is unity at centre (so the summed power is +3 dB over the
    //   input), and hard pan is +3 dB on the near side.
    static std::array<double, 2> pan_gains(InputLayout layout, double pan) noexcept;

private:
    struct Biquad { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };  // normalised so a0 = 1
    // One band in the space the EQ ramps in: dB, log2 Hz, log2 Q.
    struct EqPoint { double gain_db = 0, log2_freq = 0, log2_q = 0; };
    using EqPoints = std::array<EqPoint, kEqBands>;
    using Coefs = std::array<Biquad, kEqBands>;

    // Per-sample linear ramp group: level, side, pan left, pan right.
    using Gains = std::array<double, 4>;

    Gains gains_of(const rt::RtParams& p) const noexcept;
    static EqPoints eq_of(const rt::RtParams& p) noexcept;
    Coefs coefs_at(const EqPoints& points) const noexcept;
    EqPoints eq_at(std::uint64_t t) const noexcept;  // the EQ ramp's value t samples after it started
    void start_segment() noexcept;
    void retarget(const rt::RtParams& params) noexcept;

    std::uint32_t control_block_;
    double sample_rate_ = 48000.0;
    InputLayout layout_ = InputLayout::Stereo;
    rt::RtParams target_{};           // the params of the last process() or reset()

    Gains gains_{}, gain_step_{}, gain_target_{};
    std::uint32_t gains_left_ = 0;    // samples left in the gain ramp

    EqPoints eq_from_{}, eq_to_{};
    std::uint64_t eq_t_ = 0;          // samples since the EQ ramp started
    std::uint32_t eq_len_ = 0;        // EQ ramp length in samples
    bool eq_ramping_ = false;

    // Current coefficients, their value at the next grid point, and the per-sample step between.
    Coefs coef_{}, coef_end_{}, coef_step_{};
    std::uint32_t segment_left_ = 0;  // samples to the next grid point
    std::uint32_t grid_phase_ = 0;    // samples since the last grid point
    bool interpolating_ = false;

    FilterState state_{};
};

} // namespace sp
