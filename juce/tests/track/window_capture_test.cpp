// WindowCapture and AnalysisThread as one track runs them, with a scripted host: blocks of random size
// 15 to 512 on a looping timeline that splits blocks at the loop edge, as REAPER does. The analysis
// drains inline after every block, as in offline render, so every test is deterministic.
// Builds into test-juce-track. Run it with `ctest --test-dir build -R juce.track`.
#include "common/AnalysisThread.h"
#include "common/WindowCapture.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <new>
#include <random>
#include <vector>

namespace
{
thread_local bool counting = false;
thread_local int allocations = 0;
} // namespace

// Counts allocations made on this thread while `counting` is set. The default aligned and nothrow
// forms end up here or in free(), so they stay compatible.
void* operator new (std::size_t n)
{
	if (counting)
		++allocations;
	if (void* p = std::malloc (n ? n : 1))
		return p;
	throw std::bad_alloc {};
}
void operator delete (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
using Catch::Approx;
using sp::wire::AbortReason;

constexpr double rate = 48000.0;
constexpr std::int64_t loopLength = 96000;	 // 2 s, from timeline sample 0
constexpr std::int64_t windowLength = 48000; // 1 s

// A source indexed by timeline sample: decaying noise bursts on a sine, different on each channel, so
// a window that opens one sample off reads differently.
struct Source
{
	std::vector<float> left, right;
	Source() : left (loopLength), right (loopLength)
	{
		std::mt19937 rng (11);
		std::normal_distribution<float> noise (0.0f, 0.2f);
		for (std::int64_t i = 0; i < loopLength; ++i)
		{
			const auto t = static_cast<double> (i) / rate;
			const auto burst = static_cast<float> (std::exp (-30.0 * std::fmod (t, 0.25)));
			const auto u = static_cast<std::size_t> (i);
			left[u] = 0.3f * static_cast<float> (std::sin (2.0 * M_PI * 220.0 * t)) + burst * noise (rng);
			right[u] = 0.2f * static_cast<float> (std::sin (2.0 * M_PI * 330.0 * t)) + burst * noise (rng);
		}
	}
};

const Source& source()
{
	static const Source s;
	return s;
}

sp::WindowSpec specAt (std::uint64_t id, std::int64_t start)
{
	sp::WindowSpec spec;
	spec.id = sp::WindowId { id };
	spec.start = sp::SamplePos { start };
	spec.length_samples = windowLength;
	spec.sample_rate = rate;
	return spec;
}

// What the plugin arms for a spec, as TrackProcessor::window_arm does.
sp::rt::ArmedWindow armedFor (const sp::WindowSpec& spec)
{
	const auto settle = static_cast<std::int64_t> (sp::Analyzer::settle_samples (rate));
	return { .epoch = static_cast<std::uint32_t> (spec.id.v),
			 .start_sample = spec.start.v,
			 .length_samples = spec.length_samples + settle,
			 .loop_samples = loopLength,
			 .wait_samples = loopLength + static_cast<std::int64_t> (rate) };
}

// One track: ring, capture and analysis, and a host that plays the source on a loop.
struct Track
{
	sp::rt::SampleRing ring;
	sp::WindowCapture capture { ring };
	std::vector<sp::AnalysisThread::Finished> finished;
	sp::AnalysisThread analysis { ring, [this] (const sp::AnalysisThread::Finished& f) { finished.push_back (f); } };
	std::mt19937 rng;
	std::uniform_int_distribution<std::uint32_t> size { 15, 512 };
	std::int64_t position = 0;
	std::vector<float> left = std::vector<float> (512), right = std::vector<float> (512);
	bool drainEachBlock = true;

	explicit Track (unsigned seed, std::uint32_t ringFrames = static_cast<std::uint32_t> (11 * rate)) : rng (seed)
	{
		ring.prepare (ringFrames);
	}

	void arm (const sp::WindowSpec& spec)
	{
		analysis.expect (spec);
		capture.arm (armedFor (spec));
	}

	void cancel (sp::WindowId window)
	{
		if (analysis.forget (window))
			capture.arm ({});
	}

	// One block. The host splits a block at the loop end, and the next starts at the loop start.
	// Returns the block size.
	std::uint32_t block (bool playing = true, std::int64_t rampLeft = 0)
	{
		const auto n = static_cast<std::uint32_t> (std::min<std::int64_t> (size (rng), loopLength - position));
		for (std::uint32_t i = 0; i < n; ++i)
		{
			const auto at = static_cast<std::size_t> (position + i);
			left[i] = source().left[at];
			right[i] = source().right[at];
		}
		counting = true;
		capture.process ({ .timeline = position, .playing = playing, .looping = false, .rampLeft = rampLeft }, left.data(), right.data(), n);
		counting = false;
		if (playing)
			position = (position + n) % loopLength;
		if (drainEachBlock)
			analysis.drain();
		return n;
	}

	// Plays until a report comes, for at most two loops and a second.
	bool playUntilReport()
	{
		for (std::int64_t played = 0; finished.empty() && played < 2 * loopLength + static_cast<std::int64_t> (rate);)
			played += block();
		return ! finished.empty();
	}

	void playUntil (sp::WindowCapture::State state)
	{
		for (int i = 0; capture.state() != state; ++i)
		{
			REQUIRE (i < 2000);
			block();
		}
	}
};

// The window an Analyzer reads from `start` on the looping timeline, pushed in one go.
sp::Analyzer expected (std::int64_t start)
{
	sp::Analyzer a (rate, windowLength);
	const auto settle = static_cast<std::int64_t> (sp::Analyzer::settle_samples (rate));
	for (std::int64_t i = 0; i < windowLength + settle; ++i)
	{
		const auto at = static_cast<std::size_t> ((start + i) % loopLength);
		a.push (&source().left[at], &source().right[at], 1);
	}
	return a;
}

AbortReason abortOf (const sp::AnalysisThread::Finished& f)
{
	const auto* abort = std::get_if<sp::wire::WindowAbort> (&f.report);
	REQUIRE (abort != nullptr);
	return abort->reason;
}

} // namespace

