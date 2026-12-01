// MasterProcessor: SP Master's host callbacks. Mono or stereo, in equal to out.
#include "master/MasterProcessor.h"

#include "common/Realtime.h"

MasterProcessor::MasterProcessor()
	: AudioProcessor (BusesProperties()
						  .withInput ("Input", juce::AudioChannelSet::stereo())
						  .withOutput ("Output", juce::AudioChannelSet::stereo()))
{
}

bool MasterProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
	const auto main = layouts.getMainOutputChannelSet();
	return main == layouts.getMainInputChannelSet()
		&& (main == juce::AudioChannelSet::mono() || main == juce::AudioChannelSet::stereo());
}

void MasterProcessor::prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock)
{
	log.prepared (sampleRate, maximumExpectedSamplesPerBlock, isNonRealtime());
}

void MasterProcessor::releaseResources()
{
	log.released();
}

void MasterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) SP_NONBLOCKING
{
	// Input and output share the buffer and the channel count, so leaving it alone passes audio through.
	log.noteBlock (buffer.getNumSamples());
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
	return new MasterProcessor();
}
