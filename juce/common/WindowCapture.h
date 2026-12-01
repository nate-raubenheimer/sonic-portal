#pragma once

// The audio thread's state machine that copies a measurement window into the SampleRing. SP Track owns
// one. AnalysisThread.h is the reading half.

#include "sp/rt.h"

#include <cstdint>
#include <optional>
#include <variant>

namespace sp
{

// The audio thread's half of a window (architecture section 3). The net thread arms a window through
// rt::EpochRequest. On the block whose timeline range holds the window's start sample, the audio
// thread starts copying into the SampleRing at that exact sample, and stops once the window and the
// frame that settles it have gone in. Nothing is copied while no window runs.
//
// A window ends early, with one record that names why, when:
//   transport_stopped  the transport stops, or the host gives no position, after the start
//   transport_jumped   the playhead moves other than forward by a block or back by one loop
//   overrun            the ring is full, because the analysis thread fell behind
//   missed             an agent ramp still runs at the start sample, or the start never comes round
//   sample_rate_changed / host_suspended  the host prepares again (prepare())
// While armed and waiting for the start, a stopped transport only waits.
class WindowCapture
{
public:
	// The most samples one ring record holds. A longer block goes in as several records.
	static constexpr std::uint32_t maxRecord = 2048;

	// One block as the host described it.
	struct Block
	{
		std::optional<std::int64_t> timeline = std::nullopt; // the block's first sample on the host timeline, if the host gave one
		bool playing = false;
		bool looping = false;		 // the host says it loops: any move back is then a loop wrap
		std::int64_t rampLeft = 0;	 // samples left of an agent ramp at the block's first sample
	};

	explicit WindowCapture (rt::SampleRing& r) : ring (r) {}

	// Net thread. A new epoch replaces any window armed or running. Epoch 0 cancels.
	void arm (const rt::ArmedWindow& window) noexcept { request.store (window); }

	// Never during process(): TrackProcessor calls it from prepareToPlay. The host prepared again, so the
	// audio stream broke: a running window ends, and an armed one keeps waiting unless the sample rate
	// changed.
	void prepare (bool rateChanged) noexcept;

	// Audio thread. Never allocates, locks or waits. `right` may equal `left`.
	void process (const Block&, const float* left, const float* right, std::uint32_t n) noexcept;

	// What the audio thread is doing, for tests. Not synchronised: read it only between process() calls.
	enum class State
	{
		idle,
		armed,
		capturing,
		aborting,
		finished
	};
	State state() const noexcept { return static_cast<State> (phase.index()); }

private:
	struct Idle // no window armed
	{
	};
	struct Armed // waiting for the start sample
	{
		rt::ArmedWindow window;
		std::int64_t waited = 0; // processed samples since it was armed
	};
	struct Capturing
	{
		rt::ArmedWindow window;
		std::int64_t left;	   // samples still to copy
		std::int64_t expected; // the timeline position the next block should start at
	};
	struct Aborting // the record that ends the window early has not fit in the ring yet
	{
		std::uint32_t epoch;
		wire::AbortReason why;
	};
	struct Finished // done or aborted. The request still names it, so it must not run again.
	{
		std::uint32_t epoch;
	};
	using Phase = std::variant<Idle, Armed, Capturing, Aborting, Finished>;

	void follow (const rt::ArmedWindow& wanted) noexcept;
	void wait (Armed&, const Block&, const float* left, const float* right, std::uint32_t n) noexcept;
	void capture (Capturing&, const Block&, const float* left, const float* right, std::uint32_t n) noexcept;
	// Copies [first, first + count) of the block, at most what the window still needs.
	void copy (Capturing&, rt::BlockMeta, const float* left, const float* right, std::uint32_t first, std::uint32_t count) noexcept;
	void end (std::uint32_t epoch, wire::AbortReason) noexcept;
	void flush (const Aborting&) noexcept;

	rt::EpochRequest request;
	rt::ArmedWindow wanted {}; // the last request read whole
	rt::SampleRing& ring;
	Phase phase = Idle {};
};

} // namespace sp
