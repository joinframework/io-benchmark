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
#include <common/metrics.hpp>

// Libraries.
#include <benchmark/benchmark.h>

// C++.
#include <cstdint>
#include <cstddef>

using bench::reportLatency;
using bench::dumpLatency;
using bench::RunProbe;

/// reads per batch.
static constexpr uint64_t reads = 16384;

/// latency samples reserved per benchmark.
static constexpr size_t latencySamples = 256 * reads;

template <typename Adapter>
static void BM_Disk (benchmark::State& state, bool direct)
{
    const int depth = static_cast<int> (state.range (0));

    bench::IO_BENCH_MODEL::Disk<Adapter> scenario (depth, direct, latencySamples);
    Adapter adapter;
    scenario.setup (adapter);

    scenario.run (reads);
    scenario.clearLatencies ();

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        scenario.run (reads);
    }
    const uint64_t ops = static_cast<uint64_t> (state.iterations ()) * reads;
    probe.report (state, ops);
    reportLatency (state, scenario.latencies ());
    if (depth == 1)
    {
        dumpLatency (state, scenario.latencies ());
    }

    state.SetItemsProcessed (static_cast<int64_t> (ops));
    state.SetLabel (Adapter::name);
}

#define IO_BENCH_REGISTER_DISK(Adapter, tag, direct)            \
    BENCHMARK_CAPTURE (BM_Disk<bench::Adapter>, tag, direct)    \
        ->Name (IO_BENCH_MODEL_NAME "/Disk/" #tag "/" #Adapter) \
        ->ArgName ("depth")                                     \
        ->Arg (1)                                               \
        ->Arg (32)                                              \
        ->UseRealTime ()                                        \
        ->Unit (benchmark::kMillisecond)

#define IO_BENCH_ADAPTER(Adapter)                    \
    IO_BENCH_REGISTER_DISK (Adapter, Cached, false); \
    IO_BENCH_REGISTER_DISK (Adapter, Direct, true);

IO_BENCH_ADAPTERS

BENCHMARK_MAIN ();