TEST_CASE ("A window opens on its exact start sample whatever the block sizes, across the loop wrap", "[window_capture]")
{
	// The window runs from 1.7 s, past the loop end at 2 s, and on from the loop start.
	const std::int64_t start = 1024 * 80;
	const auto want = expected (start);
	const auto wantMetrics = want.metrics();
	const auto wantCells = want.cells();
	int offsetsInsideABlock = 0;
	for (unsigned seed : { 1u, 2u, 3u, 4u, 5u })
	{
		Track track (seed);
		track.arm (specAt (7, start));
		REQUIRE (track.playUntilReport());
		REQUIRE (track.finished.size() == 1);
		const auto& done = track.finished[0];
		const auto* result = std::get_if<sp::wire::WindowResult> (&done.report);
		REQUIRE (result != nullptr);
		CHECK (result->window == sp::WindowId { 7 });
		CHECK (done.startSample == start);
		offsetsInsideABlock += done.startOffset > 0;
		CHECK (result->metrics.lufs == Approx (wantMetrics.lufs).epsilon (1e-9));
		CHECK (result->metrics.true_peak_db == Approx (wantMetrics.true_peak_db).epsilon (1e-9));
		for (std::size_t b = 0; b < wantMetrics.bands_db.size(); ++b)
			CHECK (result->metrics.bands_db[b] == Approx (wantMetrics.bands_db[b]).epsilon (1e-9));
		REQUIRE (result->cells.frames() == wantCells.frames());
		CHECK (result->cells.data() == wantCells.data());
		CHECK (! result->silent);
		CHECK (track.capture.state() == sp::WindowCapture::State::finished);
	}
	CHECK (offsetsInsideABlock >= 3); // the start fell inside a block, not on its edge, for most seeds
}

TEST_CASE ("A window one sample later reads differently, so the start check can fail", "[window_capture]")
{
	const std::int64_t start = 1024 * 80;
	Track track (1);
	track.arm (specAt (7, start + 1));
	REQUIRE (track.playUntilReport());
	const auto& result = std::get<sp::wire::WindowResult> (track.finished[0].report);
	CHECK (result.cells.data() != expected (start).cells().data());
}

TEST_CASE ("Stopping mid-window aborts with transport_stopped, and waiting stopped before the start does not", "[window_capture]")
{
	Track track (2);
	track.arm (specAt (3, 1024 * 10));
	for (int i = 0; i < 50; ++i)
		track.block (false); // stopped while armed: it waits
	CHECK (track.capture.state() == sp::WindowCapture::State::armed);
	track.playUntil (sp::WindowCapture::State::capturing);
	for (int i = 0; i < 20; ++i)
		track.block();
	track.block (false);
	REQUIRE (track.finished.size() == 1);
	CHECK (abortOf (track.finished[0]) == AbortReason::TransportStopped);
	CHECK (track.finished[0].startSample == 1024 * 10);
	CHECK (std::get<sp::wire::WindowAbort> (track.finished[0].report).window == sp::WindowId { 3 });
}

