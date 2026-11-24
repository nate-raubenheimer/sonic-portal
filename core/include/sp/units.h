// Strong numeric types. No JUCE, no OS. A value of these types is always in range.
#pragma once
#include <cmath>
#include <cstdint>
#include <optional>

namespace sp {

// Quantity<Traits>: a double that is always finite and inside [Traits::lo, Traits::hi].
// The only ways to get one are make() (reject out of range) and clamp() (saturate).
template <class Traits>
class Quantity {
public:
    static constexpr double lo = Traits::lo;
    static constexpr double hi = Traits::hi;

    static constexpr std::optional<Quantity> make(double v) noexcept {
        if (!(v >= lo && v <= hi)) return std::nullopt; // also rejects NaN
        return Quantity{v};
    }
    static constexpr Quantity clamp(double v) noexcept {
        if (!(v == v)) return Quantity{Traits::neutral}; // NaN -> neutral
        return Quantity{v < lo ? lo : (v > hi ? hi : v)};
    }
    static constexpr Quantity neutral() noexcept { return Quantity{Traits::neutral}; }

    constexpr double value() const noexcept { return v_; }
    friend constexpr bool operator==(Quantity, Quantity) = default;
    friend constexpr auto operator<=>(Quantity, Quantity) = default;

private:
    constexpr explicit Quantity(double v) noexcept : v_(v) {}
    double v_ = Traits::neutral;
};

// Absolute user-facing ranges (what the plugin UI and host parameters allow).
struct LevelDbTraits  { static constexpr double lo = -60.0, hi = 12.0, neutral = 0.0; };
struct PanTraits      { static constexpr double lo = -1.0,  hi = 1.0,  neutral = 0.0; };   // -1 L, +1 R
struct SideDbTraits   { static constexpr double lo = -24.0, hi = 6.0,  neutral = 0.0; };   // M/S side gain
struct EqGainTraits   { static constexpr double lo = -15.0, hi = 15.0, neutral = 0.0; };
struct EqFreqTraits   { static constexpr double lo = 20.0,  hi = 20000.0, neutral = 1000.0; };
struct EqQTraits      { static constexpr double lo = 0.2,   hi = 10.0, neutral = 0.71; };

using LevelDb = Quantity<LevelDbTraits>;
using Pan     = Quantity<PanTraits>;
using SideDb  = Quantity<SideDbTraits>;
using EqGain  = Quantity<EqGainTraits>;
using EqFreq  = Quantity<EqFreqTraits>;   // Hz
using EqQ     = Quantity<EqQTraits>;

// Offsets and deltas. Plain doubles wrapped so a delta cannot be passed where an absolute is expected.
// They may be negative and are range-checked by the guardrails, not here.
template <class Tag>
struct Delta {
    double v = 0.0;
    friend constexpr bool operator==(Delta, Delta) = default;
};
struct DbTag {};      using DbDelta  = Delta<DbTag>;
struct PanTag {};     using PanDelta = Delta<PanTag>;
struct OctTag {};     using OctDelta = Delta<OctTag>;   // EQ centre frequency, in octaves
struct Log2Tag {};    using Log2Delta = Delta<Log2Tag>; // EQ Q, as log2 of a ratio

// Time is counted in audio samples. Wall-clock is only for timeouts.
struct SamplePos {
    std::int64_t v = 0;
    friend constexpr auto operator<=>(SamplePos, SamplePos) = default;
};
struct Millis {
    std::int64_t v = 0;
    friend constexpr auto operator<=>(Millis, Millis) = default;
};

} // namespace sp
