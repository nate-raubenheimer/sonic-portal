// sp-net-fixture: listens on the first free port in 47900..47909, prints "listening <port>", echoes each
// NDJSON line back, and answers each HTTP POST that passes the transport's checks with 200 and its body.
// Runs until killed. tests/live.sh drives it with curl and nc.
#include <cstdio>
#include "sp/net/poll_loop.h"

using namespace sp::net;

struct Echo : Handler {
	void on_line(PollLoop& loop, sp::ConnId c, std::string_view line) override { loop.send_line(c, line); }
	void on_http(PollLoop& loop, sp::ConnId c, HttpRequest request) override {
		loop.respond(c, HttpResponse{200, "application/json", request.body, {}});
	}
	void on_closed(PollLoop&, sp::ConnId, CloseReason) override {}
};

int main() {
	auto listener = Listener::bind_first_free();
	if (!listener) {
		std::fprintf(stderr, "no free port in %d..%d\n", kFirstPort, kLastPort);
		return 1;
	}
	std::printf("listening %d\n", listener->port());
	std::fflush(stdout);
	Echo echo;
	PollLoop loop(echo);
	loop.listen(std::move(*listener));
	for (;;) loop.run_once(sp::Millis{1000});
}
