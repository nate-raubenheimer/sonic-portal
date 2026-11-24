#include "track/TrackProcessor.h"

#include "common/Realtime.h"

TrackProcessor::TrackProcessor()
	: AudioProcessor (BusesProperties()
						  .withInput ("Input", juce::AudioChannelSet::stereo())
						  .withOutput ("Output", juce::AudioChannelSet::stereo()))
{
}

bool TrackProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
	const auto main = layouts.getMainOutputChannelSet();
	return main == layouts.getMainInputChannelSet()
		&& (main == juce::AudioChannelSet::mono() || main == juce::AudioChannelSet::stereo());
}

void TrackProcessor::prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock)
{
	log.prepared (sampleRate, maximumExpectedSamplesPerBlock, isNonRealtime());
}

void TrackProcessor::releaseResources()
{
	log.released();
}

void TrackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) SP_NONBLOCKING
{
	// Input and output share the buffer and the channel count, so leaving it alone passes audio through.
	log.noteBlock (buffer.getNumSamples());
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
	return new TrackProcessor();
}
