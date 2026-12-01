// The wire codec and base64 (sp/wire_codec.h). Every schemas/examples wire example round-trips in its
// direction, every invalid one is refused, and envelope, size and direction rules hold. Added with P10,
// issue #20. The track_state bypass cases came with issue #64.
#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <nlohmann/json.hpp>
#include "sp/wire_codec.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace sp;
using namespace sp::wire;

namespace {

// Direction of each wire type, as validate.sh's TO_HUB and TO_TRACK lists.
const std::set<std::string> kToHubTypes{"hello", "track_state", "layer_ack", "window_result", "window_abort", "heartbeat"};
const std::set<std::string> kToTrackTypes{"welcome", "reject", "layer_set", "window_arm", "window_cancel", "agent_enable", "bye", "heartbeat"};

// "wire.track_state+trial.json" -> "track_state"
std::string wire_type(const fs::path& p) {
    std::string stem = p.stem().string();
    stem = stem.substr(stem.find('.') + 1);
    return stem.substr(0, stem.find('+'));
}

std::vector<fs::path> examples(const fs::path& dir) {
    std::vector<fs::path> out;
    for (const auto& e : fs::directory_iterator(dir))
        if (e.path().extension() == ".json" && e.path().filename().string().starts_with("wire.")) out.push_back(e.path());
    std::sort(out.begin(), out.end());
    return out;
}

json read_json(const fs::path& p) {
    std::ifstream in(p);
    return json::parse(in);
}

template <class Msg>
bool is_envelope(const Parsed<Msg>& p) { return std::holds_alternative<Envelope<Msg>>(p); }

template <class Msg>
std::string describe(const Parsed<Msg>& p) {
    if (const auto* m = std::get_if<Malformed>(&p)) return "malformed: " + m->why;
    if (const auto* u = std::get_if<UnknownType>(&p)) return "unknown type: " + u->type;
    return "envelope";
}

// Parse, serialize, and require the output to be the same JSON value as the input.
template <class Msg>
std::string round_trip(const Parsed<Msg>& parsed, const json& original) {
    INFO(describe(parsed));
    REQUIRE(is_envelope(parsed));
    const std::string out = serialize(std::get<Envelope<Msg>>(parsed));
    CHECK(out.find('\n') == std::string::npos);
    CHECK(json::parse(out) == original);
    return out;
}

const Metrics kMetrics = [] {
    Metrics m;
    m.lufs = -16.0;
    m.true_peak_db = -3.0;
    m.crest_factor_db = 9.0;
    m.phase_correlation = 0.5;
    m.bands_db.fill(-30.0);
    m.tonal_db.fill(-6.0);
    return m;
}();

std::string bye_line(std::size_t total_bytes) {
    const std::string head = R"({"v":1,"id":1,"t":"bye","why":")", tail = R"("})";
    return head + std::string(total_bytes - head.size() - tail.size(), 'x') + tail;
}

} // namespace

TEST_CASE("every wire example round-trips in each direction it travels") {
    const fs::path out_dir = SP_CODEC_OUT_DIR;
    fs::create_directories(out_dir);
    const auto files = examples(SP_SCHEMAS_DIR "/examples");
    std::set<std::string> covered, all = kToHubTypes;
    all.insert(kToTrackTypes.begin(), kToTrackTypes.end());
    for (const auto& path : files) covered.insert(wire_type(path));
    CHECK(covered == all);
    for (const auto& path : files) {
        DYNAMIC_SECTION(path.filename().string()) {
            const json original = read_json(path);
            const std::string line = original.dump();
            const std::string type = wire_type(path);
            REQUIRE((kToHubTypes.contains(type) || kToTrackTypes.contains(type)));
            std::string out;
            if (kToHubTypes.contains(type)) out = round_trip(parse_to_hub(line), original);
            if (kToTrackTypes.contains(type)) out = round_trip(parse_to_track(line), original);
            // The ajv step in tests.cmake validates this file against the schema and its union.
            std::ofstream(out_dir / path.filename()) << out << '\n';
        }
    }
}

TEST_CASE("every invalid wire example is refused at parse") {
    const auto files = examples(SP_SCHEMAS_DIR "/examples/invalid");
    REQUIRE(!files.empty());
    for (const auto& path : files) {
        DYNAMIC_SECTION(path.filename().string()) {
            const std::string line = read_json(path).dump();
            const std::string type = wire_type(path);
            if (kToHubTypes.contains(type)) CHECK(std::holds_alternative<Malformed>(parse_to_hub(line)));
            if (kToTrackTypes.contains(type)) CHECK(std::holds_alternative<Malformed>(parse_to_track(line)));
        }
    }
}

