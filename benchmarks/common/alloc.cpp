// Interposes the glibc allocator to count allocations and track the live heap of the whole process.
// Every library allocates through malloc (operator new included), so every one is measured the same way.

#include "common/alloc.hpp"

#include <cerrno>
#include <cstddef>

#include <malloc.h>

extern "C"
{
    void* __libc_malloc (size_t size);
    void* __libc_calloc (size_t count, size_t size);
    void* __libc_realloc (void* ptr, size_t size);
    void* __libc_memalign (size_t alignment, size_t size);
    void __libc_free (void* ptr);
}

namespace alloc_stats
{
    std::atomic<uint64_t> count{0};
    std::atomic<int64_t> live{0};
}

namespace
{
    inline void* track (void* ptr) noexcept
    {
        if (ptr)
        {
            alloc_stats::count.fetch_add (1, std::memory_order_relaxed);
            alloc_stats::live.fetch_add (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
        }
        return ptr;
    }

    inline void untrack (void* ptr) noexcept
    {
        if (ptr)
        {
            alloc_stats::live.fetch_sub (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
        }
    }
}

extern "C"
{
    void* malloc (size_t size)
    {
        return track (__libc_malloc (size));
    }

    void* calloc (size_t count, size_t size)
    {
        return track (__libc_calloc (count, size));
    }

    void* realloc (void* ptr, size_t size)
    {
        untrack (ptr);
        void* out = __libc_realloc (ptr, size);
        if (!out && size)
        {
            // the old block is still allocated.
            alloc_stats::live.fetch_add (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
            return nullptr;
        }
        return track (out);
    }

    void free (void* ptr)
    {
        untrack (ptr);
        __libc_free (ptr);
    }

    void* memalign (size_t alignment, size_t size)
    {
        return track (__libc_memalign (alignment, size));
    }

    void* aligned_alloc (size_t alignment, size_t size)
    {
        return track (__libc_memalign (alignment, size));
    }

    int posix_memalign (void** out, size_t alignment, size_t size)
    {
        if (alignment % sizeof (void*) || (alignment & (alignment - 1)))
        {
            return EINVAL;
        }
        void* ptr = track (__libc_memalign (alignment, size));
        if (!ptr)
        {
            return ENOMEM;
        }
        *out = ptr;
        return 0;
    }

    void* valloc (size_t size)
    {
        return track (__libc_memalign (static_cast<size_t> (sysconf (_SC_PAGESIZE)), size));
    }
}
