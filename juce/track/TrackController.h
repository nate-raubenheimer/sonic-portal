#pragma once

#include "sp/domain.h"
#include "sp/rt.h"

#include <mutex>

namespace sp
{

// Owns the track's agent state and hands the audio thread the layer it adds to the user layer.
// Writers (the message thread on state load, the net thread for layer_set) serialise on one mutex,
// which the audio thread never takes. The audio thread picks up the newest layer with one atomic
// exchange.
//
// The audio thread composes effective(user, layer) itself. Hosts deliver automation on the audio
// thread (JUCE's VST3 wrapper sets parameters inside process()), so composing on the message thread
// would apply automation late, and in an offline render at the wrong place.
class TrackController
{
public:
	TrackController();

	// Audio thread. The active agent layer, or zero offsets while the user's A/B switch is off.
	const AgentLayer& agentLayer() noexcept { return published.acquire(); }
	// Any thread but the audio thread: the whole agent state, for track_state.
	AgentState agentState() const;

private:
	void publish(); // caller holds mutex

	mutable std::mutex mutex;
	AgentState state;
	rt::TripleBuffer<AgentLayer> published;
};

} // namespace sp
