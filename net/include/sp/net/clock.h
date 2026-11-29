// ports::Clock on the OS monotonic clock.
#pragma once
#include "sp/ports.h"

namespace sp::net {

class SteadyClock final : public ports::Clock {
public:
	Millis now() const override;
	double thread_cpu_ms() const override;
};

// CPU time the calling thread has used, in milliseconds.
double thread_cpu_ms();

} // namespace sp::net
