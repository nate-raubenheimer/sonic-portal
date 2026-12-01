// ports::Clock on the OS monotonic clock. sp-hubd and SP Track's net thread (juce/track/TrackNet.h) use it.
#pragma once
#include "sp/ports.h"

namespace sp::net {

// Stateless, so one instance may be shared by every thread.
class SteadyClock final : public ports::Clock {
public:
	// Milliseconds on std::chrono::steady_clock. The epoch is unspecified, so compare only differences.
	Millis now() const override;
	// Same as the free thread_cpu_ms().
	double thread_cpu_ms() const override;
};

// CPU time the calling thread has used, user plus kernel, in milliseconds. Never throws, and does not
// report an OS failure.
double thread_cpu_ms();

} // namespace sp::net
