// JSON readers and writers that wire_codec.cpp and mcp_codec.cpp share. Internal to sp-core.
// A reader throws Bad on anything its schema refuses.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <nlohmann/json.hpp>
#include "sp/domain.h"
#include "sp/ids.h"
#include "sp/telemetry.h"
#include "sp/units.h"

namespace sp::codec {

using json = nlohmann::json;

// Thrown inside a parse and caught at its entry point, so every reader is a straight line.
struct Bad { std::string why; };
[[noreturn]] inline void bad(std::string why) { throw Bad{std::move(why)}; }

// ---- readers ---------------------------------------------------------------------------------
// Each takes the key `k` it reads and names it in the Bad it throws, so a refusal says which field.

inline const json& field(const json& o, const char* k) {
    const auto it = o.find(k);
    if (it == o.end()) bad(std::string("missing ") + k);
    return *it;
}

inline const json& object(const json& o, const char* k) {
    const json& v = field(o, k);
    if (!v.is_object()) bad(std::string(k) + " is not an object");
    return v;
}

// `v` is the value itself. The field readers below look `k` up in an object first. JSON Schema counts
// 20.0 as an integer, so an integral float is read too, within the range a double holds exactly
// (2^53).
template <class Int>
Int integer_value(const json& v, const char* k, Int lo = std::numeric_limits<Int>::min(),
                  Int hi = std::numeric_limits<Int>::max()) {
    auto check = [&](auto x) {
        if (std::cmp_less(x, lo) || std::cmp_greater(x, hi)) bad(std::string(k) + " out of range");
        return static_cast<Int>(x);
    };
    if (v.is_number_unsigned()) return check(v.get<std::uint64_t>());
    if (v.is_number_integer()) return check(v.get<std::int64_t>());
    if (v.is_number_float()) {
        const double x = v.get<double>();
        if (x != std::trunc(x)) bad(std::string(k) + " is not an integer");
        if (!(std::fabs(x) <= 9007199254740992.0)) bad(std::string(k) + " out of range");
        return check(static_cast<std::int64_t>(x));
    }
    bad(std::string(k) + " is not an integer");
}

inline double number_value(const json& v, const char* k, double lo = -std::numeric_limits<double>::max(),
                           double hi = std::numeric_limits<double>::max()) {
    if (!v.is_number()) bad(std::string(k) + " is not a number");
    const double x = v.get<double>();
    if (!(x >= lo && x <= hi)) bad(std::string(k) + " out of range");
    return x;
}

template <class Int>
Int integer(const json& o, const char* k, Int lo = std::numeric_limits<Int>::min(), Int hi = std::numeric_limits<Int>::max()) {
    return integer_value<Int>(field(o, k), k, lo, hi);
}

inline std::uint64_t u64(const json& o, const char* k) { return integer<std::uint64_t>(o, k); }
inline std::uint32_t u32(const json& o, const char* k) { return integer<std::uint32_t>(o, k); }

inline double number(const json& o, const char* k, double lo = -std::numeric_limits<double>::max(),
                     double hi = std::numeric_limits<double>::max()) {
    return number_value(field(o, k), k, lo, hi);
}

// A units.h quantity. Q::make refuses a value outside Q's absolute range.
template <class Q>
Q quantity(const json& o, const char* k) {
    if (const auto q = Q::make(number(o, k))) return *q;
    bad(std::string(k) + " out of range");
}

inline bool boolean(const json& o, const char* k) {
    const json& v = field(o, k);
    if (!v.is_boolean()) bad(std::string(k) + " is not a boolean");
    return v.get<bool>();
}

inline std::string string(const json& o, const char* k) {
    const json& v = field(o, k);
    if (!v.is_string()) bad(std::string(k) + " is not a string");
    return v.get<std::string>();
}

// Each enum's wire names, indexed by its underlying value.
template <class E, std::size_t N>
E enumerated(const json& o, const char* k, const std::array<std::string_view, N>& names) {
    const std::string s = string(o, k);
    for (std::size_t i = 0; i < N; ++i)
        if (names[i] == s) return static_cast<E>(i);
    bad(std::string(k) + " has unknown value " + s);
}

template <class E, std::size_t N>
std::string_view name(E e, const std::array<std::string_view, N>& names) { return names[static_cast<std::size_t>(e)]; }

// Wire names both codecs use, in the order of Role and EqBandKind.
inline constexpr std::array<std::string_view, 4> kRole{"track", "group", "master", "unknown"};
inline constexpr std::array<std::string_view, 3> kEqBandKind{"low_shelf", "bell", "high_shelf"};

// ---- shared shapes ---------------------------------------------------------------------------

// 8-4-4-4-12 hex, as ajv's "uuid" format. Read in either case, written lowercase. kUuidDashes holds
// the string index of each dash.
inline constexpr std::array<std::size_t, 4> kUuidDashes{8, 13, 18, 23};

inline Uid128 uuid(const json& v, const char* k) {
    if (!v.is_string()) bad(std::string(k) + " is not a string");
    const auto& s = v.get_ref<const std::string&>();
    Uid128 u;
    std::size_t byte = 0;
    auto nibble = [&](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        bad(std::string(k) + " is not a uuid");
    };
    if (s.size() != 36) bad(std::string(k) + " is not a uuid");
    for (std::size_t i = 0; i < s.size();) {
        if (std::find(kUuidDashes.begin(), kUuidDashes.end(), i) != kUuidDashes.end()) {
            if (s[i] != '-') bad(std::string(k) + " is not a uuid");
            ++i;
            continue;
        }
        u.bytes[byte++] = static_cast<std::uint8_t>(nibble(s[i]) << 4 | nibble(s[i + 1]));
        i += 2;
    }
    return u;
}

inline std::string uuid_str(const Uid128& u) {
    constexpr std::string_view hex = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < u.bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) s += '-';
        s += hex[u.bytes[i] >> 4];
        s += hex[u.bytes[i] & 15];
    }
    return s;
}

