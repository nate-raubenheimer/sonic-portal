// Ports: the seams between portable sp-core and platform glue. Core depends on these, never on JUCE or sockets.
// Each port has one real implementation (sp-net or sp-juce) and one in-memory fake for tests.
#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "sp/ids.h"
#include "sp/loop.h"
#include "sp/units.h"
#include "sp/wire.h"

namespace sp::ports {

struct Clock {                      // wall clock for timeouts and leases only. Windows use samples.
    virtual ~Clock() = default;
    virtual Millis now() const = 0;
    // CPU time the calling thread has used, for the hub's own perf log lines and nothing else.
    // 0 where nothing measures it, as in the test fakes.
    virtual double thread_cpu_ms() const { return 0.0; }
};

// Hub side of one track connection. Messages are already parsed and direction-checked.
// The hub numbers its envelopes, so a welcome or reject can answer the hello's id.
struct TrackLink {
    virtual ~TrackLink() = default;
    virtual void send(ConnId to, const wire::Envelope<wire::ToTrack>& msg) = 0;   // non-blocking. Queues, drops the connection on overflow.
    virtual void close(ConnId c) = 0;
};

// One answer to a POST /mcp: 200 with a JSON-RPC response as the body, or with no body 202 for a
// notification, 400 for an unknown protocol version and 401 for a bad token.
struct McpReply {
    int status = 200;
    std::string body;
};

// Hub side of the MCP HTTP connections. The hub answers each request it is handed exactly once: at
// once, or later for a long-poll call it parked.
struct McpLink {
    virtual ~McpLink() = default;
    virtual void respond(ConnId c, McpReply reply) = 0;
};

// What the master processor publishes for the hub. Written by the audio thread through a seqlock,
// read by the hub thread. The hub never calls into the processor.
struct TransportSource {
    virtual ~TransportSource() = default;
    virtual TransportView read() const = 0;
};

// Discovery files for MCP clients and track plugins. A standby master (a second live master with
// the same session id) publishes a record with no port: it does not listen.
struct Listening { int port = 0; std::string mcp_url; };   // one listener serves /mcp and the track protocol
struct HubRecord {
    SessionId session;
    std::string label;
    std::string instance;           // unique per master instance, e.g. "4925-ma2"
    std::uint32_t pid = 0;
    std::optional<Listening> listening;   // nullopt iff standby
    std::optional<SessionId> forked_from; // set after "Make this a separate project"
    std::int64_t started_unix_ms = 0;
    std::string version;
    bool standby() const noexcept { return !listening.has_value(); }
};
struct DiscoveryStore {
    virtual ~DiscoveryStore() = default;
    virtual void publish(const HubRecord& r) = 0;                  // atomic write: temp file then rename
    virtual void withdraw(const std::string& instance) = 0;
    virtual std::vector<HubRecord> list_live() = 0;                // drops files whose pid is dead or port refuses
};

// The per-install token: 32 random bytes, hex, in a 0600 file next to the discovery directory.
// Created on first use. Required for MCP HTTP and for the track link. Never in a discovery record.
struct TokenFile {
    virtual ~TokenFile() = default;
    virtual std::string read_or_create() = 0;
};

struct AuditLog {                   // append-only JSONL, written off the hub thread
    virtual ~AuditLog() = default;
    virtual void append(const std::string& json_line) = 0;
};

// Persistence of the two things the master owns.
struct MasterState {
    SessionId session;
    std::string label;
    std::int32_t default_loops = 1;
    std::int32_t fallback_bars = 4;
    std::int32_t iteration_cap = 4;
};
struct TrackPersisted {              // the track plugin's own state chunk, minus the host parameters
    TrackUid uid;
    std::optional<std::string> name_override;
    Role role = Role::Unknown;
    std::string group;
    AgentLayer committed;
    bool agent_enabled = true;
    std::optional<SessionId> bound_session;
    std::uint32_t layer_rev = 0;
    // No trial and no snapshots. Both are dropped on save by construction.
};

} // namespace sp::ports