TEST_CASE("a line over 4 MiB is refused and a line of exactly 4 MiB is not") {
    CHECK(is_envelope(parse_to_track(bye_line(kMaxLineBytes))));
    CHECK(std::holds_alternative<Malformed>(parse_to_track(bye_line(kMaxLineBytes + 1))));
    CHECK(is_envelope(parse_to_track(bye_line(kMaxLineBytes) + "\n")));
}

TEST_CASE("an unknown t is skipped and reported with its name") {
    const auto p = parse_to_hub(R"({"v":1,"id":3,"t":"future_thing","x":[1,2]})");
    REQUIRE(std::holds_alternative<UnknownType>(p));
    CHECK(std::get<UnknownType>(p).type == "future_thing");
}

TEST_CASE("a known type sent the wrong way is malformed, not unknown") {
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(R"({"v":1,"id":3,"t":"bye","why":"x"})")));
    CHECK(std::holds_alternative<Malformed>(parse_to_track(R"({"v":1,"id":3,"t":"window_abort","window":1,"reason":"overrun"})")));
}

TEST_CASE("envelope problems are malformed") {
    CHECK(std::holds_alternative<Malformed>(parse_to_track("not json")));
    CHECK(std::holds_alternative<Malformed>(parse_to_track("[1]")));
    CHECK(std::holds_alternative<Malformed>(parse_to_track(R"({"v":2,"id":1,"t":"bye","why":"x"})")));
    CHECK(std::holds_alternative<Malformed>(parse_to_track(R"({"v":1,"id":-1,"t":"bye","why":"x"})")));
    CHECK(std::holds_alternative<Malformed>(parse_to_track(R"({"v":1,"t":"bye","why":"x"})")));
    CHECK(std::holds_alternative<Malformed>(parse_to_track(R"({"v":1,"id":1,"re":"7","t":"bye","why":"x"})")));
    CHECK(std::holds_alternative<Malformed>(parse_to_track(R"({"v":1,"id":1,"t":"bye"})")));
}

TEST_CASE("unknown fields are ignored and not written back") {
    const auto p = parse_to_track(R"({"v":1,"id":4,"re":2,"t":"agent_enable","enabled":true,"added_in_v1_1":{"a":1}})");
    REQUIRE(is_envelope(p));
    const auto& e = std::get<Envelope<ToTrack>>(p);
    CHECK(e.id.v == 4);
    CHECK(e.re->v == 2);
    CHECK(std::get<AgentEnable>(e.body).enabled);
    CHECK(json::parse(serialize(e)) == json{{"v", 1}, {"id", 4}, {"re", 2}, {"t", "agent_enable"}, {"enabled", true}});
}

TEST_CASE("a heartbeat never carries re") {
    const Envelope<ToTrack> pong{Seq{9}, Seq{8}, Heartbeat{true, 41}};
    CHECK(json::parse(serialize(pong)) == json{{"v", 1}, {"id", 9}, {"t", "pong"}, {"n", 41}});
}

TEST_CASE("layer_set carries the layer for trial and restore only") {
    AgentLayer layer;
    layer.level = {1.5};
    const auto set = [&](LayerOp op) { return json::parse(serialize(Envelope<ToTrack>{Seq{1}, {}, LayerSet{TrialId{3}, op, layer, 50, 4}})); };
    CHECK(set(LayerOp::Trial).contains("layer"));
    CHECK(set(LayerOp::Restore).contains("layer"));
    CHECK_FALSE(set(LayerOp::Commit).contains("layer"));
    CHECK_FALSE(set(LayerOp::Rollback).contains("layer"));
    CHECK(is_envelope(parse_to_track(R"({"v":1,"id":7,"t":"layer_set","trial":1,"op":"commit","ramp_ms":50,"layer_rev":5})")));
    CHECK(std::holds_alternative<Malformed>(parse_to_track(R"({"v":1,"id":7,"t":"layer_set","trial":1,"op":"trial","ramp_ms":50,"layer_rev":5})")));
}

