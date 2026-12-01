// PollLoop over real loopback sockets: wake(), outbound connects, connect failures and peer closes.
// Part of test-net (net.unit). Ports come from test_ports.h.
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>
#include "sp/net/clock.h"
#include "sp/net/poll_loop.h"
#include "test_support.h"

using namespace sp::net;
using sp::net::test::bind_test_listener;
using sp::net::test::last_test_port;
using sp::net::test::pump;
using sp::net::test::RawClient;
using sp::net::test::Recorder;

TEST_CASE("wake() from another thread ends a long run_once early") {
	Recorder handler;
	PollLoop loop(handler);
	SteadyClock clock;
	std::thread waker([&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		loop.wake();
	});
	sp::Millis start = clock.now();
	loop.run_once(sp::Millis{5000});
	sp::Millis took{clock.now().v - start.v};
	waker.join();
	CHECK(took.v >= 40);
	CHECK(took.v < 1000);
}

TEST_CASE("A connector sends lines queued before it connects and reads the echo") {
	Recorder server;
	server.echo = true;
	PollLoop hub(server);
	auto l = bind_test_listener();
	REQUIRE(l);
	const int port = l->port();
	hub.listen(std::move(*l));

	Recorder client;
	PollLoop track(client);
	sp::ConnId c = track.connect(port);
	track.send_line(c, "{\"t\":\"hello\"}");
	track.send_line(c, "{\"t\":\"track_state\"}");
	REQUIRE(pump(track, [&] {
		hub.run_once(sp::Millis{0});
		return client.lines.size() == 2;
	}));
	CHECK(client.lines[0] == std::pair{c, std::string("{\"t\":\"hello\"}")});
	CHECK(client.lines[1].second == "{\"t\":\"track_state\"}");

	hub.close(server.lines[0].first);
	REQUIRE(pump(track, [&] { return !client.closed.empty(); }));
	CHECK(client.closed[0] == std::pair{c, CloseReason::PeerClosed});
	CHECK(server.closed.empty());
}

TEST_CASE("A connect to a port with no listener fails with on_closed(ConnectFailed)") {
	Recorder client;
	PollLoop track(client);
	sp::ConnId c = track.connect(last_test_port());
	track.send_line(c, "{\"t\":\"hello\"}");
	REQUIRE(pump(track, [&] { return !client.closed.empty(); }));
	CHECK(client.closed[0] == std::pair{c, CloseReason::ConnectFailed});
	CHECK(track.connection_count() == 0);
}

TEST_CASE("A peer that disconnects raises on_closed(PeerClosed) once, and close() raises nothing") {
	Recorder handler;
	PollLoop loop(handler);
	auto l = bind_test_listener();
	REQUIRE(l);
	const int port = l->port();
	loop.listen(std::move(*l));
	{
		RawClient leaves(port);
		REQUIRE(leaves.write(loop, "{\"t\":\"hello\"}\n"));
		REQUIRE(pump(loop, [&] { return handler.lines.size() == 1; }));
	}
	REQUIRE(pump(loop, [&] { return !handler.closed.empty(); }));
	CHECK(handler.closed[0] == std::pair{handler.lines[0].first, CloseReason::PeerClosed});

	RawClient stays(port);
	REQUIRE(stays.write(loop, "{\"t\":\"hello\"}\n"));
	REQUIRE(pump(loop, [&] { return handler.lines.size() == 2; }));
	loop.close(handler.lines[1].first);
	stays.read_to_eof(loop);
	CHECK(stays.eof());
	loop.run_once(sp::Millis{20});
	CHECK(handler.closed.size() == 1);
}
