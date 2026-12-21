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

using bench::timer_resolution_v;
using bench::reportLatency;
using bench::TimerCancel;
using bench::dumpLatency;
using bench::MemoryProbe;
using bench::TimerDelay;
using bench::RunProbe;
using bench::Proto;

/// delay samples reserved per benchmark.
static constexpr size_t delaySamples = 131'072;

/// timers armed and cancelled per round.
static constexpr int64_t cancelBurst = 128;

/// rounds of arm and cancel per batch.
static constexpr size_t cancelRounds = 64;

/// idle timeout re-armed by every message.
static constexpr std::chrono::seconds idleTimeout{30};

/// round trips per batch.
static constexpr uint64_t roundTrips = 16384;

/// message size.
static constexpr size_t messageSize = 64;

/// latency samples reserved per benchmark.
static constexpr size_t latencySamples = 256 * roundTrips;

template <typename Adapter>
static void BM_TimerDelay (benchmark::State& state)
{
    TimerDelay<Adapter> scenario (std::chrono::microseconds (state.range (0)), delaySamples);
    Adapter adapter;
    scenario.setup (adapter);
    scenario.run ();
    scenario.clearSamples ();

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        scenario.run ();
    }
    probe.report (state, static_cast<uint64_t> (state.iterations ()));
    reportLatency (state, scenario.samples ());
    dumpLatency (state, scenario.samples ());

    state.SetLabel (Adapter::name);
}

template <typename Adapter>
static void BM_TimerCancel (benchmark::State& state)
{
    const size_t count = static_cast<size_t> (state.range (0));

    TimerCancel<Adapter> scenario (count, cancelRounds);
    MemoryProbe memory;
    Adapter adapter;
    scenario.setup (adapter);
    memory.report (state);
    scenario.run ();

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        scenario.run ();
    }
    const uint64_t ops = static_cast<uint64_t> (state.iterations ()) * count * cancelRounds;
    probe.report (state, ops);

    state.SetItemsProcessed (static_cast<int64_t> (ops));
    state.SetLabel (Adapter::name);
}

template <typename Adapter>
static void BM_TimerRearm (benchmark::State& state)
{
    const int conns = static_cast<int> (state.range (0));
    const uint64_t perConn = roundTrips / static_cast<uint64_t> (conns);

    bench::IO_BENCH_MODEL::PingPong<Adapter> scenario (Proto::Tcp, conns, messageSize, latencySamples, idleTimeout);
    Adapter adapter;
    scenario.setup (adapter);
    scenario.run (perConn);
    scenario.clearLatencies ();

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        scenario.run (perConn);
    }
    const uint64_t ops = static_cast<uint64_t> (state.iterations ()) * perConn * static_cast<uint64_t> (conns);
    probe.report (state, ops);

    state.SetItemsProcessed (static_cast<int64_t> (ops));
    state.SetLabel (Adapter::name);
}

template <typename Adapter>
static void delayArgs (benchmark::Benchmark* registration)
{
    for (int64_t us : {100, 1'000, 10'000})
    {
        if (std::chrono::microseconds (us) >= timer_resolution_v<Adapter>)
        {
            registration->Arg (us);
        }
    }
}

#define IO_BENCH_ADAPTER(Adapter)                              \
    BENCHMARK_TEMPLATE (BM_TimerDelay, bench::Adapter)         \
        ->Name (IO_BENCH_MODEL_NAME "/Timer/Delay/" #Adapter)  \
        ->ArgName ("delay_us")                                 \
        ->Apply (delayArgs<bench::Adapter>)                    \
        ->MinTime (3)                                          \
        ->UseRealTime ()                                       \
        ->Unit (benchmark::kMicrosecond);                      \
    BENCHMARK_TEMPLATE (BM_TimerCancel, bench::Adapter)        \
        ->Name (IO_BENCH_MODEL_NAME "/Timer/Cancel/" #Adapter) \
        ->ArgName ("timers")                                   \
        ->Arg (cancelBurst)                                    \
        ->UseRealTime ()                                       \
        ->Unit (benchmark::kMicrosecond);                      \
    BENCHMARK_TEMPLATE (BM_TimerRearm, bench::Adapter)         \
        ->Name (IO_BENCH_MODEL_NAME "/Timer/Rearm/" #Adapter)  \
        ->ArgName ("conns")                                    \
        ->Arg (128)                                            \
        ->UseRealTime ()                                       \
        ->Unit (benchmark::kMillisecond);

IO_BENCH_ADAPTERS

BENCHMARK_MAIN ();
