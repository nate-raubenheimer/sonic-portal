#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <vector>
#include "sp/net/listener.h"
#include "test_support.h"

using namespace sp::net;
using sp::net::test::pump;
using sp::net::test::RawClient;
using sp::net::test::Recorder;

TEST_CASE("A listener that finds 47900 taken binds 47901") {
	auto blocker = Listener::bind_first_free();
	REQUIRE(blocker);
	REQUIRE(blocker->port() == 47900);
	auto second = Listener::bind_first_free();
	REQUIRE(second);
	CHECK(second->port() == 47901);
}

TEST_CASE("Binding fails once all ten ports are taken") {
	std::vector<Listener> held;
	for (int port = kFirstPort; port <= kLastPort; ++port) {
		auto l = Listener::bind_first_free();
		REQUIRE(l);
		CHECK(l->port() == port);
		held.push_back(std::move(*l));
	}
	CHECK_FALSE(Listener::bind_first_free());
}

// The server closes each connection first, which leaves it in TIME_WAIT on 47900. A master that is
// removed and re-added must still get 47900, so the port in its discovery record stays the same.
TEST_CASE("14 bind, serve and close cycles all rebind 47900") {
	for (int cycle = 0; cycle < 14; ++cycle) {
		INFO("cycle " << cycle);
		auto l = Listener::bind_first_free();
		REQUIRE(l);
		REQUIRE(l->port() == 47900);
		struct CloseAfterEcho : Recorder {
			void on_line(PollLoop& loop, sp::ConnId c, std::string_view line) override {
				loop.send_line(c, line);
				loop.close(c);
			}
		} handler;
		PollLoop loop(handler);
		loop.listen(std::move(*l));
		RawClient client(47900);
		REQUIRE(client.connected());
		REQUIRE(client.write(loop, "{\"t\":\"ping\"}\n"));
		CHECK(client.read_to_eof(loop) == "{\"t\":\"ping\"}\n");
	}
}
