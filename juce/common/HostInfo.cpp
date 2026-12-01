// HostInfo: merging host deliveries, the user's overrides and their state, the JUCE TrackProperties
// adapter, and the playhead reader. The VST3 and CLAP adapters live in Vst3Info.cpp and ClapInfo.cpp.
#include "common/HostInfo.h"

#include <array>
#include <tuple>
#include <utility>

namespace sp
{
namespace
{

const juce::Identifier userInfoType ("UserInfo"), nameKey ("name"), roleKey ("role"), groupKey ("group");

// Saved by name, so the enum's order never reaches a project file.
constexpr std::array<std::pair<Role, const char*>, 4> roleNames { { { Role::Track, "track" },
																	 { Role::Group, "group" },
																	 { Role::Master, "master" },
																	 { Role::Unknown, "unknown" } } };

const char* nameOf (Role role)
{
	for (const auto& [r, name] : roleNames)
		if (r == role)
			return name;
	return "unknown";
}

std::optional<Role> roleNamed (const juce::String& name)
{
	for (const auto& [r, n] : roleNames)
		if (name == n)
			return r;
	return std::nullopt;
}

const char* nameOf (InfoSource source)
{
	switch (source)
	{
		case InfoSource::Host: return "host";
		case InfoSource::User: return "user";
		case InfoSource::None: break;
	}
	return "none";
}

template <typename T>
void take (std::optional<T>& into, const std::optional<T>& update)
{
	if (update)
		into = update;
}

} // namespace

bool HostInfo::merge (const HostFields& update)
{
	const auto before = host;
	take (host.name, update.name);
	take (host.colour_argb, update.colour_argb);
	take (host.index, update.index);
	take (host.role, update.role);
	return host != before;
}

TrackInfo HostInfo::effective() const
{
	TrackInfo info;
	info.group = user.group;
	info.colour_argb = host.colour_argb;
	const auto hostName = host.name.value_or (std::string());
	if (! user.name.empty())
		std::tie (info.name, info.name_source) = std::tuple (user.name, InfoSource::User);
	else if (! hostName.empty())
		std::tie (info.name, info.name_source) = std::tuple (hostName, InfoSource::Host);

	if (user.role)
		std::tie (info.role, info.role_source) = std::tuple (*user.role, InfoSource::User);
	else if (host.role)
		std::tie (info.role, info.role_source) = std::tuple (*host.role, InfoSource::Host);
	else if (juce::String (hostName).trim().equalsIgnoreCase ("master")) // Bitwig: no flag, only the name
		std::tie (info.role, info.role_source) = std::tuple (Role::Master, InfoSource::Host);
	return info;
}

void saveUserInfo (const UserInfo& user, juce::ValueTree& state)
{
	juce::ValueTree tree (userInfoType);
	tree.setProperty (nameKey, juce::String (user.name), nullptr);
	if (user.role)
		tree.setProperty (roleKey, nameOf (*user.role), nullptr);
	tree.setProperty (groupKey, juce::String (user.group), nullptr);
	state.removeChild (state.getChildWithName (userInfoType), nullptr);
	state.appendChild (tree, nullptr);
}

UserInfo loadUserInfo (const juce::ValueTree& state)
{
	const auto tree = state.getChildWithName (userInfoType);
	if (! tree.isValid())
		return {};
	return { .name = tree[nameKey].toString().toStdString(),
			 .role = roleNamed (tree[roleKey].toString()),
			 .group = tree[groupKey].toString().toStdString() };
}

juce::DynamicObject::Ptr describe (const HostInfo& info)
{
	const auto now = info.effective();
	auto fields = juce::DynamicObject::Ptr (new juce::DynamicObject());
	fields->setProperty ("name", juce::String (now.name));
	fields->setProperty ("name_source", nameOf (now.name_source));
	fields->setProperty ("role", nameOf (now.role));
	fields->setProperty ("role_source", nameOf (now.role_source));
	fields->setProperty ("group", juce::String (now.group));
	if (now.colour_argb)
		fields->setProperty ("colour", juce::String::toHexString (static_cast<juce::int64> (*now.colour_argb)));
	if (info.host.index)
		fields->setProperty ("index", static_cast<juce::int64> (*info.host.index));
	return fields;
}

HostReport fromTrackProperties (const juce::AudioProcessor::TrackProperties& properties)
{
	HostReport report;
	report.via = "track_properties";
	if (properties.name)
	{
		report.fields.name = properties.name->toStdString();
		report.raw.set ("name", *properties.name);
	}
	if (properties.colourARGB)
	{
		report.fields.colour_argb = *properties.colourARGB;
		report.raw.set ("colour", juce::String::toHexString (static_cast<juce::int64> (*properties.colourARGB)));
	}
	return report;
}

Playhead readPlayhead (const juce::AudioPlayHead::PositionInfo& position) noexcept
{
	Playhead out;
	out.playing = position.getIsPlaying();
	if (const auto bpm = position.getBpm())
		out.tempoBpm = *bpm;
	if (const auto sig = position.getTimeSignature())
		std::tie (out.timeSigNum, out.timeSigDen) = std::tuple (sig->numerator, sig->denominator);
	// REAPER's VST3 reports the loop while stopped, and its AU and CLAP report (0, 0), so a stopped
	// transport never counts (spike 03).
	const auto loop = position.getLoopPoints();
	if (out.playing && position.getIsLooping() && loop && loop->ppqEnd > loop->ppqStart)
	{
		out.loopKnown = true;
		out.loopStartPpq = loop->ppqStart;
		out.loopEndPpq = loop->ppqEnd;
	}
	return out;
}

juce::DynamicObject::Ptr describe (const Playhead& playhead)
{
	auto fields = juce::DynamicObject::Ptr (new juce::DynamicObject());
	fields->setProperty ("playing", playhead.playing);
	fields->setProperty ("loop_known", playhead.loopKnown);
	if (playhead.loopKnown)
	{
		fields->setProperty ("loop_start_ppq", playhead.loopStartPpq);
		fields->setProperty ("loop_end_ppq", playhead.loopEndPpq);
	}
	fields->setProperty ("bpm", playhead.tempoBpm);
	fields->setProperty ("time_sig", juce::String (playhead.timeSigNum) + "/" + juce::String (playhead.timeSigDen));
	return fields;
}

} // namespace sp
