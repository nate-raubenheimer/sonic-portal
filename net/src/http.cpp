// The HTTP/1.1 subset that http.h declares. It parses only what the MCP endpoint needs and refuses the rest.
#include "sp/net/http.h"
#include <algorithm>
#include <cctype>

namespace sp::net {
namespace {

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

std::string lowercase(std::string_view s) {
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), lower);
	return out;
}

bool iequals(std::string_view a, std::string_view b) {
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower(x) == lower(y); });
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	return s;
}

bool all_digits(std::string_view s) {
	return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool is_token(std::string_view s) {
	return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
	});
}

// "127.0.0.1", "localhost" or "[::1]", each with an optional ":port". Checking Host and Origin stops
// DNS rebinding and browser pages from reaching the loopback endpoint.
bool is_loopback_authority(std::string_view a) {
	std::string_view host = a;
	std::string_view port;
	if (a.starts_with('[')) {
		std::size_t close = a.find(']');
		if (close == std::string_view::npos) return false;
		host = a.substr(0, close + 1);
		port = a.substr(close + 1);
	} else if (std::size_t colon = a.rfind(':'); colon != std::string_view::npos) {
		host = a.substr(0, colon);
		port = a.substr(colon);
	}
	if (!port.empty() && !(port.front() == ':' && all_digits(port.substr(1)))) return false;
	return host == "127.0.0.1" || host == "[::1]" || iequals(host, "localhost");
}

bool is_loopback_origin(std::string_view origin) {
	for (std::string_view scheme : {"http://", "https://"}) {
		if (origin.size() > scheme.size() && iequals(origin.substr(0, scheme.size()), scheme)) {
			std::string_view rest = origin.substr(scheme.size());
			return is_loopback_authority(rest.substr(0, rest.find('/')));
		}
	}
	return false;
}

std::string_view reason(int status) {
	switch (status) {
	case 200: return "OK";
	case 202: return "Accepted";
	case 204: return "No Content";
	case 400: return "Bad Request";
	case 401: return "Unauthorized";
	case 403: return "Forbidden";
	case 404: return "Not Found";
	case 405: return "Method Not Allowed";
	case 409: return "Conflict";
	case 413: return "Content Too Large";
	case 431: return "Request Header Fields Too Large";
	case 500: return "Internal Server Error";
	case 501: return "Not Implemented";
	case 503: return "Service Unavailable";
	default: return "Status";
	}
}

std::optional<HttpRequest> parse_head(std::string_view head) {
	std::size_t eol = head.find("\r\n");
	std::string_view line = head.substr(0, eol);
	std::size_t sp1 = line.find(' ');
	std::size_t sp2 = sp1 == std::string_view::npos ? sp1 : line.find(' ', sp1 + 1);
	if (sp2 == std::string_view::npos) return std::nullopt;
	HttpRequest r;
	r.method = line.substr(0, sp1);
	r.target = line.substr(sp1 + 1, sp2 - sp1 - 1);
	std::string_view version = line.substr(sp2 + 1);
	if (!is_token(r.method) || r.target.empty() || !version.starts_with("HTTP/1.")) return std::nullopt;

	while (eol != std::string_view::npos) {
		std::size_t start = eol + 2;
		eol = head.find("\r\n", start);
		std::string_view field = head.substr(start, eol == std::string_view::npos ? std::string_view::npos : eol - start);
		std::size_t colon = field.find(':');
		if (colon == std::string_view::npos || !is_token(field.substr(0, colon))) return std::nullopt;
		r.headers.emplace_back(lowercase(field.substr(0, colon)), trim(field.substr(colon + 1)));
	}
	return r;
}

} // namespace

std::optional<std::string_view> HttpRequest::header(std::string_view lowercase_name) const {
	for (const auto& [name, value] : headers)
		if (name == lowercase_name) return value;
	return std::nullopt;
}

std::optional<std::string_view> HttpRequest::bearer_token() const {
	auto auth = header("authorization");
	if (!auth || auth->size() < 7 || !iequals(auth->substr(0, 7), "bearer ")) return std::nullopt;
	return trim(auth->substr(7));
}

std::string serialize(const HttpResponse& r) {
	std::string out = "HTTP/1.1 " + std::to_string(r.status) + " " + std::string(reason(r.status)) + "\r\n";
	if (!r.content_type.empty()) out += "Content-Type: " + r.content_type + "\r\n";
	out += "Content-Length: " + std::to_string(r.body.size()) + "\r\nConnection: close\r\n";
	for (const auto& [name, value] : r.headers) out += name + ": " + value + "\r\n";
	out += "\r\n";
	out += r.body;
	return out;
}

HttpParser::Result HttpParser::feed(std::string_view bytes) {
	buf_.append(bytes);
	if (!head_) {
		std::size_t end = buf_.find("\r\n\r\n");
		if (end == std::string::npos) {
			if (buf_.size() > kMaxHeaderBytes) return Bad{431};
			return NeedMore{};
		}
		if (end > kMaxHeaderBytes) return Bad{431};
		head_ = parse_head(std::string_view(buf_).substr(0, end));
		if (!head_) return Bad{400};
		if (head_->header("transfer-encoding")) return Bad{501};
		std::optional<std::string_view> length;
		for (const auto& [name, value] : head_->headers) {
			if (name != "content-length") continue;
			// Ten digits fit std::stoull with room to spare. Repeated Content-Length headers must agree.
			if (!all_digits(value) || value.size() > 10 || (length && *length != value)) return Bad{400};
			length = value;
		}
		body_len_ = length ? std::stoull(std::string(*length)) : 0;
		if (body_len_ > kMaxBodyBytes) return Bad{413};
		body_at_ = end + 4;
	}
	if (buf_.size() - body_at_ < body_len_) return NeedMore{};
	head_->body = buf_.substr(body_at_, body_len_);
	return std::move(*head_);
}

std::optional<HttpResponse> refuse(const HttpRequest& r) {
	auto host = r.header("host");
	auto origin = r.header("origin");
	if (!host || !is_loopback_authority(*host) || (origin && !is_loopback_origin(*origin))) return status_response(403);
	if (r.method != "POST") {
		HttpResponse res = status_response(405);
		res.headers.emplace_back("Allow", "POST");
		return res;
	}
	return std::nullopt;
}

HttpResponse status_response(int status) {
	return HttpResponse{status, "text/plain", std::string(reason(status)) + "\n", {}};
}

} // namespace sp::net
