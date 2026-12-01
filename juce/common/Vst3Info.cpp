// The VST3 channel-context adapter. It replaces JUCE's IInfoListener so the plug-in also learns the
// track's index and namespace, which stock JUCE drops.
#include "common/HostInfo.h"

#include <atomic>

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE ("-Wnon-virtual-dtor", "-Wshadow", "-Wsign-conversion", "-Wextra-semi")
#include <pluginterfaces/vst/ivstattributes.h>
#include <pluginterfaces/vst/ivstchannelcontextinfo.h>
JUCE_END_IGNORE_WARNINGS_GCC_LIKE

namespace sp
{
namespace
{

using namespace Steinberg;
namespace Context = Vst::ChannelContext;
using Sink = std::function<void (const HostReport&)>;

std::optional<juce::String> readString (Vst::IAttributeList& list, Vst::IAttributeList::AttrID key)
{
	Vst::String128 text {};
	if (list.getString (key, text, sizeof (text)) != kResultTrue)
		return std::nullopt;
	text[std::size (text) - 1] = 0;
	return juce::String (juce::CharPointer_UTF16 (reinterpret_cast<const juce::CharPointer_UTF16::CharType*> (text)));
}

std::optional<int64> readInt (Vst::IAttributeList& list, Vst::IAttributeList::AttrID key)
{
	int64 value = 0;
	if (list.getInt (key, value) != kResultTrue)
		return std::nullopt;
	return value;
}

HostReport read (Vst::IAttributeList& list)
{
	HostReport report;
	report.via = "vst3_channel_context";
	auto& raw = report.raw;
	if (const auto name = readString (list, Context::kChannelNameKey))
	{
		report.fields.name = name->toStdString();
		raw.set ("name", *name);
	}
	if (const auto colour = readInt (list, Context::kChannelColorKey))
	{
		report.fields.colour_argb = static_cast<std::uint32_t> (*colour);
		raw.set ("colour", juce::String::toHexString (static_cast<juce::int64> (static_cast<std::uint32_t> (*colour))));
	}
	if (const auto index = readInt (list, Context::kChannelIndexKey))
	{
		report.fields.index = *index;
		raw.set ("index", static_cast<juce::int64> (*index));
	}
	if (const auto space = readString (list, Context::kChannelIndexNamespaceKey))
	{
		// REAPER names the master's namespace MASTER and every track's TRACK. Bitwig sends none.
		if (space->equalsIgnoreCase ("MASTER"))
			report.fields.role = Role::Master;
		raw.set ("namespace", *space);
	}
	if (const auto order = readInt (list, Context::kChannelIndexNamespaceOrderKey))
		raw.set ("namespace_order", static_cast<juce::int64> (*order));
	if (const auto location = readInt (list, Context::kChannelPluginLocationKey))
		raw.set ("plugin_location", static_cast<juce::int64> (*location));
	if (const auto uid = readString (list, Context::kChannelUIDKey))
		raw.set ("uid", *uid);
	return report;
}

// A COM object of its own, deleted when the last reference goes, because a host may keep it longer
// than the plugin instance lives. It reaches the instance only through a weak pointer.
class InfoListener final : public Context::IInfoListener
{
public:
	explicit InfoListener (std::weak_ptr<const Sink> s) : sink (std::move (s)) {}

	tresult PLUGIN_API queryInterface (const TUID iid, void** obj) override
	{
		if (FUnknownPrivate::iidEqual (iid, Context::IInfoListener_iid) || FUnknownPrivate::iidEqual (iid, FUnknown_iid))
		{
			addRef();
			*obj = this;
			return kResultOk;
		}
		*obj = nullptr;
		return kNoInterface;
	}

	uint32 PLUGIN_API addRef() override { return ++refs; }

	uint32 PLUGIN_API release() override
	{
		const auto left = --refs;
		if (left == 0)
			delete this;
		return left;
	}

	// The SDK says hosts call this on the UI thread. JUCE's own listener does not count on it, so
	// neither does this one.
	tresult PLUGIN_API setChannelContextInfos (Vst::IAttributeList* list) override
	{
		if (list == nullptr)
			return kInvalidArgument;
		auto deliver = [weak = sink, report = read (*list)]
		{
			if (const auto target = weak.lock())
				(*target) (report);
		};
		if (juce::MessageManager::getInstance()->isThisTheMessageThread())
			deliver();
		else
			juce::MessageManager::callAsync (std::move (deliver));
		return kResultOk;
	}

private:
	std::weak_ptr<const Sink> sink;
	std::atomic<uint32> refs { 1 };
};

class Vst3Info final : public juce::VST3ClientExtensions
{
public:
	explicit Vst3Info (Sink onReport) : sink (std::make_shared<const Sink> (std::move (onReport))), listener (new InfoListener (sink)) {}
	~Vst3Info() override { listener->release(); }

	// Asked for every interface the host queries on the edit controller. Answering IInfoListener
	// replaces JUCE's listener, so ours also passes on the name and colour that JUCE's would have.
	// Debug builds of JUCE assert once here because JUCE implements the interface too.
	int32_t queryIEditController (const TUID iid, void** obj) override
	{
		if (FUnknownPrivate::iidEqual (iid, Context::IInfoListener_iid))
			return listener->queryInterface (iid, obj);
		*obj = nullptr;
		return kNoInterface;
	}

private:
	std::shared_ptr<const Sink> sink;
	InfoListener* listener;
};

} // namespace

std::unique_ptr<juce::VST3ClientExtensions> makeVst3Info (std::function<void (const HostReport&)> onReport)
{
	return std::make_unique<Vst3Info> (std::move (onReport));
}

} // namespace sp
