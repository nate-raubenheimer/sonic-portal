// Types that cross the audio thread boundary (architecture section 3, plan P05). The audio thread
// never allocates, locks or does I/O, and no call here makes either side wait.
// - TripleBuffer: one writer hands the audio thread its newest value. The track plugin carries its
//   agent targets in one.
// - SeqCell: a small value behind a seqlock. EpochRequest carries a window arm into the audio thread.
//   TransportCell is meant to carry the master's transport out of it.
// - SampleRing: the audio thread pushes BlockMeta records plus samples for the analysis thread.
// Everything here is fixed size from construction, except SampleRing, which prepare() sizes.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>
#include "sp/domain.h"
#include "sp/wire.h"

namespace sp::rt {

// One block's strip targets: effective(user, active agent layer), inside the ranges units.h allows.
// The track plugin's audio thread composes it at each block start (TrackProcessor::targets) and
// passes it to StripProcessor::process, which ramps toward it: level, pan and width linearly over
// ramp_samples, EQ per 64-sample control block. RtParams{} is the neutral strip.
struct RtParams {
    float level_gain = 1.0f;               // linear
    float pan = 0.0f;                      // -1 hard left .. 1 hard right
    float side_gain = 1.0f;                // linear M/S side gain
    // One band. Band b's shape is kEqBandKinds[b].
    struct Eq { float freq_hz = 1000.0f, gain_db = 0.0f, q = 0.71f; };
    std::array<Eq, kEqBands> eq{};
    // Samples a move to these targets takes. The strip reads it only on a call where a target
    // changed. 2400 is 50 ms at 48 kHz. TrackProcessor sets the hub's ramp on the block an agent
    // move arrives, and 20 ms otherwise.
    std::uint32_t ramp_samples = 2400;
    // Which agent layer these values came from. The plugin leaves it 0 and the strip ignores it.
    // rt_bench uses it as a sequence number.
    std::uint32_t layer_rev = 0;
};
static_assert(std::is_trivially_copyable_v<RtParams>);

// One writer at a time, one reader. In the track plugin the writers are the message and net
// threads, serialised by TrackController's mutex, which the audio thread never takes. The reader
// is the audio thread. Neither side allocates, locks or waits.
//
// publish() copies into the back slot and swaps it in. acquire() is one atomic load, plus one
// exchange when a newer value is waiting. A value the reader has not picked up yet is replaced by
// the next publish, so the reader sees only the newest. It never sees a value older than one it
// already saw. Before the first publish, acquire() returns T{}.
template <class T>
class TripleBuffer {
    static_assert(std::is_trivially_copyable_v<T>);
    static_assert(std::atomic<std::uint8_t>::is_always_lock_free);
public:
    // Writer. Callers serialise among themselves.
    void publish(const T& value) noexcept {
        slots_[back_] = value;
        back_ = middle_.exchange(back_ | kFresh, std::memory_order_acq_rel) & kIndex;
    }
    // Reader only. The reference stays valid until the next acquire().
    const T& acquire() noexcept {
        if (middle_.load(std::memory_order_relaxed) & kFresh)
            front_ = middle_.exchange(front_, std::memory_order_acq_rel) & kIndex;
        return slots_[front_];
    }
private:
    static constexpr std::uint8_t kFresh = 0x80, kIndex = 0x03;
    std::array<T, 3> slots_{};
    std::atomic<std::uint8_t> middle_{1};  // slot index, high bit = fresh
    std::uint8_t back_ = 0, front_ = 2;    // the writer's slot, the reader's slot
};

// A value of trivially copyable T behind a seqlock whose storage is all atomics, so a torn read is
// a retry, not a data race. One writer, any number of readers. Neither side allocates, locks or
// waits. The writer makes seq odd, stores the words, makes seq even. A reader loads seq, the words,
// then seq again, and try_load() returns nullopt when the two differ or a write was in progress.
// The caller retries later. Before the first store the cell holds T{}.
//
// Release stores and acquire loads on every word, instead of fences, keep the ordering visible to
// ThreadSanitizer and to GCC's -Wtsan.
template <class T>
class SeqCell {
    static_assert(std::is_trivially_copyable_v<T>);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static constexpr std::size_t kWords = (sizeof(T) + 7) / 8;
    using Words = std::array<std::uint64_t, kWords>;
public:
    SeqCell() noexcept { store_words(to_words(T{})); }

