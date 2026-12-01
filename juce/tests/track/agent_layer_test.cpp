// SP Track's agent layer as the hub and the host see it: layer_set changes the sound only inside the
// guardrails, never touches a host parameter, and the committed layer survives save and load.
// Builds into test-juce-track. Run it with `ctest --test-dir build -R juce.track`.
#include "track/TrackState.h"

#include "sp/net/clock.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>
#include <memory>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace
{

using Catch::Approx;

constexpr float input = 0.25f;

std::unique_ptr<juce::AudioProcessor> makeTrack()
{
	std::unique_ptr<juce::AudioProcessor> p (createPluginFilter());
	p->setRateAndBufferSizeDetails (48000, 64);
	p->prepareToPlay (48000, 64);
	return p;
}

sp::AgentInbox& inbox (juce::AudioProcessor& p)
{
	auto* agent = dynamic_cast<sp::AgentInbox*> (&p);
	REQUIRE (agent != nullptr);
	return *agent;
}

// Runs constant input through `p` for 100 ms in 64-sample blocks, past any 50 ms ramp, and returns the
// last left sample over the input in dB.
double gainDb (juce::AudioProcessor& p)
{
	juce::AudioBuffer<float> buffer (2, 64);
	juce::MidiBuffer midi;
	for (int done = 0; done < 4800; done += 64)
	{
		for (int ch = 0; ch < 2; ++ch)
			juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), input, 64);
		p.processBlock (buffer, midi);
	}
	return 20.0 * std::log10 (buffer.getSample (0, 63) / input);
}

sp::wire::LayerSet layerSet (std::uint64_t trial, sp::LayerOp op, std::uint32_t rev, sp::AgentLayer layer = {})
{
	return { sp::TrialId { trial }, op, layer, 50, rev };
}

sp::AgentLayer level (double db)
{
	sp::AgentLayer l;
	l.level = sp::DbDelta { db };
	return l;
}

// A layer inside one step of zero whose every value has a long mantissa, so a lossy save shows.
sp::AgentLayer awkwardLayer()
{
	sp::AgentLayer l;
	l.level = sp::DbDelta { std::nextafter (2.75, 0.0) };
	l.pan = sp::PanDelta { std::nextafter (0.2, 1.0) };
	l.width = sp::DbDelta { -2.123456789012345 };
	l.makeup = sp::DbDelta { 1.2345678901234567 };
	for (std::size_t b = 0; b < l.eq.size(); ++b)
	{
		const auto k = static_cast<double> (b);
		l.eq[b] = { sp::DbDelta { 0.1 * (k + 1) + 1e-13 }, sp::OctDelta { 0.3 - 0.01 * k - 1e-14 }, sp::Log2Delta { -0.5 + 0.07 * k } };
	}
	return l;
}

bool sameBits (const sp::AgentLayer& a, const sp::AgentLayer& b) { return std::memcmp (&a, &b, sizeof a) == 0; }

juce::MemoryBlock save (juce::AudioProcessor& p)
{
	juce::MemoryBlock data;
	p.getStateInformation (data);
	return data;
}

juce::ValueTree tree (const juce::MemoryBlock& data) { return juce::ValueTree::readFromData (data.getData(), data.getSize()); }

sp::TrackSaved saved (juce::AudioProcessor& p)
{
	const auto loaded = sp::loadTrackState (tree (save (p)));
	REQUIRE (loaded);
	return *loaded;
}

void load (juce::AudioProcessor& p, const juce::MemoryBlock& data) { p.setStateInformation (data.getData(), static_cast<int> (data.getSize())); }

struct ParameterWatch final : juce::AudioProcessorListener
{
	int changes = 0;
	void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override { ++changes; }
	void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails&) override {}
};

} // namespace

