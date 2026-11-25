#pragma once

#include "common/EventLog.h"
#include "common/HostInfo.h"
#include "track/TrackController.h"
#include "track/TrackParams.h"

#include "sp/strip.h"

#include <clap-juce-extensions/clap-juce-extensions.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>
#include <mutex>
#include <vector>

// SP Track: a channel strip (level, pan, M/S width, 5-band EQ) whose host parameters are the user
// layer. No editor yet: hosts show their generic one. It also learns its track's name, colour, index
// and role from the host, and logs the playhead.
class TrackProcessor final : public juce::AudioProcessor,
							 public clap_juce_extensions::clap_properties,
							 public clap_juce_extensions::clap_juce_audio_processor_capabilities,
							 private juce::Timer
{
public:
	TrackProcessor();
	~TrackProcessor() override;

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

	// Host track info, from every format. All three run on the message thread.
	void updateTrackProperties (const TrackProperties&) override;
	juce::VST3ClientExtensions* getVST3ClientExtensions() override { return vst3Info.get(); }
	void trackInfoReceived (const clap_track_info&) noexcept override;

	// The track as the user and the host describe it. Thread safe.
	sp::TrackInfo trackInfo() const;
	// The role picker and name override. Saved in plugin state, never as a host parameter.
	void setUserInfo (const sp::UserInfo&);

private:
	void report (const sp::HostReport&);
	void timerCallback() override; // logs the playhead when it changes
	// This block's strip targets: effective (user, agent layer), with pan held at centre on a mono output.
	sp::rt::RtParams targets() noexcept;

	sp::EventLog log { "track", *this };
	sp::TrackParams params { *this };
	sp::TrackController controller;
	sp::StripProcessor strip;
	std::uint32_t automationRamp = 960; // 20 ms, set in prepareToPlay
	bool monoOutput = false;
	std::vector<float> monoScratch; // the strip's discarded right channel on a mono output

	mutable std::mutex infoLock; // the host and user write on the message thread, state calls on any
	sp::HostInfo info;
	std::unique_ptr<juce::VST3ClientExtensions> vst3Info = sp::makeVst3Info ([this] (const sp::HostReport& r) { report (r); });
	sp::rt::SeqCell<sp::Playhead> playhead; // audio thread to timerCallback
	sp::Playhead loggedPlayhead;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackProcessor)
};
