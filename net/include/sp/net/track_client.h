// The track side of the wire protocol (architecture section 4): finds a hub through discovery, connects,
// sends hello, reports track_state, answers pings, hands layer_set, agent_enable, window_arm and
// window_cancel to the track's AgentInbox, sends the window reports it has ready, and reconnects with
// backoff when the link ends.
// Runs on one thread, the track's net thread, and never on the audio thread.
#pragma once
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <variant>
#include "sp/discovery_rules.h"
#include "sp/net/listener.h"
#include "sp/net/poll_loop.h"
#include "sp/ports.h"
#include "sp/track_model.h"
#include "sp/wire.h"

namespace sp::net {

// The delay after the first failed attempt. It doubles per failure up to kBackoffMax, and jitter takes
// up to a quarter off each delay.
inline constexpr Millis kBackoffFirst{250};
inline constexpr Millis kBackoffMax{2000};
// The track declares the link dead after this much silence, the same span as the hub's
// HubConfig::link_timeout. Before a welcome, it bounds the wait.
inline constexpr Millis kLinkSilence{5000};
// How often a rejected track re-reads discovery to see whether it changed.
inline constexpr Millis kRejectedRecheck{2000};

// What the track window shows, and what the event log records on every change.
enum class LinkPhase : std::uint8_t {
	Searching,    // no hub to try yet, or waiting out the backoff after a failed attempt
	Connecting,   // hello sent, no welcome yet
	Registered,   // welcomed
	Rejected,     // refused. No retry until the discovery directory changes.
	PickHub,      // more than one hub fits, so the track window must ask the user
	NoToken,      // the token file cannot be read or created
};

// The link as the track window shows it. TrackClient logs a net_link line whenever it changes.
struct LinkStatus {
	LinkPhase phase = LinkPhase::Searching;
	std::string detail;                       // why: the reject message, the token error, or what it waits for
	std::optional<wire::RejectCode> reject;   // while Rejected
	std::optional<TrackId> track_id;          // while Registered
	int port = 0;                             // the hub's port while Connecting or Registered
	bool operator==(const LinkStatus&) const = default;
};

// The phase's name in the event log, such as pick_hub.
const char* to_string(LinkPhase p) noexcept;

struct TrackClientConfig {
	wire::Hello hello;                        // uid, pids, format and version. Token and resume are filled per attempt.
	int scan_first = kFirstPort;              // the ports scanned when discovery cannot be read
	int scan_last = kLastPort;
	std::uint64_t seed = 0;                   // the backoff jitter
};

// Every method except wake() runs on the track's net thread. The references passed to the constructor
// must outlive the client.
class TrackClient final : private Handler {
public:
	// `log` gets one JSON line per event: net_link (each status change), token_error and net_skipped.
	// `inbox` gets the hub's commands, and hub_link once per turn. While registered, each turn also sends
	// what window_reports() returns, so a thread with a report ready calls wake(). The first attempt
	// starts on the first turn.
	TrackClient(TrackClientConfig config, const ports::Clock& clock, ports::DiscoveryStore& discovery,
	            ports::TokenFile& token, AgentInbox& inbox, ports::AuditLog& log);

	// The latest state. It goes out after the welcome and again whenever it differs from what was sent.
	// The next hello's resume carries its layer_rev and open trial.
	void set_state(const wire::TrackState& state);
	// The uid and binding a loaded project saved. They go out in the next hello. A change while
	// connecting, connected or rejected closes the link and starts a new attempt at once.
	void set_identity(TrackUid uid, std::optional<SessionId> bound_session);
	// Waits for socket activity until the next deadline, at most `max_wait`, then acts on timers.
	// Never throws for a token or discovery failure: those become the status.
	void turn(Millis max_wait);
	// Makes the current or next turn return early. Safe from any thread.
	void wake() { loop_.wake(); }

	const LinkStatus& status() const noexcept { return status_; }
	// The session this track binds to: the one set_identity gave, or the one a binding welcome named.
	const std::optional<SessionId>& bound_session() const noexcept { return side_.bound_session; }

private:
	struct Idle { Millis due; };                                  // the next attempt starts at `due`
	struct Linking { ConnId conn; Millis heard; int port; bool scanning; };   // hello sent
	struct Linked { ConnId conn; Millis heard; };
	struct Parked { std::string discovery; Millis recheck; };     // rejected, waiting for discovery to change
	using State = std::variant<Idle, Linking, Linked, Parked>;

	void on_line(PollLoop& loop, ConnId c, std::string_view line) override;
	void on_http(PollLoop& loop, ConnId c, HttpRequest request) override;
	void on_closed(PollLoop& loop, ConnId c, CloseReason why) override;

	void tick(Millis now);
	Millis next_due() const;
	void attempt(Millis now);
	void connect(Millis now, int port, bool scanning);
	// The link or attempt ended: try the next scanned port, or wait out the backoff.
	void give_up(Millis now, std::string why);
	void back_off(Millis now, LinkPhase phase, std::string detail);
	void send(ConnId c, wire::ToHub msg, std::optional<Seq> re = std::nullopt);
	void send_state();
	void send_reports();                      // while registered, whatever window reports the inbox has
	std::string discovery_key();
	void show(LinkStatus next);
	std::optional<ConnId> conn() const;

	TrackClientConfig config_;
	const ports::Clock& clock_;
	ports::DiscoveryStore& discovery_;
	ports::TokenFile& token_;
	AgentInbox& inbox_;
	ports::AuditLog& log_;
	PollLoop loop_;

	State link_ = Idle{};
	LinkStatus status_;
	discovery::TrackSide side_;
	int failures_ = 0;                        // failed attempts since the last welcome, up to 3, for the backoff
	std::minstd_rand jitter_;
	std::uint64_t next_seq_ = 1;
	std::string token_error_;
	std::optional<wire::TrackState> state_;
	std::string state_line_, state_sent_;     // the state serialized with id 0: the latest, and the last sent
};

} // namespace sp::net
