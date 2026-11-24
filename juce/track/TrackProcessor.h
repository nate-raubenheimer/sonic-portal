#pragma once

#include "common/EventLog.h"
#include "track/TrackController.h"
#include "track/TrackParams.h"

#include "sp/strip.h"

#include <clap-juce-extensions/clap-juce-extensions.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <vector>

// SP Track: a channel strip (level, pan, M/S width, 5-band EQ) whose host parameters are the user
// layer. No editor yet: hosts show their generic one.
class TrackProcessor final : public juce::AudioProcessor, public clap_juce_extensions::clap_properties
{
public:
	TrackProcessor();

	bool isBusesLayoutSupported (const BusesLayout&) const override;
	void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
	void releaseResources() override;
	juce::AudioProcessorParameter* getBypassParameter() const override { return &params.bypass(); }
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
	void getStateInformation (juce::MemoryBlock&) override;
	void setStateInformation (const void*, int) override;

private:
	// This block's strip targets: effective (user, agent layer), with pan held at centre on a mono output.
	sp::rt::RtParams targets() noexcept;

	sp::EventLog log { "track", *this };
	sp::TrackParams params { *this };
	sp::TrackController controller;
	sp::StripProcessor strip;
	std::uint32_t automationRamp = 960; // 20 ms, set in prepareToPlay
	bool monoOutput = false;
	std::vector<float> monoScratch; // the strip's discarded right channel on a mono output

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackProcessor)
};
