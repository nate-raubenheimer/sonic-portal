// TrackState: saving and loading the identity and the committed agent layer as a ValueTree child.
#include "track/TrackState.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace sp
{
namespace
{

// These names are in saved projects, so they are permanent.
const juce::Identifier savedType ("track_saved");
const juce::Identifier uidKey ("uid"), sessionKey ("bound_session"), revKey ("layer_rev"), enabledKey ("agent_enabled");
const juce::Identifier levelKey ("level"), panKey ("pan"), widthKey ("width"), makeupKey ("makeup");

juce::Identifier bandKey (std::size_t band, const char* field)
{
	return juce::Identifier ("eq" + std::to_string (band + 1) + "_" + field);
}

juce::String hex (const Uid128& id)
{
	return juce::String::toHexString (id.bytes.data(), static_cast<int> (id.bytes.size()), 0);
}

std::optional<Uid128> parseHex (const juce::var& value)
{
	const auto text = value.toString();
	if (text.length() != 32 || ! text.containsOnly ("0123456789abcdef"))
		return std::nullopt;
	juce::MemoryBlock bytes;
	bytes.loadFromHexString (text);
	Uid128 id;
	std::memcpy (id.bytes.data(), bytes.getData(), id.bytes.size());
	return id;
}

// One entry per layer value, so save and load cannot list them differently.
template <class Layer, class Visit>
void eachValue (Layer& layer, Visit&& visit)
{
	visit (levelKey, layer.level.v);
	visit (panKey, layer.pan.v);
	visit (widthKey, layer.width.v);
	visit (makeupKey, layer.makeup.v);
	for (std::size_t b = 0; b < layer.eq.size(); ++b)
	{
		visit (bandKey (b, "gain"), layer.eq[b].gain.v);
		visit (bandKey (b, "freq"), layer.eq[b].freq.v);
		visit (bandKey (b, "q"), layer.eq[b].q.v);
	}
}

} // namespace

void saveTrackState (const TrackSaved& saved, juce::ValueTree& state)
{
	juce::ValueTree tree (savedType);
	tree.setProperty (uidKey, hex (saved.identity.uid.u), nullptr);
	if (saved.identity.boundSession)
		tree.setProperty (sessionKey, hex (saved.identity.boundSession->u), nullptr);
	tree.setProperty (revKey, static_cast<juce::int64> (saved.agent.layerRev), nullptr);
	tree.setProperty (enabledKey, saved.agent.enabled, nullptr);
	eachValue (saved.agent.committed, [&] (const juce::Identifier& key, double value) { tree.setProperty (key, value, nullptr); });
	state.removeChild (state.getChildWithName (savedType), nullptr);
	state.appendChild (tree, nullptr);
}

std::optional<TrackSaved> loadTrackState (const juce::ValueTree& state)
{
	const auto tree = state.getChildWithName (savedType);
	const auto uid = parseHex (tree[uidKey]);
	if (! tree.isValid() || ! uid)
		return std::nullopt;
	TrackSaved saved;
	saved.identity.uid = { *uid };
	if (const auto session = parseHex (tree[sessionKey]))
		saved.identity.boundSession = SessionId { *session };
	const auto rev = static_cast<juce::int64> (tree[revKey]);
	saved.agent.layerRev = static_cast<std::uint32_t> (std::clamp<juce::int64> (rev, 0, 0xFFFFFFFF));
	saved.agent.enabled = tree.getProperty (enabledKey, true);
	eachValue (saved.agent.committed, [&] (const juce::Identifier& key, double& value) { value = tree[key]; });
	return saved;
}

} // namespace sp
