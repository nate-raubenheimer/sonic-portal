// SteadyClock and thread_cpu_ms on each OS's clock calls.
#include "sp/net/clock.h"
#include <chrono>

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

namespace sp::net {

Millis SteadyClock::now() const {
	auto since = std::chrono::steady_clock::now().time_since_epoch();
	return Millis{std::chrono::duration_cast<std::chrono::milliseconds>(since).count()};
}

double SteadyClock::thread_cpu_ms() const { return net::thread_cpu_ms(); }

double thread_cpu_ms() {
#ifdef _WIN32
	// FILETIME counts 100 ns ticks, so 1e4 ticks make a millisecond.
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

} // namespace sp::net
