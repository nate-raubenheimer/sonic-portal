// sp-net-fixture [<first> <last>]: listens on the first free port in first..last, or in the tests' port
// block (test_ports.h) when not given, prints "listening <port>", echoes each NDJSON line back, and
// answers each HTTP POST that passes the transport's checks with 200 and its body. Runs until killed.
// tests/live.sh drives it with curl and nc.
#include <cstdio>
#include <cstdlib>
#include "sp/net/poll_loop.h"
#include "test_ports.h"

using namespace sp::net;
using namespace sp::net::test;

struct Echo : Handler {
	void on_line(PollLoop& loop, sp::ConnId c, std::string_view line) override { loop.send_line(c, line); }
	void on_http(PollLoop& loop, sp::ConnId c, HttpRequest request) override {
		loop.respond(c, HttpResponse{200, "application/json", request.body, {}});
	}
	void on_closed(PollLoop&, sp::ConnId, CloseReason) override {}
};

int main(int argc, char** argv) {
	int first = argc == 3 ? std::atoi(argv[1]) : first_test_port();
	int last = argc == 3 ? std::atoi(argv[2]) : last_test_port();
	auto listener = Listener::bind_first_free(first, last);
	if (!listener) {
		std::fprintf(stderr, "no free port in %d..%d\n", first, last);
		return 1;
	}
	std::printf("listening %d\n", listener->port());
	std::fflush(stdout);
	Echo echo;
	PollLoop loop(echo);
	loop.listen(std::move(*listener));
	for (;;) loop.run_once(sp::Millis{1000});
}
