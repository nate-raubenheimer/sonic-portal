#include "track/TrackProcessor.h"

#include "common/Realtime.h"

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

// Stereo in, or mono in on a mono track. The output is always stereo, so pan has somewhere to go.
bool TrackProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
	const auto in = layouts.getMainInputChannelSet();
	return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo()
		&& (in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo());
}

void TrackProcessor::prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock)
{
	log.prepared (sampleRate, maximumExpectedSamplesPerBlock, isNonRealtime());
	automationRamp = static_cast<std::uint32_t> (std::lround (automationRampSeconds * sampleRate));
	strip.prepare (sampleRate, getMainBusNumInputChannels() == 1 ? sp::InputLayout::Mono : sp::InputLayout::Stereo);
	strip.reset (sp::toRtParams (sp::effective (params.read(), controller.agentLayer(), true), automationRamp));
}

void TrackProcessor::releaseResources()
{
	log.released();
}

void TrackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) SP_NONBLOCKING
{
	log.noteBlock (buffer.getNumSamples());
	// The output bus is stereo, so the buffer always has two channels. On a mono input the strip
	// reads only the first.
	const auto targets = sp::toRtParams (sp::effective (params.read(), controller.agentLayer(), true), automationRamp);
	strip.process (targets, buffer.getWritePointer (0), buffer.getWritePointer (1), static_cast<std::uint32_t> (buffer.getNumSamples()));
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
