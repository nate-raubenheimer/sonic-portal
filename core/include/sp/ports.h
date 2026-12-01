// Ports: the seams between portable sp-core and platform glue. Core depends on these, never on JUCE or sockets.
// The real implementations live in sp-net, sp-juce and tools/sp-hubd. Tests use in-memory fakes.
// Every port the Hub takes is called on the thread that drives the Hub (architecture section 3).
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

struct Clock {                      // real time for timeouts and leases only. Windows count samples.
    virtual ~Clock() = default;
    // Milliseconds on a monotonic clock with an arbitrary origin. net::SteadyClock reads the OS one.
    virtual Millis now() const = 0;
    // CPU time the calling thread has used, for the hub's own perf log lines and nothing else.
    // 0 where nothing measures it, as in the test fakes.
    virtual double thread_cpu_ms() const { return 0.0; }
};

// Hub side of the track connections, one ConnId each. The hub numbers its envelopes, so a welcome or
// reject can answer the hello's id. An implementation never calls back into the hub from these.
struct TrackLink {
    virtual ~TrackLink() = default;
    // Never blocks. Queues msg. A connection whose send backlog overflows is dropped, and the hub hears
    // of it later through Hub::on_closed.
    virtual void send(ConnId to, const wire::Envelope<wire::ToTrack>& msg) = 0;
    // Closes c at once. No Hub::on_closed follows for c.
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
    // c is the ConnId the request came with in Hub::on_mcp. A connection that already closed ignores it.
    virtual void respond(ConnId c, McpReply reply) = 0;
};

// What the master processor publishes for the hub. Written by the audio thread through a seqlock,
// read by the hub thread. The hub never calls into the processor.
struct TransportSource {
    virtual ~TransportSource() = default;
    // The latest published transport. The hub calls it on every tick().
    virtual TransportView read() const = 0;
};

// Discovery files for MCP clients and track plugins. A standby master (a second live master with
// the same session id) publishes a record with no port: it does not listen.
struct Listening { int port = 0; std::string mcp_url; };   // one listener serves /mcp and the track protocol
// One master's record, shaped by schemas/discovery/hub_record.json.
struct HubRecord {
    SessionId session;
    std::string label;              // the project label the master shows
    std::string instance;           // unique per master instance, e.g. "4925-ma2"
    std::uint32_t pid = 0;          // the master's process. Rule 2 of binding compares it.
    std::optional<Listening> listening;   // nullopt iff standby
    std::optional<SessionId> forked_from; // set after "Make this a separate project"
    std::int64_t started_unix_ms = 0;     // when the master started. The earlier one keeps a shared session.
    std::string version;
    bool standby() const noexcept { return !listening.has_value(); }
};
// The discovery directory (architecture section 5). net::FileDiscoveryStore documents what each call
// throws.
struct DiscoveryStore {
    virtual ~DiscoveryStore() = default;
    virtual void publish(const HubRecord& r) = 0;                  // atomic write: temp file then rename
    virtual void withdraw(const std::string& instance) = 0;
    // Drops files whose pid is dead or port refuses. Throws when the directory cannot be read. The hub
    // then binds no unbound track, and the track window asks the user.
    virtual std::vector<HubRecord> list_live() = 0;
};

// The per-install token: 32 random bytes as 64 hex characters, in a file only the user can read.
// net::user_token_path() says where. Created on first use. Required for MCP HTTP and for the track
// link. Never in a discovery record.
struct TokenFile {
    virtual ~TokenFile() = default;
    // Reads the file on every call, so a replaced token takes effect at once. Throws when the file
    // cannot be created or read. The hub then refuses every token.
    virtual std::string read_or_create() = 0;
};

// Append-only JSONL. Architecture section 3 has the master write it on a log thread.
struct AuditLog {
    virtual ~AuditLog() = default;
    // One JSON object, without the trailing newline.
    virtual void append(const std::string& json_line) = 0;
};

// What each plugin saves in its state chunk with the project (architecture section 2).
// The master's chunk. The three counts mean what LoopConfig::default_loops, LoopConfig::fallback_bars
// and Limits::iteration_cap mean.
struct MasterState {
    SessionId session;
    std::string label;
    std::int32_t default_loops = 1;
    std::int32_t fallback_bars = 4;
    std::int32_t iteration_cap = 4;
};
struct TrackPersisted {              // the track plugin's own state chunk, minus the host parameters
    TrackUid uid;
    std::optional<std::string> name_override;   // the user's name for the track, in place of the host's
    Role role = Role::Unknown;
    std::string group;
    AgentLayer committed;
    bool agent_enabled = true;                  // the agent A/B switch. false bypasses the agent layer.
    std::optional<SessionId> bound_session;     // binding rule 1. nullopt until the track first binds.
    std::uint32_t layer_rev = 0;                // the revision of committed, reported in hello.resume
    // No trial and no snapshots. Both are dropped on save by construction.
};

} // namespace sp::ports
