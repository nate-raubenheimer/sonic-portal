// Stateless Streamable HTTP, one JSON-RPC message per POST. Claude Code sends server/discover first and
// then speaks 2026-07-28 with no initialize. Older clients send initialize and get their version echoed.
// Implements Hub::on_mcp and Hub::complete from sp/hub.h (architecture section 5, P25 and P26).
#include <algorithm>
#include <array>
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

// `id` and `result` are JSON text already, so a tool result is not parsed again to be wrapped.
std::string response(std::string_view id, std::string_view result) {
    return R"({"jsonrpc":"2.0","id":)" + std::string(id) + R"(,"result":)" + std::string(result) + "}";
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

void Hub::on_mcp(ConnId c, const McpRequest& r) {
    json audit{{"ev", "mcp"}};
    auto finish = [&](ports::McpReply reply) {
        audit["status"] = reply.status;
        audit["t_ms"] = clock_.now().v;
        audit["tracks"] = tracks_.size();
        audit_.append(audit.dump());
        mcp_.respond(c, std::move(reply));
    };
    auto fail = [&](const json& id, int code, std::string_view message) {
        audit["error"] = code;
        return finish({200, error(id, code, message)});
    };

    if (!r.bearer || !token_matches(*r.bearer)) return finish({401, {}});
    if (r.protocol_version && !supported(*r.protocol_version)) return finish({400, {}});

    const json msg = json::parse(r.body, nullptr, false);
    if (msg.is_discarded()) return fail(nullptr, ParseError, "The body is not JSON.");
    if (!msg.is_object()) return fail(nullptr, InvalidRequest, "Send one JSON-RPC message per request.");
    const std::optional<std::string> method = string_at(msg, "method");
    if (method) audit["method"] = *method;
    // A notification, or a response to a request (this server sends none). Neither gets a reply.
    if (!msg.contains("id") || (!msg.contains("method") && (msg.contains("result") || msg.contains("error"))))
        return finish({202, {}});
    const json& id = msg["id"];
    if (!(id.is_string() || id.is_number_integer()) || string_at(msg, "jsonrpc") != "2.0" || !method)
        return fail(nullptr, InvalidRequest, "Expected jsonrpc \"2.0\", a string or integer id and a string method.");
    const std::string& m = *method;
    const json params = msg.value("params", json::object());
    if (!params.is_object()) return fail(id, InvalidParams, "params must be an object.");

    if (m == "server/discover")
        return finish({200, response(id.dump(), json{{"supportedVersions", kVersions},
                                                     {"capabilities", {{"tools", json::object()}}},
                                                     {"_meta", {{"io.modelcontextprotocol/serverInfo", server_info(config_)}}}}
                                                    .dump())});
    if (m == "initialize") {
        const std::optional<std::string> asked = string_at(params, "protocolVersion");
        const std::string version = asked && supported(*asked) ? *asked : std::string(kInitializeFallback);
        audit["version"] = version;
        return finish({200, response(id.dump(), json{{"protocolVersion", version},
                                                     {"capabilities", {{"tools", json::object()}}},
                                                     {"serverInfo", server_info(config_)}}
                                                    .dump())});
    }
    if (m == "ping") return finish({200, response(id.dump(), "{}")});
    if (m == "tools/list") return finish({200, response(id.dump(), tools_list().dump())});
    if (m != "tools/call") return fail(id, MethodNotFound, "Method not found: " + m);

    const std::optional<std::string> name = string_at(params, "name");
    if (!name) return fail(id, InvalidParams, "params.name must be a string.");
    const std::string& tool = *name;
    audit["tool"] = tool;
    if (!served(tool)) return fail(id, InvalidParams, "Unknown tool: " + tool);
    const auto args = params.find("arguments");
    const mcp::ParsedCall call = mcp::parse_call(tool, args == params.end() ? std::string() : args->dump());

    if (const auto* refused = std::get_if<mcp::Invalid>(&call))
        return finish({200, response(id.dump(), mcp::tool_error(*refused, phase_of(loop_.state), next_action(loop_)))});
    const auto* request = std::get_if<mcp::Request>(&call);
    if (request && std::holds_alternative<mcp::StatusRequest>(*request))
        return finish({200, response(id.dump(), mcp::tool_result(status_of(config_, tracks_, loop_)))});
    if (const auto* measure = request ? std::get_if<mcp::MeasureRequest>(request) : nullptr) {
        poll_transport();   // a window planned now starts from where the playhead is, not where it was a turn ago
        const Millis now = clock_.now();
        const CallId call_id{next_call_++};
        calls_.push_back({call_id, c, id.dump(), now});
        dispatch(EvMeasure{call_id, measure->loops, measure->fresh, Millis{now.v + 1000 * std::int64_t{measure->wait_s}}});
        return;
    }
    return fail(id, InvalidParams, "Unknown tool: " + tool);
}

// FxCompleteCall: the parked sp_measure gets the loop as it is now. A call whose client hung up is gone.
// reply_after_snapshot_ms is the wait from the snapshot to this reply, for a call parked before it.
void Hub::complete(CallId call) {
    const auto it = std::find_if(calls_.begin(), calls_.end(), [&](const ParkedMcp& p) { return p.call == call; });
    if (it == calls_.end()) return;
    const ParkedMcp parked = *it;
    calls_.erase(it);
    const mcp::MeasureResponse reply = measure_of(loop_, config_.masking_verified);
    const Millis now = clock_.now();
    json audit{{"ev", "mcp"}, {"method", "tools/call"}, {"tool", mcp::kToolMeasure}, {"status", 200}, {"t_ms", now.v},
               {"tracks", tracks_.size()}, {"waited_ms", now.v - parked.parked_at.v}};
    if (reply.snapshot) {
        audit["snapshot"] = reply.snapshot->id.v;
        if (parked.parked_at <= snapshot_at_) audit["reply_after_snapshot_ms"] = now.v - snapshot_at_.v;
    }
    audit_.append(audit.dump());
    mcp_.respond(parked.conn, {200, response(parked.rpc_id, mcp::tool_result(reply))});
}

} // namespace sp::hub
