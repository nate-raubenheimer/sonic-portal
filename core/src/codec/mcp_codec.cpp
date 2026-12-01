// Implements parse_call, encode, tool_result, tool_error and parse_response from sp/mcp_codec.h.
// Added by P11 (issue #21). Each shape has a reader that throws Bad and a writer. Unknown fields are
// found by writing the parsed value back and comparing keys (see unknown_key).
#include "sp/mcp_codec.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>
#include "json_fields.h"

namespace sp::mcp {
namespace {

using namespace sp::codec;

template <class... F>
struct overloaded : F... { using F::operator()...; };

// ---- enum names, indexed by each enum's underlying value -------------------------------------

constexpr std::array<std::string_view, 11> kPhase{"idle", "waiting_for_playback", "measuring", "ready", "applying", "settling",
                                                  "awaiting_decision", "committing", "rolling_back", "paused", "faulted"};
constexpr std::array<std::string_view, 9> kNextAction{"call_measure", "propose_move", "resolve_trial", "wait",
                                                      "ask_user_to_play_loop", "ask_user_to_set_loop", "ask_user_to_approve",
                                                      "select_project", "stop"};
constexpr std::array<std::string_view, 18> kRejection{
    "non_finite", "unknown_track", "track_disconnected", "track_is_master", "agent_disabled_on_track", "track_bypassed",
    "below_min_move", "at_limit", "within_deadband", "too_many_moves", "too_many_tracks", "duplicate_control",
    "iteration_cap_reached", "wrong_loop_state", "trial_pending", "no_baseline", "stale_snapshot", "session_mismatch"};
constexpr std::array<std::string_view, 3> kClamp{"step", "cumulative", "absolute_range"};   // ClampReason minus None
constexpr std::array<std::string_view, 3> kMoveOutcome{"accepted", "clamped", "rejected"};
constexpr std::array<std::string_view, 8> kTrialState{"applying", "settling", "waiting_for_playback", "awaiting_decision",
                                                      "committing", "rolling_back", "committed", "rolled_back"};
constexpr std::array<std::string_view, 4> kVerdict{"improved", "neutral", "regressed", "invalid"};
constexpr std::array<std::string_view, 8> kCause{"agent_requested", "verdict", "track_lost", "transport_jump",
                                                 "lease_expired", "user_hold", "ack_refused", "ack_timeout"};
constexpr std::array<std::string_view, 3> kSeverity{"low", "medium", "high"};
constexpr std::array<std::string_view, 3> kMixCheckStatus{"ok", "suspect", "unknown"};
constexpr std::array<std::string_view, 2> kBandMetric{"tonal_db", "bands_db"};
constexpr std::array<std::string_view, 5> kScalarMetric{"lufs", "stereo_width_db", "balance_db", "crest_factor_db", "phase_correlation"};
constexpr std::array<std::string_view, 2> kDirection{"up", "down"};
constexpr std::array<std::string_view, 3> kResolveAction{"commit", "rollback", "revert_all"};
constexpr std::array<std::string_view, 4> kResolveStatus{"committed", "rolled_back", "reverted", "refused"};
// In ApplyResponse::Outcome's order, so outcome.index() names the status.
constexpr std::array<std::string_view, 7> kApplyStatus{"rejected", "dry_run", "committed", "rolled_back",
                                                       "awaiting_decision", "settling", "waiting_for_playback"};
// kBandNames as a std::array, the shape enumerated() and name() take.
constexpr auto kBand = [] {
    std::array<std::string_view, kBands> names{};
    for (std::size_t i = 0; i < kBands; ++i) names[i] = kBandNames[i];
    return names;
}();

// A table that misses an enumerator appended to its enum fails here, not at run time.
static_assert(kPhase.size() == static_cast<std::size_t>(LoopPhase::Faulted) + 1);
static_assert(kNextAction.size() == static_cast<std::size_t>(NextAction::Stop) + 1);
static_assert(kRejection.size() == static_cast<std::size_t>(Rejection::SessionMismatch) + 1);
static_assert(kClamp.size() == static_cast<std::size_t>(ClampReason::AbsoluteRange));
static_assert(kTrialState.size() == static_cast<std::size_t>(TrialState::RolledBack) + 1);
static_assert(kCause.size() == static_cast<std::size_t>(RollbackCause::AckTimeout) + 1);
static_assert(kScalarMetric.size() == static_cast<std::size_t>(ScalarMetric::PhaseCorrelation) + 1);
static_assert(kApplyStatus.size() == std::variant_size_v<ApplyResponse::Outcome>);

// ---- small readers ---------------------------------------------------------------------------

template <class T>
std::optional<T> optional_field(const json& o, const char* k, T (*read)(const json&, const char*)) {
    if (!o.contains(k)) return std::nullopt;
    return read(o, k);
}

const json& array(const json& o, const char* k, std::size_t min, std::size_t max) {
    const json& a = field(o, k);
    if (!a.is_array()) bad(std::string(k) + " is not an array");
    if (a.size() < min || a.size() > max) bad(std::string(k) + " must hold " + std::to_string(min) + " to " + std::to_string(max) + " items");
    return a;
}

// Reads each item of the array at `k`, naming the item in any refusal: "moves[1]: missing delta_db".
template <class F>
auto items(const json& o, const char* k, F read, std::size_t min = 0, std::size_t max = SIZE_MAX) {
    const json& a = array(o, k, min, max);
    std::vector<decltype(read(a[0]))> out;
    for (std::size_t i = 0; i < a.size(); ++i) {
        try {
            if (!a[i].is_object()) bad("is not an object");
            out.push_back(read(a[i]));
        } catch (Bad& b) {
            b.why = std::string(k) + "[" + std::to_string(i) + "]: " + b.why;
            throw;
        }
    }
    return out;
}

template <class F>
json array_json(const auto& items, F write) {
    json a = json::array();
    for (const auto& x : items) a.push_back(write(x));
    return a;
}

// `prefix` then at least `min_digits` decimal digits, the value refused if it overflows 64 bits.
std::uint64_t digits_after(const json& o, const char* k, std::string_view prefix, std::size_t min_digits) {
    const std::string s = string(o, k);
    const std::string_view d = std::string_view(s).substr(std::min(prefix.size(), s.size()));
    if (!s.starts_with(prefix) || d.size() < min_digits || !std::all_of(d.begin(), d.end(), [](char c) { return c >= '0' && c <= '9'; }))
        bad(std::string(k) + " must be " + std::string(prefix) + " and digits");
    std::uint64_t v = 0;
    if (std::from_chars(d.data(), d.data() + d.size(), v).ec != std::errc{}) bad(std::string(k) + " out of range");
    return v;
}

// The digit minimums are the defs.json patterns: ^snap_[0-9]{3,}$ and ^trial_[0-9]+$.
SnapshotId snapshot_id(const json& o, const char* k) { return {digits_after(o, k, "snap_", 3)}; }
TrialId trial_id(const json& o, const char* k) { return {digits_after(o, k, "trial_", 1)}; }
CheckpointId checkpoint_id(const json& o, const char* k) { return {u64(o, k)}; }

// %03 pads to the three digits the SnapshotId pattern requires: snap_007.
std::string str(SnapshotId id) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "snap_%03llu", static_cast<unsigned long long>(id.v));
    return buf;
}
std::string str(TrialId id) { return "trial_" + std::to_string(id.v); }

