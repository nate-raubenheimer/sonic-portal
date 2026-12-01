// TrackProcessor: SP Track's host callbacks, its audio path and the hub commands it serves.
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
// The playhead log polls at 10 Hz, so a transport change shows within 100 ms.
constexpr int playheadLogHz = 10;
// A host that has not called processBlock for this long is suspended, as track_state reports it.
constexpr juce::uint32 suspendedAfterMs = 1000;
// The longest ramp layer_set's schema allows.
constexpr std::int64_t maxRampMs = 2000;
// The window ring holds about 11 s of stereo audio (architecture section 3).
constexpr double ringSeconds = 11.0;
// A window whose start has not come round within one loop and this much more is missed. The hub plans
// a start 1 s of audio ahead (architecture section 7, window rule).
constexpr double startMarginSeconds = 1.0;

const char* reasonName (sp::wire::AbortReason why)
{
	switch (why)
	{
		case sp::wire::AbortReason::TransportStopped: return "transport_stopped";
		case sp::wire::AbortReason::TransportJumped: return "transport_jumped";
		case sp::wire::AbortReason::HostSuspended: return "host_suspended";
		case sp::wire::AbortReason::Overrun: return "overrun";
		case sp::wire::AbortReason::SampleRateChanged: return "sample_rate_changed";
		case sp::wire::AbortReason::Missed: return "missed";
	}
	return "unknown";
}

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
	  // A random start, so a reloaded instance never repeats a user_rev the hub already saw.
	  userRev (static_cast<std::uint32_t> (std::random_device {}())),
	  userRevNow (userRev.rev()),
	  net (log, *this, *this, [this] { return netState(); })
{
	startTimerHz (playheadLogHz);
}

TrackProcessor::~TrackProcessor()
{
	stopTimer();
	analysis.stop(); // its reports wake the net thread, which goes first of the members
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
	agentRampLeft = 0;
	const auto before = preparedRate.load();
	// The analysis thread pops from the ring, so it stops before the ring is resized.
	analysis.stop();
	ring.prepare (static_cast<std::uint32_t> (std::ceil (ringSeconds * sampleRate)));
	capture.prepare (before > 0.0 && std::abs (before - sampleRate) > 0.5);
	analysis.start();
	preparedRate = sampleRate;
	preparedLatency = getLatencySamples();
}

void TrackProcessor::releaseResources()
{
	log.released();
	analysis.stop();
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
		agentRampLeft = ramp;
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
	sp::WindowCapture::Block block;
	if (auto* head = getPlayHead())
		if (const auto position = head->getPosition())
		{
			playhead.store (sp::readPlayhead (*position));
			block.playing = position->getIsPlaying();
			block.looping = position->getIsLooping();
			if (const auto samples = position->getTimeInSamples())
				block.timeline = *samples;
		}
	const auto user = params.read();
	userRev.observe (user, block.playing, block.timeline);
	userRevNow.store (userRev.rev(), std::memory_order_relaxed);
	const auto blockTargets = targets (user);
	auto* left = buffer.getWritePointer (0);
	auto* right = left;
	const auto n = static_cast<std::uint32_t> (buffer.getNumSamples());
	if (! monoOutput)
	{
		// A stereo output means two channels. On a mono input the strip reads only the first.
		right = buffer.getWritePointer (1);
		strip.process (blockTargets, left, right, n);
	}
	else
	{
		// Mono output: the strip's right channel goes to scratch, in pieces if the host sends a block
		// longer than it promised.
		const auto chunk = static_cast<std::uint32_t> (monoScratch.size());
		for (std::uint32_t done = 0; done < n; done += chunk)
			strip.process (blockTargets, left + done, monoScratch.data(), std::min (chunk, n - done));
	}

	// The window hears what the track sends on, after the strip.
	block.rampLeft = agentRampLeft;
	agentRampLeft = std::max<std::int64_t> (0, agentRampLeft - n);
	capture.process (block, left, right, n);
	if (isNonRealtime())
		analysis.drain(); // offline render has no deadline, and may run faster than the analysis thread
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

void TrackProcessor::window_arm (const sp::WindowSpec& spec)
{
	log.write ("window_arm", fields ({ { "window", static_cast<juce::int64> (spec.id.v) },
									   { "start_sample", static_cast<juce::int64> (spec.start.v) },
									   { "length_samples", static_cast<juce::int64> (spec.length_samples) },
									   { "loops", spec.loops },
									   { "sample_rate", spec.sample_rate } }));
	const auto rate = preparedRate.load();
	if (std::abs (spec.sample_rate - rate) > 0.5)
	{
		analysis.refuse (spec.id, sp::wire::AbortReason::SampleRateChanged);
		return;
	}
	const auto epoch = static_cast<std::uint32_t> (spec.id.v);
	if (epoch == 0) // its low 32 bits read as "disarmed" on the audio thread, so it cannot start
	{
		analysis.refuse (spec.id, sp::wire::AbortReason::Missed);
		return;
	}
	// The codec rejects loops below 1. The capture follows a host that wraps without saying it loops by
	// this length, and waits at most one loop for the start.
	const auto loop = spec.length_samples / spec.loops;
	analysis.expect (spec);
	// The capture copies past the window by one settling frame, because the Analyzer settles only then.
	capture.arm ({ .epoch = epoch,
				   .start_sample = spec.start.v,
				   .length_samples = spec.length_samples + static_cast<std::int64_t> (sp::Analyzer::settle_samples (rate)),
				   .loop_samples = loop,
				   .wait_samples = loop + std::lround (startMarginSeconds * rate) });
}

void TrackProcessor::window_cancel (sp::WindowId window)
{
	const bool armed = analysis.forget (window);
	if (armed)
		capture.arm ({});
	log.write ("window_cancel", fields ({ { "window", static_cast<juce::int64> (window.v) }, { "armed", armed } }));
}

void TrackProcessor::windowFinished (const sp::AnalysisThread::Finished& done)
{
	auto line = juce::DynamicObject::Ptr (new juce::DynamicObject());
	if (done.startSample)
	{
		line->setProperty ("start_sample", static_cast<juce::int64> (*done.startSample));
		line->setProperty ("start_offset", static_cast<juce::int64> (done.startOffset));
	}
	if (done.cpuMs && done.wallMs)
	{
		line->setProperty ("cpu_ms", *done.cpuMs);
		line->setProperty ("wall_ms", *done.wallMs);
		line->setProperty ("core_pct", *done.wallMs > 0.0 ? 100.0 * *done.cpuMs / *done.wallMs : 0.0);
	}
	if (const auto* result = std::get_if<sp::wire::WindowResult> (&done.report))
	{
		line->setProperty ("window", static_cast<juce::int64> (result->window.v));
		line->setProperty ("lufs", result->metrics.lufs);
		line->setProperty ("true_peak_db", result->metrics.true_peak_db);
		line->setProperty ("frames", static_cast<juce::int64> (result->cells.frames()));
		line->setProperty ("silent", result->silent);
		log.write ("window_result", line);
	}
	else
	{
		const auto& abort = std::get<sp::wire::WindowAbort> (done.report);
		line->setProperty ("window", static_cast<juce::int64> (abort.window.v));
		line->setProperty ("reason", reasonName (abort.reason));
		log.write ("window_abort", line);
	}
	net.wake();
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
