#pragma once

// SP Track's host parameters (the user layer) and their mapping to the strip's RtParams.

#include "sp/domain.h"
#include "sp/rt.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <cstdint>

namespace sp
{

// SP Track's host parameters, which are the user layer (architecture section 2). Hosts save and
// automate them by ID, so the IDs, ranges and order in TrackParams.cpp are permanent once a project
// saves one. Each parameter maps 1:1 to a UserParams field, with the range from units.h.
class TrackParams
{
public:
	// Creates the parameters and adds them to the processor, which owns them. Called from the
	// processor's constructor, so the pointers below live as long as the processor.
	explicit TrackParams (juce::AudioProcessor&);

	// Audio thread safe: atomic loads only.
	UserParams read() const noexcept;

	// The host's bypass switch: TrackProcessor::getBypassParameter returns it.
	juce::AudioParameterBool& bypass() const noexcept { return *bypassParam; }

	// Each parameter's plain value by ID. Values sit on a grid that survives the trip through the
	// host's 0..1 range, so load restores every value bit for bit. load ignores unknown IDs and keeps
	// the current value of any parameter the tree lacks. Any thread but the audio thread. load sets each
	// parameter through setValueNotifyingHost, so the host sees the change.
	juce::ValueTree save() const;
	void load (const juce::ValueTree&);

	// Level, pan and width, then frequency, gain and Q per EQ band. Bypass is the one bool.
	static constexpr int numFloats = 3 + 3 * kEqBands;

private:
	std::array<juce::AudioParameterFloat*, numFloats> floats {};
	juce::AudioParameterBool* bypassParam = nullptr;
};

// The strip targets for one block of `user`, ramping over `rampSamples`. Bypass sets level, pan,
// width and EQ gains to neutral and keeps EQ frequencies and Qs, so toggling it ramps gains only.
// Audio thread safe: arithmetic only.
rt::RtParams toRtParams (const UserParams& user, std::uint32_t rampSamples) noexcept;

} // namespace sp
