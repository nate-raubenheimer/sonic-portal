// After SampleRing::prepare, publish, acquire, store, try_load, push and pop on the sp/rt.h types
// allocate nothing. Verifies P05, issue #15.
// Replaces global operator new to count allocations made on this thread while a scope is open.
// Left out of the ThreadSanitizer build, whose runtime owns operator new.
#include <catch2/catch_test_macros.hpp>
#include <array>
#include <cstdlib>
#include <new>
#include "sp/rt.h"

namespace {
thread_local bool counting = false;
thread_local int allocations = 0;

template <class F>
int allocations_during(F f) {
	allocations = 0;
	counting = true;
	f();
	counting = false;
	return allocations;
}
} // namespace

void* operator new(std::size_t n) {
	if (counting) ++allocations;
	if (void* p = std::malloc(n ? n : 1)) return p;
	throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

TEST_CASE("The allocation counter sees an allocation") {
	CHECK(allocations_during([] { ::operator delete(::operator new(sizeof(int))); }) == 1);
}

TEST_CASE("Audio-thread operations allocate nothing") {
	sp::rt::TripleBuffer<sp::rt::RtParams> params;
	sp::rt::EpochRequest epoch;
	sp::rt::TransportCell transport;
	sp::rt::SampleRing ring;
	ring.prepare(4096);
	std::array<float, 64> left{}, right{};
	sp::rt::BlockMeta meta;

	CHECK(allocations_during([&] {
		for (int i = 0; i < 1000; ++i) {
			params.publish(sp::rt::RtParams{});
			(void)params.acquire();
			epoch.store({.epoch = 1, .length_samples = 64});
			(void)epoch.try_load();
			transport.store(sp::rt::Transport{});
			(void)transport.try_load();
			(void)ring.push(meta, left.data(), right.data(), 0, 64);
			(void)ring.pop(meta, left, right);
		}
	}) == 0);
}
