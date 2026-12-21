---
name: fairness
description: Fairness and measurement rules for io-benchmark. Load before changing or reviewing benchmarks/, scripts/, plots/, cmake/, adapters, scenarios, counters or benchmark reporting.
---

# Fairness and measurement

- **Same scenario code**: within a model, every library runs the scenarios of `common/reactor_scenarios.hpp` or `common/proactor_scenarios.hpp`; post, timers, the mixed background load (`Background`), the echo and churn clients are shared by both models (`common/scenarios.hpp`). A library-specific path in a scenario is a bug, even when it makes a number look right.
- **Same sockets, files and buffers**: every pair and listener comes from `common/net.hpp` (an adapter reopens one only when its library cannot adopt it, see README Fairness), the disk scenario opens the same file with the same offsets and aligned buffers; buffers belong to the scenario and are transferred in place, never copied by the adapter.
- **Adapter rules**: those of the README "Adapter contract" (one read and one write in flight, completions from the loop never inline, level-triggered readiness, explicit `flush`). The adapter adds no allocation, lock or syscall of its own per operation; native mechanisms where the library has them, else the shared `TaskQueue`; the library's own timer, never a harness one; watches and streams reused, nothing allocated per connection; library defaults beyond the backend.
- **Nothing extra in a batch**: sockets, adapters, buffers and latency storage set up before the warm-up batch; the scenario allocates nothing per operation, so `allocs` shows the library's own cost.
- **Shared state in the harness** (`Done`, `TaskQueue`, `Background`, the echo and churn clients): explicit memory orders, the weakest that stays correct (`acquire`/`release` pairs, `relaxed` for pure counters, `seq_cst` only with a reason); atomics written by different threads on their own cache line (`alignas (64)`), with a `static_assert` on a changed shared layout.
- **Placement**: loop on `LOOP_CPU`, benchmark thread on `BENCH_CPU`, Join's SQPOLL thread on `SQPOLL_CPU`, the mixed poster on `POSTER_CPU`, four distinct physical cores; no `taskset`.
- **Busy polling stays visible**: a spinning loop is reported with `cpu_loop` and `cpu_aux` (which also holds helper threads: io_uring, glibc AIO, the poster), never compared on latency alone; Join's `Rdtsc` is calibrated before the loop starts.
- **Honest reporting**: median of repetitions, each in its own process, latency percentiles pooled across repetitions, with the spread `plot.py` prints; a gap within the spread is noise; reactor and proactor are two contracts, not a ranking; a mechanism is a hypothesis until measured (`perf stat`, `strace -c`).