TEST_CASE ("A full ring aborts with overrun, and copies nothing more", "[window_capture]")
{
	Track track (3, 8192); // far less than the window, and nothing drains it
	track.drainEachBlock = false;
	track.arm (specAt (4, 0));
	track.playUntil (sp::WindowCapture::State::capturing);
	while (track.capture.state() == sp::WindowCapture::State::capturing)
		track.block();
	// The record that ends the window goes in at once if it fits, or after the next drain.
	track.drainEachBlock = true;
	track.block();
	track.block();
	REQUIRE (track.finished.size() == 1);
	CHECK (abortOf (track.finished[0]) == AbortReason::Overrun);
	CHECK (track.capture.state() == sp::WindowCapture::State::finished);
}

TEST_CASE ("Nothing is copied while idle, and the audio thread never allocates", "[window_capture]")
{
	Track track (4);
	allocations = 0;
	for (int i = 0; i < 2000; ++i)
		track.block();
	sp::rt::BlockMeta meta;
	std::vector<float> l (sp::WindowCapture::maxRecord), r (sp::WindowCapture::maxRecord);
	CHECK (! track.ring.pop (meta, l, r).has_value());

	track.drainEachBlock = false;
	track.arm (specAt (5, 0));
	track.playUntil (sp::WindowCapture::State::finished); // armed, capturing, finished
	for (int i = 0; i < 500; ++i)
		track.block();
	CHECK (allocations == 0);

	// The finished window copied exactly its samples, and nothing went in after it.
	std::int64_t copied = 0;
	while (const auto n = track.ring.pop (meta, l, r))
		copied += *n;
	CHECK (copied == armedFor (specAt (5, 0)).length_samples);
}

TEST_CASE ("A jump that is not a loop wrap aborts with transport_jumped", "[window_capture]")
{
	Track track (5);
	track.arm (specAt (6, 1024 * 4));
	track.playUntil (sp::WindowCapture::State::capturing);
	track.position = (track.position + 4800) % loopLength;
	track.block();
	REQUIRE (track.finished.size() == 1);
	CHECK (abortOf (track.finished[0]) == AbortReason::TransportJumped);
}

TEST_CASE ("An agent ramp still running at the start sample, or a start that never comes, is missed", "[window_capture]")
{
	SECTION ("ramp")
	{
		Track track (6);
		track.arm (specAt (8, 1024 * 4));
		do
			track.block (true, 1 << 20);
		while (track.capture.state() == sp::WindowCapture::State::armed);
		REQUIRE (track.finished.size() == 1);
		CHECK (abortOf (track.finished[0]) == AbortReason::Missed);
	}
	SECTION ("never")
	{
		Track track (7);
		track.arm (specAt (9, loopLength + 1024)); // past the loop end, so the playhead never gets there
		REQUIRE (track.playUntilReport());
		CHECK (abortOf (track.finished[0]) == AbortReason::Missed);
	}
}

TEST_CASE ("A cancelled window stops copying and reports nothing, and a new window replaces a running one", "[window_capture]")
{
	Track track (8);
	track.arm (specAt (10, 1024 * 4));
	track.playUntil (sp::WindowCapture::State::capturing);
	track.cancel (sp::WindowId { 10 });
	track.block();
	CHECK (track.capture.state() == sp::WindowCapture::State::idle);

	track.arm (specAt (11, 1024 * 8));
	track.playUntil (sp::WindowCapture::State::capturing);
	track.arm (specAt (12, 1024 * 40));
	REQUIRE (track.playUntilReport());
	REQUIRE (track.finished.size() == 1);
	CHECK (std::get<sp::wire::WindowResult> (track.finished[0].report).window == sp::WindowId { 12 });
}

TEST_CASE ("Preparing again ends a running window, and keeps an armed one unless the rate changed", "[window_capture]")
{
	Track track (9);
	track.arm (specAt (13, 1024 * 4));
	track.playUntil (sp::WindowCapture::State::capturing);
	track.capture.prepare (false);
	track.block();
	REQUIRE (track.finished.size() == 1);
	CHECK (abortOf (track.finished[0]) == AbortReason::HostSuspended);

	track.arm (specAt (14, 1024 * 30));
	track.block();
	track.capture.prepare (false);
	CHECK (track.capture.state() == sp::WindowCapture::State::armed);
	track.capture.prepare (true);
	track.block();
	REQUIRE (track.finished.size() == 2);
	CHECK (abortOf (track.finished[1]) == AbortReason::SampleRateChanged);
}
