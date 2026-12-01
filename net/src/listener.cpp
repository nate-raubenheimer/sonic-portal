// Listener::bind_first_free and the socket ownership of Listener.
#include "sp/net/listener.h"
#include <utility>
#include "socket.h"

namespace sp::net {

namespace {

// Darwin's SO_REUSEADDR also lets 127.0.0.1 bind a port that a socket on 0.0.0.0 or on a dual-stack
// [::] already holds, and the two sockets then share connections to that port. Binding 0.0.0.0 with
// the same option fails in exactly that case, and still succeeds beside our own 127.0.0.1 socket and
// beside connections in TIME_WAIT. Linux refuses the 127.0.0.1 bind itself, and Windows binds with
// SO_EXCLUSIVEADDRUSE, so neither probes.
bool no_wildcard_holder([[maybe_unused]] int port) {
#ifdef __APPLE__
	SocketHandle probe = os::open_socket(SOCK_STREAM);
	if (probe == kNoSocket) return false;
	os::set_int_option(probe, SOL_SOCKET, SO_REUSEADDR, 1);
	bool free = os::bind_any(probe, port);
	os::close_socket(probe);
	return free;
#else
	return true;
#endif
}

} // namespace

std::optional<Listener> Listener::bind_first_free(int first, int last) {
	for (int port = first; port <= last; ++port) {
		SocketHandle s = os::open_socket(SOCK_STREAM);
		if (s == kNoSocket) return std::nullopt;
		// SO_REUSEADDR lets a restarted master rebind a port that still has connections in TIME_WAIT.
		// On Windows it would let a second socket steal a bound port, so Windows asks for exclusive use.
#ifdef _WIN32
		os::set_int_option(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
		os::set_int_option(s, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
		if (os::bind_loopback(s, port) && no_wildcard_holder(port) && ::listen(os::native(s), SOMAXCONN) == 0 &&
			os::set_nonblocking(s))
			return Listener(s, port);
		os::close_socket(s);
	}
	return std::nullopt;
}

Listener::Listener(Listener&& other) noexcept
	: socket_(std::exchange(other.socket_, kNoSocket)), port_(other.port_) {}

Listener& Listener::operator=(Listener&& other) noexcept {
	if (this != &other) {
		os::close_socket(socket_);
		socket_ = std::exchange(other.socket_, kNoSocket);
		port_ = other.port_;
	}
	return *this;
}

Listener::~Listener() { os::close_socket(socket_); }

} // namespace sp::net
