// Binding and standby rules (architecture section 4). Pure functions over the live discovery records,
// so the track client, the master and the stdio bridge all decide the same way.
#pragma once
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>
#include "sp/ids.h"
#include "sp/ports.h"

namespace sp::discovery {

// What a track knows about itself when it looks for a hub.
struct TrackSide {
    std::optional<SessionId> bound_session;    // saved in the track's state
    std::uint32_t pid = 0;
    std::uint32_t parent_pid = 0;
    bool duplicate = false;                    // its bound hub sent reject duplicate_track: the project is open twice
};

struct Bind { ports::HubRecord hub; };               // connect to this hub and bind to it
struct Wait {};                                      // nothing to bind yet: the bound hub is absent, or no hub is live
struct Pick { std::vector<ports::HubRecord> hubs; }; // rule 4: more than one fits, so the track window asks the user
using HubChoice = std::variant<Bind, Wait, Pick>;

// `live` is DiscoveryStore::list_live(). Standby records never count, because they do not listen.
// A bound track binds only to its own session (rule 1) and never switches by itself. A duplicate
// track runs rules 2 to 4 over the hubs forked from its bound session.
HubChoice choose_hub(const std::vector<ports::HubRecord>& live, const TrackSide& track);

// True when another live, listening master holds self.session and started first: an earlier
// started_unix_ms, then the smaller instance string. A master runs this before it binds and every 2 s.
// False again once that holder is gone, so a standby master leaves standby by itself.
bool should_standby(const ports::HubRecord& self, const std::vector<ports::HubRecord>& live);

} // namespace sp::discovery
