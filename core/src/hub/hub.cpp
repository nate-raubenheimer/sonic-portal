// Implements Hub from sp/hub.h: hello admission, the registry, the link timeout and the measure window.
// mcp_router.cpp holds Hub::on_mcp and Hub::complete.
#include "sp/hub.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>
#include <variant>
#include <nlohmann/json.hpp>
#include "sp/analyzer.h"
#include "sp/discovery_rules.h"
#include "sp/wire_codec.h"

namespace sp::hub {
namespace {

using nlohmann::json;

template <class... F> struct overloaded : F... { using F::operator()...; };

template <class T> bool contains(const std::vector<T>& v, const T& x) { return std::find(v.begin(), v.end(), x) != v.end(); }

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

bool same(const LoopInfo& a, const LoopInfo& b) {
    const auto* ra = std::get_if<LoopRange>(&a);
    const auto* rb = std::get_if<LoopRange>(&b);
    return a.index() == b.index() && (!ra || (ra->start == rb->start && ra->end == rb->end));
}

bool same(const TransportView& a, const TransportView& b) {
    return a.playing == b.playing && a.non_realtime == b.non_realtime && a.tempo_bpm == b.tempo_bpm && a.ts_num == b.ts_num &&
           a.ts_den == b.ts_den && a.sample_rate == b.sample_rate && a.position == b.position && a.jump_epoch == b.jump_epoch &&
           same(a.loop, b.loop);
}

// Samples the playhead plays from `t` until it reaches the window's start. Inside a loop the start
// may lie behind the playhead, which then wraps once to reach it.
std::int64_t lead_in(const WindowSpec& spec, const TransportView& t) {
    const std::int64_t ahead = spec.start.v - t.position.v;
    const auto* loop = std::get_if<LoopRange>(&t.loop);
    if (ahead >= 0 || !loop) return std::max<std::int64_t>(ahead, 0);
    return ahead + (loop->end.v - loop->start.v);
}

} // namespace

Hub::Hub(HubConfig config, ports::TrackLink& link, ports::McpLink& mcp, const ports::TransportSource& transport,
         const ports::Clock& clock, ports::TokenFile& token, ports::DiscoveryStore& discovery, ports::AuditLog& audit)
    : config_(std::move(config)), link_(link), mcp_(mcp), transport_(transport), clock_(clock), token_(token),
      discovery_(discovery), audit_(audit), snapshots_(config_.masking_verified) {}

void Hub::on_line(ConnId c, std::string_view line) {
    const double cpu_at_line = clock_.thread_cpu_ms();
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
    } else if (auto* result = std::get_if<wire::WindowResult>(&env->body)) {
        on_result(*entry, std::move(*result), cpu_at_line);
    } else if (auto* abort = std::get_if<wire::WindowAbort>(&env->body)) {
        on_abort(*entry, *abort);
    }
}

void Hub::on_closed(ConnId c) {
    std::erase_if(hellos_, [&](const PendingHello& p) { return p.conn == c; });
    auto entry = std::find_if(tracks_.begin(), tracks_.end(), [&](const TrackEntry& t) { return t.conn == c; });
    if (entry != tracks_.end()) {
        lose(entry, "closed");
        return;
    }
    auto call = std::find_if(calls_.begin(), calls_.end(), [&](const ParkedMcp& p) { return p.conn == c; });
    if (call == calls_.end()) return;
    const CallId dropped = call->call;
    calls_.erase(call);
    write_audit(audit_, clock_.now(), tracks_.size(), {{"ev", "mcp_dropped"}, {"conn", c.v}, {"call", dropped.v}});
    dispatch(EvCallDropped{dropped});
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

    poll_transport();
    dispatch(EvTick{now});
    if (const auto p = progress(now)) dispatch(EvProgress{*p});
}

Millis Hub::next_due() const noexcept {
    Millis due = next_ping_;
    for (const TrackEntry& t : tracks_)
        if (t.unanswered_since) due = std::min(due, Millis{t.unanswered_since->v + config_.link_timeout.v});
    for (const ParkedCall& p : loop_.parked) due = std::min(due, p.deadline);
    return due;
}

