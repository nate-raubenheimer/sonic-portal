#pragma once

// SP Track's agent layer: the AgentModel behind a mutex, and its hand-off to the audio thread.

#include "sp/rt.h"
#include "sp/track_model.h"

#include <cstdint>
#include <mutex>

namespace sp
{

// What the audio thread adds to the user layer, and how fast it gets there.
struct AgentTargets
{
	AgentLayer layer {};		// the active layer, or zero offsets while the user's A/B switch is off
	std::int64_t rampMs = 0;	// how long the move to `layer` takes
	std::uint32_t seq = 0;		// moves on every publish, so the audio thread knows a move started
};
static_assert (std::is_trivially_copyable_v<AgentTargets>);

// Owns the track's agent state (an AgentModel) and hands the audio thread the layer it adds to the
// user layer. Writers (the message thread on state load and save, the net thread for the hub's
// commands) serialise on one mutex, which the audio thread never takes. The audio thread picks up the
// newest targets with one atomic exchange.
//
// The audio thread composes effective(user, layer) itself. Hosts deliver automation on the audio
// thread (JUCE's VST3 wrapper sets parameters inside process()), so composing on the message thread
// would apply automation late, and in an offline render at the wrong place.
//
// Nothing here touches a host parameter, so an agent change never makes a host undo step.
class TrackController
{
public:
	// A move the hub did not time: the dead-man timer, agent_enable, a loaded project.
	static constexpr std::int64_t ownRampMs = 50;

	// Audio thread. The targets stay valid until the next call.
	const AgentTargets& agentTargets() noexcept { return published.acquire(); }

	// Net thread. Applies one layer_set against the current user values and publishes with its ramp.
	wire::LayerAck layerSet (const wire::LayerSet&, const UserParams& user);
	// Net thread. agent_enable: the user's A/B switch, as the hub relays it.
	void setEnabled (bool);
	// Net thread. Returns true when the dead-man timer dropped the trial.
	bool hubLink (bool registered, Millis now);

	// What a project saves, and loading it back. A load drops any trial. Any thread but the audio
	// thread.
	struct Saved
	{
		AgentLayer committed {};
		std::uint32_t layerRev = 0;
		bool enabled = true;
	};
	Saved saved() const;
	void restore (const Saved&);

	// Any thread but the audio thread, for track_state.
	struct Report
	{
		AgentState agent;
		std::uint32_t layerRev = 0;
	};
	Report report() const;

private:
	void publish (std::int64_t rampMs); // caller holds mutex. Publishes only when the layer changed.

	mutable std::mutex mutex;
	AgentModel model;
	AgentLayer lastPublished {};
	std::uint32_t seq = 0;
	rt::TripleBuffer<AgentTargets> published; // single writer: publish() runs under `mutex`
};

} // namespace sp
