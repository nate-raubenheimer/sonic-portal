#include "track/TrackProcessor.h"

#include "common/Realtime.h"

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

sp::TrackUid mintUid()
{
	std::random_device random;
	sp::TrackUid uid;
	for (auto& byte : uid.u.bytes)
		byte = static_cast<std::uint8_t> (random());
	return uid;
}
} // namespace

TrackProcessor::TrackProcessor()
	: AudioProcessor (BusesProperties()
						  .withInput ("Input", juce::AudioChannelSet::stereo())
						  .withOutput ("Output", juce::AudioChannelSet::stereo())),
	  uid (mintUid()),
	  userRev (static_cast<std::uint32_t> (std::random_device {}())),
	  net (log, *this, uid, [this] { return netState(); })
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
	automationRamp = static_cast<std::uint32_t> (std::lround (automationRampSeconds * sampleRate));
	monoOutput = getMainBusNumOutputChannels() == 1;
	monoScratch.assign (monoOutput ? static_cast<std::size_t> (std::max (maximumExpectedSamplesPerBlock, 1)) : 0, 0.0f);
	strip.prepare (sampleRate, getMainBusNumInputChannels() == 1 ? sp::InputLayout::Mono : sp::InputLayout::Stereo);
	strip.reset (targets());
	preparedRate = sampleRate;
	preparedLatency = getLatencySamples();
}

void TrackProcessor::releaseResources()
{
	log.released();
}

sp::rt::RtParams TrackProcessor::targets() noexcept
{
	auto out = sp::toRtParams (sp::effective (params.read(), controller.agentLayer(), true), automationRamp);
	if (monoOutput)
		out.pan = 0.0f;
	return out;
}

void TrackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) SP_NONBLOCKING
{
	log.noteBlock (buffer.getNumSamples());
	blocks.fetch_add (1, std::memory_order_relaxed);
	if (auto* head = getPlayHead())
		if (const auto position = head->getPosition())
			playhead.store (sp::readPlayhead (*position));
	const auto blockTargets = targets();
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
	juce::MemoryOutputStream stream (data, false);
	state.writeToStream (stream);
}

void TrackProcessor::setStateInformation (const void* data, int size)
{
	const auto state = juce::ValueTree::readFromData (data, static_cast<std::size_t> (size));
	params.load (state);
	// Only a state SP Track wrote replaces the user info, the same check params.load makes.
	if (state.hasType (params.save().getType()))
		setUserInfo (sp::loadUserInfo (state));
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
	state.agent = controller.agentState();
	state.user_rev = userRev;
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
