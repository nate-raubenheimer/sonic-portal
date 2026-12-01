// SampleRing (sp/rt.h): record framing, the requested sample range, the wrap, capacity, the sticky
// overrun flag, and in-order delivery under contention. Verifies P05, issue #15.
#include <catch2/catch_test_macros.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include "sp/rt.h"
#include "stress.h"

namespace {

constexpr std::uint32_t kMaxBlock = 64;

// Block `seq` carries count samples whose values derive from seq, so the reader can check every
// sample it pops. Integers below 2^24 are exact in float.
float sample(std::uint64_t seq, std::uint32_t i) { return static_cast<float>((seq * 131 + i) % (1u << 24)); }
std::uint32_t block_size(std::uint64_t seq) { return 1 + static_cast<std::uint32_t>(seq % kMaxBlock); }

struct Source {
	std::array<float, kMaxBlock + 8> left{}, right{};
	// Fills [first, first + count) and poisons the rest, so a copy of the wrong range shows.
	sp::rt::BlockMeta fill(std::uint64_t seq, std::uint32_t first, std::uint32_t count) {
		left.fill(-1.0f);
		right.fill(-1.0f);
		for (std::uint32_t i = 0; i < count; ++i) {
			left[first + i] = sample(seq, i);
			right[first + i] = -sample(seq, i);
		}
		sp::rt::BlockMeta meta;
		meta.timeline_start = static_cast<std::int64_t>(seq);
		meta.num_samples = first + count;
		meta.epoch = 9;
		meta.epoch_start_offset = first;
		return meta;
	}
	bool push(sp::rt::SampleRing& ring, std::uint64_t seq, std::uint32_t first = 0) {
		const auto count = block_size(seq);
		return ring.push(fill(seq, first, count), left.data(), right.data(), first, count);
	}
};

struct Sink {
	std::array<float, kMaxBlock> left{}, right{};
	sp::rt::BlockMeta meta;
	// nullopt when empty, otherwise whether the popped record is block `seq` with every sample intact.
	std::optional<bool> pop(sp::rt::SampleRing& ring, std::uint64_t seq) {
		const auto count = ring.pop(meta, left, right);
		if (!count) return std::nullopt;
		if (*count != block_size(seq)) return false;
		if (meta.timeline_start != static_cast<std::int64_t>(seq) || meta.epoch != 9) return false;
		for (std::uint32_t i = 0; i < *count; ++i)
			if (left[i] != sample(seq, i) || right[i] != -sample(seq, i)) return false;
		return true;
	}
	bool pop_matches(sp::rt::SampleRing& ring, std::uint64_t seq) { return pop(ring, seq) == true; }
};

} // namespace

TEST_CASE("SampleRing pops nothing when empty or unprepared") {
	sp::rt::SampleRing ring;
	Sink sink;
	CHECK_FALSE(ring.pop(sink.meta, sink.left, sink.right));
	Source src;
	CHECK_FALSE(src.push(ring, 0));
	ring.prepare(1024);
	CHECK_FALSE(ring.pop(sink.meta, sink.left, sink.right));
}

TEST_CASE("SampleRing returns the pushed meta and only the requested sample range") {
	sp::rt::SampleRing ring;
	ring.prepare(1024);
	Source src;
	Sink sink;
	REQUIRE(src.push(ring, 5, 3));
	REQUIRE(sink.pop_matches(ring, 5));
	CHECK(sink.meta.epoch_start_offset == 3);
	CHECK(sink.meta.num_samples == 3 + block_size(5));
	CHECK_FALSE(ring.pop(sink.meta, sink.left, sink.right));
}

TEST_CASE("SampleRing keeps records intact across the wrap") {
	sp::rt::SampleRing ring;
	ring.prepare(1000);
	Source src;
	Sink sink;
	std::uint64_t pushed = 0, popped = 0, bad = 0;
	for (int round = 0; round < 500; ++round) {
		while (src.push(ring, pushed, static_cast<std::uint32_t>(pushed % 5))) ++pushed;
		for (int i = 0; i < 3; ++i)
			if (!sink.pop_matches(ring, popped++)) ++bad;
	}
	CHECK(bad == 0);
	CHECK(pushed > 1000);
}

TEST_CASE("SampleRing holds its capacity less 32 bytes per record") {
	sp::rt::SampleRing ring;
	ring.prepare(1024);   // 8192 bytes, and a 64-sample record takes 32 + 512
	std::array<float, 64> zeros{};
	const sp::rt::BlockMeta meta;
	int accepted = 0;
	while (ring.push(meta, zeros.data(), zeros.data(), 0, 64)) ++accepted;
	CHECK(accepted == 8192 / (32 + 512));
}

TEST_CASE("SampleRing refuses a push when full, sets overrun, and keeps it until cleared") {
	sp::rt::SampleRing ring;
	ring.prepare(256);
	Source src;
	Sink sink;
	CHECK_FALSE(ring.overrun());
	std::uint64_t pushed = 0;
	while (src.push(ring, pushed)) ++pushed;
	CHECK(ring.overrun());
	CHECK_FALSE(src.push(ring, pushed));

	for (std::uint64_t seq = 0; seq < pushed; ++seq) CHECK(sink.pop_matches(ring, seq));
	CHECK(src.push(ring, pushed));
	CHECK(ring.overrun());
	ring.clear_overrun();
	CHECK_FALSE(ring.overrun());
	CHECK(sink.pop_matches(ring, pushed));
}

TEST_CASE("SampleRing delivers every block in order under contention while the producer never waits") {
	sp::rt::SampleRing ring;
	ring.prepare(4096);
	std::uint64_t refused = 0, bad = 0;
	run_pair(
		[&] {
			Source src;
			for (std::uint64_t seq = 0; seq < kStressOps; ++seq)
				while (!src.push(ring, seq, static_cast<std::uint32_t>(seq % 7))) ++refused;
		},
		[&] {
			Sink sink;
			for (std::uint64_t seq = 0; seq < kStressOps;) {
				const auto matched = sink.pop(ring, seq);
				if (!matched) continue;
				if (!*matched) ++bad;
				++seq;
			}
		});
	INFO("pushes refused while full " << refused);
	CHECK(bad == 0);
}
