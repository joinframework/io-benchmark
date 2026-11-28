#pragma once

#include "common/alloc.hpp"
#include "common/loop.hpp"

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <numeric>
#include <vector>

#include <malloc.h>

namespace metrics_detail
{
    inline double clock_seconds (clockid_t clock)
    {
        timespec ts{};
        clock_gettime (clock, &ts);
        return static_cast<double> (ts.tv_sec) + static_cast<double> (ts.tv_nsec) * 1e-9;
    }

    /// resident set size of the process, in bytes.
    inline int64_t rss_bytes ()
    {
        long pages = 0;
        if (FILE* f = std::fopen ("/proc/self/statm", "r"))
        {
            long size = 0;
            if (std::fscanf (f, "%ld %ld", &size, &pages) != 2)
            {
                pages = 0;
            }
            std::fclose (f);
        }
        return static_cast<int64_t> (pages) * sysconf (_SC_PAGESIZE);
    }

    /// user and system clock ticks of a thread.
    inline void thread_ticks (pid_t tid, uint64_t& utime, uint64_t& stime)
    {
        utime = stime = 0;
        char path[64];
        std::snprintf (path, sizeof (path), "/proc/self/task/%d/stat", tid);
        FILE* f = std::fopen (path, "r");
        if (!f)
        {
            return;
        }
        char buf[1024];
        size_t n = std::fread (buf, 1, sizeof (buf) - 1, f);
        std::fclose (f);
        buf[n] = '\0';
        // fields after the parenthesised command name: state is field 3, utime 14, stime 15.
        const char* p = std::strrchr (buf, ')');
        if (!p)
        {
            return;
        }
        unsigned long long u = 0, s = 0;
        if (std::sscanf (p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &u, &s) == 2)
        {
            utime = u;
            stime = s;
        }
    }

    /// voluntary plus involuntary context switches of a thread.
    inline uint64_t thread_ctxsw (pid_t tid)
    {
        char path[64];
        std::snprintf (path, sizeof (path), "/proc/self/task/%d/status", tid);
        FILE* f = std::fopen (path, "r");
        if (!f)
        {
            return 0;
        }
        uint64_t total = 0;
        char line[256];
        while (std::fgets (line, sizeof (line), f))
        {
            unsigned long long value = 0;
            if (std::sscanf (line, "voluntary_ctxt_switches: %llu", &value) == 1 ||
                std::sscanf (line, "nonvoluntary_ctxt_switches: %llu", &value) == 1)
            {
                total += value;
            }
        }
        std::fclose (f);
        return total;
    }
}

/// memory footprint of a scenario: snapshot taken before the event loop is created, compared after setup.
class MemoryProbe
{
public:
    MemoryProbe ()
    {
        malloc_trim (0);
        _heap = alloc_stats::live.load (std::memory_order_relaxed);
        _rss = metrics_detail::rss_bytes ();
    }

    /// report the heap and RSS growth since construction.
    void report (benchmark::State& state) const
    {
        state.counters["mem_heap"] =
            static_cast<double> (alloc_stats::live.load (std::memory_order_relaxed) - _heap);
        state.counters["mem_rss"] = static_cast<double> (metrics_detail::rss_bytes () - _rss);
    }

private:
    int64_t _heap;
    int64_t _rss;
};

/// CPU, scheduling and allocation cost of the timed section.
class RunProbe
{
public:
    explicit RunProbe (const LoopThread& loop)
    : _loop (loop)
    {
        _wall = std::chrono::steady_clock::now ();
        _loopCpu = loop.cpu_seconds ();
        _procCpu = metrics_detail::clock_seconds (CLOCK_PROCESS_CPUTIME_ID);
        _benchCpu = metrics_detail::clock_seconds (CLOCK_THREAD_CPUTIME_ID);
        metrics_detail::thread_ticks (loop.tid (), _utime, _stime);
        _ctxsw = metrics_detail::thread_ctxsw (loop.tid ());
        _allocs = alloc_stats::count.load (std::memory_order_relaxed);
    }

    /// report the counters, ops being the number of operations performed in the timed section.
    void report (benchmark::State& state, uint64_t ops) const
    {
        const uint64_t allocs = alloc_stats::count.load (std::memory_order_relaxed) - _allocs;
        const uint64_t ctxsw = metrics_detail::thread_ctxsw (_loop.tid ()) - _ctxsw;
        uint64_t utime = 0, stime = 0;
        metrics_detail::thread_ticks (_loop.tid (), utime, stime);
        utime -= _utime;
        stime -= _stime;

        const double wall = std::chrono::duration<double> (std::chrono::steady_clock::now () - _wall).count ();
        const double loopCpu = _loop.cpu_seconds () - _loopCpu;
        const double procCpu = metrics_detail::clock_seconds (CLOCK_PROCESS_CPUTIME_ID) - _procCpu;
        const double benchCpu = metrics_detail::clock_seconds (CLOCK_THREAD_CPUTIME_ID) - _benchCpu;
        const double sysShare = (utime + stime) ? static_cast<double> (stime) / static_cast<double> (utime + stime) : 0.0;
        const double perOp = ops ? 1.0 / static_cast<double> (ops) : 0.0;

        state.counters["cpu_loop"] = loopCpu / wall;
        state.counters["cpu_loop_sys"] = loopCpu * sysShare / wall;
        state.counters["cpu_aux"] = std::max (0.0, procCpu - loopCpu - benchCpu) / wall;
        state.counters["ctxsw"] = static_cast<double> (ctxsw) * perOp;
        state.counters["allocs"] = static_cast<double> (allocs) * perOp;
    }

private:
    const LoopThread& _loop;
    std::chrono::steady_clock::time_point _wall;
    double _loopCpu, _procCpu, _benchCpu;
    uint64_t _utime = 0, _stime = 0, _ctxsw = 0, _allocs = 0;
};

/// report the latency distribution of samples, in nanoseconds; sorts them.
inline void report_latency (benchmark::State& state, std::vector<uint32_t>& samples)
{
    if (samples.empty ())
    {
        return;
    }
    std::sort (samples.begin (), samples.end ());
    const size_t n = samples.size ();
    const auto at = [&] (size_t permille) {
        return static_cast<double> (samples[n * permille / 1000]);
    };
    state.counters["lat_min_ns"] = static_cast<double> (samples.front ());
    state.counters["lat_mean_ns"] =
        static_cast<double> (std::accumulate (samples.begin (), samples.end (), uint64_t{0})) / static_cast<double> (n);
    state.counters["lat_p50_ns"] = at (500);
    state.counters["lat_p90_ns"] = at (900);
    state.counters["lat_p99_ns"] = at (990);
    state.counters["lat_p999_ns"] = at (999);
    state.counters["lat_max_ns"] = static_cast<double> (samples.back ());
}
