// rt_bench times one plugin's processBlock with no host. Each rt_bench_<plugin> executable links that
// plugin's shared code and calls createPluginFilter(), like a plugin wrapper does.
//
// For each config (48 kHz / 64 samples first, then 48 kHz / 32 and 44.1 kHz / 128) it makes a fresh
// processor, prepares it for stereo, runs warm-up blocks, then times each processBlock call on pink
// noise. It prints one JSON line per config to stdout and exits 1 if any processBlock call allocated.
//
// Before every block it moves each continuous parameter between 30% and 70% of its range, as host
// automation would, so a plugin that smooths its parameters is timed with every ramp restarting on
// every block. Booleans such as bypass stay put. The move happens outside the timed region, the way a
// host wrapper writes parameters before it calls processBlock. "automated" counts the parameters moved.
//
// A processor that takes hub commands (sp::AgentInbox) also gets a new agent layer before every block
// outside a cycle's quiet stretch (see below): a level trial of +1 dB, then -1 dB, each with a new trial
// id and layer_rev and a 50 ms ramp, so the agent ramp restarts on those blocks too. That also happens
// outside the timed region, where the net thread does it. "layers" counts the trials sent. bench/ab.sh
// builds this harness over a base checkout that may predate sp/track_model.h, and there it compiles to
// "layers":0.
//
// The host plays: a playhead gives each block its timeline position. The run is cut into cycles of a
// quiet stretch, with no new agent layer, then a 1 s window and the band frame that settles it. A
// processor that measures windows (juce/common/WindowCapture.h) is armed with that window at the start
// of each cycle, so it copies on almost every timed block, which is the "armed" side of bench/ab.sh.
// The quiet stretch outlasts the 50 ms agent ramp, because a window that opens during a ramp is
// missed. At the end of a cycle the harness waits, untimed, for the window's report. "windows" counts
// the results and "aborts" the aborts. On a base checkout without windows the cycles still run, with
// the same quiet stretches, and both read 0.
//
//   rt_bench_<plugin> [--blocks N] [--warmup N] [--processor plugin|alloc]
//
// --blocks is the timed blocks per config (default 20000) and --warmup the untimed ones before them
// (default 1000). ctest runs bench.<plugin> with --blocks 2000 (bench/CMakeLists.txt).
//
// --processor alloc swaps in a test processor that allocates on every block, to prove the counter and
// the RTSan build catch it.

#include "common/Realtime.h"

#if __has_include("sp/track_model.h")
	#include "sp/track_model.h"
	#define SP_BENCH_AGENT_LAYER 1
#endif
#if __has_include("common/WindowCapture.h")
	#define SP_BENCH_WINDOWS 1
#endif

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__APPLE__)
	#include <pthread.h>
#endif

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace sp::bench
{
extern thread_local bool onAudioThread;
extern std::atomic<std::uint64_t> audioAllocations;
} // namespace sp::bench

namespace
{
using Clock = std::chrono::steady_clock;
constexpr int channels = 2;

struct Config
{
	double rate;
	int block;
};
constexpr std::array configs { Config { 48000.0, 64 }, Config { 48000.0, 32 }, Config { 44100.0, 128 } };

struct Options
{
	int blocks = 20000;
	int warmup = 1000;
	bool allocating = false;
};

// Allocates a scratch buffer on every block and keeps it until the next, so the compiler cannot elide it.
class AllocatingProcessor final : public juce::AudioProcessor
{
public:
	AllocatingProcessor()
		: AudioProcessor (BusesProperties()
							  .withInput ("Input", juce::AudioChannelSet::stereo())
							  .withOutput ("Output", juce::AudioChannelSet::stereo()))
	{
	}

	void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
	{
		scratch.reset (new float[static_cast<std::size_t> (buffer.getNumSamples())]);
	}

