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

using bench::MemoryProbe;
using bench::RunProbe;

/// bytes streamed per batch.
static constexpr uint64_t batchBytes = 64 * 1024 * 1024;

template <typename Adapter>
static void BM_Pump (benchmark::State& state)
{
    const size_t chunk = static_cast<size_t> (state.range (0));

    bench::IO_BENCH_MODEL::Pump<Adapter> scenario (chunk);
    MemoryProbe memory;
    Adapter adapter;
    scenario.setup (adapter);
    memory.report (state);

    scenario.run (batchBytes);

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        scenario.run (batchBytes);
    }
    const uint64_t bytes = static_cast<uint64_t> (state.iterations ()) * batchBytes;
    probe.report (state, (bytes + chunk - 1) / chunk);

    state.SetBytesProcessed (static_cast<int64_t> (bytes));
    state.SetLabel (Adapter::name);
}

#define IO_BENCH_ADAPTER(Adapter)                          \
    BENCHMARK_TEMPLATE (BM_Pump, bench::Adapter)           \
        ->Name (IO_BENCH_MODEL_NAME "/Pump/Tcp/" #Adapter) \
        ->ArgName ("chunk")                                \
        ->Arg (4 * 1024)                                   \
        ->Arg (64 * 1024)                                  \
        ->UseRealTime ()                                   \
        ->Unit (benchmark::kMillisecond);

IO_BENCH_ADAPTERS

BENCHMARK_MAIN ();
