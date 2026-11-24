#pragma once

#include "common/EventLog.h"

#include <clap-juce-extensions/clap-juce-extensions.h>
#include <juce_audio_processors/juce_audio_processors.h>

// SP Master: passes audio through unchanged, with no parameters and no editor.
class MasterProcessor final : public juce::AudioProcessor, public clap_juce_extensions::clap_properties
{
public:
	MasterProcessor();

	bool isBusesLayoutSupported (const BusesLayout&) const override;
	void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
	void releaseResources() override;
	void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
	using AudioProcessor::processBlock;

	const juce::String getName() const override { return JucePlugin_Name; }
	bool acceptsMidi() const override { return false; }
	bool producesMidi() const override { return false; }
	double getTailLengthSeconds() const override { return 0.0; }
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
	sp::EventLog log { "master", *this };

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MasterProcessor)
};
