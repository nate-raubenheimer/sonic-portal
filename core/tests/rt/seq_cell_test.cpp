// SeqCell (sp/rt.h) as EpochRequest and TransportCell: initial values, and no torn or older read
// accepted under contention. Verifies P05, issue #15.
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include "sp/rt.h"
#include "stress.h"

namespace {

// Each n maps to a field set whose fields all derive from n, so a mix of two writes is detectable.
// make(0) is the cell's initial value.
struct WindowFields {
	using Cell = sp::rt::EpochRequest;
	static sp::rt::ArmedWindow make(std::uint64_t n) {
		const auto i = static_cast<std::int64_t>(n);
		return {static_cast<std::uint32_t>(n), i * 1024, -3 * i, 5 * i, -7 * i};
	}
	static std::uint64_t order(const sp::rt::ArmedWindow& w) { return w.epoch; }
	static bool whole(const sp::rt::ArmedWindow& w) { return w == make(w.epoch); }
};

struct TransportFields {
	using Cell = sp::rt::TransportCell;
	static sp::rt::Transport make(std::uint64_t n) {
		if (n == 0) return {};
		const auto i = static_cast<std::int64_t>(n);
		return {n % 2 == 1, n % 3 == 1, n % 5 == 1, 60.0 + static_cast<double>(n % 1000), 44100.0 + static_cast<double>(n % 7),
			i * 64, i * 2, i * 2 + 4096, static_cast<std::int32_t>(n % 13), static_cast<std::int32_t>(n % 17), n};
	}
	static std::uint64_t order(const sp::rt::Transport& t) { return t.jump_epoch; }
	static bool whole(const sp::rt::Transport& t) { return t == make(t.jump_epoch); }
};

} // namespace

TEST_CASE("EpochRequest starts disarmed and returns what was stored") {
	sp::rt::EpochRequest cell;
	REQUIRE(cell.try_load().has_value());
	CHECK(cell.try_load()->epoch == 0);
	cell.store({.epoch = 7, .start_sample = 48000, .length_samples = 96000});
	const auto w = cell.try_load();
	REQUIRE(w.has_value());
	CHECK(w->epoch == 7);
	CHECK(w->start_sample == 48000);
	CHECK(w->length_samples == 96000);
}

TEST_CASE("TransportCell starts at the default transport") {
	sp::rt::TransportCell cell;
	CHECK(cell.try_load() == sp::rt::Transport{});
	CHECK(cell.try_load()->tempo_bpm == 120.0);
	CHECK(cell.try_load()->ts_den == 4);
}

TEMPLATE_TEST_CASE("SeqCell reader never accepts a torn or older field set under contention", "", WindowFields,
		TransportFields) {
	typename TestType::Cell cell;
	std::uint64_t accepted = 0, retries = 0, torn = 0, older = 0;
	run_pair(
		[&] {
			for (std::uint64_t n = 1; n <= kStressOps; ++n) cell.store(TestType::make(n));
		},
		[&] {
			std::uint64_t last = 0;
			while (last != kStressOps || accepted + retries < kStressOps) {
				const auto v = cell.try_load();
				if (!v) {
					++retries;
					continue;
				}
				++accepted;
				if (!TestType::whole(*v)) ++torn;
				if (TestType::order(*v) < last) ++older;
				last = TestType::order(*v);
			}
		});
	INFO("accepted " << accepted << ", retried " << retries);
	CHECK(torn == 0);
	CHECK(older == 0);
	CHECK(retries > 0);
}
