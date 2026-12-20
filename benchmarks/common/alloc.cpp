/**
 * MIT License
 *
 * Copyright (c) 2026 Mathieu Rabine
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

// bench.
#include <common/alloc.hpp>

// C++.
#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <atomic>
#include <cerrno>

// C.
#include <malloc.h>
#include <unistd.h>

extern "C" {
void* __libc_memalign (size_t alignment, size_t size);
void* __libc_calloc (size_t count, size_t size);
void* __libc_realloc (void* ptr, size_t size);
void* __libc_malloc (size_t size);
void __libc_free (void* ptr);
}

namespace
{
    /**
     * @brief allocation counters of a thread.
     */
    struct alignas (64) Slot
    {
        std::atomic<uint64_t> count{0}; /**< successful allocations. */
        std::atomic<int64_t> live{0};   /**< bytes allocated minus bytes freed. */
    };

    static_assert (sizeof (Slot) == 64, "a slot must fill one cache line");

    /// number of slots, the last one shared by the threads beyond.
    constexpr size_t slotCount = 64;

    /// allocation counters, one cache line per thread.
    Slot slots[slotCount];

    /// slots handed out.
    std::atomic<size_t> slotsUsed{0};

    /// slot of the calling thread.
    thread_local Slot* threadSlot = nullptr;

    // =========================================================================
    //   CLASS     :
    //   METHOD    : slot
    // =========================================================================
    inline Slot& slot () noexcept
    {
        if (!threadSlot)
        {
            threadSlot = &slots[std::min (slotsUsed.fetch_add (1, std::memory_order_relaxed), slotCount - 1)];
        }
        return *threadSlot;
    }

    // =========================================================================
    //   CLASS     :
    //   METHOD    : used
    // =========================================================================
    inline size_t used () noexcept
    {
        return std::min (slotsUsed.load (std::memory_order_relaxed), slotCount);
    }

    // =========================================================================
    //   CLASS     :
    //   METHOD    : track
    // =========================================================================
    inline void* track (void* ptr) noexcept
    {
        if (ptr)
        {
            Slot& self = slot ();
            self.count.fetch_add (1, std::memory_order_relaxed);
            self.live.fetch_add (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
        }
        return ptr;
    }

    // =========================================================================
    //   CLASS     :
    //   METHOD    : untrack
    // =========================================================================
    inline void untrack (void* ptr) noexcept
    {
        if (ptr)
        {
            slot ().live.fetch_sub (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
        }
    }
}

namespace bench
{
    namespace alloc
    {
        // =========================================================================
        //   CLASS     :
        //   METHOD    : count
        // =========================================================================
        uint64_t count () noexcept
        {
            uint64_t total = 0;
            for (size_t i = 0; i < used (); ++i)
            {
                total += slots[i].count.load (std::memory_order_relaxed);
            }
            return total;
        }

        // =========================================================================
        //   CLASS     :
        //   METHOD    : live
        // =========================================================================
        int64_t live () noexcept
        {
            int64_t total = 0;
            for (size_t i = 0; i < used (); ++i)
            {
                total += slots[i].live.load (std::memory_order_relaxed);
            }
            return total;
        }
    }
}

extern "C" {
// =========================================================================
//   CLASS     :
//   METHOD    : malloc
// =========================================================================
void* malloc (size_t size)
{
    return track (__libc_malloc (size));
}

// =========================================================================
//   CLASS     :
//   METHOD    : calloc
// =========================================================================
void* calloc (size_t count, size_t size)
{
    return track (__libc_calloc (count, size));
}

// =========================================================================
//   CLASS     :
//   METHOD    : realloc
// =========================================================================
void* realloc (void* ptr, size_t size)
{
    untrack (ptr);
    void* out = __libc_realloc (ptr, size);
    if (!out && size)
    {
        slot ().live.fetch_add (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
        return nullptr;
    }
    return track (out);
}

// =========================================================================
//   CLASS     :
//   METHOD    : free
// =========================================================================
void free (void* ptr)
{
    untrack (ptr);
    __libc_free (ptr);
}

// =========================================================================
//   CLASS     :
//   METHOD    : memalign
// =========================================================================
void* memalign (size_t alignment, size_t size)
{
    return track (__libc_memalign (alignment, size));
}

// =========================================================================
//   CLASS     :
//   METHOD    : aligned_alloc
// =========================================================================
void* aligned_alloc (size_t alignment, size_t size)
{
    return track (__libc_memalign (alignment, size));
}

// =========================================================================
//   CLASS     :
//   METHOD    : posix_memalign
// =========================================================================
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

// =========================================================================
//   CLASS     :
//   METHOD    : valloc
// =========================================================================
void* valloc (size_t size)
{
    return track (__libc_memalign (static_cast<size_t> (sysconf (_SC_PAGESIZE)), size));
}
}
