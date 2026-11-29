// The hub: answers hello with welcome or reject, keeps the registry of connected tracks, pings every
// link, ends a link whose ping goes unanswered, and answers MCP requests. It owns no socket and reads
// time only through ports::Clock, so the same Hub runs in the master plugin, in sp-hubd and under test fakes.
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "sp/ids.h"
#include "sp/loop.h"
#include "sp/mcp.h"
#include "sp/ports.h"
#include "sp/units.h"
#include "sp/wire.h"

namespace sp::hub {

struct HubConfig {
    wire::HubInfo info;                          // session, label, pid and version, sent in every welcome
    std::string instance;                        // this hub's discovery record, so binding can tell it apart
    std::optional<SessionId> forked_from;        // set after "Make this a separate project"
    wire::ProtoRange proto{wire::kProtocolMajor, wire::kProtocolMajor};
    Millis heartbeat{1000};                      // ping period
    Millis link_timeout{5000};                   // a link ends when a ping stays unanswered this long
    LoopConfig loop{};                           // the limits that sp_status shows and reach comes from
};

// One registered track, from its welcome until its link ends.
struct TrackEntry {
    ConnId conn;
    TrackId id;
    wire::Hello hello;                           // pid, format, version and resume, as the track sent them
    std::optional<wire::TrackState> state;       // the last track_state. nullopt until the first one arrives.
    std::optional<Millis> unanswered_since;      // when the first ping since the track was last heard went out
};

// One POST /mcp, as the HTTP transport hands it over after refusing a foreign Host or Origin and every
// method but POST.
struct McpRequest {
    std::optional<std::string_view> bearer;             // from Authorization: Bearer <token>
    std::optional<std::string_view> protocol_version;   // the MCP-Protocol-Version header
    std::string_view body;
};
struct McpReply {
    int status = 200;   // 200 a JSON-RPC response, 202 a notification, 400 an unknown protocol version, 401 a bad token
    std::string body;   // the JSON-RPC response for 200, otherwise empty
};

class Hub {
public:
    Hub(HubConfig config, ports::TrackLink& link, const ports::Clock& clock, ports::TokenFile& token,
        ports::DiscoveryStore& discovery, ports::AuditLog& audit);

    // One line from a track connection. A hello waits for the next tick().
    void on_line(ConnId c, std::string_view line);
    // The connection went away without the hub closing it. A registered track is lost.
    void on_closed(ConnId c);
    // Run after every turn of the I/O loop, and at least every 50 ms. Ends silent links, sends the
    // pings that are due, then answers the hellos that arrived since the last tick. Answering after
    // the turn's closes means a track that closed and reconnected in one turn is welcomed, not
    // refused as a duplicate of itself.
    void tick();

    // The earliest time tick() has work: the next ping, or the end of a silent link. The I/O loop
    // waits no longer than this, so pings and timeouts land on time.
    Millis next_due() const noexcept;

    // Checks the bearer token against the token file, then answers server/discover, initialize, ping,
    // tools/list and tools/call. Stateless: no request depends on an earlier one.
    McpReply on_mcp(const McpRequest& r);

    const std::vector<TrackEntry>& tracks() const noexcept { return tracks_; }
    // The events for the loop since the last call, oldest first: an EvTrackLost for every link that ended.
    std::vector<Event> take_events();

private:
    struct PendingHello { ConnId conn; Seq id; wire::Hello hello; };

    void answer(const PendingHello& p);
    bool token_matches(std::string_view presented);   // against the token file, read on every call
    bool binds_here(const wire::Hello& h);
    void send(ConnId c, wire::ToTrack msg, std::optional<Seq> re = std::nullopt);
    void refuse(ConnId c, wire::RejectCode code, std::string message, std::optional<Seq> re = std::nullopt);
    std::vector<TrackEntry>::iterator lose(std::vector<TrackEntry>::iterator it, std::string_view why);

    HubConfig config_;
    ports::TrackLink& link_;
    const ports::Clock& clock_;
    ports::TokenFile& token_;
    ports::DiscoveryStore& discovery_;
    ports::AuditLog& audit_;

    std::vector<TrackEntry> tracks_;
    LoopModel loop_;
    std::vector<PendingHello> hellos_;
    std::vector<Event> events_;
    Millis next_ping_{};
    std::uint64_t next_seq_ = 1;
    std::uint64_t ping_n_ = 0;
};

// sp_status as the agent reads it. Pure. Lists every registered track that has sent its state, with
// reach from GuardrailEngine(config.loop.limits).reach(user, committed). The loop range becomes bar
// numbers, assuming one tempo and meter from the project start.
mcp::StatusResponse status_of(const HubConfig& config, const std::vector<TrackEntry>& tracks, const LoopModel& loop);

} // namespace sp::hub
