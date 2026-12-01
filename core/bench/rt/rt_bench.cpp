// ns per operation for the rt.h primitives. Each row is the median of kRuns runs with their range.
// Exits 1 when acquire, idle or with a writer publishing, is above 50 ns, or a 64-sample stereo push
// is above 300 ns (plan P05, issue #15). It also exits 1 when a push is refused or a handoff read
// misses the new value. The two handoff rows are reported, not gated: they time cross-core cache
// misses, and one miss alone is near 60 ns on an M-series Mac.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>
#include "sp/rt.h"

namespace {

constexpr int kRuns = 11;
constexpr std::uint64_t kOps = 1'000'000;
volatile std::uint64_t sink = 0;

// A compiler-only barrier in every loop iteration, so each timed call really runs. Without it clang
// merges the repeated atomic loads and stores and the loop times nothing.
void keep() { std::atomic_signal_fence(std::memory_order_seq_cst); }

// Taking an object's address here stops clang from treating its atomics as plain locals.
void* volatile escape = nullptr;

struct Row { double median, lo, hi; };

template <class F>
Row measure(F run_once) {
	std::array<double, kRuns> ns{};
	for (double& v : ns) v = run_once();
	std::sort(ns.begin(), ns.end());
	return {ns[kRuns / 2], ns.front(), ns.back()};
}

template <class F>
double ns_per_op(std::uint64_t ops, F body) {
	const auto t0 = std::chrono::steady_clock::now();
	body();
	const auto t1 = std::chrono::steady_clock::now();
	return std::chrono::duration<double, std::nano>(t1 - t0).count() / static_cast<double>(ops);
}

void print(const char* name, Row r) {
	std::printf("%-54s %8.2f ns  (range %.2f to %.2f, %d runs)\n", name, r.median, r.lo, r.hi, kRuns);
}

} // namespace

