#include "sp/net/listener.h"
#include <utility>
#include "socket.h"

namespace sp::net {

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
		if (os::bind_loopback(s, port) && ::listen(os::native(s), SOMAXCONN) == 0 && os::set_nonblocking(s))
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
