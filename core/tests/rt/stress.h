// Shared by the rt stress tests: the operation count and a two-thread runner. tests.cmake lowers
// SP_RT_STRESS_OPS to 10^6 for the ThreadSanitizer build. The default, 10^7, is plan P05's count.
#pragma once
#include <atomic>
#include <cstdint>
#include <thread>

#ifndef SP_RT_STRESS_OPS
#define SP_RT_STRESS_OPS 10'000'000
#endif
inline constexpr std::uint64_t kStressOps = SP_RT_STRESS_OPS;

// Catch2 assertions are not thread-safe, so the bodies count failures and the test checks the
// counts after the join. Both threads start together so their operations overlap.
template <class Writer, class Reader>
void run_pair(Writer writer, Reader reader) {
	std::atomic<int> ready{0};
	auto start_together = [&] {
		ready.fetch_add(1);
		while (ready.load() < 2) {}
	};
	std::thread w([&] { start_together(); writer(); });
	std::thread r([&] { start_together(); reader(); });
	w.join();
	r.join();
}
