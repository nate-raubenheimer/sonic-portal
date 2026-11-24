#include "sp/net/clock.h"
#include <chrono>

namespace sp::net {

Millis SteadyClock::now() const {
	auto since = std::chrono::steady_clock::now().time_since_epoch();
	return Millis{std::chrono::duration_cast<std::chrono::milliseconds>(since).count()};
}

} // namespace sp::net