int main() {
	sp::rt::TripleBuffer<sp::rt::RtParams> params;
	escape = &params;
	params.publish(sp::rt::RtParams{});

	const Row acquire_idle = measure([&] {
		return ns_per_op(kOps, [&] {
			std::uint64_t s = 0;
			for (std::uint64_t i = 0; i < kOps; ++i, keep()) s += params.acquire().ramp_samples;
			sink = s;
		});
	});

	std::uint64_t fresh = 0;
	const Row acquire_contended = measure([&] {
		std::atomic<bool> stop{false};
		std::thread writer([&] {
			sp::rt::RtParams p;
			while (!stop.load(std::memory_order_relaxed)) {
				++p.layer_rev;
				params.publish(p);
			}
		});
		const double ns = ns_per_op(kOps, [&] {
			std::uint32_t last = 0;
			for (std::uint64_t i = 0; i < kOps; ++i, keep()) {
				const std::uint32_t rev = params.acquire().layer_rev;
				fresh += rev != last;
				last = rev;
			}
		});
		stop = true;
		writer.join();
		return ns;
	});

	// Every acquire picks up a value the writer core just published: the cache-miss case. The two
	// threads hand off each round, and a row is the round time with the read less the round time
	// without it. The plain atomic load row is the floor any cross-thread read pays.
	constexpr std::uint64_t kRounds = 100'000;
	enum class Read { None, Atomic, Acquire };
	std::atomic<std::uint32_t> plain{0};
	escape = &plain;
	std::uint64_t handoff_errors = 0;
	auto lockstep = [&](Read read) {
		std::atomic<std::uint64_t> published{0}, taken{0};
		std::thread writer([&] {
			sp::rt::RtParams p;
			for (std::uint64_t n = 1; n <= kRounds; ++n) {
				p.layer_rev = static_cast<std::uint32_t>(n);
				params.publish(p);
				plain.store(p.layer_rev, std::memory_order_release);
				published.store(n, std::memory_order_release);
				while (taken.load(std::memory_order_acquire) != n) {}
			}
		});
		const double ns = ns_per_op(kRounds, [&] {
			for (std::uint64_t n = 1; n <= kRounds; ++n) {
				while (published.load(std::memory_order_acquire) != n) {}
				if (read == Read::Acquire) handoff_errors += params.acquire().layer_rev != n;
				if (read == Read::Atomic) handoff_errors += plain.load(std::memory_order_acquire) != n;
				taken.store(n, std::memory_order_release);
			}
		});
		writer.join();
		return ns;
	};
	const Row acquire_fresh = measure([&] { return lockstep(Read::Acquire) - lockstep(Read::None); });
	const Row atomic_fresh = measure([&] { return lockstep(Read::Atomic) - lockstep(Read::None); });

	const Row publish = measure([&] {
		sp::rt::RtParams p;
		return ns_per_op(kOps, [&] {
			for (std::uint64_t i = 0; i < kOps; ++i, keep()) {
				p.layer_rev = static_cast<std::uint32_t>(i);
				params.publish(p);
			}
		});
	});

	sp::rt::EpochRequest epoch;
	escape = &epoch;
	epoch.store({.epoch = 1, .start_sample = 48000, .length_samples = 96000});
	const Row epoch_load = measure([&] {
		return ns_per_op(kOps, [&] {
			std::uint64_t s = 0;
			for (std::uint64_t i = 0; i < kOps; ++i, keep()) s += epoch.try_load()->epoch;
			sink = s;
		});
	});

	sp::rt::TransportCell transport;
	escape = &transport;
	const Row transport_store = measure([&] {
		sp::rt::Transport t;
		return ns_per_op(kOps, [&] {
			for (std::uint64_t i = 0; i < kOps; ++i, keep()) {
				t.position = static_cast<std::int64_t>(i);
				transport.store(t);
			}
		});
	});

	// A 2^20-frame ring takes about 15 400 64-sample records. Each run times batches of pushes into
	// an empty ring and drains it untimed between batches.
	constexpr std::uint32_t kBlock = 64, kBatch = 15'000;
	constexpr int kBatches = 64;
	sp::rt::SampleRing ring;
	escape = &ring;
	ring.prepare(1u << 20);
	std::vector<float> left(kBlock, 0.25f), right(kBlock, -0.25f), out(kBlock);
	sp::rt::BlockMeta meta;
	std::uint64_t refused = 0;
	const Row push = measure([&] {
		double total = 0;
		for (int b = 0; b < kBatches; ++b) {
			total += ns_per_op(1, [&] {
				for (std::uint32_t i = 0; i < kBatch; ++i, keep()) {
					meta.timeline_start = i;
					refused += !ring.push(meta, left.data(), right.data(), 0, kBlock);
				}
			});
			while (ring.pop(meta, out, out)) {}
		}
		return total / (kBatch * kBatches);
	});

	print("TripleBuffer::acquire, no new value", acquire_idle);
	print("TripleBuffer::acquire, writer publishing", acquire_contended);
	print("TripleBuffer::acquire, new value from the writer core", acquire_fresh);
	print("std::atomic load, new value from the writer core", atomic_fresh);
	print("TripleBuffer::publish (RtParams)", publish);
	print("EpochRequest::try_load", epoch_load);
	print("TransportCell::store", transport_store);
	print("SampleRing::push, 64-sample stereo block", push);
	print("SampleRing::push, per pushed sample", {push.median / kBlock, push.lo / kBlock, push.hi / kBlock});
	std::printf("acquires that picked up a new value while the writer published: %.1f%%\n",
		100.0 * static_cast<double>(fresh) / static_cast<double>(kOps * kRuns));
	std::printf("handoff reads that missed the new value: %llu (must be 0)\n",
		static_cast<unsigned long long>(handoff_errors));
	std::printf("pushes refused: %llu (must be 0)\n", static_cast<unsigned long long>(refused));

	const double worst_acquire = std::max(acquire_idle.median, acquire_contended.median);
	const bool pass = worst_acquire <= 50.0 && push.median <= 300.0 && refused == 0 && handoff_errors == 0;
	std::printf("%s: worst acquire %.2f ns (limit 50), 64-sample push %.2f ns (limit 300)\n",
		pass ? "PASS" : "FAIL", worst_acquire, push.median);
	return pass ? 0 : 1;
}
