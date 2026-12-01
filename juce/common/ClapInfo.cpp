// The CLAP track-info adapter. clap-juce-extensions calls trackInfoReceived on the main thread, which
// is JUCE's message thread.
#include "common/HostInfo.h"

#include <clap/ext/track-info.h>

namespace sp
{

// Only the role. The wrapper passes the name and colour on through updateTrackProperties right after.
// No flag means nothing: Bitwig sets none on its master, and REAPER sets IS_FOR_BUS on no folder.
HostReport fromClapTrackInfo (const clap_track_info& info)
{
	HostReport report;
	report.via = "clap_track_info";
	const auto flags = info.flags;
	if ((flags & CLAP_TRACK_INFO_IS_FOR_MASTER) != 0)
		report.fields.role = Role::Master;
	else if ((flags & (CLAP_TRACK_INFO_IS_FOR_BUS | CLAP_TRACK_INFO_IS_FOR_RETURN_TRACK)) != 0)
		report.fields.role = Role::Group;

	report.raw.set ("flags", static_cast<juce::int64> (flags));
	report.raw.set ("is_for_master", (flags & CLAP_TRACK_INFO_IS_FOR_MASTER) != 0);
	report.raw.set ("is_for_bus", (flags & CLAP_TRACK_INFO_IS_FOR_BUS) != 0);
	report.raw.set ("is_for_return_track", (flags & CLAP_TRACK_INFO_IS_FOR_RETURN_TRACK) != 0);
	if ((flags & CLAP_TRACK_INFO_HAS_TRACK_NAME) != 0)
		report.raw.set ("name", juce::String (juce::CharPointer_UTF8 (info.name)));
	if ((flags & CLAP_TRACK_INFO_HAS_AUDIO_CHANNEL) != 0)
		report.raw.set ("channels", static_cast<int> (info.audio_channel_count));
	return report;
}

} // namespace sp
