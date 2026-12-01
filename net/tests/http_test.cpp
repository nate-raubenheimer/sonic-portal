// HttpParser, refuse() and the HTTP side of PollLoop: first-byte routing, refusals, 401 and late
// responses. Part of test-net (net.unit). Ports come from test_ports.h.
#include <catch2/catch_test_macros.hpp>
#include <string>
#include "sp/net/http.h"
#include "test_support.h"

using namespace sp::net;
using sp::net::test::bind_test_listener;
using sp::net::test::pump;
using sp::net::test::RawClient;
using sp::net::test::Recorder;

namespace {

std::string post(std::string_view body, std::string_view extra_headers = "") {
	return "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:47900\r\nContent-Type: application/json\r\nContent-Length: " +
	       std::to_string(body.size()) + "\r\n" + std::string(extra_headers) + "\r\n" + std::string(body);
}

HttpParser::Result parse(std::string_view bytes) {
	HttpParser p;
	return p.feed(bytes);
}

int bad_status(const HttpParser::Result& r) {
	auto* bad = std::get_if<HttpParser::Bad>(&r);
	return bad ? bad->status : 0;
}

HttpRequest request(std::string method, std::string host, std::string origin = "") {
	HttpRequest r{std::move(method), "/mcp", {{"host", std::move(host)}}, ""};
	if (!origin.empty()) r.headers.emplace_back("origin", std::move(origin));
	return r;
}

int refused_status(const HttpRequest& r) {
	auto res = refuse(r);
	return res ? res->status : 0;
}

// Status code of a raw HTTP reply, or 0 if it is not one.
int status_of(const std::string& reply) {
	return reply.starts_with("HTTP/1.1 ") && reply.size() >= 12 ? std::stoi(reply.substr(9, 3)) : 0;
}

} // namespace

TEST_CASE("HttpParser waits for the whole Content-Length body across reads") {
	HttpParser p;
	std::string bytes = post("{\"jsonrpc\":\"2.0\"}", "Authorization: Bearer abc\r\n");
	CHECK(std::holds_alternative<HttpParser::NeedMore>(p.feed(bytes.substr(0, 20))));
	CHECK(std::holds_alternative<HttpParser::NeedMore>(p.feed(bytes.substr(20, bytes.size() - 25))));
	auto done = p.feed(bytes.substr(bytes.size() - 5));
	REQUIRE(std::holds_alternative<HttpRequest>(done));
	const auto& r = std::get<HttpRequest>(done);
	CHECK(r.method == "POST");
	CHECK(r.target == "/mcp");
	CHECK(r.body == "{\"jsonrpc\":\"2.0\"}");
	CHECK(r.header("content-type") == "application/json");
	CHECK(r.bearer_token() == "abc");
}

TEST_CASE("HttpParser refuses malformed, oversized and chunked requests") {
	CHECK(bad_status(parse("POST /mcp\r\n\r\n")) == 400);
	CHECK(bad_status(parse("POST /mcp HTTP/1.1\r\nno colon here\r\n\r\n")) == 400);
	CHECK(bad_status(parse("POST /mcp HTTP/1.1\r\nContent-Length: 1x\r\n\r\n")) == 400);
	CHECK(bad_status(parse("POST /mcp HTTP/1.1\r\nContent-Length: 2\r\nContent-Length: 3\r\n\r\n")) == 400);
	CHECK(bad_status(parse("POST /mcp HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n")) == 501);
	CHECK(bad_status(parse("POST /mcp HTTP/1.1\r\nContent-Length: " + std::to_string(kMaxBodyBytes + 1) + "\r\n\r\n")) == 413);
	CHECK(bad_status(parse("POST /mcp HTTP/1.1\r\nX: " + std::string(kMaxHeaderBytes, 'a'))) == 431);
}

