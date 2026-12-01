#pragma once

// The per-instance debug event log that SP Track and SP Master write, and that the verify/ kit reads
// as evidence of what a host did.

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <climits>
#include <cstdint>
#include <mutex>

namespace sp
{

// "vst3", "au", "clap", or "other" for a processor no plugin wrapper made. Call it after the
// processor's bases are constructed.
const char* pluginFormat (const juce::AudioProcessor&);

// One JSON line per lifecycle event of a plugin instance. The log is on only when the file
// <dir>/debug-log exists, where <dir> is the discovery directory (architecture section 5). A file
// switch reaches hosts started from the Dock, where an environment variable would not. The file is
// ~/Library/Logs/SonicPortal/<pid>-<role>-<format>-<n>.jsonl, with n counting instances per binary.
//
// noteBlock runs on the audio thread. It only updates atomics and never writes. Every other method
// runs off the audio thread, allocates, and may block on the file. The log lives as long as its
// processor. macOS only for now: on other platforms the log is always off.
class EventLog
{
public:
	// Logs "construct". Reads the plugin format, so construct it after the processor's bases.
	EventLog (const char* role, const juce::AudioProcessor&);
	// Logs any unreported block sizes, then "destruct".
	~EventLog();

	// Logs "prepare". Called from prepareToPlay.
	void prepared (double sampleRate, int maximumBlockSize, bool nonRealtime);
	// Logs the smallest and largest block since the last report, then "release".
	void released();
	// Audio thread. Counts one block. Lock free and allocation free.
	void noteBlock (int numSamples) noexcept;
	// One event line: ts, ev, id, then `fields`. Any thread but the audio thread. Lines from several
	// threads serialise on `writing`.
	void write (const char* event, juce::DynamicObject::Ptr fields = nullptr);

private:
	void reportBlocks();

	juce::File file;
	bool enabled = false; // fixed at construction, so noteBlock reads it without a lock
	juce::String id;
	std::mutex writing;
	// The audio thread writes these. reportBlocks resets them from released() and the destructor, when
	// no block runs.
	std::atomic<int> smallestBlock { INT_MAX }, largestBlock { 0 };
	std::atomic<std::int64_t> blocks { 0 };

	JUCE_DECLARE_NON_COPYABLE (EventLog)
};

} // namespace sp
