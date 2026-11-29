#include "track/TrackProcessor.h"

#include "common/Realtime.h"
#include "track/TrackState.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace
{
// Host automation and edits ramp over 20 ms (architecture section 3).
constexpr double automationRampSeconds = 0.020;
constexpr int playheadLogHz = 10;
// A host that has not called processBlock for this long is suspended, as track_state reports it.
constexpr juce::uint32 suspendedAfterMs = 1000;
// The longest ramp layer_set's schema allows.
constexpr std::int64_t maxRampMs = 2000;

const char* opName (sp::LayerOp op)
{
	switch (op)
	{
		case sp::LayerOp::Trial: return "trial";
		case sp::LayerOp::Commit: return "commit";
		case sp::LayerOp::Rollback: return "rollback";
		case sp::LayerOp::Restore: return "restore";
	}
	return "unknown";
}

juce::DynamicObject::Ptr fields (std::initializer_list<std::pair<const char*, juce::var>> values)
{
	auto out = juce::DynamicObject::Ptr (new juce::DynamicObject());
	for (const auto& [name, value] : values)
		out->setProperty (name, value);
	return out;
}
} // namespace

TrackProcessor::TrackProcessor()
	: AudioProcessor (BusesProperties()
						  .withInput ("Input", juce::AudioChannelSet::stereo())
						  .withOutput ("Output", juce::AudioChannelSet::stereo())),
	  userRev (static_cast<std::uint32_t> (std::random_device {}())),
	  userRevNow (userRev.rev()),
	  net (log, *this, *this, [this] { return netState(); })
{
	startTimerHz (playheadLogHz);
}

TrackProcessor::~TrackProcessor()
{
	stopTimer();
}

// Stereo, mono to stereo, or mono. The strip pans a mono input with constant power when the output is
// stereo. A mono output has nowhere to pan to, so pan is held at centre and the host's panner after
// the plug-in does the job.
bool TrackProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
	const auto mono = juce::AudioChannelSet::mono(), stereo = juce::AudioChannelSet::stereo();
	const auto in = layouts.getMainInputChannelSet(), out = layouts.getMainOutputChannelSet();
	return (in == mono || in == stereo) && (out == mono || out == stereo) && ! (in == stereo && out == mono);
}

void TrackProcessor::prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock)
{
	log.prepared (sampleRate, maximumExpectedSamplesPerBlock, isNonRealtime());
	currentRate = sampleRate;
	automationRamp = static_cast<std::uint32_t> (std::lround (automationRampSeconds * sampleRate));
	monoOutput = getMainBusNumOutputChannels() == 1;
	monoScratch.assign (monoOutput ? static_cast<std::size_t> (std::max (maximumExpectedSamplesPerBlock, 1)) : 0, 0.0f);
	strip.prepare (sampleRate, getMainBusNumInputChannels() == 1 ? sp::InputLayout::Mono : sp::InputLayout::Stereo);
	strip.reset (targets (params.read()));
	preparedRate = sampleRate;
	preparedLatency = getLatencySamples();
}

void TrackProcessor::releaseResources()
{
	log.released();
}

sp::rt::RtParams TrackProcessor::targets (const sp::UserParams& user) noexcept
{
	const auto& agent = controller.agentTargets();
	auto ramp = automationRamp;
	if (agent.seq != agentSeq)
	{
		agentSeq = agent.seq;
		const auto ms = std::clamp<std::int64_t> (agent.rampMs, 0, maxRampMs);
		ramp = static_cast<std::uint32_t> (std::lround (static_cast<double> (ms) * currentRate / 1000.0));
	}
	auto out = sp::toRtParams (sp::effective (user, agent.layer, true), ramp);
	if (monoOutput)
		out.pan = 0.0f;
	return out;
}

void TrackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) SP_NONBLOCKING
{
	log.noteBlock (buffer.getNumSamples());
	blocks.fetch_add (1, std::memory_order_relaxed);
	bool playing = false;
	std::optional<std::int64_t> timeline;
	if (auto* head = getPlayHead())
		if (const auto position = head->getPosition())
		{
			playhead.store (sp::readPlayhead (*position));
			playing = position->getIsPlaying();
			if (const auto samples = position->getTimeInSamples())
				timeline = *samples;
		}
	const auto user = params.read();
	userRev.observe (user, playing, timeline);
	userRevNow.store (userRev.rev(), std::memory_order_relaxed);
	const auto blockTargets = targets (user);
	auto* left = buffer.getWritePointer (0);
	const auto n = static_cast<std::uint32_t> (buffer.getNumSamples());
	if (! monoOutput)
	{
		// A stereo output means two channels. On a mono input the strip reads only the first.
		strip.process (blockTargets, left, buffer.getWritePointer (1), n);
		return;
	}
	// Mono output: the strip's right channel goes to scratch, in pieces if the host sends a block
	// longer than it promised.
	const auto chunk = static_cast<std::uint32_t> (monoScratch.size());
	for (std::uint32_t done = 0; done < n; done += chunk)
		strip.process (blockTargets, left + done, monoScratch.data(), std::min (chunk, n - done));
}

