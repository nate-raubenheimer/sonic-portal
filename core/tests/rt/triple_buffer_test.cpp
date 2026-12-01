// TripleBuffer (sp/rt.h): T{} before the first publish, newest value wins, and no torn or older
// value under contention. Verifies P05, issue #15.
#include <catch2/catch_test_macros.hpp>
#include <array>
#include <cstdint>
#include "sp/rt.h"
#include "stress.h"

namespace {

// Every field derives from n, and Stamp{} is stamp(0), so a mix of two publishes is detectable.
struct Stamp {
	std::uint64_t n = 0;
	std::array<std::uint64_t, 7> echo{};
};

Stamp stamp(std::uint64_t n) {
	Stamp s{n, {}};
	for (std::size_t i = 0; i < s.echo.size(); ++i) s.echo[i] = n * (i + 3);
	return s;
}

bool whole(const Stamp& s) {
	for (std::size_t i = 0; i < s.echo.size(); ++i)
		if (s.echo[i] != s.n * (i + 3)) return false;
	return true;
}

} // namespace

TEST_CASE("TripleBuffer returns T{} before the first publish") {
	sp::rt::TripleBuffer<sp::rt::RtParams> tb;
	CHECK(tb.acquire().level_gain == 1.0f);
	CHECK(tb.acquire().ramp_samples == 2400);
}

TEST_CASE("TripleBuffer acquire returns the newest publish and holds it until another arrives") {
	sp::rt::TripleBuffer<Stamp> tb;
	tb.publish(stamp(1));
	tb.publish(stamp(2));
	CHECK(tb.acquire().n == 2);
	CHECK(tb.acquire().n == 2);
	tb.publish(stamp(3));
	CHECK(tb.acquire().n == 3);
	CHECK(tb.acquire().n == 3);
}

TEST_CASE("TripleBuffer reader never sees a torn or older value under contention") {
	sp::rt::TripleBuffer<Stamp> tb;
	std::uint64_t acquires = 0, torn = 0, older = 0, distinct = 0;
	run_pair(
		[&] {
			for (std::uint64_t n = 1; n <= kStressOps; ++n) tb.publish(stamp(n));
		},
		[&] {
			std::uint64_t last = 0;
			while (last != kStressOps || acquires < kStressOps) {
				const Stamp& s = tb.acquire();
				++acquires;
				if (!whole(s)) ++torn;
				if (s.n < last) ++older;
				if (s.n != last) ++distinct;
				last = s.n;
			}
		});
	INFO("acquires " << acquires << ", distinct values seen " << distinct);
	CHECK(torn == 0);
	CHECK(older == 0);
	CHECK(distinct > 1);
}
