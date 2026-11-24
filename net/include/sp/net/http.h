// Minimal HTTP/1.1: one request per connection, a Content-Length body, and Connection: close.
#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace sp::net {

inline constexpr std::size_t kMaxHeaderBytes = std::size_t{64} << 10;
inline constexpr std::size_t kMaxBodyBytes = std::size_t{4} << 20;

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

struct HttpRequest {
	std::string method;
	std::string target;
	HttpHeaders headers;   // names lowercased, values trimmed
	std::string body;

	std::optional<std::string_view> header(std::string_view lowercase_name) const;
	// The token from "Authorization: Bearer <token>", for the bearer-auth hook.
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

class HttpParser {
public:
	struct NeedMore {};
	struct Bad { int status; };   // 400, 413, 431 or 501
	using Result = std::variant<NeedMore, HttpRequest, Bad>;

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

HttpResponse status_response(int status);

} // namespace sp::net
