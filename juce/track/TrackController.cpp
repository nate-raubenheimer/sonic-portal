#include "track/TrackController.h"

namespace sp
{

TrackController::TrackController()
{
	const std::scoped_lock lock (mutex);
	publish();
}

void TrackController::publish()
{
	published.publish (state.enabled ? state.active() : AgentLayer {});
}

} // namespace sp
