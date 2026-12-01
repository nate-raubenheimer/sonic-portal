// The loopback listening socket that serves both the track protocol and HTTP. A hub binds one and hands
// it to PollLoop::listen.
#pragma once
#include <cstdint>
#include <optional>

namespace sp::net {

// A file descriptor on POSIX, a SOCKET on Windows.
using SocketHandle = std::uintptr_t;
inline constexpr SocketHandle kNoSocket = ~SocketHandle{0};

// The ten ports a hub may listen on. Discovery records outside this range are rejected, and a track
// scans these ports when discovery cannot be read.
inline constexpr int kFirstPort = 47900;
inline constexpr int kLastPort = 47909;

// Owns a bound, listening, non-blocking socket and closes it on destruction. Move-only.
class Listener {
public:
	// Binds 127.0.0.1 on the first free port in [first, last]. On macOS, a port that another program
	// holds on 0.0.0.0 or [::] also counts as taken (#82). nullopt when every port is taken or no
	// socket can be opened.
	static std::optional<Listener> bind_first_free(int first = kFirstPort, int last = kLastPort);

	Listener(Listener&& other) noexcept;
	Listener& operator=(Listener&& other) noexcept;
	Listener(const Listener&) = delete;
	Listener& operator=(const Listener&) = delete;
	~Listener();

	int port() const noexcept { return port_; }

private:
	friend class PollLoop;
	Listener(SocketHandle s, int port) : socket_(s), port_(port) {}
	SocketHandle socket_ = kNoSocket;
	int port_ = 0;
};

} // namespace sp::net