TEST_CASE("track_state refuses eq bands out of order or of the wrong kind") {
    json j = read_json(SP_SCHEMAS_DIR "/examples/wire.track_state.json");
    json swapped = j;
    std::swap(swapped["user"]["eq"][1], swapped["user"]["eq"][2]);
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(swapped.dump())));
    json wrong_kind = j;
    wrong_kind["user"]["eq"][0]["kind"] = "bell";
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(wrong_kind.dump())));
    json level_out_of_range = j;
    level_out_of_range["user"]["level_db"] = 12.5;
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(level_out_of_range.dump())));
}

TEST_CASE("track_state carries bypass, and a track that leaves it out is not bypassed") {
    json j = read_json(SP_SCHEMAS_DIR "/examples/wire.track_state.json");
    const auto bypass = [](const json& line) {
        const auto p = parse_to_hub(line.dump());
        REQUIRE(is_envelope(p));
        return std::get<TrackState>(std::get<Envelope<ToHub>>(p).body).user.bypass;
    };
    j["bypass"] = true;
    CHECK(bypass(j));
    round_trip(parse_to_hub(j.dump()), j);
    j.erase("bypass");
    CHECK_FALSE(bypass(j));
    j["bypass"] = "yes";
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(j.dump())));
}

TEST_CASE("a 768 x 30 cell matrix round-trips bit for bit") {
    constexpr std::size_t frames = 768;
    std::mt19937 rng(20);
    std::uniform_real_distribution<float> power(0.0f, 1.0f);
    std::vector<float> data(frames * kCells);
    for (auto& x : data) x = power(rng);
    data[0] = 0.0f;
    data[1] = std::numeric_limits<float>::denorm_min();
    data[2] = std::numeric_limits<float>::max();
    const auto cells = CellMatrix::make(frames, data);
    REQUIRE(cells);
    const Envelope<ToHub> sent{Seq{6}, Seq{8}, WindowResult{WindowId{2}, kMetrics, *cells, false}};

    const auto p = parse_to_hub(serialize(sent));
    INFO(describe(p));
    REQUIRE(is_envelope(p));
    const auto& got = std::get<WindowResult>(std::get<Envelope<ToHub>>(p).body);
    CHECK(got.cells.frames() == frames);
    REQUIRE(got.cells.data().size() == data.size());
    CHECK(std::memcmp(got.cells.data().data(), data.data(), data.size() * sizeof(float)) == 0);
}

TEST_CASE("window_result refuses cells that do not match frames or are not powers") {
    json j = read_json(SP_SCHEMAS_DIR "/examples/wire.window_result.json");
    json more_frames = j;
    more_frames["frames"] = 3;
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(more_frames.dump())));
    json not_base64 = j;
    not_base64["cells_f32le_b64"] = "@@@@";
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(not_base64.dump())));

    std::vector<float> negative(kCells, 1.0f);
    negative[5] = -1.0f;
    json neg = j;
    neg["frames"] = 1;
    neg["cells_f32le_b64"] = base64_encode(std::as_bytes(std::span(negative)));
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(neg.dump())));
    std::vector<float> nan(kCells, 1.0f);
    nan[0] = std::numeric_limits<float>::quiet_NaN();
    neg["cells_f32le_b64"] = base64_encode(std::as_bytes(std::span(nan)));
    CHECK(std::holds_alternative<Malformed>(parse_to_hub(neg.dump())));
}

TEST_CASE("base64 matches the RFC 4648 test vectors and refuses non-canonical text") {
    const auto enc = [](std::string_view s) { return base64_encode(std::as_bytes(std::span(s.data(), s.size()))); };
    const auto dec = [](std::string_view s) -> std::optional<std::string> {
        const auto b = base64_decode(s);
        if (!b) return std::nullopt;
        return std::string(reinterpret_cast<const char*>(b->data()), b->size());
    };
    const std::pair<std::string_view, std::string_view> vectors[] = {
        {"", ""}, {"f", "Zg=="}, {"fo", "Zm8="}, {"foo", "Zm9v"}, {"foob", "Zm9vYg=="}, {"fooba", "Zm9vYmE="}, {"foobar", "Zm9vYmFy"}};
    for (const auto& [plain, coded] : vectors) {
        CHECK(enc(plain) == coded);
        CHECK(dec(coded) == std::string(plain));
    }
    for (std::string_view bad : {"Zg=", "Zg", "Zh==", "Zm9=", "Z===", "=Zg=", "Zm 9", "Zm9v\n", "Zg==Zg=="})
        CHECK_FALSE(base64_decode(bad));
}
