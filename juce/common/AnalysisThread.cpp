// AnalysisThread: drains the SampleRing, runs one Analyzer per window, and queues the reports.
#include "common/AnalysisThread.h"

#include "common/WindowCapture.h"

#include "sp/net/clock.h"

#include <utility>

namespace sp
{
namespace
{
// Far inside the 11 s ring, so only a stall of seconds overruns it.
constexpr auto drainEvery = std::chrono::milliseconds (10);
// The net thread takes reports on every turn and a window lasts seconds, so the cap only matters when
// the net thread stalls. Then the oldest go first.
constexpr std::size_t keptReports = 16;
constexpr double silentLufs = -120.0; // integrated loudness when no 400 ms block passes the gates

// The audio thread knows a window only by the low 32 bits of its id, as TrackProcessor::window_arm arms it.
std::uint32_t epochOf (WindowId window) { return static_cast<std::uint32_t> (window.v); }
} // namespace

AnalysisThread::AnalysisThread (rt::SampleRing& r, OnFinished finished)
	: ring (r), onFinished (std::move (finished)), left (WindowCapture::maxRecord), right (WindowCapture::maxRecord)
{
}

AnalysisThread::~AnalysisThread()
{
	stop();
}

void AnalysisThread::expect (const WindowSpec& spec)
{
	const std::scoped_lock lock (specLock);
	expected = spec;
}

bool AnalysisThread::forget (WindowId window)
{
	const std::scoped_lock lock (specLock);
	if (! expected || expected->id != window)
		return false;
	expected.reset();
	return true;
}

void AnalysisThread::refuse (WindowId window, wire::AbortReason why)
{
	finish ({ .report = wire::WindowAbort { window, why } }, false);
}

std::vector<WindowReport> AnalysisThread::take()
{
	const std::scoped_lock lock (outLock);
	std::vector<WindowReport> all (std::make_move_iterator (out.begin()), std::make_move_iterator (out.end()));
	out.clear();
	return all;
}

void AnalysisThread::start()
{
	if (thread.joinable())
		return;
	stopping = false;
	thread = std::thread ([this] { run(); });
}

void AnalysisThread::stop()
{
	if (! thread.joinable())
		return;
	{
		const std::scoped_lock lock (runLock);
		stopping = true;
	}
	woken.notify_all();
	thread.join();
	const std::scoped_lock lock (drainLock);
	open.reset();
}

void AnalysisThread::run()
{
	cpuMark = net::thread_cpu_ms();
	wallMark = std::chrono::steady_clock::now();
	std::unique_lock lock (runLock);
	while (! stopping)
	{
		lock.unlock();
		drainFrom (true);
		lock.lock();
		woken.wait_for (lock, drainEvery, [this] { return stopping; });
	}
}

void AnalysisThread::drainFrom (bool onThread)
{
	const std::scoped_lock lock (drainLock);
	rt::BlockMeta meta;
	while (const auto count = ring.pop (meta, left, right))
		feed (meta, *count, onThread);
}

std::optional<WindowSpec> AnalysisThread::specFor (std::uint32_t epoch)
{
	const std::scoped_lock lock (specLock);
	if (expected && epochOf (expected->id) == epoch)
		return expected;
	return std::nullopt;
}

// One record. A record for a window the net thread no longer expects, because it was cancelled or
// replaced, is dropped.
void AnalysisThread::feed (const rt::BlockMeta& meta, std::uint32_t count, bool onThread)
{
	if (meta.abort)
	{
		const auto spec = specFor (meta.epoch);
		Finished done { .report = wire::WindowAbort { spec ? spec->id : WindowId {}, *meta.abort } };
		if (open && epochOf (open->spec.id) == meta.epoch)
		{
			done.startSample = open->startSample;
			done.startOffset = open->startOffset;
			open.reset();
		}
		if (spec)
			finish (std::move (done), onThread);
		return;
	}
	if (meta.epoch_start_offset != rt::kNoEpochStart)
	{
		open.reset();
		if (const auto spec = specFor (meta.epoch))
			open.emplace (Open { *spec, Analyzer (spec->sample_rate, static_cast<std::size_t> (spec->length_samples)), meta.timeline_start + meta.epoch_start_offset, meta.epoch_start_offset });
	}
	if (! open || epochOf (open->spec.id) != meta.epoch)
		return;
	open->analyzer.push (left.data(), right.data(), count);
	if (! open->analyzer.settled())
		return;
	if (! specFor (meta.epoch)) // cancelled while it ran
	{
		open.reset();
		return;
	}
	wire::WindowResult result { open->spec.id, open->analyzer.metrics(), open->analyzer.cells(), false };
	result.silent = result.metrics.lufs <= silentLufs;
	Finished done { .report = std::move (result), .startSample = open->startSample, .startOffset = open->startOffset };
	open.reset();
	finish (std::move (done), onThread);
}

void AnalysisThread::finish (Finished done, bool onThread)
{
	if (onThread)
	{
		const auto cpu = net::thread_cpu_ms();
		const auto wall = std::chrono::steady_clock::now();
		done.cpuMs = cpu - cpuMark;
		done.wallMs = std::chrono::duration<double, std::milli> (wall - wallMark).count();
		cpuMark = cpu;
		wallMark = wall;
	}
	{
		const std::scoped_lock lock (outLock);
		out.push_back (done.report);
		while (out.size() > keptReports)
			out.pop_front();
	}
	if (onFinished)
		onFinished (done);
}

} // namespace sp
