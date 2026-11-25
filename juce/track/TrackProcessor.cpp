#include "track/TrackProcessor.h"

#include "common/Realtime.h"

#include <algorithm>
#include <cmath>

namespace
{
// Host automation and edits ramp over 20 ms (architecture section 3).
constexpr double automationRampSeconds = 0.020;
} // namespace

TrackProcessor::TrackProcessor()
	: AudioProcessor (BusesProperties()
						  .withInput ("Input", juce::AudioChannelSet::stereo())
						  .withOutput ("Output", juce::AudioChannelSet::stereo()))
{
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
	juce::MemoryOutputStream stream (data, false);
	params.save().writeToStream (stream);
}

void TrackProcessor::setStateInformation (const void* data, int size)
{
	params.load (juce::ValueTree::readFromData (data, static_cast<std::size_t> (size)));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
	return new TrackProcessor();
}
