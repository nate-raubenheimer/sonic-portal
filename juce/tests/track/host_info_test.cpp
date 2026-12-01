// What SP Track learns about its track from the host, what the user overrides, and what it saves.
// The references are the spike #3 and O1 tables: hosts send partial updates, REAPER sends the VST3
// namespace MASTER and the CLAP IS_FOR_MASTER flag on the master, Bitwig sends neither and names the
// master "Master", and loop points count only while playing.
// Builds into test-juce-track. Run it with `ctest --test-dir build -R juce.track`.
#include "common/HostInfo.h"
#include "track/TrackProcessor.h"

#include <catch2/catch_test_macros.hpp>

#include <clap/ext/track-info.h>
#include <pluginterfaces/vst/ivstattributes.h>
#include <pluginterfaces/vst/ivstchannelcontextinfo.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace
{

using namespace Steinberg;
namespace Context = Vst::ChannelContext;

// The attribute list a VST3 host passes to setChannelContextInfos.
class Attributes final : public Vst::IAttributeList
{
public:
	std::map<std::string, int64> ints;
	std::map<std::string, std::u16string> strings;

	tresult PLUGIN_API queryInterface (const TUID, void** obj) override
	{
		*obj = nullptr;
		return kNoInterface;
	}
	uint32 PLUGIN_API addRef() override { return 1; }
	uint32 PLUGIN_API release() override { return 1; }
	tresult PLUGIN_API setInt (AttrID, int64) override { return kNotImplemented; }
	tresult PLUGIN_API getInt (AttrID id, int64& value) override
	{
		const auto found = ints.find (id);
		if (found == ints.end())
			return kResultFalse;
		value = found->second;
		return kResultTrue;
	}
	tresult PLUGIN_API setFloat (AttrID, double) override { return kNotImplemented; }
	tresult PLUGIN_API getFloat (AttrID, double&) override { return kResultFalse; }
	tresult PLUGIN_API setString (AttrID, const Vst::TChar*) override { return kNotImplemented; }
	tresult PLUGIN_API getString (AttrID id, Vst::TChar* out, uint32 sizeInBytes) override
	{
		const auto found = strings.find (id);
		if (found == strings.end())
			return kResultFalse;
		const auto chars = std::min<std::size_t> (found->second.size(), sizeInBytes / sizeof (Vst::TChar) - 1);
		std::copy_n (found->second.data(), chars, out);
		out[chars] = 0;
		return kResultTrue;
	}
	tresult PLUGIN_API setBinary (AttrID, const void*, uint32) override { return kNotImplemented; }
	tresult PLUGIN_API getBinary (AttrID, const void*&, uint32&) override { return kResultFalse; }
};

// REAPER's channel context for an instance on the master (spike #3).
Attributes reaperMaster()
{
	Attributes list;
	list.strings[Context::kChannelNameKey] = u"MASTER";
	list.strings[Context::kChannelIndexNamespaceKey] = u"MASTER";
	list.ints[Context::kChannelIndexKey] = 0;
	list.ints[Context::kChannelColorKey] = 0xff102030;
	return list;
}

Context::IInfoListener* queryListener (juce::VST3ClientExtensions& extensions)
{
	void* obj = nullptr;
	if (extensions.queryIEditController (Context::IInfoListener_iid, &obj) != kResultOk)
		return nullptr;
	return static_cast<Context::IInfoListener*> (obj);
}

std::unique_ptr<TrackProcessor> makeTrack()
{
	return std::unique_ptr<TrackProcessor> (static_cast<TrackProcessor*> (createPluginFilter()));
}

juce::MemoryBlock stateOf (juce::AudioProcessor& processor)
{
	juce::MemoryBlock data;
	processor.getStateInformation (data);
	return data;
}

clap_track_info clapInfo (std::uint64_t flags, const char* name)
{
	clap_track_info info {};
	info.flags = flags | CLAP_TRACK_INFO_HAS_TRACK_NAME;
	juce::String (name).copyToUTF8 (info.name, sizeof (info.name));
	return info;
}

juce::AudioPlayHead::PositionInfo position (bool playing, bool looping, std::optional<juce::AudioPlayHead::LoopPoints> loop)
{
	juce::AudioPlayHead::PositionInfo p;
	p.setIsPlaying (playing);
	p.setIsLooping (looping);
	p.setBpm (128.0);
	p.setTimeSignature (juce::AudioPlayHead::TimeSignature { 3, 4 });
	if (loop)
		p.setLoopPoints (*loop);
	return p;
}

} // namespace

