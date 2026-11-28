#pragma once

#include <atomic>
#include <cstdint>

#include <unistd.h>

/// process-wide allocation counters, maintained by the malloc interposer in alloc.cpp.
namespace alloc_stats
{
    /// number of successful allocations since start.
    extern std::atomic<uint64_t> count;

    /// bytes currently allocated (usable size).
    extern std::atomic<int64_t> live;
}