	const juce::String getName() const override { return "alloc"; }
	void prepareToPlay (double, int) override {}
	void releaseResources() override {}
	double getTailLengthSeconds() const override { return 0.0; }
	bool acceptsMidi() const override { return false; }
	bool producesMidi() const override { return false; }
	bool hasEditor() const override { return false; }
	juce::AudioProcessorEditor* createEditor() override { return nullptr; }
	int getNumPrograms() override { return 1; }
	int getCurrentProgram() override { return 0; }
	void setCurrentProgram (int) override {}
	const juce::String getProgramName (int) override { return {}; }
	void changeProgramName (int, const juce::String&) override {}
	void getStateInformation (juce::MemoryBlock&) override {}
	void setStateInformation (const void*, int) override {}

private:
	std::unique_ptr<float[]> scratch;
};

// A host that plays from sample 0 and moves on by one block per block.
class PlayingHead final : public juce::AudioPlayHead
{
public:
	juce::Optional<PositionInfo> getPosition() const override
	{
		PositionInfo info;
		info.setIsPlaying (true);
		info.setTimeInSamples (position);
		info.setBpm (120.0);
		return info;
	}
	std::int64_t position = 0;
};

// The bench's windows: a quiet stretch longer than the 50 ms agent ramp, then 1 s and the 16384-sample
// band frame. The same on every checkout, so both sides of bench/ab.sh send the same agent layers.
struct Cycle
{
	int quiet, length;
	Cycle (Config c)
		: quiet (static_cast<int> (std::ceil (0.05 * c.rate / c.block)) + 1),
		  length (quiet + static_cast<int> (std::ceil ((c.rate + 16384.0) / c.block)) + 1)
	{
	}
};

// The one call rt_bench treats as the audio thread. Under RTSan this function is nonblocking, so a
// processor that allocates or locks aborts here even if it forgot SP_NONBLOCKING on its own processBlock.
void processOnAudioThread (juce::AudioProcessor& processor, juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) SP_NONBLOCKING
{
	processor.processBlock (buffer, midi);
}

// Paul Kellet's economy pink filter over a fixed-seed xorshift white source, one stream per channel.
std::vector<float> pinkNoise (int frames, std::uint32_t seed)
{
	std::vector<float> out (static_cast<std::size_t> (frames));
	float b0 = 0, b1 = 0, b2 = 0;
	for (auto& sample : out)
	{
		seed ^= seed << 13;
		seed ^= seed >> 17;
		seed ^= seed << 5;
		const float white = static_cast<float> (seed) / 2147483648.0f - 1.0f;
		b0 = 0.99765f * b0 + white * 0.0990460f;
		b1 = 0.96300f * b1 + white * 0.2965164f;
		b2 = 0.57000f * b2 + white * 1.0526913f;
		sample = 0.1f * (b0 + b1 + b2 + white * 0.1848f);
	}
	return out;
}

double micros (Clock::duration d) { return std::chrono::duration<double, std::micro> (d).count(); }

// Sorted ascending. The value at or below which the fraction q of samples fall.
double percentile (const std::vector<Clock::duration>& sorted, double q)
{
	const auto rank = static_cast<std::size_t> (std::ceil (q * static_cast<double> (sorted.size())));
	return micros (sorted[std::clamp<std::size_t> (rank, 1, sorted.size()) - 1]);
}

// What the timing itself costs: an empty timed region, and the smallest step the clock takes.
struct ClockFloor
{
	double timerMicros;
	double tickMicros;
};

ClockFloor measureClock (int samples)
{
	Clock::duration total {}, tick = Clock::duration::max();
	for (int i = 0; i < samples; ++i)
	{
		const auto t0 = Clock::now();
		const auto t1 = Clock::now();
		total += t1 - t0;
		if (t1 > t0)
			tick = std::min (tick, t1 - t0);
	}
	return { micros (total) / samples, micros (tick) };
}

std::uint64_t runConfig (const Options& options, Config config, const ClockFloor& floor)
{
	std::unique_ptr<juce::AudioProcessor> processor (options.allocating ? new AllocatingProcessor() : createPluginFilter());
	processor->setNonRealtime (false);
	processor->setRateAndBufferSizeDetails (config.rate, config.block);
	processor->prepareToPlay (config.rate, config.block);

	const int noiseFrames = 1 << 16;
	const std::array noise { pinkNoise (noiseFrames, 0x9e3779b9u), pinkNoise (noiseFrames, 0x85ebca6bu) };
	juce::AudioBuffer<float> buffer (channels, config.block);
	juce::MidiBuffer midi;
	std::vector<Clock::duration> times (static_cast<std::size_t> (options.blocks));
	std::vector<juce::AudioProcessorParameter*> automated;
	for (auto* param : processor->getParameters())
		if (! param->isBoolean())
			automated.push_back (param);
	std::uint64_t layers = 0, windows = 0, aborts = 0;
#ifdef SP_BENCH_AGENT_LAYER
	auto* agent = dynamic_cast<sp::AgentInbox*> (processor.get());
#endif
	PlayingHead head;
	processor->setPlayHead (&head);
	const Cycle cycle (config);

	const auto before = sp::bench::audioAllocations.load();
	int offset = 0;
	for (int i = 0; i < options.warmup + options.blocks; ++i)
	{
		if (offset + config.block > noiseFrames)
			offset = 0;
		for (int ch = 0; ch < channels; ++ch)
			buffer.copyFrom (ch, 0, noise[static_cast<std::size_t> (ch)].data() + offset, config.block);
		offset += config.block;
		for (auto* param : automated)
			param->setValue (i % 2 == 0 ? 0.3f : 0.7f);
		[[maybe_unused]] const int inCycle = i % cycle.length;
#ifdef SP_BENCH_WINDOWS
		if (agent != nullptr && inCycle == 0)
		{
			sp::WindowSpec spec;
			spec.id = sp::WindowId { static_cast<std::uint64_t> (i / cycle.length + 1) };
			spec.start = sp::SamplePos { head.position + static_cast<std::int64_t> (cycle.quiet) * config.block };
			spec.length_samples = static_cast<std::int64_t> (config.rate);
			spec.sample_rate = config.rate;
			agent->window_arm (spec);
		}
#endif
#ifdef SP_BENCH_AGENT_LAYER
		if (agent != nullptr && inCycle > cycle.quiet) // the window opens on block `quiet`
		{
			sp::wire::LayerSet set;
			set.trial = sp::TrialId { layers + 1 };
			set.op = sp::LayerOp::Trial;
			set.layer.level = sp::DbDelta { i % 2 == 0 ? 1.0 : -1.0 };
			set.ramp_ms = 50;
			set.layer_rev = static_cast<std::uint32_t> (layers + 1);
			if (agent->layer_set (set).ok)
				++layers;
		}
#endif

		sp::bench::onAudioThread = true;
		const auto t0 = Clock::now();
		processOnAudioThread (*processor, buffer, midi);
		const auto t1 = Clock::now();
		sp::bench::onAudioThread = false;
		head.position += config.block;
		if (i >= options.warmup)
			times[static_cast<std::size_t> (i - options.warmup)] = t1 - t0;
#ifdef SP_BENCH_WINDOWS
		// The window ended on this cycle's last block or before. Wait, untimed, for its report. The wait
		// spins rather than sleeps: a core that sleeps comes back at a lower clock, and the next blocks
		// would time the clock, not the plugin.
		if (agent != nullptr && inCycle == cycle.length - 1)
			for (const auto deadline = Clock::now() + std::chrono::seconds (2); Clock::now() < deadline;)
			{
				const auto reports = agent->window_reports();
				for (const auto& report : reports)
					++(std::holds_alternative<sp::wire::WindowResult> (report) ? windows : aborts);
				if (! reports.empty())
					break;
				std::this_thread::yield();
			}
#endif
	}
	const auto allocations = sp::bench::audioAllocations.load() - before;
	processor->releaseResources();

	Clock::duration total {};
	for (auto t : times)
		total += t;
	std::sort (times.begin(), times.end());
	std::printf ("{\"plugin\":\"%s\",\"rate\":%g,\"block\":%d,\"blocks\":%d,\"mean_us\":%.4f,\"p50_us\":%.4f,"
				 "\"p99_us\":%.4f,\"p999_us\":%.4f,\"max_us\":%.4f,\"allocs\":%llu,\"automated\":%zu,\"layers\":%llu,"
				 "\"windows\":%llu,\"aborts\":%llu,\"tick_us\":%.4f,\"timer_us\":%.4f}\n",
				 processor->getName().toRawUTF8(), config.rate, config.block, options.blocks,
				 micros (total) / options.blocks, percentile (times, 0.5), percentile (times, 0.99),
				 percentile (times, 0.999), micros (times.back()), static_cast<unsigned long long> (allocations),
				 automated.size(), static_cast<unsigned long long> (layers), static_cast<unsigned long long> (windows),
				 static_cast<unsigned long long> (aborts), floor.tickMicros, floor.timerMicros);
	std::fflush (stdout);
	return allocations;
}

bool parse (int argc, char** argv, Options& options)
{
	for (int i = 1; i < argc; ++i)
	{
		const std::string_view arg = argv[i];
		const char* value = i + 1 < argc ? argv[i + 1] : nullptr;
		if (arg == "--blocks" && value)
			options.blocks = std::atoi (argv[++i]);
		else if (arg == "--warmup" && value)
			options.warmup = std::atoi (argv[++i]);
		else if (arg == "--processor" && value && (std::strcmp (value, "plugin") == 0 || std::strcmp (value, "alloc") == 0))
			options.allocating = std::strcmp (argv[++i], "alloc") == 0;
		else
			return false;
	}
	return options.blocks > 0 && options.warmup >= 0;
}
} // namespace

int main (int argc, char** argv)
{
	Options options;
	if (! parse (argc, argv, options))
	{
		std::fprintf (stderr, "usage: %s [--blocks N] [--warmup N] [--processor plugin|alloc]\n", argv[0]);
		return 2;
	}
#if defined(__APPLE__)
	// Keeps the run on the performance cores, where a host's audio thread runs.
	pthread_set_qos_class_self_np (QOS_CLASS_USER_INTERACTIVE, 0);
#endif

	const auto floor = measureClock (options.blocks);
	std::uint64_t allocations = 0;
	for (const auto config : configs)
		allocations += runConfig (options, config, floor);
	if (allocations > 0)
		std::fprintf (stderr, "%llu allocations on the audio thread\n", static_cast<unsigned long long> (allocations));
	return allocations > 0 ? 1 : 0;
}