TEST_CASE ("A partial host update changes only the fields it carries")
{
	sp::HostInfo info;
	CHECK (info.merge ({ .name = "Bass" }));
	CHECK (info.merge ({ .colour_argb = 0xffff0000u }));
	CHECK (info.effective().name == "Bass");
	CHECK (info.effective().colour_argb == 0xffff0000u);

	CHECK (info.merge ({ .name = "Bass DI" }));
	CHECK (info.effective().name == "Bass DI");
	CHECK (info.effective().colour_argb == 0xffff0000u);

	CHECK_FALSE (info.merge ({ .name = "Bass DI" }));
	CHECK_FALSE (info.merge ({}));
}

TEST_CASE ("A user name beats the host's name, and clearing it brings the host's back")
{
	sp::HostInfo info;
	CHECK (info.effective().name_source == sp::InfoSource::None);
	info.merge ({ .name = "Audio 3" });
	CHECK (info.effective().name == "Audio 3");
	CHECK (info.effective().name_source == sp::InfoSource::Host);

	info.user.name = "Lead Vocal";
	info.merge ({ .name = "Audio 3 (renamed)" });
	CHECK (info.effective().name == "Lead Vocal");
	CHECK (info.effective().name_source == sp::InfoSource::User);

	info.user.name.clear();
	CHECK (info.effective().name == "Audio 3 (renamed)");
	CHECK (info.effective().name_source == sp::InfoSource::Host);
}

TEST_CASE ("An empty host name counts as no name")
{
	// REAPER gives a CLAP instance on the master an empty name.
	sp::HostInfo info;
	info.merge ({ .name = "" });
	CHECK (info.effective().name_source == sp::InfoSource::None);
}

TEST_CASE ("The role comes from the user, then the host's flag, then a host name of Master")
{
	sp::HostInfo info;
	CHECK (info.effective().role == sp::Role::Unknown);
	CHECK (info.effective().role_source == sp::InfoSource::None);

	info.merge ({ .name = "Master" }); // Bitwig: no flag in any format, the name says it
	CHECK (info.effective().role == sp::Role::Master);
	CHECK (info.effective().role_source == sp::InfoSource::Host);

	info.merge ({ .role = sp::Role::Group });
	CHECK (info.effective().role == sp::Role::Group);

	info.user.role = sp::Role::Track;
	CHECK (info.effective().role == sp::Role::Track);
	CHECK (info.effective().role_source == sp::InfoSource::User);

	sp::HostInfo plain;
	plain.merge ({ .name = "Drums Bus" });
	CHECK (plain.effective().role == sp::Role::Unknown);
}

TEST_CASE ("TrackProperties carry only the fields the host set")
{
	juce::AudioProcessor::TrackProperties nameOnly;
	nameOnly.name = "Rhythm Guitar";
	const auto report = sp::fromTrackProperties (nameOnly);
	CHECK (report.fields == sp::HostFields { .name = "Rhythm Guitar" });

	juce::AudioProcessor::TrackProperties colourOnly;
	colourOnly.colourARGB = 0xff00ff00u;
	CHECK (sp::fromTrackProperties (colourOnly).fields == sp::HostFields { .colour_argb = 0xff00ff00u });
}