TEST_CASE ("A trial of +3 dB level raises the output by 3 dB after the hub's ramp, with no host parameter change", "[agent_layer]")
{
	const auto track = makeTrack();
	ParameterWatch watch;
	track->addListener (&watch);
	REQUIRE (gainDb (*track) == Approx (0).margin (1e-6));

	const auto ack = inbox (*track).layer_set (layerSet (1, sp::LayerOp::Trial, 1, level (3.0)));
	CHECK (ack.ok);
	CHECK (ack.layer_rev == 1);
	CHECK (gainDb (*track) == Approx (3).margin (1e-4));

	CHECK (inbox (*track).layer_set (layerSet (1, sp::LayerOp::Commit, 2)).ok);
	CHECK (gainDb (*track) == Approx (3).margin (1e-4));
	CHECK (watch.changes == 0);
	track->removeListener (&watch);
}

TEST_CASE ("A trial of +4 dB is refused and the output does not change", "[agent_layer]")
{
	const auto track = makeTrack();
	const auto ack = inbox (*track).layer_set (layerSet (1, sp::LayerOp::Trial, 1, level (4.0)));
	CHECK (! ack.ok);
	CHECK (ack.error == std::string (sp::kLayerOutsideLimits));
	CHECK (ack.layer_rev == 0);
	CHECK (gainDb (*track) == Approx (0).margin (1e-6));
}

TEST_CASE ("agent_enable(false) plays the user layer only, and true brings the agent layer back", "[agent_layer]")
{
	const auto track = makeTrack();
	inbox (*track).layer_set (layerSet (1, sp::LayerOp::Trial, 1, level (-3.0)));
	REQUIRE (gainDb (*track) == Approx (-3).margin (1e-4));
	inbox (*track).agent_enable (false);
	CHECK (gainDb (*track) == Approx (0).margin (1e-6));
	inbox (*track).agent_enable (true);
	CHECK (gainDb (*track) == Approx (-3).margin (1e-4));
}

TEST_CASE ("The dead-man drops the trial 10 s after the hub is lost, back to the committed layer", "[agent_layer]")
{
	const auto track = makeTrack();
	auto& agent = inbox (*track);
	agent.layer_set (layerSet (1, sp::LayerOp::Trial, 1, level (2.0)));
	agent.layer_set (layerSet (1, sp::LayerOp::Commit, 2));
	agent.layer_set (layerSet (2, sp::LayerOp::Trial, 3, level (-1.0)));
	REQUIRE (gainDb (*track) == Approx (-1).margin (1e-4));
	// The track's own net thread reports the link down too, on the same clock, at any moment. Times
	// on that clock with a second of slack either side keep the two from racing. AgentModel's own
	// tests pin the exact 10 s.
	const auto t0 = sp::net::SteadyClock().now();
	agent.hub_link (false, t0);
	agent.hub_link (false, sp::Millis { t0.v + 9000 });
	CHECK (gainDb (*track) == Approx (-1).margin (1e-4));
	agent.hub_link (false, sp::Millis { t0.v + 11000 });
	CHECK (gainDb (*track) == Approx (2).margin (1e-4));
}

