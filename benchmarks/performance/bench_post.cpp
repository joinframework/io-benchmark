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
#include <common/task_queue.hpp>
#include <common/scenarios.hpp>
#include <common/metrics.hpp>

// Libraries.
#include <benchmark/benchmark.h>

// C++.
#include <type_traits>
#include <cstdint>
#include <cstddef>

using bench::MemoryProbe;
using bench::QueuedTask;
using bench::RunProbe;
using bench::Post;

template <typename Adapter>
static void BM_Post (benchmark::State& state)
{
    const size_t burst = static_cast<size_t> (state.range (0));

    Post<Adapter> scenario (burst);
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
    const uint64_t ops = static_cast<uint64_t> (state.iterations ()) * burst;
    probe.report (state, ops);

    state.SetItemsProcessed (static_cast<int64_t> (ops));
    state.SetLabel (Adapter::name);
}

template <typename Adapter>
static void postArgs (benchmark::Benchmark* registration)
{
    registration->Arg (1);
    if constexpr (!std::is_same_v<typename Adapter::Task, QueuedTask>)
    {
        registration->Arg (1000);
    }
}

#define IO_BENCH_ADAPTER(Adapter)                            \
    BENCHMARK_TEMPLATE (BM_Post, bench::Adapter)             \
        ->Name (IO_BENCH_MODEL_NAME "/Post/Burst/" #Adapter) \
        ->ArgName ("burst")                                  \
        ->Apply (postArgs<bench::Adapter>)                   \
        ->UseRealTime ()                                     \
        ->Unit (benchmark::kMicrosecond);

IO_BENCH_ADAPTERS

BENCHMARK_MAIN ();
