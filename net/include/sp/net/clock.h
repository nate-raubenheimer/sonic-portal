// ports::Clock on the OS monotonic clock.
#pragma once
#include "sp/ports.h"

namespace sp::net {

class SteadyClock final : public ports::Clock {
public:
	Millis now() const override;
};

} // namespace sp::net