TEST_CASE ("Save then load restores the committed layer bit for bit, layer_rev, the A/B switch and the identity, and drops the trial", "[agent_layer]")
{
	const auto source = makeTrack();
	auto& agent = inbox (*source);
	REQUIRE (agent.layer_set (layerSet (4, sp::LayerOp::Trial, 8, awkwardLayer())).ok);
	REQUIRE (agent.layer_set (layerSet (4, sp::LayerOp::Commit, 9)).ok);
	REQUIRE (agent.layer_set (layerSet (5, sp::LayerOp::Trial, 10, level (1.0))).ok);
	agent.agent_enable (false);

	// A session, as a welcome would have bound it, goes in through a saved state.
	auto state = tree (save (*source));
	auto withSession = *sp::loadTrackState (state);
	withSession.identity.boundSession = sp::SessionId {};
	withSession.identity.boundSession->u.bytes = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
	sp::saveTrackState (withSession, state);
	juce::MemoryBlock data;
	{
		juce::MemoryOutputStream stream (data, false);
		state.writeToStream (stream);
	}

	const auto loaded = makeTrack();
	const auto fresh = saved (*loaded);
	load (*loaded, data);
	const auto after = saved (*loaded);
	CHECK (fresh.identity.uid != withSession.identity.uid);
	CHECK (after.identity == withSession.identity);
	CHECK (sameBits (after.agent.committed, awkwardLayer()));
	CHECK (after.agent.layerRev == 10);
	CHECK (! after.agent.enabled);

	// The trial was not saved: a commit of it is refused, and the A/B switch on plays the committed layer.
	const auto commit = inbox (*loaded).layer_set (layerSet (5, sp::LayerOp::Commit, 11));
	CHECK (! commit.ok);
	CHECK (commit.error == std::string (sp::kNoTrial));
	inbox (*loaded).agent_enable (true);
	const auto reference = makeTrack();
	REQUIRE (inbox (*reference).layer_set (layerSet (1, sp::LayerOp::Trial, 1, awkwardLayer())).ok);
	const auto expected = gainDb (*reference);
	CHECK (expected > 3.0);
	CHECK (gainDb (*loaded) == Approx (expected).margin (1e-6));

	SECTION ("loading into the instance that holds the trial drops it too")
	{
		load (*source, data);
		CHECK (! inbox (*source).layer_set (layerSet (5, sp::LayerOp::Commit, 11)).ok);
	}
}

TEST_CASE ("A project saved before the agent layer loads with no agent layer and keeps the instance's uid", "[agent_layer]")
{
	const auto track = makeTrack();
	inbox (*track).layer_set (layerSet (1, sp::LayerOp::Trial, 1, level (2.0)));
	inbox (*track).layer_set (layerSet (1, sp::LayerOp::Commit, 2));
	const auto uid = saved (*track).identity.uid;

	auto old = tree (save (*track));
	old.removeChild (old.getChildWithName ("track_saved"), nullptr);
	REQUIRE (! sp::loadTrackState (old));
	juce::MemoryBlock data;
	{
		juce::MemoryOutputStream stream (data, false);
		old.writeToStream (stream);
	}
	load (*track, data);
	const auto after = saved (*track);
	CHECK (after.identity.uid == uid);
	CHECK (sameBits (after.agent.committed, sp::AgentLayer {}));
	CHECK (after.agent.layerRev == 0);
	CHECK (after.agent.enabled);
	CHECK (gainDb (*track) == Approx (0).margin (1e-6));
}

TEST_CASE ("TrackState round-trips every field through the state stream", "[agent_layer]")
{
	sp::TrackSaved in;
	in.identity.uid.u.bytes = { 0xff, 0, 0x10, 0xab, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0xfe };
	in.identity.boundSession = sp::SessionId {};
	in.identity.boundSession->u.bytes.fill (0xc3);
	in.agent = { awkwardLayer(), 0xFFFFFFFFu, false };
	in.agent.committed.level = sp::DbDelta { -0.0 };

	juce::ValueTree state ("anything");
	sp::saveTrackState (in, state);
	sp::saveTrackState (in, state); // replaces, never adds a second child
	CHECK (state.getNumChildren() == 1);
	juce::MemoryOutputStream stream;
	state.writeToStream (stream);
	const auto out = sp::loadTrackState (juce::ValueTree::readFromData (stream.getData(), stream.getDataSize()));
	REQUIRE (out);
	CHECK (out->identity == in.identity);
	CHECK (sameBits (out->agent.committed, in.agent.committed));
	CHECK (out->agent.layerRev == in.agent.layerRev);
	CHECK (out->agent.enabled == in.agent.enabled);

	in.identity.boundSession.reset();
	sp::saveTrackState (in, state);
	CHECK (! sp::loadTrackState (state)->identity.boundSession);
}