TEST_CASE ("CLAP flags pre-fill the role, and no flag leaves it alone")
{
	CHECK (sp::fromClapTrackInfo (clapInfo (CLAP_TRACK_INFO_IS_FOR_MASTER, "")).fields.role == sp::Role::Master);
	CHECK (sp::fromClapTrackInfo (clapInfo (CLAP_TRACK_INFO_IS_FOR_BUS, "Drums")).fields.role == sp::Role::Group);
	CHECK (sp::fromClapTrackInfo (clapInfo (CLAP_TRACK_INFO_IS_FOR_RETURN_TRACK, "Verb")).fields.role == sp::Role::Group);

	const auto plain = sp::fromClapTrackInfo (clapInfo (CLAP_TRACK_INFO_HAS_TRACK_COLOR, "Master"));
	CHECK (plain.fields == sp::HostFields {}); // the wrapper passes name and colour on separately
	CHECK (plain.raw["is_for_master"] == juce::var (false));
	CHECK (plain.raw["name"] == juce::var ("Master"));
}

TEST_CASE ("The VST3 listener reads name, colour, index and the MASTER namespace")
{
	juce::MessageManager::getInstance(); // this thread is the message thread
	std::vector<sp::HostReport> reports;
	auto extensions = sp::makeVst3Info ([&] (const sp::HostReport& r) { reports.push_back (r); });

	void* other = nullptr;
	CHECK (extensions->queryIEditController (FUnknown_iid, &other) != kResultOk);
	CHECK (other == nullptr);

	auto* listener = queryListener (*extensions);
	REQUIRE (listener != nullptr);
	auto list = reaperMaster();
	CHECK (listener->setChannelContextInfos (&list) == kResultOk);
	listener->release();

	REQUIRE (reports.size() == 1);
	CHECK (reports[0].fields == sp::HostFields { .name = "MASTER", .colour_argb = 0xff102030u, .index = 0, .role = sp::Role::Master });
	CHECK (reports[0].raw["namespace"] == juce::var ("MASTER"));

	Attributes track;
	track.strings[Context::kChannelIndexNamespaceKey] = u"TRACK";
	track.ints[Context::kChannelIndexKey] = 3;
	listener = queryListener (*extensions);
	listener->setChannelContextInfos (&track);
	listener->release();
	REQUIRE (reports.size() == 2);
	CHECK (reports[1].fields == sp::HostFields { .index = 3 });
}

TEST_CASE ("A host that keeps the VST3 listener after the plugin is gone reaches nothing")
{
	juce::MessageManager::getInstance();
	int calls = 0;
	auto extensions = sp::makeVst3Info ([&] (const sp::HostReport&) { ++calls; });
	auto* listener = queryListener (*extensions);
	REQUIRE (listener != nullptr);
	extensions.reset();

	auto list = reaperMaster();
	CHECK (listener->setChannelContextInfos (&list) == kResultOk);
	CHECK (calls == 0);
	CHECK (listener->release() == 0);
}

TEST_CASE ("SP Track takes its name and role from the host through every format's path")
{
	juce::MessageManager::getInstance();
	auto vst3 = makeTrack();
	auto* listener = queryListener (*vst3->getVST3ClientExtensions());
	REQUIRE (listener != nullptr);
	auto list = reaperMaster();
	listener->setChannelContextInfos (&list);
	listener->release();
	CHECK (vst3->trackInfo().name == "MASTER");
	CHECK (vst3->trackInfo().role == sp::Role::Master);
	CHECK (vst3->trackInfo().colour_argb == 0xff102030u);

	auto clap = makeTrack();
	clap->trackInfoReceived (clapInfo (CLAP_TRACK_INFO_IS_FOR_MASTER, ""));
	juce::AudioProcessor::TrackProperties properties;
	properties.name = "";
	clap->updateTrackProperties (properties);
	CHECK (clap->trackInfo().role == sp::Role::Master);
	CHECK (clap->trackInfo().role_source == sp::InfoSource::Host);

	auto au = makeTrack();
	properties.name = "Lead Vocal";
	au->updateTrackProperties (properties);
	CHECK (au->trackInfo().name == "Lead Vocal");
	CHECK (au->trackInfo().role == sp::Role::Unknown);
}

