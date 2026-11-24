// Test helpers: a raw loopback client that sends any bytes, and a pump that runs a loop until a condition holds.
// Everything runs on the test thread, so handler state needs no locks.
#pragma once
#include <chrono>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "socket.h"
#include "sp/net/poll_loop.h"
#include "test_ports.h"

namespace sp::net::test {

// Runs the loop in 5 ms turns until `done` or the deadline. Returns done().
inline bool pump(PollLoop& loop, const std::function<bool()>& done, int max_ms = 3000) {
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
	while (!done()) {
		if (std::chrono::steady_clock::now() > deadline) return false;
		loop.run_once(Millis{5});
	}
	return true;
}

// Records every callback. Echoes lines and answers requests with 200 and the request body when asked.
struct Recorder : Handler {
	bool echo = false;
	bool answer = false;
	bool allow = true;
	std::vector<std::pair<ConnId, std::string>> lines;
	std::vector<std::pair<ConnId, HttpRequest>> requests;
	std::vector<std::pair<ConnId, CloseReason>> closed;

	void on_line(PollLoop& loop, ConnId c, std::string_view line) override {
		lines.emplace_back(c, std::string(line));
		if (echo) loop.send_line(c, line);
	}
	void on_http(PollLoop& loop, ConnId c, HttpRequest request) override {
		if (answer) loop.respond(c, HttpResponse{200, "application/json", request.body, {}});
		requests.emplace_back(c, std::move(request));
	}
	void on_closed(PollLoop&, ConnId c, CloseReason why) override { closed.emplace_back(c, why); }
	bool authorize(const HttpRequest&) override { return allow; }
};

class RawClient {
public:
	// Connects blocking, which completes on loopback before the server accepts, then turns non-blocking.
	explicit RawClient(int port) : s_(os::open_socket(SOCK_STREAM)) {
		connected_ = s_ != kNoSocket && os::connect_loopback(s_, port) == 0 && os::set_nonblocking(s_);
	}
	RawClient(const RawClient&) = delete;
	RawClient& operator=(const RawClient&) = delete;
	~RawClient() { os::close_socket(s_); }

	bool connected() const { return connected_; }

	// Sends every byte, running `loop` whenever the socket is full. false if the peer closed first.
	bool write(PollLoop& loop, std::string_view bytes, int max_ms = 5000) {
		std::size_t at = 0;
		bool ok = pump(loop, [&] {
			while (at < bytes.size()) {
				std::ptrdiff_t n = os::send_some(s_, bytes.data() + at, bytes.size() - at);
				if (n < 0) {
					if (os::would_block(os::error_code())) return false;
					failed_ = true;
					return true;
				}
				at += static_cast<std::size_t>(n);
			}
			return true;
		}, max_ms);
		return ok && !failed_;
	}

	// Reads what has arrived. Sets eof() at end of stream or reset.
	std::string drain() {
		std::string got;
		char buf[64 * 1024];
		for (;;) {
			std::ptrdiff_t n = os::recv_some(s_, buf, sizeof buf);
			if (n > 0) {
				got.append(buf, static_cast<std::size_t>(n));
				continue;
			}
			if (n < 0 && os::would_block(os::error_code())) return got;
			eof_ = true;
			return got;
		}
	}

	// Runs `loop` and reads until the server closes the connection.
	std::string read_to_eof(PollLoop& loop, int max_ms = 3000) {
		std::string got;
		pump(loop, [&] {
			got += drain();
			return eof_;
		}, max_ms);
		return got;
	}

	bool eof() const { return eof_; }

private:
	SocketHandle s_;
	bool connected_ = false;
	bool failed_ = false;
	bool eof_ = false;
};

} // namespace sp::net::test
