// The MCP codec (sp/mcp_codec.h). Every schemas/examples tools example round-trips, every invalid one
// is refused for the reason its name gives, and parse_call keeps the input schemas' defaults, item
// counts, id patterns and unknown-field rule. Added with P11, issue #21. P26 (issue #36) added the
// sp_measure warnings case.
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <nlohmann/json.hpp>
#include "../support/snapshots.h"
#include "sp/mcp_codec.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace sp;
using namespace sp::mcp;

namespace {

// "tools.sp_apply.output+dry_run.json" -> {"sp_apply", "output"}
std::pair<std::string, std::string> tool_and_side(const fs::path& p) {
    std::string stem = p.stem().string();
    stem = stem.substr(stem.find('.') + 1);
    stem = stem.substr(0, stem.find('+'));
    const auto dot = stem.find('.');
    return {stem.substr(0, dot), stem.substr(dot + 1)};
}

// "...+eq_move_without_delta.json" -> "eq_move_without_delta"
std::string variant_of(const fs::path& p) {
    const std::string stem = p.stem().string();
    const auto plus = stem.find('+');
    return plus == std::string::npos ? "" : stem.substr(plus + 1);
}

std::vector<fs::path> tool_examples(const fs::path& dir) {
    std::vector<fs::path> out;
    for (const auto& e : fs::directory_iterator(dir))
        if (e.path().extension() == ".json" && e.path().filename().string().starts_with("tools.")) out.push_back(e.path());
    std::sort(out.begin(), out.end());
    return out;
}

json read_json(const fs::path& p) {
    std::ifstream in(p);
    return json::parse(in);
}

// What parsing one side of a tool call gave: the value written back as JSON, or the refusal.
struct Read { bool ok = false; std::string text; };

template <class Response>
Read output_as(std::string_view text) {
    const auto parsed = parse_response<Response>(text);
    if (const auto* refused = std::get_if<Invalid>(&parsed)) return {false, refused->why};
    const auto& response = std::get<Response>(parsed);
    // The CallToolResult carries the same JSON as structuredContent and as its one text block.
    const json result = json::parse(tool_result(response));
    CHECK(result.size() == 2u);
    CHECK(result["structuredContent"] == json::parse(encode(response)));
    REQUIRE(result["content"].size() == 1u);
    CHECK(result["content"][0]["type"] == "text");
    CHECK(json::parse(result["content"][0]["text"].get<std::string>()) == result["structuredContent"]);
    return {true, encode(response)};
}

Read read_output(const std::string& tool, std::string_view text) {
    if (tool == kToolStatus) return output_as<StatusResponse>(text);
    if (tool == kToolMeasure) return output_as<MeasureResponse>(text);
    if (tool == kToolApply) return output_as<ApplyResponse>(text);
    if (tool == kToolResolve) return output_as<ResolveResponse>(text);
    FAIL("no response type for " << tool);
    return {};
}

Read read_input(const std::string& tool, std::string_view text) {
    const auto parsed = parse_call(tool, text);
    if (const auto* refused = std::get_if<Invalid>(&parsed)) return {false, refused->why};
    REQUIRE(std::holds_alternative<Request>(parsed));
    return {true, std::visit([](const auto& r) { return encode(r); }, std::get<Request>(parsed))};
}

Read read_side(const fs::path& path, std::string_view text) {
    const auto [tool, side] = tool_and_side(path);
    return side == "input" ? read_input(tool, text) : read_output(tool, text);
}

template <class T>
T parsed_request(std::string_view tool, std::string_view arguments) {
    const auto p = parse_call(tool, arguments);
    if (const auto* refused = std::get_if<Invalid>(&p)) FAIL(refused->why);
    REQUIRE(std::holds_alternative<Request>(p));
    REQUIRE(std::holds_alternative<T>(std::get<Request>(p)));
    return std::get<T>(std::get<Request>(p));
}

std::string refusal(std::string_view tool, std::string_view arguments) {
    const auto p = parse_call(tool, arguments);
    REQUIRE(std::holds_alternative<Invalid>(p));
    return std::get<Invalid>(p).why;
}

const std::string kApplyInput = read_json(SP_SCHEMAS_DIR "/examples/tools.sp_apply.input.json").dump();

} // namespace

