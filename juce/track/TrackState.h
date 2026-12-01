#pragma once

// The part of SP Track's state chunk that belongs to the agent layer and the hub link.

#include "track/TrackController.h"
#include "track/TrackNet.h"

#include <juce_data_structures/juce_data_structures.h>

#include <optional>

namespace sp
{

// What SP Track keeps in its state chunk besides the host parameters and the user's track info
// (saveUserInfo): its identity, and the committed agent layer with its layer_rev and the A/B switch.
// Never the trial (architecture section 8).
struct TrackSaved
{
	TrackNet::Identity identity;
	TrackController::Saved agent;
};

// Adds or replaces the saved child of `state`. Every layer value goes in as a double, bit for bit.
// Both functions are pure and run on whichever thread saves or loads the state.
void saveTrackState (const TrackSaved&, juce::ValueTree& state);
// nullopt when `state` has no saved child with a uid: a project saved before the agent layer existed.
std::optional<TrackSaved> loadTrackState (const juce::ValueTree& state);

} // namespace sp
