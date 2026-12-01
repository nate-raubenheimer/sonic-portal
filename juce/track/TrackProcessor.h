#pragma once

// SP Track's AudioProcessor: the glue between the host, the strip DSP, the window capture and the net
// thread. The class comment says what it does. Each member says which thread calls it.

#include "common/AnalysisThread.h"
#include "common/EventLog.h"
#include "common/HostInfo.h"
#include "common/WindowCapture.h"
#include "track/TrackController.h"
#include "track/TrackNet.h"
#include "track/TrackParams.h"

#include "sp/strip.h"

#include <clap-juce-extensions/clap-juce-extensions.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

// SP Track: a channel strip (level, pan, M/S width, 5-band EQ) whose host parameters are the user
// layer, plus the agent layer the hub sets, which it saves with the project. No editor yet: hosts show
// their generic one. It also learns its track's name, colour, index and role from the host, logs the
// playhead, reports itself to the hub from its net thread, and measures the windows the hub arms on
// its output, after the strip.
class TrackProcessor final : public juce::AudioProcessor,
							 public sp::AgentInbox,
							 public clap_juce_extensions::clap_properties,
							 public clap_juce_extensions::clap_juce_audio_processor_capabilities,
							 private juce::Timer
{
public:
	// The host creates and destroys the processor on the message thread. Construction starts the net
	// thread. Destruction stops the analysis thread, then the net thread.
	TrackProcessor();
	~TrackProcessor() override;

	// JUCE overrides. prepareToPlay and releaseResources run while no block runs. They allocate, and
	// stop and start the analysis thread. processBlock is the audio thread: no allocation, lock or wait
	// (SP_NONBLOCKING), except the analysis drain in offline render.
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
	// The project's state chunk: the host parameters, the user's track info, the identity and the
	// committed agent layer. Any thread but the audio thread. They allocate and take locks, and the
	// audio thread keeps playing meanwhile.
	void getStateInformation (juce::MemoryBlock&) override;
	void setStateInformation (const void*, int) override;

	// Host track info, from every format. All three run on the message thread.
	void updateTrackProperties (const TrackProperties&) override;
	juce::VST3ClientExtensions* getVST3ClientExtensions() override { return vst3Info.get(); }
	void trackInfoReceived (const clap_track_info&) noexcept override;

	// The track as the user and the host describe it. Thread safe.
	sp::TrackInfo trackInfo() const;
	// The role picker and name override. Saved in plugin state, never as a host parameter. Any thread
	// but the audio thread.
	void setUserInfo (const sp::UserInfo&);
	// The link to the hub, for the track window. Thread safe.
	sp::net::LinkStatus linkStatus() const { return net.status(); }

	// The hub's commands, from the net thread. Each writes an event log line. None touches a host
	// parameter, so none makes a host undo step.
	sp::wire::LayerAck layer_set (const sp::wire::LayerSet&) override;
	void agent_enable (bool enabled) override;
	void hub_link (bool registered, sp::Millis now) override;
	void window_arm (const sp::WindowSpec&) override;
	void window_cancel (sp::WindowId) override;
	std::vector<sp::WindowReport> window_reports() override { return analysis.take(); }

private:
	void windowFinished (const sp::AnalysisThread::Finished&); // logs it and wakes the net thread
	void report (const sp::HostReport&); // message thread: merges a host delivery and logs it
	void timerCallback() override; // logs the playhead when it changes
	// This block's strip targets: effective (user, agent layer), with pan held at centre on a mono output.
	// They ramp over the hub's ramp on the block an agent move arrives, and over 20 ms otherwise. Audio
	// thread, and prepareToPlay.
	sp::rt::RtParams targets (const sp::UserParams&) noexcept;
	// What track_state reports. Runs on the net thread.
	sp::wire::TrackState netState();

	sp::EventLog log { "track", *this };
	sp::TrackParams params { *this }; // the host parameters: the user layer
	sp::TrackController controller; // the agent layer
	sp::StripProcessor strip; // the DSP. Audio thread, after prepareToPlay sizes it
	std::uint32_t automationRamp = 960; // 20 ms, set in prepareToPlay
	double currentRate = 48000.0;		// set in prepareToPlay
	std::uint32_t agentSeq = 0;			// audio thread: the last agent move it started
	std::int64_t agentRampLeft = 0;		// audio thread: samples left of that move's ramp
	sp::UserRev userRev;				// audio thread
	std::atomic<std::uint32_t> userRevNow; // userRev.rev() for the net thread
	bool monoOutput = false; // set in prepareToPlay, read on the audio thread
	std::vector<float> monoScratch; // the strip's discarded right channel on a mono output

	mutable std::mutex infoLock; // the host and user write on the message thread, state calls on any
	sp::HostInfo info;
	std::unique_ptr<juce::VST3ClientExtensions> vst3Info = sp::makeVst3Info ([this] (const sp::HostReport& r) { report (r); });
	sp::rt::SeqCell<sp::Playhead> playhead; // audio thread to timerCallback
	sp::Playhead loggedPlayhead;

	// Written in prepareToPlay and processBlock, read by the net thread.
	std::atomic<double> preparedRate { 0.0 };
	std::atomic<std::int32_t> preparedLatency { 0 };
	std::atomic<std::uint64_t> blocks { 0 };
	// Net thread only: when the block count last moved, to tell when the host stopped calling processBlock.
	std::uint64_t netBlocks = 0;
	juce::uint32 netBlocksMovedMs = 0;

	// Windows. The ring is sized in prepareToPlay, where the analysis thread starts.
	sp::rt::SampleRing ring;
	sp::WindowCapture capture { ring };
	sp::AnalysisThread analysis { ring, [this] (const sp::AnalysisThread::Finished& done) { windowFinished (done); } };
	// Last, so the net thread stops before anything it reads is destroyed.
	sp::TrackNet net;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackProcessor)
};