TEST_CASE("every tools example round-trips") {
    const fs::path out_dir = SP_CODEC_OUT_DIR;
    fs::create_directories(out_dir);
    const auto files = tool_examples(SP_SCHEMAS_DIR "/examples");
    std::set<std::pair<std::string, std::string>> covered;
    for (const auto& path : files) covered.insert(tool_and_side(path));
    CHECK(covered.size() == 8u);   // sp_status, sp_measure, sp_apply and sp_resolve, input and output
    for (const auto& path : files) {
        DYNAMIC_SECTION(path.filename().string()) {
            const json original = read_json(path);
            const Read read = read_side(path, original.dump());
            INFO(read.text);
            REQUIRE(read.ok);
            CHECK(json::parse(read.text) == original);
            // The ajv step in tests.cmake validates this file against its schema in schemas/tools/.
            std::ofstream(out_dir / path.filename()) << read.text << '\n';
        }
    }
}

TEST_CASE("every invalid tools example is refused for the reason its name gives") {
    const std::map<std::string, std::string> reason{
        {"band_out_of_range", "moves[0]: band out of range"},
        {"eq_move_without_delta", "moves[0]: eq move needs gain_db, freq_oct or q_log2"},
        {"missing_based_on", "missing based_on"},
        {"wait_s_over_25", "wait_s out of range"},
        {"committed_without_verification", "verification"},
        {"missing_next_action", "missing next_action"},
        {"commit_without_trial", "trial_id is required for commit and rollback"},
        {"reach_excludes_zero", "tracks[1]: pan must have lo <= 0 <= hi"},
        {"track_without_reach", "tracks[0]: missing reach"},
    };
    const auto files = tool_examples(SP_SCHEMAS_DIR "/examples/invalid");
    REQUIRE(files.size() == reason.size());
    for (const auto& path : files) {
        DYNAMIC_SECTION(path.filename().string()) {
            const Read read = read_side(path, read_json(path).dump());
            CHECK_FALSE(read.ok);
            REQUIRE(reason.contains(variant_of(path)));
            INFO(read.text);
            CHECK(read.text.find(reason.at(variant_of(path))) != std::string::npos);
        }
    }
}

TEST_CASE("unknown fields are refused at any depth, as additionalProperties is false") {
    json top = json::parse(kApplyInput);
    top["note"] = "hi";
    CHECK(refusal(kToolApply, top.dump()) == "unknown field note");
    json nested = json::parse(kApplyInput);
    nested["moves"][1]["band"] = 2;
    CHECK(refusal(kToolApply, nested.dump()) == "unknown field moves[1].band");
    CHECK(refusal(kToolStatus, R"({"verbose":true})") == "unknown field verbose");
    // A field that belongs to another shape of a oneOf is refused too.
    json overlap_target = json::parse(kApplyInput);
    overlap_target["expect"][0]["target"] = -6;
    CHECK(refusal(kToolApply, overlap_target.dump()) == "unknown field expect[0].target");
}

TEST_CASE("an sp_measure reply with an empty warnings list reads, as the schema allows it") {
    json waiting = read_json(SP_SCHEMAS_DIR "/examples/tools.sp_measure.output+waiting.json");
    REQUIRE_FALSE(waiting.contains("warnings"));
    waiting["warnings"] = json::array();
    const Read read = output_as<MeasureResponse>(waiting.dump());
    INFO(read.text);
    CHECK(read.ok);
    // Only an empty list is let through: an unknown field beside it is still refused.
    waiting["note"] = "hi";
    CHECK(output_as<MeasureResponse>(waiting.dump()).text == "unknown field note");
}

TEST_CASE("left-out arguments read as the schema defaults") {
    parsed_request<StatusRequest>(kToolStatus, "");
    parsed_request<StatusRequest>(kToolStatus, "{}");
    const auto m = parsed_request<MeasureRequest>(kToolMeasure, "");
    CHECK(m.wait_s == 20);
    CHECK_FALSE(m.loops);
    CHECK_FALSE(m.fresh);
    json apply = json::parse(kApplyInput);
    apply.erase("wait_s");
    apply.erase("dry_run");
    const auto a = parsed_request<ApplyRequest>(kToolApply, apply.dump());
    CHECK(a.wait_s == 20);
    CHECK_FALSE(a.dry_run);
    const auto r = parsed_request<ResolveRequest>(kToolResolve, R"({"action":"revert_all"})");
    CHECK(r.action == ResolveAction::RevertAll);
    CHECK_FALSE(r.trial);
}

TEST_CASE("an integer field takes an integral float, as JSON Schema does") {
    CHECK(parsed_request<MeasureRequest>(kToolMeasure, R"({"wait_s":20.0})").wait_s == 20);
    CHECK(refusal(kToolMeasure, R"({"wait_s":20.5})") == "wait_s is not an integer");
    CHECK(refusal(kToolMeasure, R"({"loops":0})") == "loops out of range");
}