    // Writer only.
    void store(const T& value) noexcept {
        const std::uint64_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1, std::memory_order_relaxed);
        store_words(to_words(value));
        seq_.store(s + 2, std::memory_order_release);
    }

    // Any reader. nullopt when a store overlapped the read.
    std::optional<T> try_load() const noexcept {
        const std::uint64_t before = seq_.load(std::memory_order_acquire);
        if (before & 1) return std::nullopt;
        Words w{};
        for (std::size_t i = 0; i < kWords; ++i) w[i] = words_[i].load(std::memory_order_acquire);
        if (seq_.load(std::memory_order_relaxed) != before) return std::nullopt;
        T value{};
        std::memcpy(static_cast<void*>(&value), w.data(), sizeof(T));
        return value;
    }
private:
    static Words to_words(const T& value) noexcept {
        Words w{};
        std::memcpy(w.data(), &value, sizeof(T));
        return w;
    }
    void store_words(const Words& w) noexcept {
        for (std::size_t i = 0; i < kWords; ++i) words_[i].store(w[i], std::memory_order_release);
    }
    std::atomic<std::uint64_t> seq_{0};
    std::array<std::atomic<std::uint64_t>, kWords> words_;
};

// Net thread -> audio thread: "window `epoch` starts at timeline sample `start_sample`. Copy
// `length_samples` processed samples from there". The net thread stores it (WindowCapture::arm) and
// the audio thread loads it at each block start. On a torn read the audio thread keeps the last
// value it loaded and tries again next block. A new epoch replaces the window in hand.
struct ArmedWindow {
    std::uint32_t epoch = 0;               // low 32 bits of the WindowId. 0 = disarmed.
    std::int64_t start_sample = 0;         // grid aligned, inside the loop range
    std::int64_t length_samples = 0;       // the window plus the band frame that settles it
    std::int64_t loop_samples = 0;         // one loop. The playhead moving back by exactly this is a loop wrap.
    std::int64_t wait_samples = 0;         // processed samples the start may take to come round, else `missed`
    bool operator==(const ArmedWindow&) const = default;
};
using EpochRequest = SeqCell<ArmedWindow>;

// BlockMeta::epoch_start_offset on every record but the one that opens a window.
inline constexpr std::uint32_t kNoEpochStart = 0xFFFFFFFFu;

// Written by the audio thread in front of each run of samples it pushes. The window starts at the
// exact sample `epoch_start_offset` inside the block whose timeline range contains start_sample. The
// audio thread copies from that sample on, and nothing before it, so every track's window opens on
// the same timeline sample whatever its block size. A window that ends early ends with one record
// that holds no samples and names why.
struct BlockMeta {
    std::int64_t timeline_start = 0;              // host position of the block's first sample
    // The host block's size, any size up to the max block (REAPER splits at loop edges). A block
    // pushed as several records repeats it. SampleRing::pop returns the record's own sample count.
    std::uint32_t num_samples = 0;
    std::uint32_t epoch = 0;                      // window this record belongs to
    std::uint32_t epoch_start_offset = kNoEpochStart; // set only on the record that opens the window
    std::optional<wire::AbortReason> abort = std::nullopt; // set only on the record that ends the window early
};
static_assert(std::is_trivially_copyable_v<BlockMeta>);

// SPSC ring of records, each a BlockMeta, a sample count, then that many left and that many right
// floats. Sized in prepareToPlay, about 11 s. The producer is the audio thread, which pushes only
// while a window is armed. The consumer is the analysis thread. In an offline render the thread
// that calls processBlock also drains it, and AnalysisThread serialises the two with a lock.
// A full ring refuses the push whole and sets the sticky `overrun` flag. An empty ring pops nullopt.
// push and pop never allocate, lock or wait.
class SampleRing {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
public:
    // Allocates, so never on the audio thread, and not concurrent with push or pop. Empties the ring
    // and clears overrun. Holds capacity_frames stereo frames, less 32 bytes per record.
    void prepare(std::uint32_t capacity_frames) {
        data_.assign(std::size_t{capacity_frames} * 2 * sizeof(float), std::byte{});
        write_.store(0, std::memory_order_relaxed);
        read_.store(0, std::memory_order_relaxed);
        overrun_.store(false, std::memory_order_relaxed);
    }

