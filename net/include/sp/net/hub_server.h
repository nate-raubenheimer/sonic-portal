// Runs a hub::Hub on one PollLoop thread: the hub thread. Track lines go to the hub, its wire messages
// go out on their connections, and the hub ticks after every turn. POST /mcp goes to the hub too. Any
// other path gets 404. tools/sp-hubd hosts the hub this way.
#pragma once
#include <atomic>
#include "sp/hub.h"
#include "sp/net/listener.h"
#include "sp/net/poll_loop.h"

namespace sp::net {

// The hub thread wakes at least this often. It is the cadence at which the hub will read the transport.
inline constexpr Millis kHubTurn{50};

// Every method except wake() runs on the hub thread. The references passed to the constructor must
// outlive the server. The hub only reads discovery. The owner publishes and withdraws the record.
class HubServer final : private Handler, private ports::TrackLink, private ports::McpLink {
public:
	// Takes the listener and serves it from the first turn.
	HubServer(Listener listener, hub::HubConfig config, const ports::TransportSource& transport, const ports::Clock& clock,
	          ports::TokenFile& token, ports::DiscoveryStore& discovery, ports::AuditLog& audit);

	int port() const noexcept { return port_; }
	// For reading on the hub thread, between turns.
	const hub::Hub& hub() const noexcept { return hub_; }

	// Waits for socket activity until the hub's next deadline, at most kHubTurn, runs the callbacks,
	// then ticks the hub.
	void turn();
	// Turns until `stop`. Every `cpu_log_every` it appends a hub_cpu line with this thread's CPU time
	// over that period, as a share of one core. Another thread sets `stop`, then calls wake() so the
	// current turn ends without waiting out kHubTurn.
	void run(const std::atomic<bool>& stop, Millis cpu_log_every = Millis{60000});
	// Makes the current or next turn return early. Safe from any thread.
	void wake() { loop_.wake(); }

private:
	void on_line(PollLoop& loop, ConnId c, std::string_view line) override;
	void on_http(PollLoop& loop, ConnId c, HttpRequest request) override;
	void on_closed(PollLoop& loop, ConnId c, CloseReason why) override;
	void send(ConnId to, const wire::Envelope<wire::ToTrack>& msg) override;
	void close(ConnId c) override;
	void respond(ConnId c, ports::McpReply reply) override;

	const ports::Clock& clock_;
	ports::AuditLog& audit_;
	int port_;
	hub::Hub hub_;
	PollLoop loop_;
};

} // namespace sp::net