TEST_CASE("the request carries what the agent asked for") {
    const auto a = parsed_request<ApplyRequest>(kToolApply, kApplyInput);
    CHECK(a.based_on == SnapshotId{42});
    REQUIRE(a.moves.size() == 2u);
    const auto& eq = std::get<EqMove>(a.moves[0]);
    CHECK(eq.track().str() == "trk_7be204");
    CHECK(eq.band().one_based() == 3);
    CHECK(eq.gain()->v == -4.0);
    CHECK(eq.freq()->v == -0.1);
    CHECK_FALSE(eq.q());
    CHECK(std::get<LevelMove>(a.moves[1]).delta.v == 1.0);
    REQUIRE(a.expect.size() == 2u);
    const auto& overlap = std::get<OverlapExpect>(a.expect[0]);
    CHECK(overlap.a.str() == "trk_a3f9c1");
    CHECK(overlap.b.str() == "trk_7be204");
    CHECK(overlap.band == Band::UpperMid);
    CHECK(std::get<ScalarExpect>(a.expect[1]).metric == ScalarMetric::Lufs);
    CHECK(parsed_request<ResolveRequest>(kToolResolve, R"({"action":"commit","trial_id":"trial_17"})").trial == TrialId{17});
}

TEST_CASE("ids follow their patterns") {
    json apply = json::parse(kApplyInput);
    for (const char* bad : {"snap_42", "snap_", "snapshot_042", "snap_04a", "snap_99999999999999999999"}) {
        apply["based_on"] = bad;
        INFO(bad);
        CHECK(std::holds_alternative<Invalid>(parse_call(kToolApply, apply.dump())));
    }
    apply["based_on"] = "snap_1000";
    CHECK(parsed_request<ApplyRequest>(kToolApply, apply.dump()).based_on == SnapshotId{1000});
    CHECK(refusal(kToolResolve, R"({"action":"commit","trial_id":"trial_"})") == "trial_id must be trial_ and digits");
    json track = json::parse(kApplyInput);
    track["moves"][1]["track_id"] = "trk_A3F9C1";
    CHECK(refusal(kToolApply, track.dump()) == "moves[1]: track_id is not trk_ and 6 hex");
}

TEST_CASE("reason is limited to 200 code points, not bytes") {
    std::string accents;
    for (int i = 0; i < kMaxReasonChars; ++i) accents += "\xc3\xa9";   // U+00E9, two bytes each
    json apply = json::parse(kApplyInput);
    apply["reason"] = accents;
    CHECK(parsed_request<ApplyRequest>(kToolApply, apply.dump()).reason == accents);
    apply["reason"] = accents + "e";
    CHECK(refusal(kToolApply, apply.dump()) == "reason is over 200 characters");
}

TEST_CASE("arrays keep the schema's item counts") {
    json apply = json::parse(kApplyInput);
    apply["moves"] = json::array();
    CHECK(refusal(kToolApply, apply.dump()) == "moves must hold 1 to 4 items");
    apply = json::parse(kApplyInput);
    for (int i = 0; i < 5; ++i) apply["expect"].push_back(apply["expect"][1]);
    CHECK(refusal(kToolApply, apply.dump()) == "expect must hold 1 to 6 items");
}

TEST_CASE("arguments that are not a JSON object, and unknown tools") {
    CHECK(refusal(kToolMeasure, "not json") == "not JSON");
    CHECK(refusal(kToolMeasure, "[]") == "not an object");
    CHECK(refusal(kToolApply, "{\"reason\":\"\xff\"}") == "not JSON");   // ill-formed UTF-8
    const auto p = parse_call("sp_projects", "{}");
    REQUIRE(std::holds_alternative<UnknownTool>(p));
    CHECK(std::get<UnknownTool>(p).name == "sp_projects");
}

TEST_CASE("refused arguments are a tool result with next_action, not a JSON-RPC error") {
    const json result = json::parse(tool_error(Invalid{"moves[0]: band out of range"}, LoopPhase::Ready, NextAction::ProposeMove));
    CHECK(result["isError"] == true);
    CHECK_FALSE(result.contains("structuredContent"));
    REQUIRE(result["content"].size() == 1u);
    CHECK(result["content"][0]["type"] == "text");
    CHECK(json::parse(result["content"][0]["text"].get<std::string>()) ==
          json{{"error", "invalid_arguments"}, {"message", "moves[0]: band out of range"}, {"phase", "ready"}, {"next_action", "propose_move"}});
}