// step() and then the effects it returns, in order, on this thread. No effect dispatches an event.
void Hub::dispatch(const Event& ev) {
    Transition t = step(std::move(loop_), ev, config_.loop);
    loop_ = std::move(t.next);
    for (const Effect& fx : t.effects) execute(fx);
}

// The trial effects come with sp_apply and sp_resolve, which this hub does not serve yet (P27, issue #37).
void Hub::execute(const Effect& fx) {
    std::visit(overloaded{
        [&](const FxArmWindow& a) { arm(a.spec); },
        [&](const FxCancelWindow& c) { cancel(c.id); },
        [&](const FxCompleteCall& c) { complete(c.call); },
        [&](const FxAudit& a) { write_audit(audit_, clock_.now(), tracks_.size(), {{"ev", "loop"}, {"line", a.line}}); },
        [&](const auto&) { write_audit(audit_, clock_.now(), tracks_.size(), {{"ev", "effect_skipped"}, {"effect", fx.index()}}); },
    }, fx);
}

// The master publishes the transport and the hub reads it here, so the loop sees a change within one turn.
void Hub::poll_transport() {
    const TransportView view = transport_.read();
    if (!same(view, loop_.transport)) dispatch(EvTransport{view});
}

// FxArmWindow: window_arm to every track that has reported its state and is not suspended. The first
// track whose role is master reports the master bus, and any later master track is left out. A track
// that never reports keeps the window open until its link ends or the loop cancels the window.
void Hub::arm(const WindowSpec& spec) {
    OpenWindow w{spec, clock_.now(), lead_in(spec, loop_.transport), {}, std::nullopt, {}, 0.0};
    std::vector<ArmedTrack> armed;
    for (const TrackEntry& t : tracks_) {
        if (!t.state || t.state->suspended) continue;
        const wire::TrackState& s = *t.state;
        if (s.info.role == Role::Master) {
            if (w.master) continue;
            w.master = t.hello.uid;
        } else {
            // A track with no stated role is a track in the snapshot, as masking already counts it.
            armed.push_back({t.hello.uid, TrackStamp{t.id, s.user_rev, s.agent.active()}, s.info.name,
                             s.info.role == Role::Group ? Role::Group : Role::Track, s.info.group});
        }
        w.expected.push_back(t.hello.uid);
        send(t.conn, wire::WindowArm{spec});
    }
    snapshots_.arm(spec, std::move(armed));
    write_audit(audit_, w.armed_at, tracks_.size(),
                {{"ev", "window_armed"}, {"window", spec.id.v}, {"start_sample", spec.start.v},
                 {"length_samples", spec.length_samples}, {"reporters", w.expected.size()}, {"master", w.master.has_value()}});
    window_ = std::move(w);
}

void Hub::cancel(WindowId id) {
    if (!window_ || window_->spec.id != id) return;
    snapshots_.cancel(id);
    for (const TrackEntry& t : tracks_)
        if (contains(window_->expected, t.hello.uid)) send(t.conn, wire::WindowCancel{id});
    window_.reset();
}

// The snapshot completes once the master and every armed track have reported. Hub thread time from the
// start of each result's line, parsing included, adds up to the window's ingest time.
void Hub::on_result(const TrackEntry& t, wire::WindowResult r, double cpu_at_line) {
    const Millis now = clock_.now();
    if (!window_ || r.window != window_->spec.id || !contains(window_->expected, t.hello.uid)) {
        write_audit(audit_, now, tracks_.size(), {{"ev", "skipped"}, {"conn", t.conn.v}, {"window_result", r.window.v}});
        return;
    }
    OpenWindow& w = *window_;
    const WindowId id = w.spec.id;
    if (!latencies_agree(w)) {
        write_audit(audit_, now, tracks_.size(), {{"ev", "window_aborted"}, {"window", id.v}, {"why", "latency_mismatch"}});
        dispatch(EvWindowAborted{id});
        return;
    }
    if (!contains(w.reported, t.hello.uid)) w.reported.push_back(t.hello.uid);
    auto snapshot = t.hello.uid == w.master ? snapshots_.report_master(id, r.metrics)
                                            : snapshots_.report({id, t.hello.uid, r.metrics, std::move(r.cells), r.silent});
    w.ingest_cpu_ms += clock_.thread_cpu_ms() - cpu_at_line;
    if (!snapshot) {
        dispatch(EvProgress{*progress(now)});
        return;
    }
    write_audit(audit_, now, tracks_.size(),
                {{"ev", "snapshot"}, {"snapshot", snapshot->id().v}, {"window", id.v}, {"reporters", w.expected.size()},
                 {"masking_alerts", snapshot->masking().size()}, {"ingest_cpu_ms", w.ingest_cpu_ms}});
    window_.reset();
    snapshot_at_ = now;
    dispatch(EvSnapshot{std::move(snapshot)});
}

