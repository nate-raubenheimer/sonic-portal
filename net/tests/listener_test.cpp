#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <vector>
#include "sp/net/listener.h"
#include "test_support.h"

using namespace sp::net;
using sp::net::test::bind_test_listener;
using sp::net::test::first_test_port;
using sp::net::test::last_test_port;
using sp::net::test::pump;
using sp::net::test::RawClient;
using sp::net::test::Recorder;

TEST_CASE("A listener that finds the first port taken binds the next") {
	auto blocker = bind_test_listener();
	REQUIRE(blocker);
	REQUIRE(blocker->port() == first_test_port());
	auto second = bind_test_listener();
	REQUIRE(second);
	CHECK(second->port() == first_test_port() + 1);
}

TEST_CASE("Binding fails once all ten ports are taken") {
	std::vector<Listener> held;
	for (int port = first_test_port(); port <= last_test_port(); ++port) {
		auto l = bind_test_listener();
		REQUIRE(l);
		CHECK(l->port() == port);
		held.push_back(std::move(*l));
	}
	CHECK_FALSE(bind_test_listener());
}

// The server closes each connection first, which leaves it in TIME_WAIT on the first port. A master
// that is removed and re-added must still get that port, so the port in its discovery record stays
// the same.
TEST_CASE("14 bind, serve and close cycles all rebind the first port") {
	for (int cycle = 0; cycle < 14; ++cycle) {
		INFO("cycle " << cycle);
		auto l = bind_test_listener();
		REQUIRE(l);
		REQUIRE(l->port() == first_test_port());
		struct CloseAfterEcho : Recorder {
			void on_line(PollLoop& loop, sp::ConnId c, std::string_view line) override {
				loop.send_line(c, line);
				loop.close(c);
			}
		} handler;
		PollLoop loop(handler);
		loop.listen(std::move(*l));
		RawClient client(first_test_port());
		REQUIRE(client.connected());
		REQUIRE(client.write(loop, "{\"t\":\"ping\"}\n"));
		CHECK(client.read_to_eof(loop) == "{\"t\":\"ping\"}\n");
	}
}
