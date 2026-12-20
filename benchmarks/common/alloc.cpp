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
#include <cstddef>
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

namespace bench
{
    namespace alloc
    {
        std::atomic<uint64_t> count{0};
        std::atomic<int64_t> live{0};
    }
}

namespace
{
    // =========================================================================
    //   CLASS     :
    //   METHOD    : track
    // =========================================================================
    inline void* track (void* ptr) noexcept
    {
        if (ptr)
        {
            bench::alloc::count.fetch_add (1, std::memory_order_relaxed);
            bench::alloc::live.fetch_add (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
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
            bench::alloc::live.fetch_sub (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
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
        bench::alloc::live.fetch_add (static_cast<int64_t> (malloc_usable_size (ptr)), std::memory_order_relaxed);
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