// The transport is read first, so a track that stopped with the host leaves the loop waiting for
// playback instead of arming a window the host will not play.
void Hub::on_abort(const TrackEntry& t, const wire::WindowAbort& a) {
    if (!window_ || a.window != window_->spec.id || !contains(window_->expected, t.hello.uid)) return;
    const json msg = json::parse(wire::serialize(wire::Envelope<wire::ToHub>{Seq{0}, std::nullopt, a}));
    write_audit(audit_, clock_.now(), tracks_.size(),
                {{"ev", "window_aborted"}, {"window", a.window.v}, {"track", t.id.str()}, {"why", msg["reason"]}});
    poll_transport();
    dispatch(EvWindowAborted{a.window});
}

// Architecture section 11 at run time: frames line up only while every reporter's latency is within
// one hop of the others'. A track's actual start sample is not on the wire, so latency is what the hub
// can compare.
bool Hub::latencies_agree(const OpenWindow& w) const {
    std::optional<std::int32_t> lo, hi;
    for (const TrackEntry& t : tracks_) {
        if (!t.state || !contains(w.expected, t.hello.uid)) continue;
        const std::int32_t l = t.state->latency_samples;
        lo = std::min(lo.value_or(l), l);
        hi = std::max(hi.value_or(l), l);
    }
    return !lo || *hi - *lo <= w.spec.cell_hop;
}

// Samples heard so far, estimated from the wall clock since the arm, and the reporters heard from.
// needed is one window plus one band frame, as architecture section 6 times a measurement. The band
// frame is the tracks' Analyzer's at the window's rate, which grows with the rate, not spec.fft_n.
std::optional<MeasureProgress> Hub::progress(Millis now) const {
    if (!window_) return std::nullopt;
    const OpenWindow& w = *window_;
    const std::int64_t needed =
        w.spec.length_samples + static_cast<std::int64_t>(Analyzer::settle_samples(w.spec.sample_rate));
    const std::int64_t heard =
        std::llround(static_cast<double>(now.v - w.armed_at.v) * w.spec.sample_rate / 1000.0) - w.lead_in;
    return MeasureProgress{w.spec.id, std::clamp<std::int64_t>(heard, 0, needed), needed,
                           static_cast<std::int32_t>(w.reported.size()), static_cast<std::int32_t>(w.expected.size())};
}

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
    // Every TrackId is from_uid of its uid, which the loop relies on, so a second uid with the same
    // first 3 bytes cannot be given another id. Refusing it keeps each id naming one track.
    const TrackId id = TrackId::from_uid(h.uid);
    if (std::any_of(tracks_.begin(), tracks_.end(), [&](const TrackEntry& t) { return t.id == id; })) {
        refuse(p.conn, wire::RejectCode::TrackIdTaken,
               "Another track already has the id " + id.str() + ". Remove Sonic Portal from this track and add it again to get a new id.",
               p.id);
        return;
    }
    wire::Welcome welcome{*proto, config_.info, id, bound.has_value() || binds_here(h),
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

// The loop hears of the loss after the registry forgets the track, so a window it re-arms leaves the
// track out. Dispatching never adds or removes a registry entry, so the returned position stays valid.
std::vector<TrackEntry>::iterator Hub::lose(std::vector<TrackEntry>::iterator it, std::string_view why) {
    const TrackUid uid = it->hello.uid;
    json line{{"ev", "track_lost"}, {"conn", it->conn.v}, {"track", it->id.str()}, {"why", why}};
    const auto next = tracks_.erase(it) - tracks_.begin();
    write_audit(audit_, clock_.now(), tracks_.size(), std::move(line));
    dispatch(EvTrackLost{uid});
    return tracks_.begin() + next;
}

} // namespace sp::hub
