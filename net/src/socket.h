// The only file in sp-net that names an OS socket API. POSIX and Winsock behind one set of calls.
#pragma once
#include <cstddef>
#include <cstdint>
#include "sp/net/listener.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace sp::net::os {

#ifdef _WIN32
using Native = SOCKET;
inline Native native(SocketHandle h) { return static_cast<Native>(h); }
inline int error_code() { return WSAGetLastError(); }
inline bool would_block(int e) { return e == WSAEWOULDBLOCK; }
inline bool connect_pending(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
// Winsock needs WSAStartup before the first socket. A function-local static runs it once, thread-safely,
// and cleans up at exit.
inline void start() {
	struct Wsa {
		Wsa() { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); }
		~Wsa() { WSACleanup(); }
	};
	static Wsa wsa;
}
#else
using Native = int;
inline Native native(SocketHandle h) { return static_cast<Native>(h); }
inline int error_code() { return errno; }
// EINTR counts as would-block: the caller goes back to poll, which reports the socket again.
inline bool would_block(int e) { return e == EWOULDBLOCK || e == EAGAIN || e == EINTR; }
inline bool connect_pending(int e) { return e == EINPROGRESS || e == EINTR; }
inline void start() {}
#endif

inline void close_socket(SocketHandle h) {
	if (h == kNoSocket) return;
#ifdef _WIN32
	closesocket(native(h));
#else
	::close(native(h));
#endif
}

inline bool set_nonblocking(SocketHandle h) {
#ifdef _WIN32
	u_long on = 1;
	return ioctlsocket(native(h), static_cast<long>(FIONBIO), &on) == 0;
#else
	int flags = fcntl(native(h), F_GETFL, 0);
	return flags >= 0 && fcntl(native(h), F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

inline void set_int_option(SocketHandle h, int level, int name, int value) {
	setsockopt(native(h), level, name, reinterpret_cast<const char*>(&value), sizeof value);
}

// Close-on-exec, and no SIGPIPE on a write to a closed peer where the OS signals one per socket.
inline void configure(SocketHandle h, int type) {
#ifndef _WIN32
	fcntl(native(h), F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
	set_int_option(h, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
#endif
	if (type == SOCK_STREAM) set_int_option(h, IPPROTO_TCP, TCP_NODELAY, 1);
}

// A TCP (SOCK_STREAM) or UDP (SOCK_DGRAM) IPv4 socket, blocking. kNoSocket on failure.
inline SocketHandle open_socket(int type) {
	start();
	Native s = ::socket(AF_INET, type, 0);
#ifdef _WIN32
	if (s == INVALID_SOCKET) return kNoSocket;
#else
	if (s < 0) return kNoSocket;
#endif
	auto h = static_cast<SocketHandle>(s);
	configure(h, type);
	return h;
}

inline sockaddr_in loopback(int port) {
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(static_cast<std::uint16_t>(port));
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	return a;
}

inline bool bind_loopback(SocketHandle h, int port) {
	sockaddr_in a = loopback(port);
	return ::bind(native(h), reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
}

// Binds 0.0.0.0, every IPv4 address. Only the probe in listener.cpp does this. Nothing listens there.
inline bool bind_any(SocketHandle h, int port) {
	sockaddr_in a = loopback(port);
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	return ::bind(native(h), reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
}

// 0 when connected or in progress on a non-blocking socket, else the error code.
inline int connect_loopback(SocketHandle h, int port) {
	sockaddr_in a = loopback(port);
	if (::connect(native(h), reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0) return 0;
	int e = error_code();
	return connect_pending(e) ? 0 : e;
}

// The port a socket is bound to, or 0 on failure.
inline int local_port(SocketHandle h) {
	sockaddr_in a{};
	socklen_t len = sizeof a;
	if (getsockname(native(h), reinterpret_cast<sockaddr*>(&a), &len) != 0) return 0;
	return ntohs(a.sin_port);
}

// The pending error on a socket, such as the outcome of a non-blocking connect. 0 means none.
inline int socket_error(SocketHandle h) {
	int e = 0;
	socklen_t len = sizeof e;
	if (getsockopt(native(h), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &len) != 0) return error_code();
	return e;
}

// The next pending connection on a non-blocking listener, or kNoSocket when none is waiting.
inline SocketHandle accept_one(SocketHandle listener) {
	Native s = ::accept(native(listener), nullptr, nullptr);
#ifdef _WIN32
	if (s == INVALID_SOCKET) return kNoSocket;
#else
	if (s < 0) return kNoSocket;
#endif
	auto h = static_cast<SocketHandle>(s);
	configure(h, SOCK_STREAM);
	return h;
}

// Bytes sent or received, or -1 with error_code() set. recv_some returns 0 at end of stream. Winsock
// takes an int length, so one call moves at most 1 GiB. MSG_NOSIGNAL is Linux's per-call form of
// SO_NOSIGPIPE.
inline std::ptrdiff_t send_some(SocketHandle h, const char* data, std::size_t n) {
#ifdef _WIN32
	return ::send(native(h), data, static_cast<int>(n > 0x40000000 ? 0x40000000 : n), 0);
#elif defined(MSG_NOSIGNAL)
	return ::send(native(h), data, n, MSG_NOSIGNAL);
#else
	return ::send(native(h), data, n, 0);
#endif
}

inline std::ptrdiff_t recv_some(SocketHandle h, char* data, std::size_t n) {
#ifdef _WIN32
	return ::recv(native(h), data, static_cast<int>(n > 0x40000000 ? 0x40000000 : n), 0);
#else
	return ::recv(native(h), data, n, 0);
#endif
}

inline int poll_sockets(pollfd* fds, std::size_t n, int timeout_ms) {
#ifdef _WIN32
	return WSAPoll(fds, static_cast<ULONG>(n), timeout_ms);
#else
	return ::poll(fds, static_cast<nfds_t>(n), timeout_ms);
#endif
}

} // namespace sp::net::os