void TrackProcessor::getStateInformation (juce::MemoryBlock& data)
{
	auto state = params.save();
	{
		const std::scoped_lock lock (infoLock);
		sp::saveUserInfo (info.user, state);
	}
	sp::saveTrackState ({ net.identity(), controller.saved() }, state);
	juce::MemoryOutputStream stream (data, false);
	state.writeToStream (stream);
}

void TrackProcessor::setStateInformation (const void* data, int size)
{
	const auto state = juce::ValueTree::readFromData (data, static_cast<std::size_t> (size));
	params.load (state);
	// Only a state SP Track wrote replaces the user info and the agent layer, the same check params.load
	// makes. A project saved before the agent layer existed plays with none and keeps this uid.
	if (! state.hasType (params.save().getType()))
		return;
	setUserInfo (sp::loadUserInfo (state));
	const auto saved = sp::loadTrackState (state);
	controller.restore (saved ? saved->agent : sp::TrackController::Saved {});
	if (saved)
		net.setIdentity (saved->identity);
}

sp::wire::LayerAck TrackProcessor::layer_set (const sp::wire::LayerSet& set)
{
	const auto ack = controller.layerSet (set, params.read());
	auto line = fields ({ { "trial", static_cast<juce::int64> (set.trial.v) },
						  { "op", opName (set.op) },
						  { "ok", ack.ok },
						  { "layer_rev", static_cast<juce::int64> (ack.layer_rev) } });
	if (ack.error)
		line->setProperty ("error", juce::String (*ack.error));
	log.write ("layer_set", line);
	return ack;
}

void TrackProcessor::agent_enable (bool enabled)
{
	controller.setEnabled (enabled);
	log.write ("agent_enable", fields ({ { "enabled", enabled } }));
}

void TrackProcessor::hub_link (bool registered, sp::Millis now)
{
	if (controller.hubLink (registered, now))
		log.write ("trial_dropped", fields ({ { "why", "dead_man" }, { "layer_rev", static_cast<juce::int64> (controller.report().layerRev) } }));
}

void TrackProcessor::updateTrackProperties (const TrackProperties& properties)
{
	report (sp::fromTrackProperties (properties));
}

void TrackProcessor::trackInfoReceived (const clap_track_info& clapInfo) noexcept
{
	report (sp::fromClapTrackInfo (clapInfo));
}

sp::TrackInfo TrackProcessor::trackInfo() const
{
	const std::scoped_lock lock (infoLock);
	return info.effective();
}

// Logs the raw delivery, then the effective info when it changed. Logging happens outside the lock.
void TrackProcessor::report (const sp::HostReport& delivery)
{
	auto raw = juce::DynamicObject::Ptr (new juce::DynamicObject());
	raw->getProperties() = delivery.raw;
	log.write (delivery.via, raw);
	std::unique_lock lock (infoLock);
	if (! info.merge (delivery.fields))
		return;
	const auto now = sp::describe (info);
	lock.unlock();
	log.write ("track_info", now);
}

void TrackProcessor::setUserInfo (const sp::UserInfo& user)
{
	std::unique_lock lock (infoLock);
	if (info.user == user)
		return;
	info.user = user;
	const auto now = sp::describe (info);
	lock.unlock();
	log.write ("track_info", now);
}

sp::wire::TrackState TrackProcessor::netState()
{
	sp::wire::TrackState state;
	state.info = trackInfo();
	state.user = params.read();
	const auto agent = controller.report();
	state.agent = agent.agent;
	state.layer_rev = agent.layerRev;
	state.user_rev = userRevNow.load (std::memory_order_relaxed);
	state.sample_rate = preparedRate;
	state.latency_samples = preparedLatency;
	const auto now = juce::Time::getMillisecondCounter();
	if (const auto count = blocks.load (std::memory_order_relaxed); count != netBlocks)
	{
		netBlocks = count;
		netBlocksMovedMs = now;
	}
	state.suspended = netBlocks == 0 || now - netBlocksMovedMs >= suspendedAfterMs;
	return state;
}

void TrackProcessor::timerCallback()
{
	const auto now = playhead.try_load();
	if (! now || *now == loggedPlayhead)
		return;
	loggedPlayhead = *now;
	log.write ("playhead", sp::describe (*now));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
	return new TrackProcessor();
}
