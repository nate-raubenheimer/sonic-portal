// EventLog: one JSON line per lifecycle event of a plug-in instance, behind a file switch.
#include "common/EventLog.h"

#include <clap-juce-extensions/clap-juce-extensions.h>

#if JUCE_MAC
#include <pwd.h>
#include <unistd.h>
#endif

namespace sp
{
namespace
{

// The log file, or an empty File when the debug-log switch is absent. macOS only for now.
juce::File logFileFor (const juce::String& id)
{
#if JUCE_MAC
	// getpwuid, not $HOME: a sandboxed host may point $HOME into its container (architecture section 5).
	const auto* account = getpwuid (getuid());
	if (account == nullptr)
		return {};
	const juce::File home (account->pw_dir);
	if (! home.getChildFile ("Library/Caches/SonicPortal/debug-log").exists())
		return {};
	const auto dir = home.getChildFile ("Library/Logs/SonicPortal");
	if (! dir.createDirectory())
		return {};
	return dir.getChildFile (juce::String (getpid()) + "-" + id + ".jsonl");
#else
	juce::ignoreUnused (id);
	return {};
#endif
}

// Instances of this binary so far, so two instances in one host process log to different files.
std::atomic<int> instances { 0 };

} // namespace

const char* pluginFormat (const juce::AudioProcessor& processor)
{
	// The CLAP wrapper leaves wrapperType undefined and marks the instance through clap_properties.
	if (auto* clap = dynamic_cast<const clap_juce_extensions::clap_properties*> (&processor); clap != nullptr && clap->is_clap)
		return "clap";
	if (processor.wrapperType == juce::AudioProcessor::wrapperType_VST3)
		return "vst3";
	if (processor.wrapperType == juce::AudioProcessor::wrapperType_AudioUnit)
		return "au";
	return "other";
}

EventLog::EventLog (const char* role, const juce::AudioProcessor& processor)
	: id (juce::String (role) + "-" + pluginFormat (processor) + "-" + juce::String (++instances))
{
	file = logFileFor (id);
	enabled = file != juce::File();
	auto fields = juce::DynamicObject::Ptr (new juce::DynamicObject());
	fields->setProperty ("host", juce::PluginHostType().getHostDescription());
	fields->setProperty ("version", JucePlugin_VersionString);
	write ("construct", fields);
}

EventLog::~EventLog()
{
	reportBlocks();
	write ("destruct");
}

void EventLog::prepared (double sampleRate, int maximumBlockSize, bool nonRealtime)
{
	auto fields = juce::DynamicObject::Ptr (new juce::DynamicObject());
	fields->setProperty ("rate", sampleRate);
	fields->setProperty ("block", maximumBlockSize);
	fields->setProperty ("non_realtime", nonRealtime);
	write ("prepare", fields);
}

void EventLog::released()
{
	reportBlocks();
	write ("release");
}

void EventLog::noteBlock (int numSamples) noexcept
{
	if (! enabled)
		return;
	// The audio thread is the only writer, so a load and a store need no compare-exchange.
	if (numSamples < smallestBlock.load (std::memory_order_relaxed))
		smallestBlock.store (numSamples, std::memory_order_relaxed);
	if (numSamples > largestBlock.load (std::memory_order_relaxed))
		largestBlock.store (numSamples, std::memory_order_relaxed);
	blocks.store (blocks.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

void EventLog::reportBlocks()
{
	const auto count = blocks.exchange (0, std::memory_order_relaxed);
	if (count == 0)
		return;
	auto fields = juce::DynamicObject::Ptr (new juce::DynamicObject());
	fields->setProperty ("smallest", smallestBlock.exchange (INT_MAX, std::memory_order_relaxed));
	fields->setProperty ("largest", largestBlock.exchange (0, std::memory_order_relaxed));
	fields->setProperty ("count", count);
	write ("blocks", fields);
}

void EventLog::write (const char* event, juce::DynamicObject::Ptr fields)
{
	if (! enabled)
		return;
	auto line = juce::DynamicObject::Ptr (new juce::DynamicObject());
	line->setProperty ("ts", juce::Time::currentTimeMillis());
	line->setProperty ("ev", event);
	line->setProperty ("id", id);
	if (fields != nullptr)
		for (const auto& field : fields->getProperties())
			line->setProperty (field.name, field.value);
	const std::scoped_lock lock (writing);
	file.appendText (juce::JSON::toString (juce::var (line.get()), true) + "\n");
}

} // namespace sp
