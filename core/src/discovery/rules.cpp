// Implements choose_hub and should_standby from sp/discovery_rules.h.
#include "sp/discovery_rules.h"
#include <algorithm>
#include <iterator>
#include <tuple>
#include <utility>

namespace sp::discovery {
namespace {

using ports::HubRecord;

bool started_before(const HubRecord& a, const HubRecord& b) {
    return std::tie(a.started_unix_ms, a.instance) < std::tie(b.started_unix_ms, b.instance);
}

// Rules 2 to 4 over hubs that all listen.
HubChoice unbound(std::vector<HubRecord> hubs, const TrackSide& track) {
    std::vector<HubRecord> same_process;
    std::copy_if(hubs.begin(), hubs.end(), std::back_inserter(same_process), [&](const HubRecord& h) {
        return h.pid == track.pid || h.pid == track.parent_pid;
    });
    if (same_process.size() == 1) return Bind{std::move(same_process.front())};
    if (hubs.size() == 1) return Bind{std::move(hubs.front())};
    if (hubs.empty()) return Wait{};
    return Pick{std::move(hubs)};
}

} // namespace

HubChoice choose_hub(const std::vector<HubRecord>& live, const TrackSide& track) {
    std::vector<HubRecord> listening;
    std::copy_if(live.begin(), live.end(), std::back_inserter(listening), [](const HubRecord& h) { return !h.standby(); });
    if (!track.bound_session) return unbound(std::move(listening), track);

    const SessionId& bound = *track.bound_session;
    if (track.duplicate) {
        std::erase_if(listening, [&](const HubRecord& h) { return h.forked_from != bound; });
        return unbound(std::move(listening), track);
    }

    // Two listening hubs share a session only until the later one goes standby. Bind to the one that stays.
    std::erase_if(listening, [&](const HubRecord& h) { return h.session != bound; });
    if (listening.empty()) return Wait{};
    return Bind{*std::min_element(listening.begin(), listening.end(), started_before)};
}

bool should_standby(const HubRecord& self, const std::vector<HubRecord>& live) {
    return std::any_of(live.begin(), live.end(), [&](const HubRecord& other) {
        return other.instance != self.instance && !other.standby() && other.session == self.session &&
               started_before(other, self);
    });
}

} // namespace sp::discovery
