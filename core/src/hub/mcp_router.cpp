// Stateless Streamable HTTP, one JSON-RPC message per POST. Claude Code sends server/discover first and
// then speaks 2026-07-28 with no initialize. Older clients send initialize and get their version echoed.
#include <algorithm>
#include <array>
#include <exception>
#include <optional>
#include <string>
#include <variant>
#include <nlohmann/json.hpp>
#include "sp/hub.h"
#include "sp/mcp_codec.h"
#include "tools.h"

namespace sp::hub {
namespace {

using nlohmann::json;

constexpr std::array<std::string_view, 4> kVersions{"2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26"};
constexpr std::string_view kInitializeFallback = "2025-11-25";   // newest version that has initialize

enum RpcError { ParseError = -32700, InvalidRequest = -32600, MethodNotFound = -32601, InvalidParams = -32602 };

bool supported(std::string_view v) { return std::find(kVersions.begin(), kVersions.end(), v) != kVersions.end(); }

std::optional<std::string> string_at(const json& o, const char* key) {
    const auto it = o.find(key);
    if (it == o.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

// Looks at every byte whatever the first difference, so the time taken does not leak the token.
bool same_token(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

// `result` is JSON text already, so a tool result is not parsed again to be wrapped.
std::string response(const json& id, std::string_view result) {
    return R"({"jsonrpc":"2.0","id":)" + id.dump() + R"(,"result":)" + std::string(result) + "}";
}

std::string error(const json& id, int code, std::string_view message) {
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}}.dump();
}

json server_info(const HubConfig& c) { return {{"name", "sonic-portal"}, {"title", "Sonic Portal"}, {"version", c.info.version}}; }

json tools_list() {
    json tools = json::array();
    for (const ToolDescription& t : served_tools())
        tools.push_back({{"name", t.name},
                         {"title", t.title},
                         {"description", t.description},
                         {"inputSchema", json::parse(t.input_schema)},
                         {"annotations", {{"readOnlyHint", t.read_only}, {"openWorldHint", false}}}});
    return {{"tools", std::move(tools)}};
}

bool served(std::string_view name) {
    const auto tools = served_tools();
    return std::any_of(tools.begin(), tools.end(), [&](const ToolDescription& t) { return t.name == name; });
}

} // namespace

McpReply Hub::on_mcp(const McpRequest& r) {
    json audit{{"ev", "mcp"}};
    auto finish = [&](McpReply reply) {
        audit["status"] = reply.status;
        audit["t_ms"] = clock_.now().v;
        audit["tracks"] = tracks_.size();
        audit_.append(audit.dump());
        return reply;
    };
    auto fail = [&](const json& id, int code, std::string_view message) {
        audit["error"] = code;
        return finish({200, error(id, code, message)});
    };

    std::string token;
    try {
        token = token_.read_or_create();
    } catch (const std::exception& e) {
        audit["token_unreadable"] = e.what();
    }
    if (token.empty() || !r.bearer || !same_token(*r.bearer, token)) return finish({401, {}});
    if (r.protocol_version && !supported(*r.protocol_version)) return finish({400, {}});

    const json msg = json::parse(r.body, nullptr, false);
    if (msg.is_discarded()) return fail(nullptr, ParseError, "The body is not JSON.");
    if (!msg.is_object()) return fail(nullptr, InvalidRequest, "Send one JSON-RPC message per request.");
    const std::optional<std::string> method = string_at(msg, "method");
    if (method) audit["method"] = *method;
    if (!msg.contains("id")) return finish({202, {}});   // a notification, or a response to a request this server never sends
    const json& id = msg["id"];
    if (!(id.is_string() || id.is_number_integer()) || string_at(msg, "jsonrpc") != "2.0" || !method)
        return fail(nullptr, InvalidRequest, "Expected jsonrpc \"2.0\", a string or integer id and a string method.");
    const std::string& m = *method;
    const json params = msg.value("params", json::object());
    if (!params.is_object()) return fail(id, InvalidParams, "params must be an object.");

    if (m == "server/discover")
        return finish({200, response(id, json{{"supportedVersions", kVersions},
                                              {"capabilities", {{"tools", json::object()}}},
                                              {"_meta", {{"io.modelcontextprotocol/serverInfo", server_info(config_)}}}}
                                             .dump())});
    if (m == "initialize") {
        const std::optional<std::string> asked = string_at(params, "protocolVersion");
        const std::string version = asked && supported(*asked) ? *asked : std::string(kInitializeFallback);
        audit["version"] = version;
        return finish({200, response(id, json{{"protocolVersion", version},
                                              {"capabilities", {{"tools", json::object()}}},
                                              {"serverInfo", server_info(config_)}}
                                             .dump())});
    }
    if (m == "ping") return finish({200, response(id, "{}")});
    if (m == "tools/list") return finish({200, response(id, tools_list().dump())});
    if (m != "tools/call") return fail(id, MethodNotFound, "Method not found: " + m);

    const std::optional<std::string> name = string_at(params, "name");
    if (!name) return fail(id, InvalidParams, "params.name must be a string.");
    const std::string& tool = *name;
    audit["tool"] = tool;
    if (!served(tool)) return fail(id, InvalidParams, "Unknown tool: " + tool);
    const auto args = params.find("arguments");
    const mcp::ParsedCall call = mcp::parse_call(tool, args == params.end() ? std::string() : args->dump());

    if (const auto* refused = std::get_if<mcp::Invalid>(&call))
        return finish({200, response(id, mcp::tool_error(*refused, phase_of(loop_.state), next_action(loop_)))});
    const auto* request = std::get_if<mcp::Request>(&call);
    if (request && std::holds_alternative<mcp::StatusRequest>(*request))
        return finish({200, response(id, mcp::tool_result(status_of(config_, tracks_, loop_)))});
    return fail(id, InvalidParams, "Unknown tool: " + tool);
}

} // namespace sp::hub
