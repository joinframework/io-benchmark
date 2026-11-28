#include <benchmark/benchmark.h>

#include ADAPTER_HEADER
#include "common/metrics.hpp"
#include "common/scenarios.hpp"

/// round trips per connection and per batch: every batch moves the same total, whatever the connection count.
static constexpr uint64_t kRoundTrips = 16384;

/// message size.
static constexpr size_t kMessage = 64;

/// latency samples kept per benchmark: 256 batches, the benchmark aborts beyond.
static constexpr size_t kSamples = 256 * kRoundTrips;

template <typename Adapter>
static void BM_PingPong (benchmark::State& state, Proto proto)
{
    const int conns = static_cast<int> (state.range (0));
    const uint64_t perConn = kRoundTrips / static_cast<uint64_t> (conns);

    BENCH_MODEL::PingPong<Adapter> scenario (proto, conns, kMessage, kSamples);
    MemoryProbe memory;
    Adapter adapter;
    scenario.setup (adapter);
    memory.report (state);

    scenario.run (perConn);  // warm-up batch.
    scenario.clearLatencies ();

    RunProbe probe (adapter.thread ());
    for (auto _ : state)
    {
        scenario.run (perConn);
    }
    const uint64_t ops = static_cast<uint64_t> (state.iterations ()) * perConn * static_cast<uint64_t> (conns);
    probe.report (state, ops);
    report_latency (state, scenario.latencies ());

    state.SetItemsProcessed (static_cast<int64_t> (ops));
    state.SetLabel (Adapter::name);
}

#define REGISTER_PINGPONG(Adapter, tag, proto)                                                     \
    BENCHMARK_CAPTURE (BM_PingPong<Adapter>, tag, proto)                                           \
        ->Name (BENCH_MODEL_NAME "/PingPong/" #tag "/" #Adapter)                                                   \
        ->ArgName ("conns")                                                                        \
        ->Arg (1)                                                                                  \
        ->Arg (16)                                                                                 \
        ->Arg (128)                                                                                \
        ->UseRealTime ()                                                                           \
        ->Unit (benchmark::kMillisecond)

#define X(Adapter)                               \
    REGISTER_PINGPONG (Adapter, Tcp, Proto::Tcp); \
    REGISTER_PINGPONG (Adapter, Udp, Proto::Udp);

BENCH_ADAPTERS

BENCHMARK_MAIN ();
