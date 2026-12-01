// Converts one NDJSON line to and from the wire.h types. Field names and ranges follow schemas/wire/.
// Parsing is the boundary: an Envelope that comes out holds only values the schemas allow.
#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#include "sp/wire.h"

namespace sp::wire {

// A well-formed envelope whose `t` this protocol version does not know. Skip the line and log `type`.
struct UnknownType { std::string type; };

// Everything else the codec refuses: a line over kMaxLineBytes, bad JSON, a bad envelope, a body the
// schema refuses, or a known type sent the wrong way. `why` is for the log.
struct Malformed { std::string why; };

template <class Msg>
using Parsed = std::variant<Envelope<Msg>, UnknownType, Malformed>;

// `line` is one line with or without its trailing "\n" or "\r\n". kMaxLineBytes counts the line
// without that terminator. Unknown fields are ignored.
Parsed<ToHub>   parse_to_hub(std::string_view line);
Parsed<ToTrack> parse_to_track(std::string_view line);

// Compact JSON with no newline. The transport appends '\n'. Invalid UTF-8 in a string becomes U+FFFD.
std::string serialize(const Envelope<ToHub>& e);
std::string serialize(const Envelope<ToTrack>& e);

} // namespace sp::wire

namespace sp {

// RFC 4648 base64 with padding. decode returns nullopt for anything encode would not produce:
// missing padding, whitespace, or nonzero bits under the padding.
std::string base64_encode(std::span<const std::byte> bytes);
std::optional<std::vector<std::byte>> base64_decode(std::string_view text);

} // namespace sp
