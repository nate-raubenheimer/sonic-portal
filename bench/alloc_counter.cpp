// Replaces the global allocation functions so rt_bench can count the allocations a processor makes on
// the audio thread. A call counts while the calling thread's onAudioThread flag is set. Memory that
// comes straight from malloc is not counted here. The RTSan build catches that.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <new>

namespace sp::bench
{
thread_local bool onAudioThread = false;
std::atomic<std::uint64_t> audioAllocations { 0 };
} // namespace sp::bench

namespace
{
void* allocate (std::size_t size, std::size_t alignment) noexcept
{
	if (sp::bench::onAudioThread)
		sp::bench::audioAllocations.fetch_add (1, std::memory_order_relaxed);
	if (size == 0)
		size = 1;
	if (alignment <= alignof (std::max_align_t))
		return std::malloc (size);
#if defined(_WIN32)
	return _aligned_malloc (size, alignment);
#else
	void* p = nullptr;
	return posix_memalign (&p, alignment, size) == 0 ? p : nullptr;
#endif
}

void* allocateOrThrow (std::size_t size, std::size_t alignment)
{
	if (void* p = allocate (size, alignment))
		return p;
	throw std::bad_alloc();
}

void release (void* p, std::size_t alignment) noexcept
{
#if defined(_WIN32)
	if (alignment > alignof (std::max_align_t))
		return _aligned_free (p);
#endif
	(void) alignment;
	std::free (p);
}

constexpr std::size_t plain = alignof (std::max_align_t);
} // namespace

void* operator new (std::size_t n) { return allocateOrThrow (n, plain); }
void* operator new[] (std::size_t n) { return allocateOrThrow (n, plain); }
void* operator new (std::size_t n, std::align_val_t a) { return allocateOrThrow (n, static_cast<std::size_t> (a)); }
void* operator new[] (std::size_t n, std::align_val_t a) { return allocateOrThrow (n, static_cast<std::size_t> (a)); }
void* operator new (std::size_t n, const std::nothrow_t&) noexcept { return allocate (n, plain); }
void* operator new[] (std::size_t n, const std::nothrow_t&) noexcept { return allocate (n, plain); }
void* operator new (std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return allocate (n, static_cast<std::size_t> (a)); }
void* operator new[] (std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return allocate (n, static_cast<std::size_t> (a)); }

void operator delete (void* p) noexcept { release (p, plain); }
void operator delete[] (void* p) noexcept { release (p, plain); }
void operator delete (void* p, std::size_t) noexcept { release (p, plain); }
void operator delete[] (void* p, std::size_t) noexcept { release (p, plain); }
void operator delete (void* p, std::align_val_t a) noexcept { release (p, static_cast<std::size_t> (a)); }
void operator delete[] (void* p, std::align_val_t a) noexcept { release (p, static_cast<std::size_t> (a)); }
void operator delete (void* p, std::size_t, std::align_val_t a) noexcept { release (p, static_cast<std::size_t> (a)); }
void operator delete[] (void* p, std::size_t, std::align_val_t a) noexcept { release (p, static_cast<std::size_t> (a)); }
void operator delete (void* p, const std::nothrow_t&) noexcept { release (p, plain); }
void operator delete[] (void* p, const std::nothrow_t&) noexcept { release (p, plain); }
void operator delete (void* p, std::align_val_t a, const std::nothrow_t&) noexcept { release (p, static_cast<std::size_t> (a)); }
void operator delete[] (void* p, std::align_val_t a, const std::nothrow_t&) noexcept { release (p, static_cast<std::size_t> (a)); }
