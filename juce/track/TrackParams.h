#pragma once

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
	// Creates the parameters and adds them to the processor, which owns them.
	explicit TrackParams (juce::AudioProcessor&);

	// Audio thread safe: atomic loads only.
	UserParams read() const noexcept;

	juce::AudioParameterBool& bypass() const noexcept { return *bypassParam; }

	// Each parameter's plain value by ID. Values sit on a grid that survives the trip through the
	// host's 0..1 range, so load restores every value bit for bit. load ignores unknown IDs and keeps
	// the current value of any parameter the tree lacks.
	juce::ValueTree save() const;
	void load (const juce::ValueTree&);

	static constexpr int numFloats = 3 + 3 * kEqBands;

private:
	std::array<juce::AudioParameterFloat*, numFloats> floats {};
	juce::AudioParameterBool* bypassParam = nullptr;
};

// The strip targets for one block of `user`, ramping over ramp_samples. Bypass sets level, pan,
// width and EQ gains to neutral and keeps EQ frequencies and Qs, so toggling it ramps gains only.
rt::RtParams toRtParams (const UserParams& user, std::uint32_t rampSamples) noexcept;

} // namespace sp
