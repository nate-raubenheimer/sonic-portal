// Types that cross the audio thread boundary. The audio thread never allocates, locks or does I/O.
// It reads RtParams and EpochRequest, and writes BlockMeta plus samples into SampleRing.
// Everything here is preallocated in prepareToPlay or at construction.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <type_traits>
#include "sp/domain.h"

namespace sp::rt {

// One block's strip targets: effective(user, active agent layer), already saturated to the legal
// ranges. TrackController (message and net threads, one mutex) composes it. The audio thread ramps
// toward it: level, pan and width linearly over ramp_samples, EQ per 64-sample control block.
struct RtParams {
    float level_gain = 1.0f;               // linear
    float pan = 0.0f;                      // -1..1
    float side_gain = 1.0f;                // linear M/S side gain
    struct Eq { float freq_hz = 1000.0f, gain_db = 0.0f, q = 0.71f; };
    std::array<Eq, kEqBands> eq{};
    std::uint32_t ramp_samples = 2400;     // 50 ms at 48 kHz, set by the hub per move
    std::uint32_t layer_rev = 0;           // which agent layer these values came from
};
static_assert(std::is_trivially_copyable_v<RtParams>);

// One writer (serialised by TrackController's mutex, which the audio thread never takes), one
// reader (the audio thread). publish() copies into the back slot and swaps it in. acquire() is one
// atomic exchange at block start. T is trivially copyable, so nothing allocates.
template <class T>
class TripleBuffer {
    static_assert(std::is_trivially_copyable_v<T>);
public:
    void publish(const T& value) noexcept;
    const T& acquire() noexcept;
private:
    std::array<T, 3> slots_{};
    std::atomic<std::uint8_t> middle_{1};  // slot index, high bit = fresh
    std::uint8_t back_ = 0, front_ = 2;
};

// Net thread -> audio thread: "window `epoch` starts at timeline sample `start_sample` and lasts
// `length_samples` processed samples". A seqlock over atomics: the writer makes seq odd, stores the
// fields, makes seq even. The audio thread reads seq, the fields, then seq again, and on a torn read
// tries again next block. Every field is atomic, so a torn read is a retry, not a data race.
struct EpochRequest {
    std::atomic<std::uint32_t> seq{0};
    std::atomic<std::uint32_t> epoch{0};          // low 32 bits of the WindowId. 0 = disarmed.
    std::atomic<std::int64_t> start_sample{0};    // grid aligned, inside the loop range
    std::atomic<std::int64_t> length_samples{0};
};

inline constexpr std::uint32_t kNoEpochStart = 0xFFFFFFFFu;

// Written by the audio thread in front of each block it pushes. The window starts at the exact
// sample `epoch_start_offset` inside the block whose timeline range contains start_sample. The
// audio thread copies from that sample on, and nothing before it, so every track's window opens on
// the same timeline sample whatever its block size.
struct BlockMeta {
    std::int64_t timeline_start = 0;              // host position of the block's first sample
    std::uint32_t num_samples = 0;                // any size up to the max block (REAPER splits at loop edges)
    std::uint32_t epoch = 0;                      // window this block belongs to
    std::uint32_t epoch_start_offset = kNoEpochStart; // set only on the block where the window starts
    bool playing = false;
    bool non_realtime = false;
    bool discontinuity = false;                   // position jumped and it was not a loop wrap
    bool ramp_active = false;                     // a parameter ramp was still running at the window start
};
static_assert(std::is_trivially_copyable_v<BlockMeta>);

// SPSC ring of BlockMeta plus stereo float samples, about 11 s, sized in prepareToPlay. The audio
// thread pushes only while a window is armed. A full ring sets `overrun` and the track aborts the
// window. The audio thread never waits.
class SampleRing {
public:
    bool push(const BlockMeta& meta, const float* left, const float* right,
              std::uint32_t first_sample, std::uint32_t count) noexcept;   // false: full
    bool overrun() const noexcept { return overrun_.load(std::memory_order_relaxed); }
private:
    std::atomic<bool> overrun_{false};
};

// Master only: transport as the audio thread saw it, read by the hub every 50 ms. Seqlock over
// atomics, same rule as EpochRequest.
struct TransportCell {
    std::atomic<std::uint32_t> seq{0};
    std::atomic<bool> playing{false}, looping{false}, non_realtime{false};
    std::atomic<double> tempo_bpm{120.0}, sample_rate{48000.0};
    std::atomic<std::int64_t> position{0}, loop_start{0}, loop_end{0};
    std::atomic<std::int32_t> ts_num{4}, ts_den{4};
    std::atomic<std::uint64_t> jump_epoch{0};
};

} // namespace sp::rt