    // Audio thread. Copies left and right [first_sample, first_sample + count). false: full, nothing
    // written, overrun set. left and right must be valid pointers even when count is 0.
    bool push(const BlockMeta& meta, const float* left, const float* right,
              std::uint32_t first_sample, std::uint32_t count) noexcept {
        const std::uint64_t w = write_.load(std::memory_order_relaxed);
        const std::uint64_t bytes = sizeof(Header) + std::uint64_t{count} * 2 * sizeof(float);
        if (data_.size() - (w - read_.load(std::memory_order_acquire)) < bytes) {
            overrun_.store(true, std::memory_order_relaxed);
            return false;
        }
        const Header header{meta, count};
        std::uint64_t at = w;
        at = copy_in(at, &header, sizeof header);
        at = copy_in(at, left + first_sample, count * sizeof(float));
        at = copy_in(at, right + first_sample, count * sizeof(float));
        write_.store(at, std::memory_order_release);
        return true;
    }

    // Consumer. Copies the oldest record out and returns its sample count, or nullopt when empty.
    // left and right must hold the largest count pushed.
    std::optional<std::uint32_t> pop(BlockMeta& meta, std::span<float> left, std::span<float> right) noexcept {
        const std::uint64_t r = read_.load(std::memory_order_relaxed);
        if (write_.load(std::memory_order_acquire) == r) return std::nullopt;
        Header header{};
        std::uint64_t at = copy_out(r, &header, sizeof header);
        assert(header.count <= left.size() && header.count <= right.size());
        at = copy_out(at, left.data(), header.count * sizeof(float));
        at = copy_out(at, right.data(), header.count * sizeof(float));
        read_.store(at, std::memory_order_release);
        meta = header.meta;
        return header.count;
    }

    // Any thread. True once a push was refused, until clear_overrun() or prepare().
    bool overrun() const noexcept { return overrun_.load(std::memory_order_relaxed); }
    void clear_overrun() noexcept { overrun_.store(false, std::memory_order_relaxed); }

private:
    struct Header { BlockMeta meta; std::uint32_t count; };

    // An unprepared ring never reaches a copy, because push and pop see it as full and empty. The
    // check keeps the modulo visibly safe for MSVC, whose C4724 otherwise fails the build.
    std::size_t offset(std::uint64_t at) const noexcept {
        return data_.empty() ? 0 : static_cast<std::size_t>(at % data_.size());
    }
    std::uint64_t copy_in(std::uint64_t at, const void* src, std::size_t n) noexcept {
        const std::size_t i = offset(at), first = std::min(n, data_.size() - i);
        std::memcpy(data_.data() + i, src, first);
        std::memcpy(data_.data(), static_cast<const std::byte*>(src) + first, n - first);
        return at + n;
    }
    std::uint64_t copy_out(std::uint64_t at, void* dst, std::size_t n) const noexcept {
        const std::size_t i = offset(at), first = std::min(n, data_.size() - i);
        std::memcpy(dst, data_.data() + i, first);
        std::memcpy(static_cast<std::byte*>(dst) + first, data_.data(), n - first);
        return at + n;
    }

    std::vector<std::byte> data_;
    std::atomic<std::uint64_t> write_{0}, read_{0};   // byte positions, never wrapped
    std::atomic<bool> overrun_{false};
};

// Transport as the master's audio thread saw it, the trivially copyable form of TransportView
// (loop.h). Architecture section 3 has the master's audio thread store it in a TransportCell and
// the hub read it every 50 ms. P34 (issue #45) wires that up. Until then only tests and benches use it.
struct Transport {
    bool playing = false, looping = false, non_realtime = false; // non_realtime: offline render
    double tempo_bpm = 120.0, sample_rate = 48000.0;             // sample_rate in Hz
    std::int64_t position = 0, loop_start = 0, loop_end = 0;     // timeline samples
    std::int32_t ts_num = 4, ts_den = 4;                         // time signature, such as 3/4
    // Bumps on a seek that is not a loop wrap, a tempo change, or a sample-rate change.
    std::uint64_t jump_epoch = 0;
    bool operator==(const Transport&) const = default;
};
using TransportCell = SeqCell<Transport>;

} // namespace sp::rt
