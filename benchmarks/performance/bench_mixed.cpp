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
#include IO_BENCH_ADAPTER_HEADER
#include <common/scenarios.hpp>
#include <common/metrics.hpp>
#include <common/net.hpp>

// Libraries.
#include <benchmark/benchmark.h>

// C++.
#include <cstdint>
#include <cstddef>
#include <chrono>

using bench::reportLatency;
using bench::dumpLatency;
using bench::Background;
using bench::RunProbe;
using bench::Proto;

/// round trips per batch.
static constexpr uint64_t roundTrips = 16384;

/// message size.
static constexpr size_t messageSize = 64;

/// latency samples reserved per benchmark.
static constexpr size_t latencySamples = 256 * roundTrips;

/// interval between two background posts.
static constexpr std::chrono::microseconds postInterval{100};

/// period of the background timer.
static constexpr std::chrono::milliseconds timerPeriod{1};

template <typename Adapter>
static void BM_Mixed (benchmark::State& state)
{
    const int conns = static_cast<int> (state.range (0));
    const uint64_t perConn = roundTrips / static_cast<uint64_t> (conns);

    bench::IO_BENCH_MODEL::PingPong<Adapter> scenario (Proto::Tcp, conns, messageSize, latencySamples);
    Adapter adapter;
    scenario.setup (adapter);
    Background<Adapter> background (postInterval, timerPeriod);
    background.start (adapter);

    scenario.run (perConn);
    scenario.clearLatencies ();

    const uint64_t posts = background.posts ();
    const uint64_t expiries = background.expiries ();
    const uint64_t skipped = background.skipped ();
    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        scenario.run (perConn);
    }
    const uint64_t postsRun = background.posts () - posts;
    const uint64_t expiriesRun = background.expiries () - expiries;
    const uint64_t skippedRun = background.skipped () - skipped;
    const uint64_t ops = static_cast<uint64_t> (state.iterations ()) * perConn * static_cast<uint64_t> (conns);
    probe.report (state, ops);
    reportLatency (state, scenario.latencies ());
    if (conns == 1)
    {
        dumpLatency (state, scenario.latencies ());
    }

    state.counters["bg_posts"] = benchmark::Counter (static_cast<double> (postsRun), benchmark::Counter::kIsRate);
    state.counters["bg_timers"] = benchmark::Counter (static_cast<double> (expiriesRun), benchmark::Counter::kIsRate);
    state.counters["bg_skipped"] = benchmark::Counter (static_cast<double> (skippedRun), benchmark::Counter::kIsRate);
    state.SetItemsProcessed (static_cast<int64_t> (ops));
    state.SetLabel (Adapter::name);
}

#define IO_BENCH_ADAPTER(Adapter)                           \
    BENCHMARK_TEMPLATE (BM_Mixed, bench::Adapter)           \
        ->Name (IO_BENCH_MODEL_NAME "/Mixed/Tcp/" #Adapter) \
        ->ArgName ("conns")                                 \
        ->Arg (1)                                           \
        ->Arg (128)                                         \
        ->UseRealTime ()                                    \
        ->Unit (benchmark::kMillisecond);

IO_BENCH_ADAPTERS

BENCHMARK_MAIN ();
