// Hub::on_mcp: the JSON-RPC methods, protocol versions, the bearer token and tools/call, as a client sends them.
// Added with P25, issue #35.
#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <sstream>
#include <string>
#include "fakes.h"
#include "sp/mcp_codec.h"

using namespace sp;
using json = nlohmann::json;

namespace {

json schema_file(const std::string& name) {
    std::ifstream f(std::string(SP_SCHEMAS_DIR) + "/tools/" + name);
    REQUIRE(f);
    std::stringstream s;
    s << f.rdbuf();
    return json::parse(s.str());
}

json call_status(test::HubRig& rig, const json& arguments = json::object()) {
    json r = rig.call("tools/call", {{"name", "sp_status"}, {"arguments", arguments}});
    REQUIRE(r.contains("result"));
    return r["result"];
}

} // namespace

TEST_CASE("Without the install's token every request is a 401 that reveals nothing") {
    test::HubRig rig;
    const std::string list = R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})";
    for (auto bearer : {std::optional<std::string_view>{}, std::optional<std::string_view>{"wrong"},
                        std::optional<std::string_view>{std::string_view(test::kToken).substr(1)}}) {
        ports::McpReply r = rig.post(list, bearer);
        CHECK(r.status == 401);
        CHECK(r.body.empty());
        CHECK(rig.audit.last()["status"] == 401);
    }
    rig.token.token.clear();   // an unreadable token file refuses everyone
    CHECK(rig.post(list).status == 401);
    rig.token.token = test::kToken;
    CHECK(rig.post(list).status == 200);
}

TEST_CASE("server/discover advertises the four versions and the tools capability") {
    test::HubRig rig;
    json r = rig.call("server/discover");
    CHECK(r["id"] == 1);
    CHECK(r["result"]["supportedVersions"] == json::array({"2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26"}));
    CHECK(r["result"]["capabilities"] == json{{"tools", json::object()}});
    CHECK(r["result"]["_meta"]["io.modelcontextprotocol/serverInfo"]["name"] == "sonic-portal");
    CHECK(rig.audit.last()["method"] == "server/discover");
    CHECK_FALSE(rig.audit.last().contains("error"));
}

TEST_CASE("initialize echoes each supported version and offers 2025-11-25 for any other") {
    test::HubRig rig;
    for (const char* v : {"2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26"}) {
        json r = rig.call("initialize", {{"protocolVersion", v}, {"capabilities", json::object()}});
        CHECK(r["result"]["protocolVersion"] == v);
        CHECK(r["result"]["capabilities"] == json{{"tools", json::object()}});
        CHECK(r["result"]["serverInfo"]["version"] == "0.1.0");
    }
    CHECK(rig.call("initialize", {{"protocolVersion", "2024-11-05"}})["result"]["protocolVersion"] == "2025-11-25");
    CHECK(rig.call("initialize")["result"]["protocolVersion"] == "2025-11-25");
}

TEST_CASE("An MCP-Protocol-Version header outside the four is a 400") {
    test::HubRig rig;
    const std::string ping = R"({"jsonrpc":"2.0","id":"a","method":"ping"})";
    CHECK(rig.post(ping, test::kToken, "2024-11-05").status == 400);
    ports::McpReply ok = rig.post(ping, test::kToken, "2025-06-18");
    CHECK(ok.status == 200);
    CHECK(json::parse(ok.body) == json{{"jsonrpc", "2.0"}, {"id", "a"}, {"result", json::object()}});
}

TEST_CASE("A notification or a client's response is a 202 with no body") {
    test::HubRig rig;
    ports::McpReply r = rig.post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    CHECK(r.status == 202);
    CHECK(r.body.empty());
    CHECK(rig.audit.last()["method"] == "notifications/initialized");
    CHECK(rig.post(R"({"jsonrpc":"2.0","id":7,"result":{}})").status == 202);
    CHECK(rig.post(R"({"jsonrpc":"2.0","id":8,"error":{"code":-1,"message":"no"}})").status == 202);
}

