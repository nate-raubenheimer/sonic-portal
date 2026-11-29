#include "sp/hub.h"

#include <algorithm>
#include <exception>
#include <utility>
#include <variant>
#include <nlohmann/json.hpp>
#include "sp/discovery_rules.h"
#include "sp/wire_codec.h"

namespace sp::hub {
namespace {

using nlohmann::json;

// The highest major both sides speak, or nullopt when the ranges do not overlap.
std::optional<int> negotiate(wire::ProtoRange hub, wire::ProtoRange track) {
    const int top = std::min(hub.max, track.max);
    if (top < std::max(hub.min, track.min)) return std::nullopt;
    return top;
}

void write_audit(ports::AuditLog& log, Millis now, std::size_t tracks, json line) {
    line["t_ms"] = now.v;
    line["tracks"] = tracks;
    log.append(line.dump());
}

} // namespace

Hub::Hub(HubConfig config, ports::TrackLink& link, const ports::Clock& clock, ports::TokenFile& token,
         ports::DiscoveryStore& discovery, ports::AuditLog& audit)
    : config_(std::move(config)), link_(link), clock_(clock), token_(token), discovery_(discovery), audit_(audit) {}

void Hub::on_line(ConnId c, std::string_view line) {
    auto parsed = wire::parse_to_hub(line);
    auto entry = std::find_if(tracks_.begin(), tracks_.end(), [&](const TrackEntry& t) { return t.conn == c; });
    const bool waiting = std::any_of(hellos_.begin(), hellos_.end(), [&](const PendingHello& p) { return p.conn == c; });

    if (auto* unknown = std::get_if<wire::UnknownType>(&parsed)) {
        write_audit(audit_, clock_.now(), tracks_.size(), {{"ev", "skipped"}, {"conn", c.v}, {"type", unknown->type}});
        return;
    }
    if (entry == tracks_.end()) {
        if (waiting) return;   // nothing counts until the hello is answered
        auto* env = std::get_if<wire::Envelope<wire::ToHub>>(&parsed);
        if (auto* hello = env ? std::get_if<wire::Hello>(&env->body) : nullptr) {
            hellos_.push_back({c, env->id, *hello});
            return;
        }
        auto* bad = std::get_if<wire::Malformed>(&parsed);
        refuse(c, wire::RejectCode::Malformed, bad ? bad->why : "the first message must be hello");
        return;
    }

    entry->unanswered_since.reset();
    auto* env = std::get_if<wire::Envelope<wire::ToHub>>(&parsed);
    if (!env) {
        write_audit(audit_, clock_.now(), tracks_.size(),
                    {{"ev", "skipped"}, {"conn", c.v}, {"why", std::get<wire::Malformed>(parsed).why}});
        return;
    }
    if (auto* state = std::get_if<wire::TrackState>(&env->body)) {
        entry->state = *state;
        entry->state->info.uid = entry->hello.uid;
    } else if (auto* beat = std::get_if<wire::Heartbeat>(&env->body); beat && !beat->is_pong) {
        send(c, wire::Heartbeat{true, beat->n});
    }
}

void Hub::on_closed(ConnId c) {
    std::erase_if(hellos_, [&](const PendingHello& p) { return p.conn == c; });
    auto entry = std::find_if(tracks_.begin(), tracks_.end(), [&](const TrackEntry& t) { return t.conn == c; });
    if (entry != tracks_.end()) lose(entry, "closed");
}

void Hub::tick() {
    const Millis now = clock_.now();
    for (auto it = tracks_.begin(); it != tracks_.end();) {
        if (it->unanswered_since && now.v - it->unanswered_since->v >= config_.link_timeout.v) {
            link_.close(it->conn);
            it = lose(it, "silent");
        } else {
            ++it;
        }
    }
    if (now >= next_ping_) {
        ++ping_n_;
        for (TrackEntry& t : tracks_) {
            if (!t.unanswered_since) t.unanswered_since = now;
            send(t.conn, wire::Heartbeat{false, ping_n_});
        }
        next_ping_ = Millis{now.v + config_.heartbeat.v};
    }
    for (const PendingHello& p : std::exchange(hellos_, {})) answer(p);
}

Millis Hub::next_due() const noexcept {
    Millis due = next_ping_;
    for (const TrackEntry& t : tracks_)
        if (t.unanswered_since) due = std::min(due, Millis{t.unanswered_since->v + config_.link_timeout.v});
    return due;
}

std::vector<Event> Hub::take_events() { return std::exchange(events_, {}); }

// Reads the token file on every check, so a rotated token takes effect at once. An unreadable or empty
// file refuses everyone. Looks at every byte whatever the first difference, so the time taken does not
// leak the token.
bool Hub::token_matches(std::string_view presented) {
    std::string token;
    try {
        token = token_.read_or_create();
    } catch (const std::exception& e) {
        write_audit(audit_, clock_.now(), tracks_.size(), {{"ev", "token_unreadable"}, {"why", e.what()}});
    }
    if (token.empty() || presented.size() != token.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < token.size(); ++i) diff |= static_cast<unsigned char>(presented[i] ^ token[i]);
    return diff == 0;
}

// Token, then protocol, then session, then the registry. A refused hello learns nothing past the
// first check it fails.
void Hub::answer(const PendingHello& p) {
    const wire::Hello& h = p.hello;
    if (!token_matches(h.token)) {
        refuse(p.conn, wire::RejectCode::BadToken, "The token does not match this install's token file.", p.id);
        return;
    }
    const std::optional<int> proto = negotiate(config_.proto, h.proto);
    if (!proto) {
        refuse(p.conn, wire::RejectCode::ProtoUnsupported,
               "This hub speaks protocol " + std::to_string(config_.proto.min) + " to " + std::to_string(config_.proto.max) + ".",
               p.id);
        return;
    }
    const std::optional<SessionId>& bound = h.resume.bound_session;
    if (bound && *bound != config_.info.session && config_.forked_from != *bound) {
        refuse(p.conn, wire::RejectCode::SessionMismatch,
               "Track is bound to another project. Pick this project in the track window to rebind.", p.id);
        return;
    }
    if (std::any_of(tracks_.begin(), tracks_.end(), [&](const TrackEntry& t) { return t.hello.uid == h.uid; })) {
        refuse(p.conn, wire::RejectCode::DuplicateTrack,
               "A track with this uid is already connected. The project appears to be open twice.", p.id);
        return;
    }
    wire::Welcome welcome{*proto, config_.info, TrackId::from_uid(h.uid), bound.has_value() || binds_here(h),
                          config_.heartbeat.v};
    tracks_.push_back({p.conn, welcome.track_id, h, std::nullopt, std::nullopt});
    send(p.conn, std::move(welcome), p.id);
}

// Rules 2 to 4 for an unbound track: it binds only when choose_hub picks this hub. Otherwise the
// track window asks the user, as it does when the discovery directory cannot be read.
bool Hub::binds_here(const wire::Hello& h) {
    try {
        const discovery::HubChoice choice = discovery::choose_hub(discovery_.list_live(), {std::nullopt, h.pid, h.parent_pid});
        const auto* bind = std::get_if<discovery::Bind>(&choice);
        return bind && bind->hub.instance == config_.instance;
    } catch (const std::exception&) {
        return false;
    }
}

void Hub::send(ConnId c, wire::ToTrack msg, std::optional<Seq> re) {
    const wire::Envelope<wire::ToTrack> env{Seq{next_seq_++}, re, std::move(msg)};
    if (!std::holds_alternative<wire::Heartbeat>(env.body))
        write_audit(audit_, clock_.now(), tracks_.size(), {{"ev", "sent"}, {"conn", c.v}, {"msg", json::parse(wire::serialize(env))}});
    link_.send(c, env);
}

void Hub::refuse(ConnId c, wire::RejectCode code, std::string message, std::optional<Seq> re) {
    send(c, wire::Reject{code, std::move(message)}, re);
    link_.close(c);
}

std::vector<TrackEntry>::iterator Hub::lose(std::vector<TrackEntry>::iterator it, std::string_view why) {
    events_.push_back(EvTrackLost{it->hello.uid});
    json line{{"ev", "track_lost"}, {"conn", it->conn.v}, {"track", it->id.str()}, {"why", why}};
    auto next = tracks_.erase(it);
    write_audit(audit_, clock_.now(), tracks_.size(), std::move(line));
    return next;
}

} // namespace sp::hub