TEST_CASE("replies built from the hub's own types encode and read back") {
    SnapshotBuilder builder;
    test::FixtureTrack vocal("trk_a3f9c1");
    vocal.name = "Lead Vocal";
    vocal.group = "Vocals";
    vocal.m.lufs = -16.2;
    WindowSpec spec;
    spec.id = WindowId{1};
    spec.start = SamplePos{768000};
    spec.length_samples = 384000;
    const auto snap = test::build_snapshot(builder, Metrics{}, {vocal}, spec);
    const SnapshotView view = SnapshotView::of(*snap);

    const GuardrailEngine engine{Limits{}};
    UserParams user;
    user.pan = *Pan::make(-0.9);
    const AgentLayer agent;
    const TrackReach reach = engine.reach(user, agent);
    const Reach shown = Reach::of(reach);
    CHECK(shown.pan.lo() == reach.pan.lo());
    CHECK(shown.pan.hi() == reach.pan.hi());
    CHECK(shown.eq[4].q_log2.hi() == reach.eq[4].q_log2.hi());

    StatusResponse status{SessionId{}, "Chorus", LoopPhase::Ready, NextAction::ProposeMove, std::nullopt,
                          TransportStatus{true, true, LoopBars{17, 21}, 120.0, 3, 4}, Budget{0, 4}, engine.limits(),
                          {TrackStatus{test::track_id("trk_a3f9c1"), "Lead Vocal", Role::Track, "Vocals", true, true, user, agent,
                                       effective(user, agent, true), shown}},
                          {}, snap->id(), std::nullopt};
    const auto status_back = parse_response<StatusResponse>(encode(status));
    REQUIRE(std::holds_alternative<StatusResponse>(status_back));
    CHECK(encode(std::get<StatusResponse>(status_back)) == encode(status));
    CHECK(json::parse(encode(status))["transport"]["time_signature"] == "3/4");

    const MeasureResponse measure{LoopPhase::Ready, NextAction::ProposeMove, std::nullopt,
                                  Progress::of(MeasureProgress{WindowId{1}, 500, 400, 1, 1}), view, std::nullopt, std::nullopt,
                                  {Warning{"masking_unverified_host", "Masking is off in this DAW."}}};
    CHECK(measure.progress->fraction == 1.0);
    const json measured = json::parse(encode(measure));
    CHECK(measured["snapshot"]["snapshot_id"] == "snap_001");
    CHECK(measured["snapshot"]["window"]["seconds"] == 8.0);
    CHECK(measured["snapshot"]["window"]["start_sample"] == 768000);
    CHECK(measured["snapshot"]["tracks"][0]["metrics"]["lufs"] == -16.2);
    CHECK(measured["warnings"][0]["code"] == "masking_unverified_host");
    const auto measure_back = parse_response<MeasureResponse>(measured.dump());
    REQUIRE(std::holds_alternative<MeasureResponse>(measure_back));
    CHECK(encode(std::get<MeasureResponse>(measure_back)) == encode(measure));
}

TEST_CASE("an apply reply names each move's outcome from its clamp") {
    const auto vocal = test::track_id("trk_a3f9c1");
    const Move asked = LevelMove{vocal, DbDelta{5.0}};
    const ApplyResponse reply{ApplyResponse::DryRun{SnapshotId{42}},
                              {MoveOutcome{0, asked, MoveApplied{LevelMove{vocal, DbDelta{3.0}}, ClampReason::Step}},
                               MoveOutcome{1, asked, MoveApplied{asked, ClampReason::None}},
                               MoveOutcome{2, asked, Rejection::DuplicateControl}},
                              LoopPhase::Ready, NextAction::ProposeMove, std::nullopt, Budget{0, 4}};
    const json j = json::parse(encode(reply));
    CHECK(j["status"] == "dry_run");
    CHECK(j["moves"][0] == json{{"index", 0}, {"outcome", "clamped"}, {"clamp", "step"}, {"requested", {{"kind", "level"}, {"track_id", "trk_a3f9c1"}, {"delta_db", 5.0}}},
                                {"applied", {{"kind", "level"}, {"track_id", "trk_a3f9c1"}, {"delta_db", 3.0}}}});
    CHECK(j["moves"][1]["outcome"] == "accepted");
    CHECK_FALSE(j["moves"][1].contains("clamp"));
    CHECK(j["moves"][2]["outcome"] == "rejected");
    CHECK(j["moves"][2]["rejection"] == "duplicate_control");
    CHECK_FALSE(j["moves"][2].contains("applied"));
}
