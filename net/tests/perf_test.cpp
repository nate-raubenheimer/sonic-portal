// Hub-side CPU cost of the poll loop: receiving a burst of window results, and idling.
// Both read the CPU time of the loop's own thread, so the client thread and poll waits are not counted.
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>
#include "sp/net/clock.h"
#include "sp/net/poll_loop.h"
#include "test_support.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

using namespace sp::net;
using sp::net::test::bind_test_listener;
using sp::net::test::pump;
using sp::net::test::Recorder;

namespace {

double thread_cpu_ms() {
#ifdef _WIN32
	FILETIME created, exited, kernel, user;
	GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user);
	auto ticks = [](FILETIME f) { return (static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
	return static_cast<double>(ticks(kernel) + ticks(user)) / 1e4;
#else
	timespec t{};
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
#endif
}

constexpr std::size_t kTracks = 32;
constexpr std::size_t kWindowResultBytes = 45 * 1000;

} // namespace

TEST_CASE("The loop receives 32 concurrent 45 kB lines in under 20 ms of CPU and idles under 0.1% of a core", "[perf]") {
	const std::string window_result = "{" + std::string(kWindowResultBytes - 2, 'x') + "}";
	std::vector<double> burst_ms;

	for (int run = 0; run < 5; ++run) {
		Recorder hub;
		PollLoop loop(hub);
		auto l = bind_test_listener();
		REQUIRE(l);
		const int port = l->port();
		loop.listen(std::move(*l));

		std::atomic<bool> received{false};
		std::thread tracks([&] {
			Recorder client;
			PollLoop out(client);
			for (std::size_t i = 0; i < kTracks; ++i) out.send_line(out.connect(port), window_result);
			while (!received) out.run_once(sp::Millis{5});
		});
		double start = thread_cpu_ms();
		bool all = pump(loop, [&] { return hub.lines.size() == kTracks; }, 10000);
		double used = thread_cpu_ms() - start;

		if (all && run == 0) {
			// Share of one core over 3 s of run_once(turn). A loop that spins on an idle socket fails at any turn.
			auto idle_share = [&](sp::Millis turn) {
				SteadyClock clock;
				double cpu_start = thread_cpu_ms();
				sp::Millis wall_start = clock.now();
				while (clock.now().v - wall_start.v < 3000) loop.run_once(turn);
				return (thread_cpu_ms() - cpu_start) / static_cast<double>(clock.now().v - wall_start.v);
			};
			// The limit applies to the loop alone: with nothing due, a caller passes a long timeout.
			double own = idle_share(sp::Millis{1000});
			// The hub also wakes every 50 ms to read the transport. That cost is P24's hub-thread budget.
			double hub_cadence = idle_share(sp::Millis{50});
			std::printf("perf idle: %.4f%% of one core at 1 s turns (limit 0.1%%), %.4f%% at 50 ms turns, "
			            "%zu connections open\n", own * 100.0, hub_cadence * 100.0, loop.connection_count());
			CHECK(loop.connection_count() == kTracks);
			CHECK(own < 0.001);
		}
		received = true;
		tracks.join();
		REQUIRE(all);
		CHECK(std::all_of(hub.lines.begin(), hub.lines.end(), [&](const auto& got) { return got.second == window_result; }));
		burst_ms.push_back(used);
	}

	std::vector<double> sorted = burst_ms;
	std::sort(sorted.begin(), sorted.end());
	std::printf("perf burst: %zu x %zu B lines, loop CPU ms per run:", kTracks, kWindowResultBytes);
	for (double ms : burst_ms) std::printf(" %.2f", ms);
	std::printf(" (median %.2f, max %.2f, limit 20)\n", sorted[sorted.size() / 2], sorted.back());
	CHECK(sorted.back() < 20.0);
}
