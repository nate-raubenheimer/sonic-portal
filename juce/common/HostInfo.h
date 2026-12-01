#pragma once

// What a plug-in learns about its track from the host (name, colour, index, role), what the user
// overrides, and the playhead. Plain values plus one adapter per plug-in format. None of these types
// locks, so the owner guards them: TrackProcessor holds them under its infoLock.

#include "sp/domain.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

struct clap_track_info;

namespace sp
{

// The host's latest value of each field. A field the host never sent stays empty. Hosts send partial
// updates, so an update changes only the fields it carries.
struct HostFields
{
	std::optional<std::string> name;
	std::optional<std::uint32_t> colour_argb;
	std::optional<std::int64_t> index; // VST3 channel index. REAPER counts tracks from 1.
	std::optional<Role> role;          // only a role the host states: CLAP flags, VST3 namespace MASTER
	bool operator== (const HostFields&) const = default;
};

// One delivery from the host: the fields it carried, plus every raw value read, for the event log.
struct HostReport
{
	const char* via = ""; // the log event: track_properties, vst3_channel_context or clap_track_info
	HostFields fields;
	juce::NamedValueSet raw;
};

// What the user set for this track. Saved in plugin state, never as host parameters. The host fields
// are not saved, because hosts send them again after a project loads.
struct UserInfo
{
	std::string name;         // empty: use the host's name
	std::optional<Role> role; // empty: use the host's role, or the guess from its name
	std::string group;        // free text, such as "Drums"
	bool operator== (const UserInfo&) const = default;
};

// The host's fields and the user's overrides for one track instance.
struct HostInfo
{
	HostFields host;
	UserInfo user;

	// Applies the fields `update` carries and keeps the rest. Returns whether anything changed.
	bool merge (const HostFields& update);

	// The user's choice beats the host. The role falls back from the user's pick to the host's flag,
	// then to "Master" when the host names the track that (Bitwig sets no master flag in any format),
	// then to Unknown.
	TrackInfo effective() const;
};

// The user info as a child of the plugin's state tree. Loading gives defaults for anything the state
// lacks, so a state saved before this existed loads with no user info.
void saveUserInfo (const UserInfo&, juce::ValueTree& state);
UserInfo loadUserInfo (const juce::ValueTree& state);

// Adapters from each format's delivery to a HostReport. Each runs on the thread the host delivers on.
HostReport fromTrackProperties (const juce::AudioProcessor::TrackProperties&);
HostReport fromClapTrackInfo (const clap_track_info&); // ClapInfo.cpp

// The VST3 channel context. Stock JUCE reads only the name and colour, so this replaces its
// IInfoListener with one that also reads the index and namespace. `onReport` runs on the message
// thread, and never after the returned object is destroyed. Vst3Info.cpp.
std::unique_ptr<juce::VST3ClientExtensions> makeVst3Info (std::function<void (const HostReport&)> onReport);

// The playhead as one block saw it, in the host's units. Loop points are quarter-note beats, which need
// not fall on a bar line. They count only while playing: stopped, AU and CLAP report no loop in REAPER,
// so a stopped transport reads as "loop unknown", never as "no loop" (spike 03).
struct Playhead
{
	bool playing = false;
	bool loopKnown = false;
	double loopStartPpq = 0.0, loopEndPpq = 0.0;
	double tempoBpm = 0.0; // 0: the host gave none
	int timeSigNum = 0, timeSigDen = 0;
	// Exact on purpose: any change at all is worth a log line.
	JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE ("-Wfloat-equal")
	bool operator== (const Playhead&) const = default;
	JUCE_END_IGNORE_WARNINGS_GCC_LIKE
};

// Audio thread. Allocation and lock free.
Playhead readPlayhead (const juce::AudioPlayHead::PositionInfo&) noexcept;

// Event log fields. For HostInfo: the effective info plus the host's colour and index. Allocates, so
// never on the audio thread.
juce::DynamicObject::Ptr describe (const HostInfo&);
juce::DynamicObject::Ptr describe (const Playhead&);

} // namespace sp
