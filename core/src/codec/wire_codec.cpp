// Implements parse_to_hub, parse_to_track and serialize from sp/wire_codec.h. Added by P10 (issue #20).
#include "sp/wire_codec.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <utility>
#include <nlohmann/json.hpp>
#include "json_fields.h"

namespace sp::wire {
namespace {

using namespace sp::codec;

static_assert(std::endian::native == std::endian::little, "cells travel as float32 little endian");

// Wire names, indexed by each enum's underlying value. The order must match the enum declarations.
constexpr std::array<std::string_view, 3> kHostFamily{"vst3", "au", "clap"};
constexpr std::array<std::string_view, 3> kInfoSource{"none", "host", "user"};
constexpr std::array<std::string_view, 4> kLayerOp{"trial", "commit", "rollback", "restore"};
constexpr std::array<std::string_view, 6> kAbortReason{"transport_stopped", "transport_jumped", "host_suspended",
                                                       "overrun", "sample_rate_changed", "missed"};
constexpr std::array<std::string_view, 7> kRejectCode{"proto_unsupported", "bad_token", "session_mismatch",
                                                      "duplicate_track", "hub_shutting_down", "malformed",
                                                      "track_id_taken"};

constexpr std::size_t kCellBytes = sizeof(float) * kCells;

CellMatrix cells(const json& o) {
    const auto frames = integer<std::size_t>(o, "frames", 0);
    const auto bytes = base64_decode(string(o, "cells_f32le_b64"));
    if (!bytes) bad("cells_f32le_b64 is not base64");
    if (bytes->size() % kCellBytes != 0 || bytes->size() / kCellBytes != frames) bad("cells do not match frames");
    std::vector<float> data(bytes->size() / sizeof(float));
    std::memcpy(data.data(), bytes->data(), bytes->size());
    // Negated so that NaN, which fails every comparison, is refused too.
    for (float x : data)
        if (!(x >= 0.0f && x <= std::numeric_limits<float>::max())) bad("cell power is negative or not finite");
    return *CellMatrix::make(frames, std::move(data));
}

// ---- messages: each has a reader and a writer that returns its `t` ---------------------------

Hello read_hello(const json& j) {
    Hello m;
    const json& proto = object(j, "proto");
    m.proto = {integer<int>(proto, "min", 1), integer<int>(proto, "max", 1)};
    m.token = string(j, "token");
    if (m.token.size() != 64 || m.token.find_first_not_of("0123456789abcdef") != std::string::npos) bad("token is not 64 hex");
    m.uid = {uuid(field(j, "uid"), "uid")};
    m.pid = u32(j, "pid");
    m.parent_pid = u32(j, "parent_pid");
    m.format = enumerated<HostFamily>(j, "format", kHostFamily);
    m.plugin_version = string(j, "plugin_version");
    const json& r = object(j, "resume");
    if (const json& s = field(r, "bound_session"); !s.is_null()) m.resume.bound_session = SessionId{uuid(s, "bound_session")};
    m.resume.layer_rev = u32(r, "layer_rev");
    if (const json& t = field(r, "trial"); !t.is_null()) m.resume.trial = TrialId{integer_value<std::uint64_t>(t, "trial")};
    return m;
}

const char* write(json& j, const Hello& m) {
    j["proto"] = {{"min", m.proto.min}, {"max", m.proto.max}};
    j["token"] = m.token;
    j["uid"] = uuid_str(m.uid.u);
    j["pid"] = m.pid;
    j["parent_pid"] = m.parent_pid;
    j["format"] = name(m.format, kHostFamily);
    j["plugin_version"] = m.plugin_version;
    j["resume"] = {{"bound_session", m.resume.bound_session ? json(uuid_str(m.resume.bound_session->u)) : json(nullptr)},
                   {"layer_rev", m.resume.layer_rev},
                   {"trial", m.resume.trial ? json(m.resume.trial->v) : json(nullptr)}};
    return "hello";
}

TrackState read_track_state(const json& j) {
    TrackState m;
    const json& info = object(j, "info");
    m.info.name = string(info, "name");
    m.info.name_source = enumerated<InfoSource>(info, "name_source", kInfoSource);
    m.info.role = enumerated<Role>(info, "role", kRole);
    m.info.role_source = enumerated<InfoSource>(info, "role_source", kInfoSource);
    m.info.group = string(info, "group");
    if (info.contains("colour_argb")) m.info.colour_argb = u32(info, "colour_argb");
    m.user = user_params(object(j, "user"));
    const json& agent = object(j, "agent");
    m.agent.committed = agent_layer(object(agent, "committed"));
    if (const json& t = field(agent, "trial"); !t.is_null()) {
        if (!t.is_object()) bad("trial is not an object");
        m.agent.trial = TrialLayer{{u64(t, "trial_id")}, agent_layer(field(t, "layer"))};
    }
    m.agent.enabled = boolean(agent, "enabled");
    m.layer_rev = u32(j, "layer_rev");
    m.user_rev = u32(j, "user_rev");
    m.sample_rate = number(j, "sample_rate");
    m.latency_samples = integer<std::int32_t>(j, "latency_samples", 0);
    m.suspended = boolean(j, "suspended");
    // Issue #64 added bypass to track_state as an optional field. An absent one reads as false, so a
    // track built before it still parses.
    m.user.bypass =j.contains("bypass") && boolean(j, "bypass");
    return m;
}

const char* write(json& j, const TrackState& m) {
    json info = {{"name", m.info.name},
                 {"name_source", name(m.info.name_source, kInfoSource)},
                 {"role", name(m.info.role, kRole)},
                 {"role_source", name(m.info.role_source, kInfoSource)},
                 {"group", m.info.group}};
    if (m.info.colour_argb) info["colour_argb"] = *m.info.colour_argb;
    j["info"] = std::move(info);
    j["user"] = user_params_json(m.user);
    j["agent"] = {{"committed", agent_layer_json(m.agent.committed)},
                  {"trial", m.agent.trial ? json{{"trial_id", m.agent.trial->id.v}, {"layer", agent_layer_json(m.agent.trial->layer)}}
                                          : json(nullptr)},
                  {"enabled", m.agent.enabled}};
    j["layer_rev"] = m.layer_rev;
    j["user_rev"] = m.user_rev;
    j["sample_rate"] = m.sample_rate;
    j["latency_samples"] = m.latency_samples;
    j["suspended"] = m.suspended;
    j["bypass"] = m.user.bypass;
    return "track_state";
}

LayerAck read_layer_ack(const json& j) {
    LayerAck m;
    m.trial = {u64(j, "trial")};
    m.op = enumerated<LayerOp>(j, "op", kLayerOp);
    m.ok = boolean(j, "ok");
    if (j.contains("error")) m.error = string(j, "error");
    m.layer_rev = u32(j, "layer_rev");
    return m;
}

const char* write(json& j, const LayerAck& m) {
    j["trial"] = m.trial.v;
    j["op"] = name(m.op, kLayerOp);
    j["ok"] = m.ok;
    if (m.error) j["error"] = *m.error;
    j["layer_rev"] = m.layer_rev;
    return "layer_ack";
}

WindowResult read_window_result(const json& j) {
    return {{u64(j, "window")}, metrics(object(j, "metrics")), cells(j), boolean(j, "silent")};
}

const char* write(json& j, const WindowResult& m) {
    j["window"] = m.window.v;
    j["metrics"] = metrics_json(m.metrics);
    j["frames"] = m.cells.frames();
    j["cells_f32le_b64"] = base64_encode(std::as_bytes(std::span(m.cells.data())));
    j["silent"] = m.silent;
    return "window_result";
}

WindowAbort read_window_abort(const json& j) {
    return {{u64(j, "window")}, enumerated<AbortReason>(j, "reason", kAbortReason)};
}

const char* write(json& j, const WindowAbort& m) {
    j["window"] = m.window.v;
    j["reason"] = name(m.reason, kAbortReason);
    return "window_abort";
}

Heartbeat read_ping(const json& j) { return {false, u64(j, "n")}; }
Heartbeat read_pong(const json& j) { return {true, u64(j, "n")}; }

const char* write(json& j, const Heartbeat& m) {
    j["n"] = m.n;
    return m.is_pong ? "pong" : "ping";
}

Welcome read_welcome(const json& j) {
    const auto track_id = TrackId::parse(string(j, "track_id"));
    if (!track_id) bad("track_id is not trk_ and 6 hex");
    const json& hub = object(j, "hub");
    return {integer<int>(j, "proto", 1),
            {SessionId{uuid(field(hub, "session"), "session")}, string(hub, "label"), u32(hub, "pid"), string(hub, "version")},
            *track_id,
            boolean(j, "bind_to_hub"),
            integer<std::int64_t>(j, "heartbeat_ms", 100)};
}

const char* write(json& j, const Welcome& m) {
    j["proto"] = m.proto;
    j["hub"] = {{"session", uuid_str(m.hub.session.u)}, {"label", m.hub.label}, {"pid", m.hub.pid}, {"version", m.hub.version}};
    j["track_id"] = m.track_id.str();
    j["bind_to_hub"] = m.bind_to_hub;
    j["heartbeat_ms"] = m.heartbeat_ms;
    return "welcome";
}

Reject read_reject(const json& j) { return {enumerated<RejectCode>(j, "code", kRejectCode), string(j, "message")}; }

const char* write(json& j, const Reject& m) {
    j["code"] = name(m.code, kRejectCode);
    j["message"] = m.message;
    return "reject";
}

// Trial and Restore carry the whole layer. Commit and Rollback do not, and a layer sent with them is ignored.
bool carries_layer(LayerOp op) { return op == LayerOp::Trial || op == LayerOp::Restore; }

LayerSet read_layer_set(const json& j) {
    LayerSet m;
    m.trial = {u64(j, "trial")};
    m.op = enumerated<LayerOp>(j, "op", kLayerOp);
    if (carries_layer(m.op)) m.layer = agent_layer(field(j, "layer"));
    m.ramp_ms = integer<std::int64_t>(j, "ramp_ms", 0, 2000);
    m.layer_rev = u32(j, "layer_rev");
    return m;
}

const char* write(json& j, const LayerSet& m) {
    j["trial"] = m.trial.v;
    j["op"] = name(m.op, kLayerOp);
    if (carries_layer(m.op)) j["layer"] = agent_layer_json(m.layer);
    j["ramp_ms"] = m.ramp_ms;
    j["layer_rev"] = m.layer_rev;
    return "layer_set";
}

WindowArm read_window_arm(const json& j) {
    WindowSpec s;
    s.id = {u64(j, "window")};
    s.start = {integer<std::int64_t>(j, "start_sample", 0)};
    s.length_samples = integer<std::int64_t>(j, "length_samples", 1);
    s.loops = integer<std::int32_t>(j, "loops", 1);
    s.sample_rate = number(j, "sample_rate");
    s.fft_n = integer<std::int32_t>(j, "fft_n");
    s.cell_n = integer<std::int32_t>(j, "cell_n");
    s.cell_hop = integer<std::int32_t>(j, "cell_hop");
    return {s};
}

const char* write(json& j, const WindowArm& m) {
    j["window"] = m.spec.id.v;
    j["start_sample"] = m.spec.start.v;
    j["length_samples"] = m.spec.length_samples;
    j["loops"] = m.spec.loops;
    j["sample_rate"] = m.spec.sample_rate;
    j["fft_n"] = m.spec.fft_n;
    j["cell_n"] = m.spec.cell_n;
    j["cell_hop"] = m.spec.cell_hop;
    return "window_arm";
}

WindowCancel read_window_cancel(const json& j) { return {{u64(j, "window")}}; }

const char* write(json& j, const WindowCancel& m) {
    j["window"] = m.window.v;
    return "window_cancel";
}

AgentEnable read_agent_enable(const json& j) { return {boolean(j, "enabled")}; }

const char* write(json& j, const AgentEnable& m) {
    j["enabled"] = m.enabled;
    return "agent_enable";
}

Bye read_bye(const json& j) { return {string(j, "why")}; }

const char* write(json& j, const Bye& m) {
    j["why"] = m.why;
    return "bye";
}

// ---- dispatch --------------------------------------------------------------------------------

template <class Variant>
struct Reader {
    std::string_view t;
    Variant (*read)(const json&);
};

// Wraps a reader that returns one message type so it returns the direction's variant, which lets one
// table hold every reader. ping and pong share Heartbeat, so each direction has one more entry than
// its variant has types.
template <class Variant, class Msg, Msg (*Read)(const json&)>
Variant as(const json& j) { return Read(j); }

constexpr std::array<Reader<ToHub>, 7> kToHub{{
    {"hello", as<ToHub, Hello, read_hello>},
    {"track_state", as<ToHub, TrackState, read_track_state>},
    {"layer_ack", as<ToHub, LayerAck, read_layer_ack>},
    {"window_result", as<ToHub, WindowResult, read_window_result>},
    {"window_abort", as<ToHub, WindowAbort, read_window_abort>},
    {"ping", as<ToHub, Heartbeat, read_ping>},
    {"pong", as<ToHub, Heartbeat, read_pong>},
}};

constexpr std::array<Reader<ToTrack>, 9> kToTrack{{
    {"welcome", as<ToTrack, Welcome, read_welcome>},
    {"reject", as<ToTrack, Reject, read_reject>},
    {"layer_set", as<ToTrack, LayerSet, read_layer_set>},
    {"window_arm", as<ToTrack, WindowArm, read_window_arm>},
    {"window_cancel", as<ToTrack, WindowCancel, read_window_cancel>},
    {"agent_enable", as<ToTrack, AgentEnable, read_agent_enable>},
    {"bye", as<ToTrack, Bye, read_bye>},
    {"ping", as<ToTrack, Heartbeat, read_ping>},
    {"pong", as<ToTrack, Heartbeat, read_pong>},
}};

template <std::size_t N, class Variant>
bool known_in(const std::array<Reader<Variant>, N>& table, std::string_view t) {
    for (const auto& r : table)
        if (r.t == t) return true;
    return false;
}

template <class Variant, std::size_t N, class Other, std::size_t M>
Parsed<Variant> parse(std::string_view line, const std::array<Reader<Variant>, N>& table,
                      const std::array<Reader<Other>, M>& other_direction) {
    if (line.ends_with('\n')) line.remove_suffix(1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.size() > kMaxLineBytes) return Malformed{"line over 4 MiB"};
    const json j = json::parse(line, nullptr, false);
    if (j.is_discarded()) return Malformed{"not JSON"};
    if (!j.is_object()) return Malformed{"not an object"};
    try {
        if (integer<int>(j, "v", 0) != kProtocolMajor) bad("unsupported v");
        const Seq id{u64(j, "id")};
        const std::string t = string(j, "t");
        for (const auto& r : table) {
            if (r.t != t) continue;
            // heartbeat.json has no `re`. An `re` on a ping or pong is dropped, not refused.
            const bool heartbeat = t == "ping" || t == "pong";
            std::optional<Seq> re;
            if (!heartbeat && j.contains("re")) re = Seq{u64(j, "re")};
            return Envelope<Variant>{id, re, r.read(j)};
        }
        // A type this protocol knows, in the wrong direction, is a peer bug and not a newer version.
        if (known_in(other_direction, t)) bad(t + " is sent the other way");
        return UnknownType{t};
    } catch (const Bad& b) {
        return Malformed{b.why};
    }
}

template <class Variant>
std::string serialize_any(const Envelope<Variant>& e) {
    json j = json::object();
    j["v"] = kProtocolMajor;
    j["id"] = e.id.v;
    const char* t = std::visit([&](const auto& m) { return write(j, m); }, e.body);
    j["t"] = t;
    if (e.re && !std::holds_alternative<Heartbeat>(e.body)) j["re"] = e.re->v;
    // replace writes U+FFFD for invalid UTF-8, such as a host track name, where the default would throw.
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

} // namespace

Parsed<ToHub> parse_to_hub(std::string_view line) { return parse(line, kToHub, kToTrack); }
Parsed<ToTrack> parse_to_track(std::string_view line) { return parse(line, kToTrack, kToHub); }

std::string serialize(const Envelope<ToHub>& e) { return serialize_any(e); }
std::string serialize(const Envelope<ToTrack>& e) { return serialize_any(e); }

} // namespace sp::wire
