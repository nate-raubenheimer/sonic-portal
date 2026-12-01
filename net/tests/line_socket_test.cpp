// LineReader framing and the two connection limits: kMaxLineBytes on reads and kMaxSendBacklogBytes on
// sends. Part of test-net (net.unit). Ports come from test_ports.h.
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>
#include "sp/net/line_socket.h"
#include "test_support.h"

using namespace sp::net;
using sp::net::test::bind_test_listener;
using sp::net::test::pump;
using sp::net::test::RawClient;
using sp::net::test::Recorder;

TEST_CASE("LineReader joins a line split across reads and splits several lines in one read") {
	LineReader r;
	std::vector<std::string> out;
	CHECK(r.feed("{\"a\":", out));
	CHECK(out.empty());
	CHECK(r.feed("1}\n{\"b\":2}\n{\"c\"", out));
	CHECK(out == std::vector<std::string>{"{\"a\":1}", "{\"b\":2}"});
	CHECK(r.feed(":3}\n", out));
	CHECK(out.back() == "{\"c\":3}");
}

TEST_CASE("LineReader accepts a 4 MiB line and refuses one byte more") {
	std::vector<std::string> out;
	LineReader exact;
	CHECK(exact.feed(std::string(kMaxLineBytes, 'x') + "\n", out));
	REQUIRE(out.size() == 1);
	CHECK(out[0].size() == kMaxLineBytes);

	LineReader over_terminated;
	CHECK_FALSE(over_terminated.feed(std::string(kMaxLineBytes + 1, 'x') + "\n", out));
	LineReader over_unterminated;
	CHECK(over_unterminated.feed(std::string(kMaxLineBytes, 'x'), out));
	CHECK_FALSE(over_unterminated.feed("x", out));
}

TEST_CASE("An oversized line closes the connection") {
	Recorder handler;
	PollLoop loop(handler);
	auto l = bind_test_listener();
	REQUIRE(l);
	const int port = l->port();
	loop.listen(std::move(*l));
	RawClient client(port);
	REQUIRE(client.connected());
	client.write(loop, "{\"t\":\"ok\"}\n{" + std::string(kMaxLineBytes, 'x'));
	REQUIRE(pump(loop, [&] { return !handler.closed.empty(); }));
	CHECK(handler.lines.size() == 1);
	CHECK(handler.closed[0].second == CloseReason::LineTooLong);
	client.read_to_eof(loop);
	CHECK(client.eof());
	CHECK(loop.connection_count() == 0);
}

// The server sends 64 KiB lines as fast as it can. A peer that never reads fills the kernel buffers,
// then the 1 MiB backlog, and is dropped. A peer that reads keeps up and is never dropped.
TEST_CASE("A slow reader is dropped at 1 MiB backlog and a reader that keeps up is not") {
	const std::string line(64 * 1024, 'x');
	const std::size_t volume = 64u << 20;

	auto run = [&](bool reads) {
		Recorder handler;
		PollLoop loop(handler);
		auto l = bind_test_listener();
		REQUIRE(l);
		const int port = l->port();
		loop.listen(std::move(*l));
		RawClient client(port);
		REQUIRE(client.connected());
		REQUIRE(client.write(loop, "{\"t\":\"hello\"}\n"));
		REQUIRE(pump(loop, [&] { return !handler.lines.empty(); }));
		sp::ConnId c = handler.lines[0].first;
		std::size_t sent = 0;
		while (sent < volume && handler.closed.empty()) {
			loop.send_line(c, line);
			sent += line.size() + 1;
			loop.run_once(sp::Millis{0});
			if (reads) client.drain();
		}
		return std::pair{handler.closed, sent};
	};

	auto [slow_closed, slow_sent] = run(false);
	REQUIRE(slow_closed.size() == 1);
	CHECK(slow_closed[0].second == CloseReason::SendBacklog);
	CHECK(slow_sent > kMaxSendBacklogBytes);
	CHECK(slow_sent < volume);

	auto [fast_closed, fast_sent] = run(true);
	CHECK(fast_closed.empty());
	CHECK(fast_sent >= volume);
}
