#include <benchmark/benchmark.h>

#include ADAPTER_HEADER
#include "common/metrics.hpp"
#include "common/scenarios.hpp"

template <typename Adapter>
static void BM_Post (benchmark::State& state)
{
    const size_t burst = static_cast<size_t> (state.range (0));

    Post<Adapter> scenario (burst);
    MemoryProbe memory;
    Adapter adapter;
    scenario.setup (adapter);
    memory.report (state);

    scenario.run ();  // warm-up batch.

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

#define X(Adapter)                              \
    BENCHMARK_TEMPLATE (BM_Post, Adapter)       \
        ->Name (BENCH_MODEL_NAME "/Post/Burst/" #Adapter)       \
        ->ArgName ("burst")                     \
        ->Arg (1)                               \
        ->Arg (1000)                            \
        ->UseRealTime ()                        \
        ->Unit (benchmark::kMicrosecond);

BENCH_ADAPTERS

BENCHMARK_MAIN ();
