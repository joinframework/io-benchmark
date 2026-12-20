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

#ifndef IO_BENCH_METRICS_HPP
#define IO_BENCH_METRICS_HPP

// bench.
#include <common/alloc.hpp>
#include <common/loop.hpp>

// Libraries.
#include <benchmark/benchmark.h>

// C++.
#include <algorithm>
#include <numeric>
#include <cstring>
#include <cstdlib>
#include <chrono>
#include <string>
#include <vector>
#include <cstdio>
#include <ctime>

// C.
#include <malloc.h>
#include <unistd.h>

namespace bench
{
    namespace details
    {
        /**
         * @brief read a clock.
         * @param clock clock id.
         * @return clock value in seconds.
         */
        inline double clockSeconds (clockid_t clock)
        {
            timespec ts{};
            clock_gettime (clock, &ts);
            return static_cast<double> (ts.tv_sec) + static_cast<double> (ts.tv_nsec) * 1e-9;
        }

        /**
         * @brief get the resident set size of the process.
         * @return resident set size in bytes.
         */
        inline int64_t rssBytes ()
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

        /**
         * @brief get the user and system clock ticks of a thread.
         * @param tid kernel thread id.
         * @param utime user clock ticks.
         * @param stime system clock ticks.
         */
        inline void threadTicks (pid_t tid, uint64_t& utime, uint64_t& stime)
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

        /**
         * @brief get the context switches of a thread.
         * @param tid kernel thread id.
         * @return voluntary plus involuntary context switches.
         */
        inline uint64_t threadCtxsw (pid_t tid)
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

    /**
     * @brief memory footprint probe.
     */
    class MemoryProbe final
    {
    public:
        /**
         * @brief create instance.
         */
        MemoryProbe ()
        {
            malloc_trim (0);
            _heap = alloc::live.load (std::memory_order_relaxed);
            _rss = details::rssBytes ();
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        MemoryProbe (const MemoryProbe& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        MemoryProbe& operator= (const MemoryProbe& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        MemoryProbe (MemoryProbe&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        MemoryProbe& operator= (MemoryProbe&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~MemoryProbe () = default;

        /**
         * @brief report the heap and RSS growth.
         * @param state benchmark state.
         */
        void report (benchmark::State& state) const
        {
            state.counters["mem_heap"] = static_cast<double> (alloc::live.load (std::memory_order_relaxed) - _heap);
            state.counters["mem_rss"] = static_cast<double> (details::rssBytes () - _rss);
        }

    private:
        /// live heap at construction.
        int64_t _heap;

        /// resident set size at construction.
        int64_t _rss;
    };

    /**
     * @brief CPU, scheduling and allocation probe.
     */
    class RunProbe final
    {
    public:
        /**
         * @brief create instance.
         * @param loop event loop thread.
         */
        explicit RunProbe (const LoopThread& loop)
        : _loop (loop)
        {
            _wall = std::chrono::steady_clock::now ();
            _loopCpu = loop.cpuSeconds ();
            _procCpu = details::clockSeconds (CLOCK_PROCESS_CPUTIME_ID);
            _benchCpu = details::clockSeconds (CLOCK_THREAD_CPUTIME_ID);
            details::threadTicks (loop.tid (), _utime, _stime);
            _ctxsw = details::threadCtxsw (loop.tid ());
            _allocs = alloc::count.load (std::memory_order_relaxed);
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        RunProbe (const RunProbe& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        RunProbe& operator= (const RunProbe& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        RunProbe (RunProbe&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        RunProbe& operator= (RunProbe&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~RunProbe () = default;

        /**
         * @brief report the counters.
         * @param state benchmark state.
         * @param ops operations performed.
         */
        void report (benchmark::State& state, uint64_t ops) const
        {
            const uint64_t allocs = alloc::count.load (std::memory_order_relaxed) - _allocs;
            const uint64_t ctxsw = details::threadCtxsw (_loop.tid ()) - _ctxsw;
            uint64_t utime = 0, stime = 0;
            details::threadTicks (_loop.tid (), utime, stime);
            utime -= _utime;
            stime -= _stime;

            const double wall = std::chrono::duration<double> (std::chrono::steady_clock::now () - _wall).count ();
            const double loopCpu = _loop.cpuSeconds () - _loopCpu;
            const double procCpu = details::clockSeconds (CLOCK_PROCESS_CPUTIME_ID) - _procCpu;
            const double benchCpu = details::clockSeconds (CLOCK_THREAD_CPUTIME_ID) - _benchCpu;
            const double sysShare =
                (utime + stime) ? static_cast<double> (stime) / static_cast<double> (utime + stime) : 0.0;
            const double perOp = ops ? 1.0 / static_cast<double> (ops) : 0.0;

            state.counters["cpu_loop"] = loopCpu / wall;
            state.counters["cpu_loop_sys"] = loopCpu * sysShare / wall;
            state.counters["cpu_aux"] = std::max (0.0, procCpu - loopCpu - benchCpu) / wall;
            state.counters["ctxsw"] = static_cast<double> (ctxsw) * perOp;
            state.counters["allocs"] = static_cast<double> (allocs) * perOp;
        }

    private:
        /// event loop thread.
        const LoopThread& _loop;

        /// wall clock at construction.
        std::chrono::steady_clock::time_point _wall;

        /// loop thread CPU time at construction.
        double _loopCpu;

        /// process CPU time at construction.
        double _procCpu;

        /// benchmark thread CPU time at construction.
        double _benchCpu;

        /// loop thread user clock ticks at construction.
        uint64_t _utime = 0;

        /// loop thread system clock ticks at construction.
        uint64_t _stime = 0;

        /// loop thread context switches at construction.
        uint64_t _ctxsw = 0;

        /// allocation count at construction.
        uint64_t _allocs = 0;
    };

    /**
     * @brief report a latency distribution.
     * @param state benchmark state.
     * @param samples latencies in nanoseconds, sorted in place.
     */
    inline void reportLatency (benchmark::State& state, std::vector<uint32_t>& samples)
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
            static_cast<double> (std::accumulate (samples.begin (), samples.end (), uint64_t{0})) /
            static_cast<double> (n);
        state.counters["lat_p50_ns"] = at (500);
        state.counters["lat_p90_ns"] = at (900);
        state.counters["lat_p99_ns"] = at (990);
        state.counters["lat_p999_ns"] = at (999);
        state.counters["lat_max_ns"] = static_cast<double> (samples.back ());
    }

    /**
     * @brief write latency samples to the samples directory.
     * @param state benchmark state.
     * @param samples latencies in nanoseconds.
     */
    inline void dumpLatency (const benchmark::State& state, const std::vector<uint32_t>& samples)
    {
        const char* dir = std::getenv ("IO_BENCH_SAMPLES_DIR");
        if (!dir || samples.empty ())
        {
            return;
        }
        std::string name = state.name ();
        std::replace (name.begin (), name.end (), '/', '_');
        char path[512];
        std::snprintf (path, sizeof (path), "%s/%s_%lld.%d.u32", dir, name.c_str (),
                       static_cast<long long> (state.range (0)), getpid ());
        FILE* f = std::fopen (path, "wb");
        if (!f || std::fwrite (samples.data (), sizeof (uint32_t), samples.size (), f) != samples.size ())
        {
            fatal (path);
        }
        std::fclose (f);
    }
}

#endif
