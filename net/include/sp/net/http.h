// Minimal HTTP/1.1 for the MCP endpoint: one request per connection, a Content-Length body, and
// Connection: close. PollLoop parses with HttpParser and answers with serialize(). Everything here is a
// value type or a pure function, so any thread may use it.
#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace sp::net {

// The request line and headers may take 64 KiB. More is answered with 431.
inline constexpr std::size_t kMaxHeaderBytes = std::size_t{64} << 10;
// A Content-Length above 4 MiB is answered with 413, the same cap as one NDJSON line (kMaxLineBytes).
inline constexpr std::size_t kMaxBodyBytes = std::size_t{4} << 20;

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

struct HttpRequest {
	std::string method;
	std::string target;
	HttpHeaders headers;   // names lowercased, values trimmed
	std::string body;

	// The first header with this name. The view points into `headers`, so it dies with the request.
	std::optional<std::string_view> header(std::string_view lowercase_name) const;
	// The token from "Authorization: Bearer <token>", for the bearer-auth hook. The scheme matches in any
	// case. nullopt without that header. Points into `headers`, like header().
	std::optional<std::string_view> bearer_token() const;
};

struct HttpResponse {
	int status = 200;
	std::string content_type = "application/json";
	std::string body;
	HttpHeaders headers;   // sent after Content-Type, Content-Length and Connection
};

// The wire bytes for a response, with Content-Length and Connection: close.
std::string serialize(const HttpResponse& r);

// Parses one request from bytes as they arrive. One parser per connection.
class HttpParser {
public:
	struct NeedMore {};
	struct Bad { int status; };   // 400, 413, 431 or 501. 501 is any Transfer-Encoding.
	using Result = std::variant<NeedMore, HttpRequest, Bad>;

	// Appends `bytes` and returns the request once its head and Content-Length body are complete, or Bad
	// as soon as they cannot be. Bytes after the body are ignored. Call it no more after it returns a
	// request or Bad.
	Result feed(std::string_view bytes);

private:
	std::string buf_;
	std::optional<HttpRequest> head_;
	std::size_t body_at_ = 0;
	std::size_t body_len_ = 0;
};

// The transport's refusals, checked before any handler sees the request:
// 403 for a non-loopback Host or Origin, then 405 for any method other than POST.
std::optional<HttpResponse> refuse(const HttpRequest& r);

// A text/plain response whose body is the status's reason phrase, such as "Not Found\n".
HttpResponse status_response(int status);

} // namespace sp::net
