#pragma once

// The thread that turns window audio from the SampleRing into WindowReports for the hub. SP Track owns
// one. WindowCapture.h is the audio thread's half.

#include "sp/analyzer.h"
#include "sp/rt.h"
#include "sp/track_model.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace sp
{

// The analysis half of a window (architecture section 3). It pops what WindowCapture copied into the
// SampleRing, runs the P20 Analyzer over the window from its first sample, and turns the outcome into
// a WindowReport: the metrics and cells once the window settles, or the abort the capture recorded.
// The net thread tells it which window the capture was armed with, so a report names the whole
// WindowId, and takes the reports to send. Reports wait for the net thread, at most the newest 16.
//
// A thread of its own drains the ring every 10 ms. Offline render calls drain() after each block, so a
// render faster than real time cannot overrun the ring. Never on the real-time audio thread.
class AnalysisThread
{
public:
	// A report, and what the event log says with it.
	struct Finished
	{
		WindowReport report;
		std::optional<std::int64_t> startSample = std::nullopt; // where the window opened on the timeline, once it had
		std::uint32_t startOffset = 0;			 // the window's first sample inside that block
		// The analysis thread's CPU and wall time since its previous report. None for an inline drain.
		std::optional<double> cpuMs = std::nullopt, wallMs = std::nullopt;
	};
	using OnFinished = std::function<void (const Finished&)>;

	// `onFinished` runs on whichever thread finished the report, after it is ready for take(): the
	// analysis thread, the thread that called drain(), or the net thread for refuse(). Construction
	// allocates the record buffers and starts no thread.
	AnalysisThread (rt::SampleRing&, OnFinished);
	// Stops the thread. The ring must outlive this object.
	~AnalysisThread();

	// Net thread. The window the capture is armed with, so that its reports can name it.
	void expect (const WindowSpec&);
	// Net thread. Forgets `window` when it is the one expected, and says whether it was.
	bool forget (WindowId window);
	// Net thread. A window the track will not arm, reported at once.
	void refuse (WindowId window, wire::AbortReason why);
	// Net thread. Every report since the last call, oldest first.
	std::vector<WindowReport> take();

	// Message thread. Prepare the ring only while the thread is stopped. Stopping drops a window that
	// is half analysed. Both are safe to repeat.
	void start();
	void stop();

	// Pops and analyses everything in the ring. TrackProcessor calls it from processBlock during
	// offline render only. It takes drainLock and runs the Analyzer, so never in a real-time block.
	void drain() { drainFrom (false); }

private:
	struct Open
	{
		WindowSpec spec;
		Analyzer analyzer;
		std::int64_t startSample;
		std::uint32_t startOffset;
	};

	void run();
	void drainFrom (bool onThread);
	void feed (const rt::BlockMeta&, std::uint32_t count, bool onThread);
	std::optional<WindowSpec> specFor (std::uint32_t epoch);
	void finish (Finished, bool onThread);

	rt::SampleRing& ring;
	OnFinished onFinished;

	std::mutex specLock; // the net thread writes `expected`, the draining thread reads it
	std::optional<WindowSpec> expected;

	std::mutex drainLock; // the thread, and offline render's inline drain
	std::optional<Open> open;
	std::vector<float> left, right;

	std::mutex outLock; // the finishing thread appends to `out`, the net thread takes it
	std::deque<WindowReport> out;

	std::mutex runLock; // guards `stopping`, so stop() wakes the thread out of its 10 ms wait
	std::condition_variable woken;
	bool stopping = false;
	std::thread thread;

	// The analysis thread only.
	double cpuMark = 0.0;
	std::chrono::steady_clock::time_point wallMark;
};

} // namespace sp