TEST_CASE("refuse() lets loopback POSTs through and refuses foreign hosts, foreign origins and other methods") {
	CHECK(refused_status(request("POST", "127.0.0.1:47900")) == 0);
	CHECK(refused_status(request("POST", "localhost:47901", "http://localhost:3000")) == 0);
	CHECK(refused_status(request("POST", "[::1]:47900", "http://127.0.0.1")) == 0);

	CHECK(refused_status(request("POST", "evil.example")) == 403);
	CHECK(refused_status(request("POST", "127.0.0.1.evil.example:47900")) == 403);
	CHECK(refused_status(request("POST", "127.0.0.1:47900", "http://evil.example")) == 403);
	CHECK(refused_status(request("POST", "127.0.0.1:47900", "http://localhost.evil.example")) == 403);
	CHECK(refused_status(request("POST", "127.0.0.1:47900", "null")) == 403);
	CHECK(refused_status(HttpRequest{"POST", "/mcp", {}, ""}) == 403);

	CHECK(refused_status(request("GET", "127.0.0.1:47900")) == 405);
	CHECK(refused_status(request("DELETE", "127.0.0.1:47900")) == 405);
}

TEST_CASE("The first byte routes a connection: '{' to NDJSON, an uppercase letter to HTTP, anything else closed") {
	Recorder handler;
	handler.answer = true;
	PollLoop loop(handler);
	auto l = bind_test_listener();
	REQUIRE(l);
	const int port = l->port();
	loop.listen(std::move(*l));

	RawClient ndjson(port);
	RawClient http(port);
	RawClient other(port);
	REQUIRE(ndjson.write(loop, "{\"t\":\"hello\"}\n"));
	REQUIRE(http.write(loop, post("{\"id\":1}")));
	REQUIRE(other.write(loop, "hello\n"));

	std::string reply = http.read_to_eof(loop);
	CHECK(other.read_to_eof(loop).empty());
	CHECK(other.eof());
	REQUIRE(pump(loop, [&] { return !handler.lines.empty(); }));

	CHECK(handler.lines.size() == 1);
	CHECK(handler.lines[0].second == "{\"t\":\"hello\"}");
	REQUIRE(handler.requests.size() == 1);
	CHECK(handler.requests[0].second.body == "{\"id\":1}");
	CHECK(status_of(reply) == 200);
	CHECK(reply.find("Connection: close\r\n") != std::string::npos);
	CHECK(reply.ends_with("\r\n\r\n{\"id\":1}"));
	CHECK(handler.closed.empty());
}

TEST_CASE("Refused and unauthorized requests never reach the handler") {
	Recorder handler;
	handler.answer = true;
	handler.allow = false;
	PollLoop loop(handler);
	auto l = bind_test_listener();
	REQUIRE(l);
	const int port = l->port();
	loop.listen(std::move(*l));

	auto send = [&](const std::string& bytes) {
		RawClient c(port);
		REQUIRE(c.write(loop, bytes));
		return c.read_to_eof(loop);
	};
	CHECK(status_of(send("GET /mcp HTTP/1.1\r\nHost: 127.0.0.1:47900\r\n\r\n")) == 405);
	CHECK(status_of(send(post("{}", "Origin: http://evil.example\r\n"))) == 403);
	std::string unauthorized = send(post("{}"));
	CHECK(status_of(unauthorized) == 401);
	CHECK(unauthorized.find("WWW-Authenticate: Bearer\r\n") != std::string::npos);
	CHECK(handler.requests.empty());
}

TEST_CASE("A request answered later gets its response, and a client that leaves first raises on_closed") {
	Recorder handler;
	PollLoop loop(handler);
	auto l = bind_test_listener();
	REQUIRE(l);
	const int port = l->port();
	loop.listen(std::move(*l));

	RawClient waits(port);
	REQUIRE(waits.write(loop, post("{\"id\":1}")));
	REQUIRE(pump(loop, [&] { return handler.requests.size() == 1; }));
	loop.run_once(sp::Millis{20});
	CHECK(waits.drain().empty());
	loop.respond(handler.requests[0].first, HttpResponse{200, "application/json", "{\"late\":true}", {}});
	CHECK(waits.read_to_eof(loop).ends_with("{\"late\":true}"));

	{
		RawClient leaves(port);
		REQUIRE(leaves.write(loop, post("{\"id\":2}")));
		REQUIRE(pump(loop, [&] { return handler.requests.size() == 2; }));
	}
	REQUIRE(pump(loop, [&] { return !handler.closed.empty(); }));
	CHECK(handler.closed[0] == std::pair{handler.requests[1].first, CloseReason::PeerClosed});
}
