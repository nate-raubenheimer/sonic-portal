// The tests' own block of ten loopback ports. A running hub or another worktree's test run may hold any
// of the production ports 47900..47909, so tests use this block. The exceptions are discovery_test.cpp
// and hub_server_test.cpp: a discovery record must name a port in 47900..47909, so they bind that range.
#pragma once
#include <optional>
#include <random>
#include <utility>
#include <vector>
#include "sp/net/listener.h"

namespace sp::net::test {

inline constexpr int kTestPorts = 10;

// The first port of a block in 20000..29999, below every OS's ephemeral range, whose ten ports were all
// free when first asked. The search starts at a random block so two test runs rarely pick the same one.
inline int first_test_port() {
	static const int first = [] {
		int base = 20000 + static_cast<int>(std::random_device{}() % 1000) * kTestPorts;
		for (int tries = 0; tries < 1000; ++tries, base = base == 29990 ? 20000 : base + kTestPorts) {
			std::vector<Listener> held;
			for (int port = base; port < base + kTestPorts; ++port) {
				auto l = Listener::bind_first_free(port, port);
				if (!l) break;
				held.push_back(std::move(*l));
			}
			if (held.size() == kTestPorts) return base;
		}
		return base;
	}();
	return first;
}

inline int last_test_port() { return first_test_port() + kTestPorts - 1; }

// Listener::bind_first_free on the test block instead of the production range.
inline std::optional<Listener> bind_test_listener() {
	return Listener::bind_first_free(first_test_port(), last_test_port());
}

} // namespace sp::net::test
