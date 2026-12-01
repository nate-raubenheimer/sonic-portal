// WindowCapture: the audio thread's half of a window. Every path here is allocation, lock and wait free.
#include "common/WindowCapture.h"

#include "common/Realtime.h"

#include <algorithm>

namespace sp
{
namespace
{
template <class... F>
struct Overloaded : F...
{
	using F::operator()...;
};
template <class... F>
Overloaded (F...) -> Overloaded<F...>;

std::uint32_t epochOf (const auto& phase) noexcept
{
	return std::visit (Overloaded { [] (const auto& p) -> std::uint32_t {
								  if constexpr (requires { p.window; })
									  return p.window.epoch;
								  else if constexpr (requires { p.epoch; })
									  return p.epoch;
								  else
									  return 0;
							  } },
					   phase);
}
} // namespace

void WindowCapture::prepare (bool rateChanged) noexcept
{
	if (auto* running = std::get_if<Capturing> (&phase))
		phase = Aborting { running->window.epoch, rateChanged ? wire::AbortReason::SampleRateChanged : wire::AbortReason::HostSuspended };
	else if (auto* armed = std::get_if<Armed> (&phase); armed && rateChanged)
		phase = Aborting { armed->window.epoch, wire::AbortReason::SampleRateChanged };
}

// A request that names a window other than the one in hand replaces it, and epoch 0 cancels it. A
// pending abort goes out first, whatever the request says.
void WindowCapture::follow (const rt::ArmedWindow& next) noexcept
{
	if (std::holds_alternative<Aborting> (phase) || next.epoch == epochOf (phase))
		return;
	if (next.epoch == 0)
		phase = Idle {};
	else
		phase = Armed { next };
}

void WindowCapture::process (const Block& block, const float* left, const float* right, std::uint32_t n) noexcept SP_NONBLOCKING
{
	if (const auto latest = request.try_load())
		wanted = *latest;
	follow (wanted);
	std::visit (Overloaded { [] (Idle&) {},
							 [] (Finished&) {},
							 [this] (Aborting& a) { flush (a); },
							 [&] (Armed& a) { wait (a, block, left, right, n); },
							 [&] (Capturing& c) { capture (c, block, left, right, n); } },
				phase);
}

void WindowCapture::wait (Armed& armed, const Block& block, const float* left, const float* right, std::uint32_t n) noexcept
{
	if (! block.timeline || ! block.playing)
		return;
	const auto at = *block.timeline;
	const auto window = armed.window;
	const auto offset = window.start_sample - at;
	if (offset < 0 || offset >= n)
	{
		armed.waited += n;
		if (armed.waited > window.wait_samples)
			end (window.epoch, wire::AbortReason::Missed);
		return;
	}
	// The agent's move would still be ramping inside the window, so the window would not hear where it
	// settles.
	if (block.rampLeft > offset)
	{
		end (window.epoch, wire::AbortReason::Missed);
		return;
	}
	const auto first = static_cast<std::uint32_t> (offset);
	phase = Capturing { window, window.length_samples, at + n };
	copy (std::get<Capturing> (phase), { .timeline_start = at, .num_samples = n, .epoch = window.epoch, .epoch_start_offset = first }, left, right, first, n - first);
}

void WindowCapture::capture (Capturing& running, const Block& block, const float* left, const float* right, std::uint32_t n) noexcept
{
	const auto epoch = running.window.epoch;
	if (! block.timeline || ! block.playing)
	{
		end (epoch, wire::AbortReason::TransportStopped);
		return;
	}
	const auto at = *block.timeline;
	const bool onward = at == running.expected;
	// A move back is a loop wrap when the host says it loops, or when it is exactly one loop long for a
	// host that does not say.
	const bool wrapped = at < running.expected && (block.looping || running.expected - at == running.window.loop_samples);
	if (! onward && ! wrapped)
	{
		end (epoch, wire::AbortReason::TransportJumped);
		return;
	}
	running.expected = at + n;
	copy (running, { .timeline_start = at, .num_samples = n, .epoch = epoch }, left, right, 0, n);
}

void WindowCapture::copy (Capturing& running, rt::BlockMeta meta, const float* left, const float* right, std::uint32_t first, std::uint32_t count) noexcept
{
	count = static_cast<std::uint32_t> (std::min<std::int64_t> (count, running.left));
	for (std::uint32_t done = 0; done < count;)
	{
		const auto run = std::min (count - done, maxRecord);
		if (! ring.push (meta, left, right, first + done, run))
		{
			end (meta.epoch, wire::AbortReason::Overrun);
			return;
		}
		meta.epoch_start_offset = rt::kNoEpochStart; // only the first record opens the window
		done += run;
	}
	running.left -= count;
	if (running.left == 0)
		phase = Finished { meta.epoch };
}

void WindowCapture::end (std::uint32_t epoch, wire::AbortReason why) noexcept
{
	phase = Aborting { epoch, why };
	flush (std::get<Aborting> (phase));
}

void WindowCapture::flush (const Aborting& aborting) noexcept
{
	static constexpr float none = 0.0f; // the record holds no samples, but memcpy wants a real pointer
	const auto epoch = aborting.epoch;
	if (ring.push ({ .epoch = epoch, .abort = aborting.why }, &none, &none, 0, 0))
		phase = Finished { epoch };
}

} // namespace sp