TrackId track_id_value(const json& v, const char* k) {
    if (!v.is_string()) bad(std::string(k) + " is not a string");
    const auto id = TrackId::parse(v.get_ref<const std::string&>());
    if (!id) bad(std::string(k) + " is not trk_ and 6 hex");
    return *id;
}
TrackId track_id(const json& o, const char* k) { return track_id_value(field(o, k), k); }

// JSON Schema's maxLength counts code points. nlohmann has already refused ill-formed UTF-8.
std::size_t code_points(std::string_view s) {
    return static_cast<std::size_t>(std::count_if(s.begin(), s.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

// The first key of `in` that `out` lacks, as a path such as "moves[0].foo". Reading a value and writing
// it back writes every field the schema defines, so a key the writer left out is one the schema does
// not allow: every tool schema says additionalProperties false.
std::optional<std::string> unknown_key(const json& in, const json& out, const std::string& path = {}) {
    if (in.is_object() && out.is_object()) {
        for (const auto& [k, v] : in.items()) {
            const std::string at = path.empty() ? k : path + "." + k;
            const auto it = out.find(k);
            if (it == out.end()) return at;
            if (auto deeper = unknown_key(v, *it, at)) return deeper;
        }
    } else if (in.is_array() && out.is_array() && in.size() == out.size()) {
        for (std::size_t i = 0; i < in.size(); ++i)
            if (auto deeper = unknown_key(in[i], out[i], path + "[" + std::to_string(i) + "]")) return deeper;
    }
    return std::nullopt;
}

// ---- moves and expectations ------------------------------------------------------------------

std::optional<double> delta(const json& m, const char* k, double limit) {
    if (!m.contains(k)) return std::nullopt;
    return number(m, k, -limit, limit);
}

// Delta ranges are defs.json Move's. Fields of another kind are left unread, so unknown_key refuses them.
Move read_move(const json& m) {
    const std::string kind = string(m, "kind");
    const TrackId t = track_id(m, "track_id");
    if (kind == "level") return LevelMove{t, {number(m, "delta_db", -12, 12)}};
    if (kind == "pan") return PanMove{t, {number(m, "delta", -2, 2)}};
    if (kind == "width") return WidthMove{t, {number(m, "delta_db", -12, 12)}};
    if (kind == "eq") {
        const auto band = *BandIndex::make(integer<int>(m, "band", 1, kEqBands));
        const auto gain = delta(m, "gain_db", 12);
        const auto freq = delta(m, "freq_oct", 2);
        const auto q = delta(m, "q_log2", 2);
        auto eq = EqMove::make(t, band, gain ? std::optional(DbDelta{*gain}) : std::nullopt,
                               freq ? std::optional(OctDelta{*freq}) : std::nullopt, q ? std::optional(Log2Delta{*q}) : std::nullopt);
        if (!eq) bad("eq move needs gain_db, freq_oct or q_log2");
        return *eq;
    }
    bad("kind has unknown value " + kind);
}

Move move_at(const json& o, const char* k) {
    return read_move(object(o, k));
}

json move_json(const Move& m) {
    return std::visit(overloaded{
        [](const LevelMove& x) { return json{{"kind", "level"}, {"track_id", x.track.str()}, {"delta_db", x.delta.v}}; },
        [](const PanMove& x) { return json{{"kind", "pan"}, {"track_id", x.track.str()}, {"delta", x.delta.v}}; },
        [](const WidthMove& x) { return json{{"kind", "width"}, {"track_id", x.track.str()}, {"delta_db", x.delta.v}}; },
        [](const EqMove& x) {
            json j{{"kind", "eq"}, {"track_id", x.track().str()}, {"band", x.band().one_based()}};
            if (x.gain()) j["gain_db"] = x.gain()->v;
            if (x.freq()) j["freq_oct"] = x.freq()->v;
            if (x.q()) j["q_log2"] = x.q()->v;
            return j;
        },
    }, m);
}

Expectation expectation(const json& e) {
    const std::string metric = string(e, "metric");
    const auto dir = enumerated<Direction>(e, "direction", kDirection);
    const auto target = optional_field<double>(e, "target", [](const json& o, const char* k) { return number(o, k); });
    if (metric == "overlap_db") {
        const json& t = array(e, "tracks", 2, 2);
        if (dir != Direction::Down) bad("overlap_db direction must be down");
        return OverlapExpect{track_id_value(t[0], "tracks"), track_id_value(t[1], "tracks"), enumerated<Band>(e, "band", kBand), dir};
    }
    for (std::size_t i = 0; i < kBandMetric.size(); ++i)
        if (metric == kBandMetric[i])
            return BandExpect{track_id(e, "track_id"), enumerated<Band>(e, "band", kBand), static_cast<BandMetric>(i), dir, target};
    for (std::size_t i = 0; i < kScalarMetric.size(); ++i)
        if (metric == kScalarMetric[i]) return ScalarExpect{track_id(e, "track_id"), static_cast<ScalarMetric>(i), dir, target};
    bad("metric has unknown value " + metric);
}

json expectation_json(const Expectation& e) {
    return std::visit(overloaded{
        [](const BandExpect& x) {
            json j{{"metric", name(x.metric, kBandMetric)}, {"track_id", x.track.str()}, {"band", name(x.band, kBand)},
                   {"direction", name(x.dir, kDirection)}};
            if (x.target) j["target"] = *x.target;
            return j;
        },
        [](const ScalarExpect& x) {
            json j{{"metric", name(x.metric, kScalarMetric)}, {"track_id", x.track.str()}, {"direction", name(x.dir, kDirection)}};
            if (x.target) j["target"] = *x.target;
            return j;
        },
        [](const OverlapExpect& x) {
            return json{{"metric", "overlap_db"}, {"tracks", {x.a.str(), x.b.str()}}, {"band", name(x.band, kBand)},
                        {"direction", name(x.dir, kDirection)}};
        },
    }, e);
}

// ---- shared response shapes ------------------------------------------------------------------

Budget budget(const json& o) {
    const json& b = object(o, "budget");
    return {integer<int>(b, "iterations_used", 0), integer<int>(b, "iteration_cap", 1, Limits::iteration_cap_ceiling)};
}
json budget_json(const Budget& b) { return {{"iterations_used", b.iterations_used}, {"iteration_cap", b.iteration_cap}}; }

Warning warning(const json& w) { return {string(w, "code"), string(w, "message")}; }
json warning_json(const Warning& w) { return {{"code", w.code}, {"message", w.message}}; }

// phase, next_action and user_prompt are on every response.
struct Common { LoopPhase phase; NextAction next; std::optional<std::string> prompt; };
Common common(const json& o) {
    return {enumerated<LoopPhase>(o, "phase", kPhase), enumerated<NextAction>(o, "next_action", kNextAction),
            optional_field<std::string>(o, "user_prompt", string)};
}
void write_common(json& j, LoopPhase phase, NextAction next, const std::optional<std::string>& prompt) {
    j["phase"] = name(phase, kPhase);
    j["next_action"] = name(next, kNextAction);
    if (prompt) j["user_prompt"] = *prompt;
}

TrialStatus trial_status(const json& o, const char* k) {
    const json& t = object(o, k);
    TrialStatus s{trial_id(t, "trial_id"), string(t, "reason"), enumerated<TrialState>(t, "state", kTrialState), {}, {}};
    if (t.contains("verdict")) s.verdict = enumerated<Verdict>(t, "verdict", kVerdict);
    const bool rolling_back = s.state == TrialState::RollingBack || s.state == TrialState::RolledBack;
    if (rolling_back != t.contains("cause")) bad("trial carries a cause iff it is rolling_back or rolled_back");
    if (rolling_back) s.cause = enumerated<RollbackCause>(t, "cause", kCause);
    return s;
}
json trial_status_json(const TrialStatus& s) {
    json j{{"trial_id", str(s.id)}, {"reason", s.reason}, {"state", name(s.state, kTrialState)}};
    if (s.verdict) j["verdict"] = name(*s.verdict, kVerdict);
    if (s.cause) j["cause"] = name(*s.cause, kCause);
    return j;
}

VerifyReport verify_report(const json& o, const char* k) {
    const json& v = object(o, k);
    VerifyReport r;
    r.trial = trial_id(v, "trial_id");
    r.baseline = snapshot_id(v, "baseline_snapshot_id");
    r.after = snapshot_id(v, "after_snapshot_id");
    r.verdict = enumerated<Verdict>(v, "verdict", kVerdict);
    r.expectations = items(v, "expectations", [](const json& e) {
        return ExpectationResult{integer<std::size_t>(e, "index", 0), number(e, "before"), number(e, "after"), boolean(e, "met")};
    });
    r.collateral = items(v, "collateral", [](const json& c) {
        return Collateral{string(c, "code"), boolean(c, "blocks"), string(c, "message"), optional_field<TrackId>(c, "track_id", track_id)};
    });
    r.changes = items(v, "changes", [](const json& c) {
        std::optional<Band> band;
        if (c.contains("band")) band = enumerated<Band>(c, "band", kBand);
        return MetricChange{track_id(c, "track_id"), string(c, "metric"), band, number(c, "before"), number(c, "after")};
    });
    return r;
}
json verify_report_json(const VerifyReport& r) {
    return {{"trial_id", str(r.trial)},
            {"baseline_snapshot_id", str(r.baseline)},
            {"after_snapshot_id", str(r.after)},
            {"verdict", name(r.verdict, kVerdict)},
            {"expectations", array_json(r.expectations, [](const ExpectationResult& e) {
                 return json{{"index", e.index}, {"before", e.before}, {"after", e.after}, {"met", e.met}};
             })},
            {"collateral", array_json(r.collateral, [](const Collateral& c) {
                 json j{{"code", c.code}, {"blocks", c.blocks}, {"message", c.message}};
                 if (c.track) j["track_id"] = c.track->str();
                 return j;
             })},
            {"changes", array_json(r.changes, [](const MetricChange& c) {
                 json j{{"track_id", c.track.str()}, {"metric", c.metric}, {"before", c.before}, {"after", c.after}};
                 if (c.band) j["band"] = name(*c.band, kBand);
                 return j;
             })}};
}

constexpr std::string_view kMeasurementPoint = "insert_pre_daw_fader";

SnapshotView snapshot(const json& o, const char* k) {
    const json& s = object(o, k);
    SnapshotView v;
    v.id = snapshot_id(s, "snapshot_id");
    const json& w = object(s, "window");
    v.window = {integer<std::int32_t>(w, "loops", 1, 4), integer<std::int64_t>(w, "samples", 1), number(w, "sample_rate"),
                integer<std::int64_t>(w, "start_sample", 0)};
    const double seconds = number(w, "seconds");
    // seconds is derived, so it must agree with samples / sample_rate. A zero sample_rate fails here too.
    if (!(seconds > 0) || std::fabs(seconds - static_cast<double>(v.window.samples) / v.window.sample_rate) > 1e-6)
        bad("window seconds must be samples / sample_rate");
    if (const json& settled = field(w, "settled"); settled != true) bad("window settled must be true");
    if (string(s, "measurement_point") != kMeasurementPoint) bad("measurement_point must be insert_pre_daw_fader");
    v.master = metrics(object(s, "master"));
    v.tracks = items(s, "tracks", [](const json& t) {
        const Role role = enumerated<Role>(t, "role", kRole);
        if (role != Role::Track && role != Role::Group) bad("role must be track or group");
        return TrackReading{track_id(t, "track_id"), string(t, "name"), role, string(t, "group"), metrics(object(t, "metrics"))};
    });
    v.masking = items(s, "masking_alerts", [](const json& a) {
        const json& t = array(a, "tracks", 2, 2);
        return MaskingAlert{enumerated<Band>(a, "band", kBand),
                            {track_id_value(t[0], "tracks"), track_id_value(t[1], "tracks")},
                            number(a, "overlap_db", -std::numeric_limits<double>::max(), 0),
                            number(a, "level_diff_db", 0),
                            enumerated<Severity>(a, "severity", kSeverity)};
    }, 0, 10);
    const json& mc = object(s, "mix_check");
    v.mix_check = {enumerated<MixCheckStatus>(mc, "status", kMixCheckStatus), band_values(mc, "diff_db"), number(mc, "worst_abs_db", 0)};
    return v;
}
json snapshot_json(const SnapshotView& v) {
    const SnapshotWindow& w = v.window;
    return {{"snapshot_id", str(v.id)},
            {"window", {{"loops", w.loops}, {"seconds", static_cast<double>(w.samples) / w.sample_rate}, {"samples", w.samples},
                        {"sample_rate", w.sample_rate}, {"start_sample", w.start_sample}, {"settled", true}}},
            {"measurement_point", kMeasurementPoint},
            {"master", metrics_json(v.master)},
            {"tracks", array_json(v.tracks, [](const TrackReading& t) {
                 return json{{"track_id", t.id.str()}, {"name", t.name}, {"role", name(t.role, kRole)}, {"group", t.group},
                             {"metrics", metrics_json(t.m)}};
             })},
            {"masking_alerts", array_json(v.masking, [](const MaskingAlert& a) {
                 return json{{"band", name(a.band, kBand)}, {"tracks", {a.tracks[0].str(), a.tracks[1].str()}},
                             {"overlap_db", a.overlap_db}, {"level_diff_db", a.level_diff_db}, {"severity", name(a.severity, kSeverity)}};
             })},
            {"mix_check", {{"status", name(v.mix_check.status, kMixCheckStatus)}, {"worst_abs_db", v.mix_check.worst_abs_db},
                           {"diff_db", band_values_json(v.mix_check.diff_db)}}}};
}

// ---- sp_status -------------------------------------------------------------------------------

Range range(const json& o, const char* k) {
    const json& r = object(o, k);
    if (const auto out = Range::make(number(r, "lo"), number(r, "hi"))) return *out;
    bad(std::string(k) + " must have lo <= 0 <= hi");
}
json range_json(const Range& r) { return {{"lo", r.lo()}, {"hi", r.hi()}}; }

Reach reach(const json& o) {
    Reach r{range(o, "level_db"), range(o, "pan"), range(o, "width_db"), {}};
    const json& eq = eq_array(o);
    for (std::size_t i = 0; i < kEqBands; ++i) {
        const json& e = eq_entry(eq, i);
        r.eq[i] = {range(e, "gain_db"), range(e, "freq_oct"), range(e, "q_log2")};
    }
    return r;
}
json reach_json(const Reach& r) {
    json eq = json::array();
    for (std::size_t i = 0; i < kEqBands; ++i)
        eq.push_back({{"band", i + 1}, {"gain_db", range_json(r.eq[i].gain_db)}, {"freq_oct", range_json(r.eq[i].freq_oct)},
                      {"q_log2", range_json(r.eq[i].q_log2)}});
    return {{"level_db", range_json(r.level_db)}, {"pan", range_json(r.pan)}, {"width_db", range_json(r.width_db)}, {"eq", eq}};
}

// The six limits the agent reads, by their key in sp_status's limits object.
constexpr std::array<std::pair<const char*, ControlLimit Limits::*>, 6> kControlLimits{{
    {"level_db", &Limits::level_db}, {"pan", &Limits::pan}, {"width_db", &Limits::width_db},
    {"eq_gain_db", &Limits::eq_gain_db}, {"eq_freq_oct", &Limits::eq_freq_oct}, {"eq_q_log2", &Limits::eq_q_log2}}};

TransportStatus transport(const json& o) {
    TransportStatus t;
    t.playing = boolean(o, "playing");
    t.looping = boolean(o, "looping");
    const bool known = boolean(o, "loop_known");
    if (known != o.contains("loop_start_bar") || known != o.contains("loop_end_bar"))
        bad("loop_start_bar and loop_end_bar are present iff loop_known");
    if (known) t.loop = LoopBars{number(o, "loop_start_bar"), number(o, "loop_end_bar")};
    t.tempo_bpm = number(o, "tempo_bpm");
    const std::string ts = string(o, "time_signature");
    const auto slash = ts.find('/');
    // The pattern is ^[0-9]+/[0-9]+$. from_chars takes a leading '-', so the sign check refuses it here.
    const auto int_part = [&](std::string_view d) {
        std::int32_t v = 0;
        const auto [end, ec] = std::from_chars(d.data(), d.data() + d.size(), v);
        if (d.empty() || ec != std::errc{} || end != d.data() + d.size() || d.front() == '-' || d.front() == '+') bad("time_signature must be digits/digits");
        return v;
    };
    if (slash == std::string::npos) bad("time_signature must be digits/digits");
    t.ts_num = int_part(std::string_view(ts).substr(0, slash));
    t.ts_den = int_part(std::string_view(ts).substr(slash + 1));
    return t;
}
json transport_json(const TransportStatus& t) {
    json j{{"playing", t.playing}, {"looping", t.looping}, {"loop_known", t.loop.has_value()}, {"tempo_bpm", t.tempo_bpm},
           {"time_signature", std::to_string(t.ts_num) + "/" + std::to_string(t.ts_den)}};
    if (t.loop) {
        j["loop_start_bar"] = t.loop->start_bar;
        j["loop_end_bar"] = t.loop->end_bar;
    }
    return j;
}

StatusResponse read_status_response(const json& j) {
    const Common c = common(j);
    StatusResponse r{SessionId{uuid(field(j, "session_id"), "session_id")}, string(j, "project_label"), c.phase, c.next, c.prompt,
                     transport(object(j, "transport")), budget(j), {}, {}, {}, {}, {}};
    r.limits.deadband_db = number(j, "deadband_db");
    const json& limits = object(j, "limits");
    for (const auto& [key, member] : kControlLimits) {
        const json& l = object(limits, key);
        r.limits.*member = {number(l, "min_move"), number(l, "step"), number(l, "cumulative")};
    }
    r.tracks = items(j, "tracks", [](const json& t) {
        return TrackStatus{track_id(t, "track_id"), string(t, "name"), enumerated<Role>(t, "role", kRole), string(t, "group"),
                           boolean(t, "connected"), boolean(t, "agent_enabled"), user_params(object(t, "user")),
                           agent_layer(object(t, "agent")), user_params(object(t, "effective")), reach(object(t, "reach"))};
    });
    r.warnings = items(j, "warnings", warning);
    r.baseline_snapshot = optional_field<SnapshotId>(j, "baseline_snapshot_id", snapshot_id);
    if (j.contains("trial")) r.trial = trial_status(j, "trial");
    return r;
}

json write(const StatusResponse& r) {
    json limits = json::object();
    for (const auto& [key, member] : kControlLimits) {
        const ControlLimit& l = r.limits.*member;
        limits[key] = {{"min_move", l.min_move}, {"step", l.step}, {"cumulative", l.cumulative}};
    }
    json j{{"session_id", uuid_str(r.session.u)},
           {"project_label", r.project_label},
           {"transport", transport_json(r.transport)},
           {"budget", budget_json(r.budget)},
           {"deadband_db", r.limits.deadband_db},
           {"limits", limits},
           {"tracks", array_json(r.tracks, [](const TrackStatus& t) {
                return json{{"track_id", t.id.str()}, {"name", t.name}, {"role", name(t.role, kRole)}, {"group", t.group},
                            {"connected", t.connected}, {"agent_enabled", t.agent_enabled}, {"user", user_params_json(t.user)},
                            {"agent", agent_layer_json(t.agent)}, {"effective", user_params_json(t.effective)},
                            {"reach", reach_json(t.reach)}};
            })},
           {"warnings", array_json(r.warnings, warning_json)}};
    write_common(j, r.phase, r.next_action, r.user_prompt);
    if (r.baseline_snapshot) j["baseline_snapshot_id"] = str(*r.baseline_snapshot);
    if (r.trial) j["trial"] = trial_status_json(*r.trial);
    return j;
}

// ---- sp_measure ------------------------------------------------------------------------------

MeasureResponse read_measure_response(const json& j) {
    const Common c = common(j);
    MeasureResponse r{c.phase, c.next, c.prompt, {}, {}, {}, {}, {}};
    if (j.contains("progress")) {
        const json& p = object(j, "progress");
        r.progress = Progress{number(p, "fraction", 0, 1), integer<std::int32_t>(p, "tracks_reported", 0),
                              integer<std::int32_t>(p, "tracks_expected", 0)};
    }
    if (j.contains("snapshot")) r.snapshot = snapshot(j, "snapshot");
    if (j.contains("trial")) r.trial = trial_status(j, "trial");
    if (j.contains("verification")) r.verification = verify_report(j, "verification");
    if (j.contains("warnings")) r.warnings = items(j, "warnings", warning);
    return r;
}

json write(const MeasureResponse& r) {
    json j = json::object();
    write_common(j, r.phase, r.next_action, r.user_prompt);
    if (r.progress)
        j["progress"] = {{"fraction", r.progress->fraction}, {"tracks_reported", r.progress->tracks_reported},
                         {"tracks_expected", r.progress->tracks_expected}};
    if (r.snapshot) j["snapshot"] = snapshot_json(*r.snapshot);
    if (r.trial) j["trial"] = trial_status_json(*r.trial);
    if (r.verification) j["verification"] = verify_report_json(*r.verification);
    if (!r.warnings.empty()) j["warnings"] = array_json(r.warnings, warning_json);
    return j;
}

// ---- sp_apply --------------------------------------------------------------------------------

MoveOutcome move_outcome(const json& m) {
    const auto index = integer<std::size_t>(m, "index", 0);
    const Move requested = move_at(m, "requested");
    // Indexes into kMoveOutcome: accepted, clamped, rejected. kClamp has no entry for ClampReason::None,
    // so a clamp's wire index is its enumerator minus 1.
    switch (enumerated<int>(m, "outcome", kMoveOutcome)) {
        case 0:
            if (m.contains("clamp")) bad("an accepted move has no clamp");
            return {index, requested, MoveApplied{move_at(m, "applied"), ClampReason::None}};
        case 1:
            return {index, requested, MoveApplied{move_at(m, "applied"), static_cast<ClampReason>(enumerated<int>(m, "clamp", kClamp) + 1)}};
        default:
            return {index, requested, enumerated<Rejection>(m, "rejection", kRejection)};
    }
}

json move_outcome_json(const MoveOutcome& o) {
    json j{{"index", o.index}, {"requested", move_json(o.requested)}};
    std::visit(overloaded{
        [&](const MoveApplied& a) {
            j["outcome"] = a.clamp == ClampReason::None ? "accepted" : "clamped";
            j["applied"] = move_json(a.applied);
            if (a.clamp != ClampReason::None) j["clamp"] = kClamp[static_cast<std::size_t>(a.clamp) - 1];
        },
        [&](Rejection why) {
            j["outcome"] = "rejected";
            j["rejection"] = name(why, kRejection);
        },
    }, o.result);
    return j;
}

TrialRef trial_ref(const json& j) {
    return {trial_id(j, "trial_id"), snapshot_id(j, "baseline_snapshot_id"), optional_field<CheckpointId>(j, "checkpoint_id", checkpoint_id)};
}

std::optional<Verified> verified(const json& j) {
    if (j.contains("verification") != j.contains("snapshot")) bad("verification and snapshot come together");
    if (!j.contains("verification")) return std::nullopt;
    return Verified{verify_report(j, "verification"), snapshot(j, "snapshot")};
}

Verified required(std::optional<Verified> v, std::string_view status) {
    if (!v) bad(std::string(status) + " needs verification and snapshot");
    return std::move(*v);
}

ApplyResponse read_apply_response(const json& j) {
    // status indexes kApplyStatus, which is in Outcome's order.
    const auto status = enumerated<int>(j, "status", kApplyStatus);
    if ((status == 0) != j.contains("rejection")) bad("rejection is present iff status is rejected");
    const auto baseline = optional_field<SnapshotId>(j, "baseline_snapshot_id", snapshot_id);
    const std::string_view s = kApplyStatus[static_cast<std::size_t>(status)];
    // Built in one expression: GCC does not see the nested alternatives as default constructible.
    auto outcome = [&]() -> ApplyResponse::Outcome {
        switch (status) {
            case 0: return ApplyResponse::Rejected{enumerated<Rejection>(j, "rejection", kRejection), baseline};
            case 1: return ApplyResponse::DryRun{baseline};
            case 2: return ApplyResponse::Committed{trial_ref(j), required(verified(j), s)};
            case 3: return ApplyResponse::RolledBack{trial_ref(j), verified(j)};
            case 4: return ApplyResponse::AwaitingDecision{trial_ref(j), required(verified(j), s)};
            case 5: return ApplyResponse::Settling{trial_ref(j)};
            default: return ApplyResponse::WaitingForPlayback{trial_ref(j)};
        }
    }();
    const Common c = common(j);
    return {std::move(outcome), items(j, "moves", move_outcome), c.phase, c.next, c.prompt, budget(j)};
}

void write_trial(json& j, const TrialRef& t) {
    j["trial_id"] = str(t.id);
    j["baseline_snapshot_id"] = str(t.baseline);
    if (t.checkpoint) j["checkpoint_id"] = t.checkpoint->v;
}
void write_verified(json& j, const Verified& v) {
    j["verification"] = verify_report_json(v.report);
    j["snapshot"] = snapshot_json(v.snapshot);
}

json write(const ApplyResponse& r) {
    json j{{"status", kApplyStatus[r.outcome.index()]}, {"moves", array_json(r.moves, move_outcome_json)}, {"budget", budget_json(r.budget)}};
    std::visit(overloaded{
        [&](const ApplyResponse::Rejected& x) {
            j["rejection"] = name(x.why, kRejection);
            if (x.baseline) j["baseline_snapshot_id"] = str(*x.baseline);
        },
        [&](const ApplyResponse::DryRun& x) {
            if (x.baseline) j["baseline_snapshot_id"] = str(*x.baseline);
        },
        [&](const ApplyResponse::Committed& x) {
            write_trial(j, x.trial);
            write_verified(j, x.verified);
        },
        [&](const ApplyResponse::RolledBack& x) {
            write_trial(j, x.trial);
            if (x.verified) write_verified(j, *x.verified);
        },
        [&](const ApplyResponse::AwaitingDecision& x) {
            write_trial(j, x.trial);
            write_verified(j, x.verified);
        },
        [&](const ApplyResponse::Settling& x) { write_trial(j, x.trial); },
        [&](const ApplyResponse::WaitingForPlayback& x) { write_trial(j, x.trial); },
    }, r.outcome);
    write_common(j, r.phase, r.next_action, r.user_prompt);
    return j;
}

// ---- sp_resolve ------------------------------------------------------------------------------

ResolveResponse read_resolve_response(const json& j) {
    const Common c = common(j);
    return {enumerated<ResolveResponse::Status>(j, "status", kResolveStatus),
            optional_field<std::string>(j, "refusal", string),
            c.phase, c.next, c.prompt,
            optional_field<CheckpointId>(j, "checkpoint_id", checkpoint_id),
            optional_field<SnapshotId>(j, "baseline_snapshot_id", snapshot_id),
            budget(j)};
}

json write(const ResolveResponse& r) {
    json j{{"status", name(r.status, kResolveStatus)}, {"budget", budget_json(r.budget)}};
    if (r.refusal) j["refusal"] = *r.refusal;
    write_common(j, r.phase, r.next_action, r.user_prompt);
    if (r.checkpoint) j["checkpoint_id"] = r.checkpoint->v;
    if (r.baseline_snapshot) j["baseline_snapshot_id"] = str(*r.baseline_snapshot);
    return j;
}

// ---- requests --------------------------------------------------------------------------------

// 20 is the schema default.
std::int32_t wait_s(const json& j) {
    return j.contains("wait_s") ? integer<std::int32_t>(j, "wait_s", 0, kMaxWaitS) : 20;
}

StatusRequest read_status_request(const json&) { return {}; }
json write(const StatusRequest&) { return json::object(); }

MeasureRequest read_measure_request(const json& j) {
    MeasureRequest r;
    r.wait_s = wait_s(j);
    if (j.contains("loops")) r.loops = integer<std::int32_t>(j, "loops", 1, 4);
    if (j.contains("fresh")) r.fresh = boolean(j, "fresh");
    return r;
}
json write(const MeasureRequest& r) {
    json j{{"wait_s", r.wait_s}, {"fresh", r.fresh}};
    if (r.loops) j["loops"] = *r.loops;
    return j;
}

ApplyRequest read_apply_request(const json& j) {
    ApplyRequest r;
    r.based_on = snapshot_id(j, "based_on");
    r.moves = items(j, "moves", read_move, 1, 4);
    r.expect = items(j, "expect", expectation, 1, 6);
    r.reason = string(j, "reason");
    if (code_points(r.reason) > kMaxReasonChars) bad("reason is over 200 characters");
    r.wait_s = wait_s(j);
    if (j.contains("dry_run")) r.dry_run = boolean(j, "dry_run");
    return r;
}
json write(const ApplyRequest& r) {
    return {{"based_on", str(r.based_on)}, {"moves", array_json(r.moves, move_json)}, {"expect", array_json(r.expect, expectation_json)},
            {"reason", r.reason}, {"dry_run", r.dry_run}, {"wait_s", r.wait_s}};
}

ResolveRequest read_resolve_request(const json& j) {
    ResolveRequest r{enumerated<ResolveAction>(j, "action", kResolveAction), optional_field<TrialId>(j, "trial_id", trial_id)};
    if (r.action != ResolveAction::RevertAll && !r.trial) bad("trial_id is required for commit and rollback");
    return r;
}
json write(const ResolveRequest& r) {
    json j{{"action", name(r.action, kResolveAction)}};
    if (r.trial) j["trial_id"] = str(*r.trial);
    return j;
}

// ---- entry points ----------------------------------------------------------------------------

// Compact. replace writes U+FFFD for invalid UTF-8 where the default would throw.
std::string dump(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

// The value written back, for unknown_key to compare with what was read.
template <class T>
json written_back(const T& value, const json&) { return write(value); }
// The sp_measure writer leaves out an empty warnings list, and the schema allows it present and empty.
json written_back(const MeasureResponse& r, const json& in) {
    json j = write(r);
    if (in.contains("warnings")) j["warnings"] = array_json(r.warnings, warning_json);
    return j;
}

// Reads `j`, then refuses any key the value does not write back.
template <class T>
Parsed<T> checked(const json& j, T (*read)(const json&)) {
    try {
        T value = read(j);
        if (const auto key = unknown_key(j, written_back(value, j))) return Invalid{"unknown field " + *key};
        return value;
    } catch (const Bad& b) {
        return Invalid{b.why};
    }
}

// Empty text reads as {}, because MCP lets a client leave arguments out.
template <class T>
Parsed<T> parse_text(std::string_view json_text, T (*read)(const json&)) {
    const json j = json_text.empty() ? json::object() : json::parse(json_text, nullptr, false);
    if (j.is_discarded()) return Invalid{"not JSON"};
    if (!j.is_object()) return Invalid{"not an object"};
    return checked(j, read);
}

template <class T>
ParsedCall as_call(Parsed<T> p) {
    if (auto* v = std::get_if<T>(&p)) return Request{std::move(*v)};
    return std::get<Invalid>(std::move(p));
}

struct Tool {
    std::string_view name;
    ParsedCall (*parse)(std::string_view arguments);
};
constexpr std::array<Tool, 4> kTools{{
    {kToolStatus, [](std::string_view a) { return as_call(parse_text(a, read_status_request)); }},
    {kToolMeasure, [](std::string_view a) { return as_call(parse_text(a, read_measure_request)); }},
    {kToolApply, [](std::string_view a) { return as_call(parse_text(a, read_apply_request)); }},
    {kToolResolve, [](std::string_view a) { return as_call(parse_text(a, read_resolve_request)); }},
}};


} // namespace

ParsedCall parse_call(std::string_view tool, std::string_view arguments) {
    for (const Tool& t : kTools)
        if (t.name == tool) return t.parse(arguments);
    return UnknownTool{std::string(tool)};
}

std::string encode(const StatusRequest& r) { return dump(write(r)); }
std::string encode(const MeasureRequest& r) { return dump(write(r)); }
std::string encode(const ApplyRequest& r) { return dump(write(r)); }
std::string encode(const ResolveRequest& r) { return dump(write(r)); }
std::string encode(const StatusResponse& r) { return dump(write(r)); }
std::string encode(const MeasureResponse& r) { return dump(write(r)); }
std::string encode(const ApplyResponse& r) { return dump(write(r)); }
std::string encode(const ResolveResponse& r) { return dump(write(r)); }

template <class Response>
std::string tool_result(const Response& r) {
    const json structured = write(r);
    json block{{"type", "text"}, {"text", dump(structured)}};
    return dump(json{{"content", json::array({std::move(block)})}, {"structuredContent", structured}});
}

std::string tool_error(const Invalid& refused, LoopPhase phase, NextAction next) {
    const json body{{"error", "invalid_arguments"}, {"message", refused.why}, {"phase", name(phase, kPhase)},
                    {"next_action", name(next, kNextAction)}};
    json block{{"type", "text"}, {"text", dump(body)}};
    return dump(json{{"content", json::array({std::move(block)})}, {"isError", true}});
}

template <class Response>
Parsed<Response> parse_response(std::string_view structured) {
    if constexpr (std::is_same_v<Response, StatusResponse>) return parse_text(structured, read_status_response);
    if constexpr (std::is_same_v<Response, MeasureResponse>) return parse_text(structured, read_measure_response);
    if constexpr (std::is_same_v<Response, ApplyResponse>) return parse_text(structured, read_apply_response);
    if constexpr (std::is_same_v<Response, ResolveResponse>) return parse_text(structured, read_resolve_response);
}

template std::string tool_result(const StatusResponse&);
template std::string tool_result(const MeasureResponse&);
template std::string tool_result(const ApplyResponse&);
template std::string tool_result(const ResolveResponse&);
template Parsed<StatusResponse> parse_response(std::string_view);
template Parsed<MeasureResponse> parse_response(std::string_view);
template Parsed<ApplyResponse> parse_response(std::string_view);
template Parsed<ResolveResponse> parse_response(std::string_view);

} // namespace sp::mcp
