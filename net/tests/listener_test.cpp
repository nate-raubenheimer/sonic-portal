// Listener::bind_first_free: moving past taken ports, failing when all are taken, and rebinding a port
// whose connections are in TIME_WAIT. Part of test-net (net.unit). Ports come from test_ports.h.
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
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

namespace {

// A listening TCP socket opened by another program, without sp-net: on 127.0.0.1, on 0.0.0.0, or on
// a dual-stack [::], each of which takes connections to 127.0.0.1.
struct ForeignAddress {
	const char* name;
	int family;
	bool wildcard;
};

class ForeignListener {
public:
	ForeignListener(ForeignAddress where, bool reuse_addr, int port) {
		os::start();
		os::Native s = ::socket(where.family, SOCK_STREAM, 0);
		socket_ = static_cast<SocketHandle>(s);
#ifdef _WIN32
		if (s == INVALID_SOCKET) socket_ = kNoSocket;
#else
		if (s < 0) socket_ = kNoSocket;
#endif
		if (socket_ == kNoSocket) return;
		if (reuse_addr) os::set_int_option(socket_, SOL_SOCKET, SO_REUSEADDR, 1);
		int bound;
		if (where.family == AF_INET6) {
			os::set_int_option(socket_, IPPROTO_IPV6, IPV6_V6ONLY, 0);
			sockaddr_in6 a{};
			a.sin6_family = AF_INET6;
			a.sin6_port = htons(static_cast<std::uint16_t>(port));
			a.sin6_addr = in6addr_any;
			bound = ::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a);
		} else {
			sockaddr_in a = os::loopback(port);
			if (where.wildcard) a.sin_addr.s_addr = htonl(INADDR_ANY);
			bound = ::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a);
		}
		listening_ = bound == 0 && ::listen(s, SOMAXCONN) == 0;
	}
	ForeignListener(const ForeignListener&) = delete;
	ForeignListener& operator=(const ForeignListener&) = delete;
	~ForeignListener() { os::close_socket(socket_); }

	bool opened() const { return socket_ != kNoSocket; }
	bool listening() const { return listening_; }

private:
	SocketHandle socket_ = kNoSocket;
	bool listening_ = false;
};

} // namespace

// Another program listening on a port must make the listener move on. If both bound it, the two would
// share its connections, and an MCP client would reach either one (#82). The other tests connect to the
// first ports of the block, and a connection in TIME_WAIT would stop a plain socket binding there, so
// this test uses the last two.
TEST_CASE("A port another program listens on, with or without SO_REUSEADDR, is skipped") {
	const ForeignAddress addresses[] = {
		{"127.0.0.1", AF_INET, false},
		{"0.0.0.0", AF_INET, true},
		{"[::] dual-stack", AF_INET6, true},
	};
	const int taken = last_test_port() - 1;
	for (const ForeignAddress& where : addresses) {
		for (bool reuse_addr : {false, true}) {
			INFO(where.name << (reuse_addr ? " with SO_REUSEADDR" : " without SO_REUSEADDR"));
			ForeignListener foreign(where, reuse_addr, taken);
			if (!foreign.opened() && where.family == AF_INET6) SKIP("no IPv6 on this host");
			REQUIRE(foreign.listening());
			auto l = Listener::bind_first_free(taken, last_test_port());
			REQUIRE(l);
			CHECK(l->port() == last_test_port());
		}
	}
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
