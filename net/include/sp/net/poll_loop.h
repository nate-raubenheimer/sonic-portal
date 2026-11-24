// One single-threaded poll loop for every socket of a hub or a track: the listener, accepted
// connections, outbound connections and a wake socket that other threads ring.
#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "sp/ids.h"
#include "sp/net/http.h"
#include "sp/net/listener.h"
#include "sp/units.h"

namespace sp::net {

class PollLoop;

enum class CloseReason {
	PeerClosed,      // end of stream, reset or a socket error
	LineTooLong,     // an incoming line passed kMaxLineBytes
	SendBacklog,     // a send found kMaxSendBacklogBytes already waiting
	ConnectFailed,   // an outbound connect was refused or failed
};

// Callbacks run on the loop's thread, inside run_once. They may call any PollLoop method.
struct Handler {
	virtual ~Handler() = default;
	// A line from an NDJSON connection: accepted with first byte '{', or opened by connect().
	virtual void on_line(PollLoop& loop, ConnId c, std::string_view line) = 0;
	// A request that passed refuse() and authorize(). The handler owes respond(c, ...), now or later.
	virtual void on_http(PollLoop& loop, ConnId c, HttpRequest request) = 0;
	// A connection the handler holds went away without close() or respond() from the handler:
	// an NDJSON connection, or an HTTP connection still waiting for its response.
	virtual void on_closed(PollLoop& loop, ConnId c, CloseReason why) = 0;
	// The bearer-auth hook. false answers 401 and the handler never sees the request.
	virtual bool authorize(const HttpRequest&) { return true; }
};

class PollLoop {
public:
	explicit PollLoop(Handler& handler);
	PollLoop(const PollLoop&) = delete;
	PollLoop& operator=(const PollLoop&) = delete;
	~PollLoop();

	// Accepts connections on `listener` from the next run_once. The first byte routes each one:
	// '{' is NDJSON, an uppercase ASCII letter is HTTP, anything else is closed.
	void listen(Listener listener);
	// Opens an NDJSON connection to 127.0.0.1:port. Lines sent before it connects are queued.
	// A failure arrives as on_closed(ConnectFailed).
	ConnId connect(int port);
	// Queues `line` plus '\n'. Drops the connection with on_closed(SendBacklog) if
	// kMaxSendBacklogBytes were already waiting. A closed connection ignores the call.
	void send_line(ConnId c, std::string_view line);
	// Sends the response to an on_http request, then closes the connection.
	void respond(ConnId c, const HttpResponse& response);
	// Closes at once, without on_closed.
	void close(ConnId c);
	// Makes a run_once in progress, or the next one, return. Safe from any thread.
	void wake();
	// Waits up to `timeout` for socket activity or wake(), then runs every callback it caused.
	void run_once(Millis timeout);

	std::size_t connection_count() const noexcept { return conns_.size(); }

private:
	struct Conn;
	Conn* find(ConnId c);
	ConnId add(SocketHandle s, bool outbound);
	void accept_all();
	void read(ConnId c);
	void on_bytes(ConnId c, std::string_view bytes);
	void on_http_bytes(ConnId c, std::string_view bytes);
	void flush(ConnId c);
	void drop(ConnId c, CloseReason why);

	Handler& handler_;
	std::optional<Listener> listener_;
	SocketHandle wake_ = kNoSocket;
	std::uint64_t next_id_ = 1;
	std::unordered_map<std::uint64_t, std::unique_ptr<Conn>> conns_;
	std::vector<std::pair<ConnId, CloseReason>> closed_;
	std::vector<char> read_buf_;
};

} // namespace sp::net