// defs.json BandValues: one entry per band name, each -120..60 dB.
inline BandArray<double> band_values(const json& o, const char* k) {
    const json& b = object(o, k);
    BandArray<double> out{};
    for (std::size_t i = 0; i < kBands; ++i) out[i] = number(b, kBandNames[i], -120, 60);
    return out;
}

inline json band_values_json(const BandArray<double>& v) {
    json b = json::object();
    for (std::size_t i = 0; i < kBands; ++i) b[kBandNames[i]] = v[i];
    return b;
}

// defs.json Metrics, ranges included. phase_correlation is null when one channel is silent.
inline Metrics metrics(const json& o) {
    Metrics m;
    m.lufs = number(o, "lufs", -120, 20);
    m.true_peak_db = number(o, "true_peak_db", -120, 20);
    m.crest_factor_db = number(o, "crest_factor_db", 0, 60);
    const json& pc = field(o, "phase_correlation");
    if (!pc.is_null()) m.phase_correlation = number_value(pc, "phase_correlation", -1, 1);
    m.stereo_width_db = number(o, "stereo_width_db", -60, 60);
    m.balance_db = number(o, "balance_db", -60, 60);
    m.bands_db = band_values(o, "bands_db");
    m.tonal_db = band_values(o, "tonal_db");
    return m;
}

inline json metrics_json(const Metrics& m) {
    return {{"lufs", m.lufs},
            {"true_peak_db", m.true_peak_db},
            {"crest_factor_db", m.crest_factor_db},
            {"phase_correlation", m.phase_correlation ? json(*m.phase_correlation) : json(nullptr)},
            {"stereo_width_db", m.stereo_width_db},
            {"balance_db", m.balance_db},
            {"bands_db", band_values_json(m.bands_db)},
            {"tonal_db", band_values_json(m.tonal_db)}};
}

// The eq arrays hold one entry per band, in band order. The domain indexes bands by slot, so an
// entry out of place is refused rather than reordered.
inline const json& eq_entry(const json& eq, std::size_t slot) {
    const json& e = eq[slot];
    if (!e.is_object()) bad("eq entry is not an object");
    if (integer<int>(e, "band", 1, kEqBands) != static_cast<int>(slot) + 1) bad("eq bands out of order");
    return e;
}

inline const json& eq_array(const json& o) {
    const json& eq = field(o, "eq");
    if (!eq.is_array() || eq.size() != kEqBands) bad("eq must hold 5 bands");
    return eq;
}

// defs.json Params. Each band's kind must be the fixed kind of its slot, kEqBandKinds. bypass is not
// part of Params. The wire codec reads it from track_state.
inline UserParams user_params(const json& o) {
    UserParams p;
    p.level = quantity<LevelDb>(o, "level_db");
    p.pan = quantity<Pan>(o, "pan");
    p.width = quantity<SideDb>(o, "width_db");
    const json& eq = eq_array(o);
    for (std::size_t i = 0; i < kEqBands; ++i) {
        const json& e = eq_entry(eq, i);
        if (enumerated<EqBandKind>(e, "kind", kEqBandKind) != kEqBandKinds[i]) bad("eq kind does not match its band");
        p.eq[i] = {quantity<EqFreq>(e, "freq_hz"), quantity<EqGain>(e, "gain_db"), quantity<EqQ>(e, "q")};
    }
    return p;
}

inline json user_params_json(const UserParams& p) {
    json eq = json::array();
    for (std::size_t i = 0; i < kEqBands; ++i)
        eq.push_back({{"band", i + 1},
                      {"kind", name(kEqBandKinds[i], kEqBandKind)},
                      {"freq_hz", p.eq[i].freq.value()},
                      {"gain_db", p.eq[i].gain.value()},
                      {"q", p.eq[i].q.value()}});
    return {{"level_db", p.level.value()}, {"pan", p.pan.value()}, {"width_db", p.width.value()}, {"eq", eq}};
}

// defs.json AgentOffsets. The schema puts no range on an offset, so neither does this reader. The
// track bounds a received layer with check_layer() before it plays (architecture section 4).
inline AgentLayer agent_layer(const json& o) {
    if (!o.is_object()) bad("layer is not an object");
    AgentLayer l;
    l.level = {number(o, "level_db")};
    l.pan = {number(o, "pan")};
    l.width = {number(o, "width_db")};
    l.makeup = {number(o, "makeup_db")};
    const json& eq = eq_array(o);
    for (std::size_t i = 0; i < kEqBands; ++i) {
        const json& e = eq_entry(eq, i);
        l.eq[i] = {{number(e, "gain_db")}, {number(e, "freq_oct")}, {number(e, "q_log2")}};
    }
    return l;
}

inline json agent_layer_json(const AgentLayer& l) {
    json eq = json::array();
    for (std::size_t i = 0; i < kEqBands; ++i)
        eq.push_back({{"band", i + 1}, {"gain_db", l.eq[i].gain.v}, {"freq_oct", l.eq[i].freq.v}, {"q_log2", l.eq[i].q.v}});
    return {{"level_db", l.level.v}, {"pan", l.pan.v}, {"width_db", l.width.v}, {"eq", eq}, {"makeup_db", l.makeup.v}};
}

} // namespace sp::codec
