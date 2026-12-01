// PollLoop: one poll() over every socket, with each connection's state in a std::variant.
#include "sp/net/poll_loop.h"
#include <algorithm>
#include <climits>
#include <variant>
#include "sp/net/line_socket.h"
#include "socket.h"

namespace sp::net {
namespace {

struct Pending {};       // accepted, first byte not seen yet
struct Connecting {};    // outbound connect in progress
struct Lines { LineReader reader; };
struct HttpReading { HttpParser parser; };
struct HttpWaiting {};   // on_http delivered, the handler owes respond()
struct Closing {};       // flushing a final response, then closes
using State = std::variant<Pending, Connecting, Lines, HttpReading, HttpWaiting, Closing>;

constexpr std::size_t kReadChunk = std::size_t{64} << 10;
// At most 16 reads (1 MiB) per connection per turn, so one fast sender cannot starve the others.
constexpr int kReadsPerTurn = 16;

} // namespace

struct PollLoop::Conn {
	SocketHandle socket;
	State state;
	std::string out;
	std::size_t sent = 0;

	Conn(SocketHandle s, State st) : socket(s), state(std::move(st)) {}
	Conn(const Conn&) = delete;
	Conn& operator=(const Conn&) = delete;
	~Conn() { os::close_socket(socket); }

