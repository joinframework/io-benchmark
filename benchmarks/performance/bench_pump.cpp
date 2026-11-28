#include <benchmark/benchmark.h>

#include ADAPTER_HEADER
#include "common/metrics.hpp"
#include "common/scenarios.hpp"

/// bytes streamed per batch.
static constexpr uint64_t kBatch = 64 * 1024 * 1024;

template <typename Adapter>
static void BM_Pump (benchmark::State& state)
{
    const size_t chunk = static_cast<size_t> (state.range (0));

    BENCH_MODEL::Pump<Adapter> scenario (chunk);
    MemoryProbe memory;
    Adapter adapter;
    scenario.setup (adapter);
    memory.report (state);

    scenario.run (kBatch);  // warm-up batch.

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        scenario.run (kBatch);
    }
    const uint64_t bytes = static_cast<uint64_t> (state.iterations ()) * kBatch;
    probe.report (state, (bytes + chunk - 1) / chunk);

    state.SetBytesProcessed (static_cast<int64_t> (bytes));
    state.SetLabel (Adapter::name);
}

#define X(Adapter)                              \
    BENCHMARK_TEMPLATE (BM_Pump, Adapter)       \
        ->Name (BENCH_MODEL_NAME "/Pump/Tcp/" #Adapter)         \
        ->ArgName ("chunk")                     \
        ->Arg (4 * 1024)                        \
        ->Arg (64 * 1024)                       \
        ->UseRealTime ()                        \
        ->Unit (benchmark::kMillisecond);

BENCH_ADAPTERS

BENCHMARK_MAIN ();
