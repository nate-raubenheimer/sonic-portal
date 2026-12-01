// TrackController: every write takes the mutex, applies to the AgentModel, and publishes new targets.
#include "track/TrackController.h"

#include <cstring>

namespace sp
{
namespace
{
// Whether a publish would change what plays. Bits, not ==, because JUCE's warnings refuse a float ==.
bool sameBits (const AgentLayer& a, const AgentLayer& b)
{
	static_assert (sizeof (AgentLayer) == 19 * sizeof (double)); // no padding for memcmp to read
	return std::memcmp (&a, &b, sizeof (AgentLayer)) == 0;
}
} // namespace

wire::LayerAck TrackController::layerSet (const wire::LayerSet& set, const UserParams& user)
{
	const std::scoped_lock lock (mutex);
	auto ack = model.apply (set, user);
	publish (set.ramp_ms);
	return ack;
}

void TrackController::setEnabled (bool enabled)
{
	const std::scoped_lock lock (mutex);
	model.set_enabled (enabled);
	publish (ownRampMs);
}

bool TrackController::hubLink (bool registered, Millis now)
{
	const std::scoped_lock lock (mutex);
	if (! model.link (registered, now))
		return false;
	publish (ownRampMs);
	return true;
}

TrackController::Saved TrackController::saved() const
{
	const std::scoped_lock lock (mutex);
	return { model.state().committed, model.layer_rev(), model.state().enabled };
}

void TrackController::restore (const Saved& saved)
{
	const std::scoped_lock lock (mutex);
	model.restore_saved (saved.committed, saved.layerRev, saved.enabled);
	publish (ownRampMs);
}

TrackController::Report TrackController::report() const
{
	const std::scoped_lock lock (mutex);
	return { model.state(), model.layer_rev() };
}

void TrackController::publish (std::int64_t rampMs)
{
	const auto& state = model.state();
	const auto layer = state.enabled ? state.active() : AgentLayer {};
	if (sameBits (layer, lastPublished))
		return;
	lastPublished = layer;
	published.publish ({ layer, rampMs, ++seq });
}

} // namespace sp
