// The hub: answers hello with welcome or reject, keeps the registry of connected tracks, pings every
// link, ends a link whose ping goes unanswered, runs the loop reducer step() and carries out its effects,
// and answers MCP requests. It owns no socket and reads time only through ports::Clock, so the same Hub
// runs in the master plugin, in sp-hubd and under test fakes.
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "sp/ids.h"
#include "sp/loop.h"
#include "sp/mcp.h"
#include "sp/ports.h"
#include "sp/snapshot_builder.h"
#include "sp/units.h"
#include "sp/wire.h"

namespace sp::hub {

struct HubConfig {
    wire::HubInfo info;                          // session, label, pid and version, sent in every welcome
    std::string instance;                        // this hub's discovery record, so binding can tell it apart
    std::optional<SessionId> forked_from;        // set after "Make this a separate project"
    wire::ProtoRange proto{wire::kProtocolMajor, wire::kProtocolMajor};   // the wire protocol majors this hub speaks
    Millis heartbeat{1000};                      // ping period
    Millis link_timeout{5000};                   // a link ends when a ping stays unanswered this long
    LoopConfig loop{};                           // the limits that sp_status shows and reach comes from
    // masking_verified(host) for the DAW the hub runs in. Off: snapshots carry no masking alerts, and
    // sp_measure says why in a masking_unverified_host warning.
    bool masking_verified = false;
};

// True for a host where the PDC alignment gate (architecture section 11) passed, so a frame of every
// track is the same timeline sample and C2 masking can be trusted. host_support.cpp lists them.
bool masking_verified(std::string_view host) noexcept;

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

// Not thread-safe. One thread, the hub thread of architecture section 3, calls every member and
// receives every port call. The ports are borrowed and must outlive the Hub.
class Hub {
public:
    Hub(HubConfig config, ports::TrackLink& link, ports::McpLink& mcp, const ports::TransportSource& transport,
        const ports::Clock& clock, ports::TokenFile& token, ports::DiscoveryStore& discovery, ports::AuditLog& audit);

    // One line from a track connection. A hello waits for the next tick(), and the connection's other
    // lines are dropped until it is answered. A first line that fails to parse, or parses as anything
    // but hello, is refused as malformed. A line of an unknown type is logged and skipped.
    void on_line(ConnId c, std::string_view line);
    // The connection went away without the hub closing it. A registered track is lost. An MCP
    // connection that waited on a parked call drops the call, and nothing else changes.
    void on_closed(ConnId c);
    // Run after every turn of the I/O loop, and at least every 50 ms. Ends silent links, sends the
    // pings that are due, then answers the hellos that arrived since the last tick. Answering after
    // the turn's closes means a track that closed and reconnected in one turn is welcomed, not
    // refused as a duplicate of itself. Then it feeds the loop the time, the transport when it
    // changed, and the open window's progress.
    void tick();

    // The earliest time tick() has work: the next ping, the end of a silent link, or a parked call's
    // deadline. The I/O loop waits no longer than this, so pings, timeouts and replies land on time.
    Millis next_due() const noexcept;

    // Checks the bearer token against the token file, then answers server/discover, initialize, ping,
    // tools/list and tools/call through ports::McpLink. Every request but sp_measure is answered at
    // once. sp_measure parks until step() completes it: when the loop reaches a state the caller
    // waits for, or at the call's wait_s.
    void on_mcp(ConnId c, const McpRequest& r);

    // The registry, in welcome order.
    const std::vector<TrackEntry>& tracks() const noexcept { return tracks_; }
    // The loop reducer's state after the latest step().
    const LoopModel& loop() const noexcept { return loop_; }

private:
    // A hello read since the last tick(). id is its envelope id, which the welcome or reject answers.
    struct PendingHello { ConnId conn; Seq id; wire::Hello hello; };

    // A tools/call waiting for FxCompleteCall.
    struct ParkedMcp {
        CallId call;
        ConnId conn;
        std::string rpc_id;     // the request's JSON-RPC id, as JSON text
        Millis parked_at;
    };

    // The window the loop armed, as the hub sent it to the tracks.
    struct OpenWindow {
        WindowSpec spec;
        Millis armed_at;
        std::int64_t lead_in = 0;           // samples of playback from the arm to spec.start
        std::vector<TrackUid> expected;     // every reporter, the master bus included
        std::optional<TrackUid> master;     // the track with role master, which reports the master bus
        std::vector<TrackUid> reported;
        double ingest_cpu_ms = 0;           // hub thread time spent on this window's results so far
    };

    void dispatch(const Event& ev);
    void execute(const Effect& fx);
    void poll_transport();
    void arm(const WindowSpec& spec);
    void cancel(WindowId window);
    void on_result(const TrackEntry& t, wire::WindowResult r, double cpu_at_line);
    void on_abort(const TrackEntry& t, const wire::WindowAbort& a);
    bool latencies_agree(const OpenWindow& w) const;
    std::optional<MeasureProgress> progress(Millis now) const;
    void complete(CallId call);
    void answer(const PendingHello& p);
    bool token_matches(std::string_view presented);   // against the token file, read on every call
    bool binds_here(const wire::Hello& h);
    void send(ConnId c, wire::ToTrack msg, std::optional<Seq> re = std::nullopt);
    void refuse(ConnId c, wire::RejectCode code, std::string message, std::optional<Seq> re = std::nullopt);
    std::vector<TrackEntry>::iterator lose(std::vector<TrackEntry>::iterator it, std::string_view why);

    HubConfig config_;
    ports::TrackLink& link_;
    ports::McpLink& mcp_;
    const ports::TransportSource& transport_;
    const ports::Clock& clock_;
    ports::TokenFile& token_;
    ports::DiscoveryStore& discovery_;
    ports::AuditLog& audit_;

    std::vector<TrackEntry> tracks_;
    LoopModel loop_;
    SnapshotBuilder snapshots_;
    std::optional<OpenWindow> window_;
    Millis snapshot_at_{-1};                     // when the latest snapshot completed. -1 before the first.
    std::vector<ParkedMcp> calls_;
    std::vector<PendingHello> hellos_;
    Millis next_ping_{};
    std::uint64_t next_seq_ = 1;                 // id of the next envelope sent to any track
    std::uint64_t next_call_ = 1;                // CallId of the next parked sp_measure
    std::uint64_t ping_n_ = 0;                   // n of the latest ping round
};

// sp_status as the agent reads it. Pure. Lists every registered track that has sent its state, with
// reach from GuardrailEngine(config.loop.limits).reach(user, committed). The loop range becomes bar
// numbers, assuming one tempo and meter from the project start.
mcp::StatusResponse status_of(const HubConfig& config, const std::vector<TrackEntry>& tracks, const LoopModel& loop);

// sp_measure as the agent reads it. Pure. The baseline in Ready, the window's progress while measuring,
// and the masking_unverified_host warning beside a snapshot taken with masking off.
mcp::MeasureResponse measure_of(const LoopModel& loop, bool masking_verified);

// What the agent relays to the human when the loop waits for one: playback, a loop, or Continue. Pure.
// nullopt when the loop waits for nothing from the human.
std::optional<std::string> user_prompt(const LoopModel& loop);

} // namespace sp::hub