TEST_CASE ("The user's name, role and group save with the project, and the host's fields do not")
{
	auto source = makeTrack();
	juce::AudioProcessor::TrackProperties properties;
	properties.name = "Audio 1";
	properties.colourARGB = 0xff0000ffu;
	source->updateTrackProperties (properties);
	source->setUserInfo ({ .name = "Kick", .role = sp::Role::Track, .group = "Drums" });
	const auto saved = stateOf (*source);

	auto loaded = makeTrack();
	loaded->setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));
	const auto info = loaded->trackInfo();
	CHECK (info.name == "Kick");
	CHECK (info.name_source == sp::InfoSource::User);
	CHECK (info.role == sp::Role::Track);
	CHECK (info.role_source == sp::InfoSource::User);
	CHECK (info.group == "Drums");
	CHECK_FALSE (info.colour_argb.has_value());

	// Loading the same state twice ends in the same place.
	loaded->setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));
	CHECK (stateOf (*loaded) == saved);
}

TEST_CASE ("A state saved before user info existed loads with none, and keeps its parameters")
{
	auto withUser = makeTrack();
	withUser->setUserInfo ({ .name = "Kick" });
	auto old = juce::ValueTree::readFromData (stateOf (*withUser).getData(), stateOf (*withUser).getSize());
	old.removeAllChildren (nullptr);
	old.setProperty ("level", 3.0f, nullptr);
	juce::MemoryBlock oldState;
	juce::MemoryOutputStream stream (oldState, false);
	old.writeToStream (stream);
	stream.flush();

	auto loaded = makeTrack();
	loaded->setUserInfo ({ .name = "Snare" });
	loaded->setStateInformation (oldState.getData(), static_cast<int> (oldState.getSize()));
	CHECK (loaded->trackInfo().name_source == sp::InfoSource::None);
	CHECK (loaded->getParameters()[0]->getCurrentValueAsText() == "3.0");

	const char junk[] = "not a state";
	loaded->setUserInfo ({ .name = "Snare" });
	loaded->setStateInformation (junk, sizeof junk);
	CHECK (loaded->trackInfo().name == "Snare");
}

TEST_CASE ("Loop points count only while playing and looping, and need not sit on a bar line")
{
	const juce::AudioPlayHead::LoopPoints offBar { 2.5, 11.75 }; // Bitwig, mid-drag (O1)

	const auto playing = sp::readPlayhead (position (true, true, offBar));
	CHECK (playing.playing);
	CHECK (playing.loopKnown);
	CHECK (playing.loopStartPpq == 2.5);
	CHECK (playing.loopEndPpq == 11.75);
	CHECK (playing.tempoBpm == 128.0);
	CHECK (playing.timeSigNum == 3);
	CHECK (playing.timeSigDen == 4);

	// REAPER's VST3 still reports the loop while stopped. AU and CLAP report (0, 0). Neither counts.
	CHECK_FALSE (sp::readPlayhead (position (false, true, juce::AudioPlayHead::LoopPoints { 3.0, 12.0 })).loopKnown);
	CHECK_FALSE (sp::readPlayhead (position (false, false, juce::AudioPlayHead::LoopPoints { 0.0, 0.0 })).loopKnown);
	CHECK_FALSE (sp::readPlayhead (position (true, false, juce::AudioPlayHead::LoopPoints { 3.0, 12.0 })).loopKnown);
	CHECK_FALSE (sp::readPlayhead (position (true, true, juce::AudioPlayHead::LoopPoints { 0.0, 0.0 })).loopKnown);
	CHECK_FALSE (sp::readPlayhead (position (true, true, std::nullopt)).loopKnown);
}
