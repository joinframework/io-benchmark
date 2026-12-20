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
#include <thread>
#include <vector>

using bench::reportLatency;
using bench::dumpLatency;
using bench::spinUntil;
using bench::RunProbe;
using bench::Proto;
using bench::Post;

/// message size.
static constexpr size_t messageSize = 64;

/// latency samples reserved per benchmark.
static constexpr size_t latencySamples = 131'072;

/// idle window in milliseconds.
static constexpr int64_t windowMs = 5'000;

/// quiet time before the idle window.
static constexpr std::chrono::seconds settle{3};

template <typename Adapter>
static void BM_IdlePingPong (benchmark::State& state)
{
    const std::chrono::microseconds gap (state.range (0));

    bench::IO_BENCH_MODEL::PingPong<Adapter> scenario (Proto::Tcp, 1, messageSize, latencySamples);
    Adapter adapter;
    scenario.setup (adapter);
    scenario.run (1);
    scenario.clearLatencies ();

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        spinUntil (std::chrono::steady_clock::now () + gap);
        scenario.run (1);
    }
    probe.report (state, static_cast<uint64_t> (state.iterations ()));
    reportLatency (state, scenario.latencies ());
    dumpLatency (state, scenario.latencies ());

    state.SetLabel (Adapter::name);
}

template <typename Adapter>
static void BM_IdlePost (benchmark::State& state)
{
    const std::chrono::microseconds gap (state.range (0));

    Post<Adapter> scenario (1);
    std::vector<uint32_t> latencies;
    latencies.reserve (latencySamples);
    Adapter adapter;
    scenario.setup (adapter);
    scenario.run ();

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        spinUntil (std::chrono::steady_clock::now () + gap);
        const auto start = std::chrono::steady_clock::now ();
        scenario.run ();
        const auto elapsed = std::chrono::steady_clock::now () - start;
        latencies.push_back (
            static_cast<uint32_t> (std::chrono::duration_cast<std::chrono::nanoseconds> (elapsed).count ()));
    }
    probe.report (state, static_cast<uint64_t> (state.iterations ()));
    reportLatency (state, latencies);
    dumpLatency (state, latencies);

    state.SetLabel (Adapter::name);
}

template <typename Adapter>
static void BM_IdleLoop (benchmark::State& state)
{
    const std::chrono::milliseconds window (state.range (0));

    bench::IO_BENCH_MODEL::PingPong<Adapter> scenario (Proto::Tcp, 1, messageSize, 1);
    Adapter adapter;
    scenario.setup (adapter);
    std::this_thread::sleep_for (settle);

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        std::this_thread::sleep_for (window);
    }
    probe.report (state, 0);

    state.SetLabel (Adapter::name);
}

#define IO_BENCH_ADAPTER(Adapter)                               \
    BENCHMARK_TEMPLATE (BM_IdlePingPong, bench::Adapter)        \
        ->Name (IO_BENCH_MODEL_NAME "/Idle/PingPong/" #Adapter) \
        ->ArgName ("gap_us")                                    \
        ->Arg (100)                                             \
        ->Arg (300)                                             \
        ->Arg (1'000)                                           \
        ->MinTime (2)                                           \
        ->UseRealTime ()                                        \
        ->Unit (benchmark::kMicrosecond);                       \
    BENCHMARK_TEMPLATE (BM_IdlePost, bench::Adapter)            \
        ->Name (IO_BENCH_MODEL_NAME "/Idle/Post/" #Adapter)     \
        ->ArgName ("gap_us")                                    \
        ->Arg (100)                                             \
        ->Arg (300)                                             \
        ->Arg (1'000)                                           \
        ->MinTime (2)                                           \
        ->UseRealTime ()                                        \
        ->Unit (benchmark::kMicrosecond);                       \
    BENCHMARK_TEMPLATE (BM_IdleLoop, bench::Adapter)            \
        ->Name (IO_BENCH_MODEL_NAME "/Idle/Loop/" #Adapter)     \
        ->ArgName ("window_ms")                                 \
        ->Arg (windowMs)                                        \
        ->Iterations (1)                                        \
        ->UseRealTime ()                                        \
        ->Unit (benchmark::kMillisecond);

IO_BENCH_ADAPTERS

BENCHMARK_MAIN ();
