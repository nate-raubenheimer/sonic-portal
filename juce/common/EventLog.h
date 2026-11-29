#pragma once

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
// runs off the audio thread.
class EventLog
{
public:
	// Logs "construct". Reads the plugin format, so construct it after the processor's bases.
	EventLog (const char* role, const juce::AudioProcessor&);
	// Logs any unreported block sizes, then "destruct".
	~EventLog();

	void prepared (double sampleRate, int maximumBlockSize, bool nonRealtime);
	// Logs the smallest and largest block since the last report, then "release".
	void released();
	void noteBlock (int numSamples) noexcept;
	// One event line: ts, ev, id, then `fields`.
	void write (const char* event, juce::DynamicObject::Ptr fields = nullptr);

private:
	void reportBlocks();

	juce::File file;
	bool enabled = false;
	juce::String id;
	std::mutex writing;
	std::atomic<int> smallestBlock { INT_MAX }, largestBlock { 0 };
	std::atomic<std::int64_t> blocks { 0 };

	JUCE_DECLARE_NON_COPYABLE (EventLog)
};

} // namespace sp