TEST_CASE("Malformed messages get the JSON-RPC error codes") {
    test::HubRig rig;
    auto code = [&](const std::string& body) {
        json r = json::parse(rig.post(body).body);
        return r["error"]["code"].get<int>();
    };
    CHECK(code("{not json") == -32700);
    CHECK(code(R"([{"jsonrpc":"2.0","id":1,"method":"ping"}])") == -32600);
    CHECK(code(R"({"jsonrpc":"2.0","id":null,"method":"ping"})") == -32600);
    CHECK(code(R"({"jsonrpc":"1.0","id":1,"method":"ping"})") == -32600);
    CHECK(code(R"({"jsonrpc":"2.0","id":1,"method":7})") == -32600);
    CHECK(code(R"({"jsonrpc":"2.0","id":1,"method":"ping","params":[]})") == -32602);
    CHECK(code(R"({"jsonrpc":"2.0","id":1,"method":"resources/list"})") == -32601);
    CHECK(rig.audit.last()["error"] == -32601);
}

TEST_CASE("tools/list lists sp_status and sp_measure, with the input schemas from schemas/tools") {
    test::HubRig rig;
    json tools = rig.call("tools/list")["result"]["tools"];
    REQUIRE(tools.size() == 2);
    for (const json& t : tools) {
        CHECK(t["annotations"] == json{{"readOnlyHint", true}, {"openWorldHint", false}});
        json schema = schema_file(t["name"].get<std::string>() + ".input.json");
        for (const char* meta : {"$schema", "$id", "title", "description"}) schema.erase(meta);
        CHECK(t["inputSchema"] == schema);
    }
    CHECK(tools[0]["name"] == "sp_status");
    CHECK(tools[1]["name"] == "sp_measure");

    // Every unit an agent could misread is spelled out. O1 saw an agent read beats as bars.
    const std::string status = tools[0]["description"];
    for (const char* unit : {"decibels", "-1 is hard left", "hertz", "octaves", "log2 of the Q ratio",
                             "quarter notes per minute", "bar numbers, not beats", "fractional"})
        CHECK(status.find(unit) != std::string::npos);
    const std::string measure = tools[1]["description"];
    for (const char* unit : {"seconds", "LUFS", "dBTP", "decibels", "hertz", "-1 to +1", "user_prompt", "fresh: true",
                             "masking is off"})
        CHECK(measure.find(unit) != std::string::npos);
}

TEST_CASE("tools/call sp_status returns the registered tracks as structuredContent and the same JSON as text") {
    test::HubRig rig;
    rig.add_track(1, test::track_state("Kick"));
    rig.add_track(2, test::track_state("Bass"));
    json result = call_status(rig);
    CHECK_FALSE(result.contains("isError"));
    REQUIRE(result["content"].size() == 1);
    CHECK(result["content"][0]["type"] == "text");
    CHECK(json::parse(result["content"][0]["text"].get<std::string>()) == result["structuredContent"]);

    auto parsed = mcp::parse_response<mcp::StatusResponse>(result["structuredContent"].dump());
    REQUIRE(std::holds_alternative<mcp::StatusResponse>(parsed));
    const auto& s = std::get<mcp::StatusResponse>(parsed);
    REQUIRE(s.tracks.size() == 2);
    CHECK(s.tracks[0].name == "Kick");
    CHECK(s.tracks[1].name == "Bass");
    CHECK(s.project_label == "Chorus pass");
    CHECK(rig.audit.last()["tool"] == "sp_status");
    CHECK(rig.audit.last()["tracks"] == 2);
}

TEST_CASE("tools/call refuses unlisted tools as JSON-RPC errors and bad arguments as tool errors") {
    test::HubRig rig;
    for (const char* tool : {"sp_apply", "sp_resolve", "sp_nope"})
        CHECK(rig.call("tools/call", {{"name", tool}, {"arguments", json::object()}})["error"]["code"] == -32602);
    CHECK(rig.call("tools/call", {{"arguments", json::object()}})["error"]["code"] == -32602);

    json refused = call_status(rig, {{"loud", true}});
    CHECK(refused["isError"] == true);
    json body = json::parse(refused["content"][0]["text"].get<std::string>());
    CHECK(body["error"] == "invalid_arguments");
    CHECK(body["next_action"] == "call_measure");

    CHECK_FALSE(rig.call("tools/call", {{"name", "sp_status"}})["result"].contains("isError"));   // arguments may be left out
}
