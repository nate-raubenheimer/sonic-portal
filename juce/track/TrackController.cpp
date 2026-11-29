#include "track/TrackController.h"

namespace sp
{

TrackController::TrackController()
{
	const std::scoped_lock lock (mutex);
	publish();
}

AgentState TrackController::agentState() const
{
	const std::scoped_lock lock (mutex);
	return state;
}

void TrackController::publish()
{
	published.publish (state.enabled ? state.active() : AgentLayer {});
}

} // namespace sp
