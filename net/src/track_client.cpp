// TrackClient: the link state machine (Idle, Linking, Linked, Parked) and the wire messages it sends and
// handles.
#include "sp/net/track_client.h"
#include <algorithm>
#include <exception>
#include <utility>
#include <nlohmann/json.hpp>
#include "sp/wire_codec.h"

namespace sp::net {
namespace {

using nlohmann::json;

const char* code_name(wire::RejectCode c) {
	switch (c) {
		case wire::RejectCode::ProtoUnsupported: return "proto_unsupported";
		case wire::RejectCode::BadToken: return "bad_token";
		case wire::RejectCode::SessionMismatch: return "session_mismatch";
		case wire::RejectCode::DuplicateTrack: return "duplicate_track";
		case wire::RejectCode::HubShuttingDown: return "hub_shutting_down";
		case wire::RejectCode::Malformed: return "malformed";
		case wire::RejectCode::TrackIdTaken: return "track_id_taken";
	}
	return "unknown";
}

const char* close_name(CloseReason r) {
	switch (r) {
		case CloseReason::PeerClosed: return "the hub closed the connection";
		case CloseReason::LineTooLong: return "the hub sent a line over 4 MiB";
		case CloseReason::SendBacklog: return "the hub stopped reading";
		case CloseReason::ConnectFailed: return "no hub on that port";
	}
	return "closed";
}

// A token error names a path, which need not be UTF-8, so bad bytes are replaced rather than thrown on.
void emit(ports::AuditLog& log, const json& line) { log.append(line.dump(-1, ' ', false, json::error_handler_t::replace)); }

template <class... F> struct Overloaded : F... { using F::operator()...; };
template <class... F> Overloaded(F...) -> Overloaded<F...>;

} // namespace

const char* to_string(LinkPhase p) noexcept {
	switch (p) {
		case LinkPhase::Searching: return "searching";
		case LinkPhase::Connecting: return "connecting";
		case LinkPhase::Registered: return "registered";
		case LinkPhase::Rejected: return "rejected";
		case LinkPhase::PickHub: return "pick_hub";
		case LinkPhase::NoToken: return "no_token";
	}
	return "unknown";
}

TrackClient::TrackClient(TrackClientConfig config, const ports::Clock& clock, ports::DiscoveryStore& discovery,
                         ports::TokenFile& token, AgentInbox& inbox, ports::AuditLog& log)
    : config_(std::move(config)), clock_(clock), discovery_(discovery), token_(token), inbox_(inbox), log_(log), loop_(*this),
      link_(Idle{clock.now()}), jitter_(static_cast<std::minstd_rand::result_type>(config_.seed)) {
	side_.pid = config_.hello.pid;
	side_.parent_pid = config_.hello.parent_pid;
}

void TrackClient::set_state(const wire::TrackState& state) {
	std::string line = wire::serialize(wire::Envelope<wire::ToHub>{Seq{0}, std::nullopt, state});
	if (line == state_line_) return;
	state_ = state;
	state_line_ = std::move(line);
	send_state();
}

void TrackClient::set_identity(TrackUid uid, std::optional<SessionId> bound_session) {
	if (uid == config_.hello.uid && bound_session == side_.bound_session) return;
	config_.hello.uid = uid;
	side_.bound_session = bound_session;
	side_.duplicate = false;
	if (std::holds_alternative<Idle>(link_)) return;
	if (auto c = conn()) loop_.close(*c);
	failures_ = 0;
	link_ = Idle{clock_.now()};
	show({LinkPhase::Searching, "The track loaded a project.", std::nullopt, std::nullopt, 0});
}

void TrackClient::turn(Millis max_wait) {
	const std::int64_t wait = std::clamp<std::int64_t>(next_due().v - clock_.now().v, 0, max_wait.v);
	loop_.run_once(Millis{wait});
	const Millis now = clock_.now();
	tick(now);
	inbox_.hub_link(status_.phase == LinkPhase::Registered, now);
	send_reports();
}

void TrackClient::tick(Millis now) {
	if (auto* idle = std::get_if<Idle>(&link_)) {
		if (now >= idle->due) attempt(now);
	} else if (auto* parked = std::get_if<Parked>(&link_)) {
		if (now < parked->recheck) return;
		std::string key = discovery_key();
		if (key == parked->discovery) {
			parked->recheck = Millis{now.v + kRejectedRecheck.v};
			return;
		}
		failures_ = 0;
		attempt(now);
	} else if (now >= next_due()) {
		give_up(now, "the hub went silent");
	}
}

Millis TrackClient::next_due() const {
	return std::visit(Overloaded{[](const Idle& s) { return s.due; },
	                             [](const Linking& s) { return Millis{s.heard.v + kLinkSilence.v}; },
	                             [](const Linked& s) { return Millis{s.heard.v + kLinkSilence.v}; },
	                             [](const Parked& s) { return s.recheck; }},
	                  link_);
}

std::optional<ConnId> TrackClient::conn() const {
	if (auto* s = std::get_if<Linking>(&link_)) return s->conn;
	if (auto* s = std::get_if<Linked>(&link_)) return s->conn;
	return std::nullopt;
}

// Token, then discovery, then the binding rules. The token is read on every attempt, so a token file
// that was fixed or replaced is picked up.
void TrackClient::attempt(Millis now) {
	try {
		config_.hello.token = token_.read_or_create();
	} catch (const std::exception& e) {
		if (token_error_ != e.what()) {
			token_error_ = e.what();
			emit(log_, {{"ev", "token_error"}, {"why", token_error_}});
		}
		back_off(now, LinkPhase::NoToken, "The token file cannot be read: " + token_error_);
		return;
	}
	token_error_.clear();

	std::vector<ports::HubRecord> live;
	try {
		live = discovery_.list_live();
	} catch (const std::exception&) {
		connect(now, config_.scan_first, true);
		return;
	}
	const discovery::HubChoice choice = discovery::choose_hub(live, side_);
	if (auto* bind = std::get_if<discovery::Bind>(&choice); bind && bind->hub.listening) {
		connect(now, bind->hub.listening->port, false);
	} else if (auto* pick = std::get_if<discovery::Pick>(&choice)) {
		back_off(now, LinkPhase::PickHub, std::to_string(pick->hubs.size()) + " projects are open. Pick one in the track window.");
	} else {
		back_off(now, LinkPhase::Searching, side_.bound_session ? "Waiting for this track's project." : "No project is open.");
	}
}

void TrackClient::connect(Millis now, int port, bool scanning) {
	wire::Hello hello = config_.hello;
	hello.resume.bound_session = side_.bound_session;
	if (state_) {
		hello.resume.layer_rev = state_->layer_rev;
		if (state_->agent.trial) hello.resume.trial = state_->agent.trial->id;
	}
	const ConnId c = loop_.connect(port);
	link_ = Linking{c, now, port, scanning};
	send(c, std::move(hello));
	show({LinkPhase::Connecting, {}, std::nullopt, std::nullopt, port});
}

void TrackClient::give_up(Millis now, std::string why) {
	if (auto c = conn()) loop_.close(*c);
	if (auto* linking = std::get_if<Linking>(&link_); linking && linking->scanning && linking->port < config_.scan_last) {
		connect(now, linking->port + 1, true);
		return;
	}
	back_off(now, LinkPhase::Searching, std::move(why));
}

// 250 ms doubling to 2 s, each delay shortened by up to a quarter so tracks that lost one hub together
// do not retry in lockstep.
void TrackClient::back_off(Millis now, LinkPhase phase, std::string detail) {
	const std::int64_t full = std::min(kBackoffFirst.v << failures_, kBackoffMax.v);
	failures_ = std::min(failures_ + 1, 3);
	const std::int64_t delay = full - std::uniform_int_distribution<std::int64_t>(0, full / 4)(jitter_);
	link_ = Idle{Millis{now.v + delay}};
	show({phase, std::move(detail), std::nullopt, std::nullopt, 0});
}

void TrackClient::on_line(PollLoop&, ConnId c, std::string_view line) {
	if (conn() != c) return;
	const Millis now = clock_.now();
	if (auto* s = std::get_if<Linking>(&link_)) s->heard = now;
	if (auto* s = std::get_if<Linked>(&link_)) s->heard = now;

	auto parsed = wire::parse_to_track(line);
	if (auto* unknown = std::get_if<wire::UnknownType>(&parsed)) {
		emit(log_, {{"ev", "net_skipped"}, {"type", unknown->type}});
		return;
	}
	if (auto* bad = std::get_if<wire::Malformed>(&parsed)) {
		emit(log_, {{"ev", "net_skipped"}, {"why", bad->why}});
		return;
	}
	auto& envelope = std::get<wire::Envelope<wire::ToTrack>>(parsed);
	auto& body = envelope.body;
	if (auto* welcome = std::get_if<wire::Welcome>(&body)) {
		link_ = Linked{c, now};
		failures_ = 0;
		// A welcome that binds sets the session this track reconnects to, which the plugin saves.
		if (welcome->bind_to_hub) side_.bound_session = welcome->hub.session;
		show({LinkPhase::Registered, welcome->hub.label, std::nullopt, welcome->track_id, status_.port});
		state_sent_.clear();
		send_state();
	} else if (auto* reject = std::get_if<wire::Reject>(&body)) {
		loop_.close(c);
		if (reject->code == wire::RejectCode::DuplicateTrack) side_.duplicate = true;
		link_ = Parked{discovery_key(), Millis{now.v + kRejectedRecheck.v}};
		show({LinkPhase::Rejected, reject->message, reject->code, std::nullopt, 0});
	} else if (auto* beat = std::get_if<wire::Heartbeat>(&body); beat && !beat->is_pong) {
		send(c, wire::Heartbeat{true, beat->n});
	} else if (auto* set = std::get_if<wire::LayerSet>(&body)) {
		send(c, inbox_.layer_set(*set), envelope.id);
	} else if (auto* enable = std::get_if<wire::AgentEnable>(&body)) {
		inbox_.agent_enable(enable->enabled);
	} else if (auto* arm = std::get_if<wire::WindowArm>(&body)) {
		inbox_.window_arm(arm->spec);
	} else if (auto* cancel = std::get_if<wire::WindowCancel>(&body)) {
		inbox_.window_cancel(cancel->window);
	} else if (auto* bye = std::get_if<wire::Bye>(&body)) {
		give_up(now, "The hub said goodbye: " + bye->why);
	}
}

void TrackClient::send_reports() {
	auto* linked = std::get_if<Linked>(&link_);
	if (!linked) return;
	for (WindowReport& report : inbox_.window_reports())
		std::visit([&](auto& r) { send(linked->conn, std::move(r)); }, report);
}

// The client never listens, so no request can arrive. Handler requires the override.
void TrackClient::on_http(PollLoop& loop, ConnId c, HttpRequest) { loop.close(c); }

void TrackClient::on_closed(PollLoop&, ConnId c, CloseReason why) {
	if (conn() == c) give_up(clock_.now(), close_name(why));
}

void TrackClient::send(ConnId c, wire::ToHub msg, std::optional<Seq> re) {
	loop_.send_line(c, wire::serialize(wire::Envelope<wire::ToHub>{Seq{next_seq_++}, re, std::move(msg)}));
}

void TrackClient::send_state() {
	auto* linked = std::get_if<Linked>(&link_);
	if (!linked || !state_ || state_line_ == state_sent_) return;
	send(linked->conn, *state_);
	state_sent_ = state_line_;
}

// The live records as one string, so a rejected track can tell when discovery changed.
std::string TrackClient::discovery_key() {
	try {
		std::string key;
		for (const ports::HubRecord& r : discovery_.list_live())
			key += r.instance + ":" + std::to_string(r.listening ? r.listening->port : 0) + ";";
		return key;
	} catch (const std::exception&) {
		return "unreadable";
	}
}

void TrackClient::show(LinkStatus next) {
	if (next == status_) return;
	status_ = std::move(next);
	json line{{"ev", "net_link"}, {"phase", to_string(status_.phase)}, {"detail", status_.detail}};
	if (status_.port) line["port"] = status_.port;
	if (status_.track_id) line["track_id"] = status_.track_id->str();
	if (status_.reject) line["code"] = code_name(*status_.reject);
	emit(log_, line);
}

} // namespace sp::net