	std::size_t backlog() const { return out.size() - sent; }
	// The handler knows this id and has not let go of it, so losing it earns an on_closed.
	bool held() const {
		return std::holds_alternative<Connecting>(state) || std::holds_alternative<Lines>(state) ||
		       std::holds_alternative<HttpWaiting>(state);
	}
};

// The wake socket is a UDP socket connected to itself. WSAPoll accepts only sockets, so a pipe would
// not work on Windows.
PollLoop::PollLoop(Handler& handler) : handler_(handler), read_buf_(kReadChunk) {
	wake_ = os::open_socket(SOCK_DGRAM);
	if (wake_ == kNoSocket) return;
	if (!os::bind_loopback(wake_, 0) || os::connect_loopback(wake_, os::local_port(wake_)) != 0 ||
	    !os::set_nonblocking(wake_)) {
		os::close_socket(wake_);
		wake_ = kNoSocket;
	}
}

PollLoop::~PollLoop() { os::close_socket(wake_); }

void PollLoop::listen(Listener listener) { listener_ = std::move(listener); }

ConnId PollLoop::connect(int port) {
	SocketHandle s = os::open_socket(SOCK_STREAM);
	if (s != kNoSocket && os::set_nonblocking(s) && os::connect_loopback(s, port) == 0) return add(s, true);
	os::close_socket(s);
	ConnId id{next_id_++};
	closed_.emplace_back(id, CloseReason::ConnectFailed);
	return id;
}

void PollLoop::send_line(ConnId c, std::string_view line) {
	Conn* conn = find(c);
	if (!conn) return;
	if (conn->backlog() > kMaxSendBacklogBytes) {
		drop(c, CloseReason::SendBacklog);
		return;
	}
	conn->out.append(line);
	conn->out.push_back('\n');
	if (std::holds_alternative<Lines>(conn->state)) flush(c);
}

void PollLoop::respond(ConnId c, const HttpResponse& response) {
	Conn* conn = find(c);
	if (!conn) return;
	conn->out += serialize(response);
	conn->state = Closing{};
	flush(c);
}

void PollLoop::close(ConnId c) { conns_.erase(c.v); }

void PollLoop::wake() {
	char b = 1;
	os::send_some(wake_, &b, 1);
}

void PollLoop::run_once(Millis timeout) {
	std::vector<pollfd> fds;
	std::vector<std::uint64_t> ids;
	fds.reserve(conns_.size() + 2);
	ids.reserve(conns_.size() + 2);
	auto watch = [&](SocketHandle s, int events, std::uint64_t id) {
		pollfd p{};
		p.fd = os::native(s);
		p.events = static_cast<short>(events);
		fds.push_back(p);
		ids.push_back(id);
	};
	if (wake_ != kNoSocket) watch(wake_, POLLIN, 0);
	if (listener_) watch(listener_->socket_, POLLIN, 0);
	for (const auto& [id, conn] : conns_) {
		bool connecting = std::holds_alternative<Connecting>(conn->state);
		bool closing = std::holds_alternative<Closing>(conn->state);
		int events = (connecting || conn->backlog() > 0) ? POLLOUT : 0;
		if (!connecting && !closing) events |= POLLIN;
		watch(conn->socket, events, id);
	}

	// A queued on_closed, such as from a connect() that failed at once, is delivered without waiting.
	int wait_ms = closed_.empty() ? static_cast<int>(std::clamp<std::int64_t>(timeout.v, 0, INT_MAX)) : 0;
	if (os::poll_sockets(fds.data(), fds.size(), wait_ms) > 0) {
		std::size_t i = 0;
		if (wake_ != kNoSocket && fds[i++].revents != 0) {
			char drain[64];
			while (os::recv_some(wake_, drain, sizeof drain) > 0) {}
		}
		if (listener_ && (fds[i++].revents & POLLIN) != 0) accept_all();
		for (; i < fds.size(); ++i) {
			int revents = fds[i].revents;
			ConnId id{ids[i]};
			Conn* conn = revents != 0 ? find(id) : nullptr;
			if (!conn) continue;
			if (std::holds_alternative<Connecting>(conn->state)) {
				if (os::socket_error(conn->socket) != 0) {
					drop(id, CloseReason::ConnectFailed);
				} else if ((revents & POLLOUT) != 0) {
					conn->state = Lines{};
					flush(id);
				}
				continue;
			}
			if ((revents & (POLLIN | POLLHUP | POLLERR)) != 0) read(id);
			if ((revents & POLLOUT) != 0 && find(id)) flush(id);
		}
	}

	// on_closed runs after every socket is handled, and a callback may close more connections, so
	// deliver in batches until none are left.
	while (!closed_.empty()) {
		auto batch = std::move(closed_);
		closed_.clear();
		for (auto [id, why] : batch) handler_.on_closed(*this, id, why);
	}
}

PollLoop::Conn* PollLoop::find(ConnId c) {
	auto it = conns_.find(c.v);
	return it == conns_.end() ? nullptr : it->second.get();
}

ConnId PollLoop::add(SocketHandle s, bool outbound) {
	ConnId id{next_id_++};
	State state = outbound ? State{Connecting{}} : State{Pending{}};
	conns_.emplace(id.v, std::make_unique<Conn>(s, std::move(state)));
	return id;
}

void PollLoop::accept_all() {
	for (;;) {
		SocketHandle s = os::accept_one(listener_->socket_);
		if (s == kNoSocket) return;
		if (os::set_nonblocking(s)) add(s, false);
		else os::close_socket(s);
	}
}

void PollLoop::read(ConnId c) {
	for (int i = 0; i < kReadsPerTurn; ++i) {
		Conn* conn = find(c);
		if (!conn) return;
		std::ptrdiff_t n = os::recv_some(conn->socket, read_buf_.data(), read_buf_.size());
		if (n < 0 && os::would_block(os::error_code())) return;
		if (n <= 0) {
			drop(c, CloseReason::PeerClosed);
			return;
		}
		on_bytes(c, std::string_view(read_buf_.data(), static_cast<std::size_t>(n)));
	}
}

void PollLoop::on_bytes(ConnId c, std::string_view bytes) {
	Conn* conn = find(c);
	if (std::holds_alternative<Pending>(conn->state)) {
		char first = bytes.front();
		if (first == '{') {
			conn->state = Lines{};
		} else if (first >= 'A' && first <= 'Z') {
			conn->state = HttpReading{};
		} else {
			conns_.erase(c.v);
			return;
		}
	}
	if (auto* lines = std::get_if<Lines>(&conn->state)) {
		std::vector<std::string> complete;
		bool fits = lines->reader.feed(bytes, complete);
		for (const std::string& line : complete) {
			if (!find(c)) return;
			handler_.on_line(*this, c, line);
		}
		if (!fits) drop(c, CloseReason::LineTooLong);
	} else if (std::holds_alternative<HttpReading>(conn->state)) {
		on_http_bytes(c, bytes);
	}
}

void PollLoop::on_http_bytes(ConnId c, std::string_view bytes) {
	Conn* conn = find(c);
	HttpParser::Result parsed = std::get<HttpReading>(conn->state).parser.feed(bytes);
	if (std::holds_alternative<HttpParser::NeedMore>(parsed)) return;
	if (auto* bad = std::get_if<HttpParser::Bad>(&parsed)) {
		respond(c, status_response(bad->status));
		return;
	}
	HttpRequest request = std::move(std::get<HttpRequest>(parsed));
	if (auto refusal = refuse(request)) {
		respond(c, *refusal);
		return;
	}
	if (!handler_.authorize(request)) {
		HttpResponse unauthorized = status_response(401);
		unauthorized.headers.emplace_back("WWW-Authenticate", "Bearer");
		respond(c, unauthorized);
		return;
	}
	conn->state = HttpWaiting{};
	handler_.on_http(*this, c, std::move(request));
}

void PollLoop::flush(ConnId c) {
	Conn* conn = find(c);
	while (conn->backlog() > 0) {
		std::ptrdiff_t n = os::send_some(conn->socket, conn->out.data() + conn->sent, conn->backlog());
		if (n < 0) {
			if (os::would_block(os::error_code())) break;
			drop(c, CloseReason::PeerClosed);
			return;
		}
		conn->sent += static_cast<std::size_t>(n);
	}
	if (conn->backlog() == 0) {
		conn->out.clear();
		conn->sent = 0;
		if (std::holds_alternative<Closing>(conn->state)) conns_.erase(c.v);
	} else if (conn->sent > kReadChunk && conn->sent > conn->out.size() / 2) {
		// Drop the sent prefix only once it is large, so a slow reader does not cost a copy per send.
		conn->out.erase(0, conn->sent);
		conn->sent = 0;
	}
}

void PollLoop::drop(ConnId c, CloseReason why) {
	auto it = conns_.find(c.v);
	if (it == conns_.end()) return;
	bool held = it->second->held();
	conns_.erase(it);
	if (held) closed_.emplace_back(c, why);
}

} // namespace sp::net
