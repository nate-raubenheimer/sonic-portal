// In-memory ports and a Hub with registered tracks, for the MCP tests: mcp_router_test.cpp,
// status_test.cpp and measure_test.cpp.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "sp/hub.h"
#include "sp/wire_codec.h"

namespace sp::test {

inline const std::string kToken(64, 'b');

struct NullLink : ports::TrackLink {
    void send(ConnId, const wire::Envelope<wire::ToTrack>&) override {}
    void close(ConnId) override {}
};
// Time never moves, so no link times out.
struct StillClock : ports::Clock {
    Millis now() const override { return Millis{1000}; }
};
// Every reply the hub sent, by connection.
struct Replies : ports::McpLink {
    std::map<std::uint64_t, ports::McpReply> by_conn;
    void respond(ConnId c, ports::McpReply reply) override { by_conn[c.v] = std::move(reply); }
};
struct StoppedTransport : ports::TransportSource {
    TransportView read() const override { return {}; }
};
struct FixedToken : ports::TokenFile {
    std::string token = kToken;
    std::string read_or_create() override { return token; }
};
struct NoDiscovery : ports::DiscoveryStore {
    void publish(const ports::HubRecord&) override {}
    void withdraw(const std::string&) override {}
    std::vector<ports::HubRecord> list_live() override { return {}; }
};
struct Lines : ports::AuditLog {
    std::vector<std::string> lines;
    void append(const std::string& line) override { lines.push_back(line); }
    nlohmann::json last() const { return nlohmann::json::parse(lines.back()); }
};

inline hub::HubConfig hub_config() {
    hub::HubConfig c;
    c.info.session.u.bytes.fill(0x5c);
    c.info.label = "Chorus pass";
    c.info.version = "0.1.0";
    c.instance = "100-ma1";
    return c;
}

inline wire::TrackState track_state(std::string name) {
    wire::TrackState s;
    s.info.name = std::move(name);
    s.info.role = Role::Track;
    s.user.level = *LevelDb::make(-3.0);
    return s;
}

struct HubRig {
    NullLink link;
    Replies replies;
    StoppedTransport transport;
    StillClock clock;
    FixedToken token;
    NoDiscovery discovery;
    Lines audit;
    hub::Hub hub{hub_config(), link, replies, transport, clock, token, discovery, audit};
    std::uint64_t next_conn = 1000;   // MCP connections, apart from the tracks' own

    // Welcomes a track on connection `conn` and, when `state` is set, sends its track_state. Every uid
    // byte is the low byte of conn, so conns below 256 give distinct uids and distinct TrackIds.
    void add_track(std::uint64_t conn, const std::optional<wire::TrackState>& state) {
        wire::Hello h;
        h.token = kToken;
        h.uid.u.bytes.fill(static_cast<std::uint8_t>(conn));
        h.resume.bound_session = hub_config().info.session;
        hub.on_line(ConnId{conn}, wire::serialize(wire::Envelope<wire::ToHub>{Seq{1}, std::nullopt, h}));
        hub.tick();
        if (state) hub.on_line(ConnId{conn}, wire::serialize(wire::Envelope<wire::ToHub>{Seq{2}, std::nullopt, *state}));
    }

    // Each POST on a connection of its own, as the HTTP transport hands them over. Every request here is
    // answered at once.
    ports::McpReply post(const std::string& body, std::optional<std::string_view> bearer = kToken,
                         std::optional<std::string_view> version = std::nullopt) {
        const ConnId c{next_conn++};
        hub.on_mcp(c, {bearer, version, body});
        return replies.by_conn.at(c.v);
    }
    // POSTs a request with id 1 and returns the parsed JSON-RPC response.
    nlohmann::json call(const std::string& method, const nlohmann::json& params = nlohmann::json::object()) {
        ports::McpReply r = post(nlohmann::json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}}.dump());
        return nlohmann::json::parse(r.body);
    }
};

} // namespace sp::test
