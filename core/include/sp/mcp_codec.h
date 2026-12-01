// Converts MCP tool arguments and results to and from the mcp.h types. Field names, ranges and the
// fields each status requires follow schemas/tools/. Parsing is the boundary: a request that comes out
// holds only what the input schema allows, and unknown fields are refused, as additionalProperties is
// false in every tool schema.
#pragma once
#include <string>
#include <string_view>
#include <variant>
#include "sp/loop.h"
#include "sp/mcp.h"

namespace sp::mcp {

// What a schema refuses. `why` names the field, so an agent can correct its call.
struct Invalid { std::string why; };

template <class T>
using Parsed = std::variant<T, Invalid>;

// ---- tools/call arguments --------------------------------------------------------------------

using Request = std::variant<StatusRequest, MeasureRequest, ApplyRequest, ResolveRequest>;
struct UnknownTool { std::string name; };
using ParsedCall = std::variant<Request, UnknownTool, Invalid>;

// `arguments` is the JSON object text of params.arguments. Empty text reads as {}, since MCP lets a
// client leave arguments out. Refusing arguments is a result for the agent (tool_error), not a JSON-RPC
// error. An unknown tool name is the router's -32602.
ParsedCall parse_call(std::string_view tool, std::string_view arguments);

// The arguments object a client would send. Compact JSON. Fields with a schema default are always
// written, so a MeasureRequest carries wait_s and fresh.
std::string encode(const StatusRequest& r);
std::string encode(const MeasureRequest& r);
std::string encode(const ApplyRequest& r);
std::string encode(const ResolveRequest& r);

// ---- tools/call results ----------------------------------------------------------------------

// The structuredContent object. Compact JSON.
std::string encode(const StatusResponse& r);
std::string encode(const MeasureResponse& r);
std::string encode(const ApplyResponse& r);
std::string encode(const ResolveResponse& r);

// The CallToolResult: {"content":[{"type":"text","text":<structuredContent as text>}],"structuredContent":{...}}.
// Clients that read only content see the same JSON as clients that read structuredContent.
// Instantiated for the four response types.
template <class Response>
std::string tool_result(const Response& r);

// The CallToolResult for arguments parse_call refused: isError, with one text block holding
// {"error":"invalid_arguments","message":why,"phase":...,"next_action":...}. No structuredContent,
// because it would have to match the tool's output schema.
std::string tool_error(const Invalid& refused, LoopPhase phase, NextAction next);

// Reads a structuredContent object back, refusing what the output schema refuses, plus any field the
// response's status does not use, such as a verification on a settling sp_apply. For tests and clients.
// Instantiated for the four response types.
template <class Response>
Parsed<Response> parse_response(std::string_view structured);

} // namespace sp::mcp
