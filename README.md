# io-benchmark

Comparative benchmarks of C and C++ asynchronous I/O libraries on Linux, measuring TCP and UDP ping-pong, TCP streaming and cross-thread posting, together with the CPU, scheduling and memory cost of each event loop.

Libraries are compared within their programming model, side by side:
- **Reactor** (readiness): the library reports that a socket is readable or writable, the application performs the I/O itself.
- **Proactor** (completion): the application asks the library to receive or send, the library performs the I/O and reports the result.

Within a model, every library runs the exact same scenario code; only the event loop underneath changes. Both models run the same scenarios and are plotted next to each other on the same scale, but they are two different contracts: a proactor carries per-operation state (buffers, completion handlers, cancellation, submission from any thread) that a reactor leaves to the application.

## Table of contents

- [Libraries](#libraries)
- [Models](#models)
- [Build](#build)
- [Running benchmarks](#running-benchmarks)
- [Plots](#plots)
- [What the benchmarks measure](#what-the-benchmarks-measure)
  - [Ping-pong](#ping-pong)
  - [Pump](#pump)
  - [Post](#post)
  - [Idle](#idle)
  - [Resource counters](#resource-counters)
- [Fairness](#fairness)
- [Notes](#notes)
- [Test machine](#test-machine)
- [Results](#results)
  - [Ping-pong](#ping-pong-1)
  - [Pump](#pump-1)
  - [Post](#post-1)
  - [Idle](#idle-1)
  - [Resources](#resources)
  - [Conclusion](#conclusion)
- [License](#license)

## Libraries

| Library | Version | Reactor | Proactor | Backend selection |
|---------|---------|---------|----------|-------------------|
| [ACE](https://github.com/DOCGroup/ACE_TAO) | 8.0.6 | `ACE_Reactor` (`ACE_Dev_Poll_Reactor`): epoll | — | runtime (implementation object) |
| [Boost.Asio](https://www.boost.org/doc/libs/release/doc/html/boost_asio.html) | 1.92.0 | — | `async_receive` / `async_send`: epoll, io_uring | compile time |
| [Join](https://github.com/joinframework/join) | `main` | `Reactor`: epoll | `Proactor`: epoll, io_uring_default, io_uring_hybrid, io_uring_sqpoll | compile time (backend), template (io_uring policy) |
| [libev](http://software.schmorp.de/pkg/libev.html) | 4.33 | `ev_io`: epoll | — | runtime (`ev_loop_new` flags) |
| [libevent](https://libevent.org/) | 2.1.13-stable | `event`: epoll | — | runtime (`event_config_avoid_method`) |
| [libuv](https://libuv.org/) | 1.53.0 | `uv_poll_t`: epoll | — | — |

All dependencies are fetched automatically via CMake FetchContent, pinned to their latest release (Join is taken from its main branch); ACE, which has no CMake build, is built with its own GNU makefiles (static library, `-O3 -march=native`). liburing (>= 2.3) must be installed (`sudo apt install liburing-dev`).

ACE, where the Reactor and Proactor patterns come from, is benchmarked as a reactor (`ace/epoll`): `ACE_Reactor` over `ACE_Dev_Poll_Reactor`, its epoll implementation, which re-arms every descriptor (`EPOLLONESHOT`, `epoll_ctl`) after each upcall; tasks are posted with `ACE_Reactor::notify`. Its proactor is left out: on Linux, `ACE_Proactor` runs on POSIX AIO, which glibc implements with helper threads making blocking syscalls; it does not measure an event loop.

Boost.Asio is benchmarked as a proactor, in two configurations:
- **epoll**: the default reactor.
- **io_uring**: `BOOST_ASIO_HAS_IO_URING` and `BOOST_ASIO_DISABLE_EPOLL`, so that socket operations go through io_uring.

The `io_context` is created with a concurrency hint of 1, as a single thread runs it. Asio has no public reactor: its epoll reactor is internal, and `async_wait` is a one-shot operation of its proactor, re-armed after every notification, so it is left out of the reactor model.

Join's proactor is benchmarked in four configurations. The backend is chosen at compile time (`JOIN_HAS_IO_URING`), so the core library is built twice:
- **epoll**: the proactor emulated on top of the epoll reactor.
- **io_uring_default**: `IoDefaultPolicy`, spins for 10 µs, then sleeps in `io_uring_submit_and_wait`, woken by an eventfd for cross-thread commands.
- **io_uring_hybrid**: `IoHybridPolicy`, spins then yields, never sleeps.
- **io_uring_sqpoll**: `IoSqpollPolicy`, adds a kernel submission thread (`IORING_SETUP_SQPOLL`) that busy-polls the submission queue, so that the loop no longer calls `io_uring_enter`. This thread needs a whole core of its own, on top of the loop's: its CPU is reported in `cpu_aux`.

Join's reactor (`join::Reactor`, one `EventHandler` per socket) runs on epoll. Join's epoll loops, reactor and proactor, spin for 10 µs before sleeping in `epoll_wait`, like `io_uring_default`.

libev and libevent are benchmarked with their **epoll** backend. Their `poll` and `select` backends are left out: with at most 129 descriptors, they cannot differ from epoll. libev's io_uring backend is left out too: flagged experimental, it only uses io_uring to poll for readiness.

libuv drives sockets with epoll only: its io_uring support covers file operations, not sockets. It is benchmarked through `uv_poll_t`, its readiness API, which is not its usual socket API. Its stream API is left out of the proactor model: reading is continuous (`uv_read_start`, up to 32 reads per readiness event until `EAGAIN`), not one operation per read.

libev, libevent and libuv have no one-shot completion API, so they only appear in the reactor model.

## Models

| | Reactor | Proactor |
|---|---|---|
| The library | reports that a socket is readable or writable | performs the `recv` / `send` and reports the result |
| The application | performs the `recv` / `send` itself, loops until `EAGAIN` | provides the buffers and a completion callback per operation |
| Per-operation state | none: one registration per socket | kept by the library (operation object, handler, cancellation, timeouts) |
| Adapter interface | `watch`, `want` (`benchmarks/common/reactor_scenarios.hpp`) | `open`, `read`, `write`, `flush` (`benchmarks/common/proactor_scenarios.hpp`) |
| Adapters | `benchmarks/adapters/reactor/` | `benchmarks/adapters/proactor/` |

The post scenario and the ping-pong client are shared by both models (`benchmarks/common/scenarios.hpp`).

### Adapter contract

Every adapter, in both models, provides:

| Member | Thread | Contract |
|---|---|---|
| `static constexpr const char* name` | | `"<library>/<backend>"` |
| `Task` | | derives from `TaskBase`, with the storage a posted task needs (queue link, handler...) |
| constructor, destructor | benchmark | create the loop and start it on its `LoopThread`; stop it, no callback afterwards |
| `const LoopThread& thread () const` | any | the loop thread |
| `bool post (Task&)` | any | run `task.fn` on the loop; `false` if the queue is full |

A reactor adapter adds:

| Member | Thread | Contract |
|---|---|---|
| `Watch` | | a descriptor watched by the loop |
| `Watch* watch (int fd, bool read, bool write, ReadyCallback, void*)` | loop | watch `fd`, which stays owned by the scenario |
| `void want (Watch*, bool read, bool write)` | loop | change the events watched |

Rules: notifications are level-triggered, a descriptor still ready is reported again at the next loop iteration; an error or hang-up is reported as both readable and writable, so that the syscall reports it; the scenario closes the descriptors after the adapter is destroyed.

A proactor adapter adds:

| Member | Thread | Contract |
|---|---|---|
| `Stream` | | a socket driven by the loop |
| `Stream* open (int fd, Proto)` | loop | adopt a connected socket, closed by the adapter |
| `void read (Stream*, char*, size_t, IoCallback, void*)` | loop | one-shot receive |
| `void write (Stream*, const char*, size_t, IoCallback, void*)` | loop | one-shot send |
| `void flush ()` | loop | submit what `read` and `write` queued |

Rules: at most one read and one write in flight per stream, the scenarios guarantee it; a read completes with the bytes of a single receive, a write with the bytes of a single send; completions are always delivered from the loop, never inline from `read` or `write`; `read` and `write` may only queue the operation, the scenario calls `flush` once it has issued everything an action needs; errors are reported as a negative errno and abort the benchmark.

## Build

Configure:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
```

Compile:

```bash
cmake --build build -j$(nproc)
```

To benchmark a local Join checkout instead of `main`:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_SOURCE_DIR_JOIN=$HOME/git/join
```

## Running benchmarks

Run everything and generate plots:

```bash
bash scripts/run_bench.sh
```

Single binary (one per model, scenario and library, `bench_<model>_<scenario>_<library>`):

```bash
LOOP_CPU=2 BENCH_CPU=4 ./build/benchmarks/performance/bench_proactor_pingpong_join_io_uring \
    --benchmark_format=json \
    --benchmark_out=results/proactor_pingpong_join_io_uring.json \
    --benchmark_min_warmup_time=0.2
```

The benchmarks pin their own threads: the event loop on `LOOP_CPU` (default 2), the benchmark thread, which is also the ping-pong client, on `BENCH_CPU` (default 4). Join's io_uring SQPOLL thread is pinned at compile time on `SQPOLL_CPU` (default 6, `-DSQPOLL_CPU=<cpu>` at configure time), through the `sqThreadCpu` of its policy. Pick three distinct physical cores (`lscpu -e=CPU,CORE`). Do not wrap the binaries in `taskset`.

> [!NOTE]
> Default: 5 repetitions per binary (`REPETITIONS`), each in a new process, the median reported; `plot.py` prints the coefficient of variation across repetitions. Every process gets `BENCH_TIMEOUT` seconds (default 600): one that fails or hangs is reported and its partial result dropped, and the script exits non-zero. The 1-connection ping-pong and the idle scenario also write their raw round-trip samples to `results/runs/samples/`, which `plot.py` pools across repetitions for the latency percentiles. Extra Google Benchmark flags go through `BENCH_ARGS`, e.g. `BENCH_ARGS="--benchmark_min_time=2s"`. Raw per-repetition results are written to `results/runs/`. The script refuses to run unless the governor is `performance` and boost is disabled; `ALLOW_NOISY=1` overrides it.

## Plots

Install plotting dependencies, either from the distribution (Debian/Ubuntu):

```bash
sudo apt install python3-matplotlib python3-pandas
```

or in a virtual environment:

```bash
python3 -m venv .venv
.venv/bin/pip install -r plots/requirements.txt
```

Generate the charts:

```bash
python3 plots/plot.py results/runs/*.json
```

Bars show the median repetition. Its resource counters come from that same run. Latency percentiles are computed over the samples of every repetition pooled. Every chart has two columns, reactor on the left and proactor on the right, with the same scale on a row.

PNGs are written to `plots/`:
- `performance_pingpong.png`: round trips per second, TCP and UDP, 1 and 128 connections
- `latency_pingpong.png`: round-trip latency with one connection, p50, p99 and p99.9, TCP and UDP
- `performance_pump.png`: TCP throughput, 4 KiB and 64 KiB writes
- `performance_post.png`: post-and-wait round trip (burst of 1) and posting throughput (burst of 1000, native mechanisms only)
- `idle.png`: latency of a sporadic request (TCP ping-pong and post-and-wait after 0.1, 0.3 and 1 ms of quiet, p50 and p99), loop CPU at that load, loop CPU and wakeups with no activity
- `resources.png`: loop CPU under back-to-back posts (burst of 1), kernel share of the loop CPU, allocations per round trip, heap per socket, resident memory mapped by the loop

## What the benchmarks measure

The event loop runs on its own pinned thread for the whole benchmark, as it would in an application. A Google Benchmark iteration is one batch. In pump and post, the benchmark thread starts it with a single post and waits for the loop to signal its end (a short spin, then a futex): the cross-thread hand-off costs one wakeup per batch, amortised over thousands of operations, except in the post scenario where it is the point. In ping-pong, the benchmark thread is the client itself. A warm-up batch runs before timing starts. Times are wall-clock (`UseRealTime`).

### Ping-pong

`N` loopback client/server pairs (`N` = 1, 128). The servers run on the event loop under test and echo every message. The clients run on the benchmark thread, on another core, with plain non-blocking syscalls busy-polled through `epoll_wait` with a zero timeout: the same client for every library of both models, so that only the server side changes. Each client sends a 64-byte message and the next one once the whole echo is back. A batch is 16384 round trips in total, spread evenly across the connections. The same scenario runs over TCP (`TCP_NODELAY`) and over connected UDP sockets.

- **Reactor**: each server socket is watched for reading; when it is readable, the server receives the message and sends it back right away.
- **Proactor**: each server keeps one read in flight; its completion issues one write, whose completion issues the next read.

This measures the per-operation overhead of the loop: completion dispatch, submission, and the syscalls the backend needs per I/O. With 1 connection every round trip is serial and the client times each one (`steady_clock`), which gives the latency distribution of a request served by an otherwise idle loop; with 128 connections the loop is saturated and can batch completions per wakeup, the figure is throughput.

### Pump

One TCP connection, both ends on the event loop. Chunks are 4 KiB or 64 KiB; a batch is 64 MiB received by the server.

- **Reactor**: while the client end is writable, the client sends chunks until the socket is full (`EAGAIN`) or the batch is sent; while the server end is readable, the server reads chunks until it is drained. The client is only watched for writing during a batch.
- **Proactor**: the client streams writes of one chunk, one in flight at a time; the server reads into a buffer of the same size, one read in flight at a time.

This measures throughput when the loop is never idle. With 64 KiB writes the kernel copy dominates; with 4 KiB writes the per-operation cost of the loop shows.

### Post

The benchmark thread posts a burst of tasks to the loop and waits for the last one to run. Each task increments a counter on the loop thread.

- **Burst of 1**: a back-to-back post-and-wait round trip. A loop that has not gone back to sleep when the next post arrives pays no wakeup: `ctxsw` per post shows how often it does. The wakeup of a quiet loop is measured by the idle scenario.
- **Burst of 1000**: posting throughput, the producer and the loop running concurrently.

The scenario is the same in both models; only the loop differs. Native mechanisms are used where they exist, each with the task storage the library can take from the caller: `boost::asio::post` with the handler stored in the task (`bind_allocator`), Join `Proactor::invoke (fn, false)` and `Reactor::invoke (fn, false)`, ACE `ACE_Reactor::notify`, libevent `event_active` on a pre-assigned event (with `evthread_use_pthreads`). libuv and libev have no cross-thread post: they share the same lock-free intrusive MPSC queue, drained by a `uv_async_t` / `ev_async` watcher. They only run the burst of 1, which measures their native wakeup: a burst of 1000 would measure the shared queue, not the library.

### Idle

The other scenarios keep the loop busy; this one measures a loop that has gone quiet, the usual case of a server under light load.

- **Ping-pong after a quiet gap**: one TCP connection, each request sent 0.1, 0.3 or 1 ms after the previous reply. Between two requests the client busy-waits on its own core, so only the loop is cold. p50 and p99 of the round trip; the loop CPU at that load.
- **Post after a quiet gap**: the post-and-wait round trip of a burst of 1, sent to a loop that has been quiet for 0.1, 0.3 or 1 ms.
- **No activity**: the loop with one registered socket, after 3 s without traffic (longer than any idle timeout of the loops, 2 s for Join's SQPOLL thread), then 5 s measured. The loop CPU and its wakeups per second when there is nothing to do.

Each repetition gives from about 2700 samples per case (1 ms) to 27000 (0.1 ms); the percentiles pool every repetition. p99.9 is not reported: at 1 ms it would rest on a dozen samples. The latencies include the wakeup of a sleeping core, so they depend on the CPU idle states of the machine (see Test machine).

### Resource counters

Every benchmark reports, next to its time:

| Counter | Meaning |
|---------|---------|
| `cpu_loop` | CPU time of the loop thread / wall time (1 = one full core) |
| `cpu_loop_sys` | kernel part of `cpu_loop` (from `/proc/self/task/<tid>/stat`, clock-tick resolution) |
| `cpu_aux` | CPU of the other threads of the process / wall time, the benchmark thread excluded: io_uring SQPOLL and io-wq threads, libuv thread pool |
| `ctxsw` | voluntary + involuntary context switches of the loop thread, per operation |
| `ctxsw_rate` | the same context switches per second of wall time (wakeups of an idle loop) |
| `allocs` | heap allocations per operation, all threads (malloc is interposed) |
| `mem_heap` | live heap after setup, relative to before the loop was created: loop plus sockets |
| `mem_rss` | resident set growth over the same span: includes mappings outside the heap (io_uring rings, thread stack); heap pages reused from a previous benchmark in the same process do not show |
| `lat_*_ns` | ping-pong and idle: round-trip latency seen by the client, min, mean, p50, p90, p99, p99.9 and max, over every timed round trip |

Ping-pong and post count one operation per round trip / task; pump counts one per chunk.

## Fairness

Within a model, every library runs the same scenario code. Across models, the scenarios do the same work, but the application side differs by design; compare the two columns as two contracts, not as a ranking.

- **Same sockets**: every connected pair is created by the same code (`benchmarks/common/net.hpp`). A proactor adopts the server side (both sides in pump), and closes it; Join cannot adopt a UDP descriptor, so its proactor adapter reopens a socket on the same addresses (setup only). A reactor only watches the descriptors, which stay owned by the scenario.
- **Same buffers and message flow**: buffers belong to the scenario, the libraries transfer them in place.
- **Proactor rules**: at most one read and one write in flight per socket, completions always delivered from the loop and never inline.
- **Reactor rules**: level-triggered notifications, an error or hang-up reported as both readable and writable, interest changed only when it differs (`want`).
- **Explicit submission** (proactor): the scenarios call the adapter's `flush ()` once they have issued everything an action needs (end of a callback, start of a batch). Join queues its operations with `flush = false`; while it dispatches a batch of completions, `flush ()` is deferred to the end of the batch, so it submits once per batch, as Asio does. The other libraries submit on their own and ignore it.
- **Library defaults**: every library otherwise runs with its default settings beyond the backend choice; Asio uses its default io_uring setup. Two settings follow from the scenarios: Asio's `io_context` gets a concurrency hint of 1, as it runs on one thread, and libevent enables its locks (`evthread_use_pthreads`), which its cross-thread `event_active` requires.
- **Busy polling is visible, not hidden**: Join's hybrid and SQPOLL loops spin and never sleep; its other loops spin for 10 µs before sleeping in the kernel, so a loop that gets a new event within 10 µs never sleeps. `cpu_loop` and `cpu_aux` show what that costs; read them next to the latency figures.
- **Join's `Rdtsc` is calibrated** (`join::Rdtsc::calibrate`) before the loop starts: its backoff times the spin and yield phases with it, and an uncalibrated clock would keep the loop spinning forever.

## Notes

- Everything runs over loopback, so the figures measure the event loop and the kernel socket path, not a NIC.
- Join's io_uring SQPOLL thread needs a whole core: it is pinned to its own one (`SQPOLL_CPU`), apart from the loop and the client, and its CPU shows in `cpu_aux`. Its throughput lead is paid with that extra core.
- WSL2 kernels support io_uring but their timing is not representative; use a native Linux host for published figures.

## Test machine

All figures below come from a single run on this machine (5 repetitions, each in its own process). They are not portable: `-march=native` alone makes them specific to this CPU.

| | |
|---|---|
| CPU | AMD Ryzen 7 2700X, 8 cores / 16 threads (Zen+), 1 socket, 1 NUMA node |
| Frequency | 3700 MHz, `performance` governor, boost disabled |
| CPU idle | `acpi_idle` driver, `menu` governor, states POLL, C1 (exit latency 1 µs) and C2 (400 µs) enabled |
| Caches | L1d 8 × 32 KiB, L1i 8 × 64 KiB, L2 8 × 512 KiB, L3 2 × 8 MiB |
| SMT pairing | logical CPU `n` and `n+8` share one physical core |
| RAM | 16 GiB |
| OS | Ubuntu 26.04.1 LTS, kernel 7.0.0-48-generic |
| Mitigations | Spectre v2: retpolines; Retbleed: untrained return thunk. Every syscall pays them, which favours the backends that make fewer |
| Toolchain | GCC 15.2.0, glibc 2.43, CMake 4.2.3, liburing 2.14 |
| Compile flags | `-O3 -DNDEBUG -march=native -std=c++20` |
| Join | `main` at `f7a6931` (2026-12-20) |
| Pinning | event loop on CPU 2, benchmark thread and ping-pong client on CPU 4, Join SQPOLL thread on CPU 6: three physical cores. CPU 2 is on the first L3 (CPUs 0 to 3), CPUs 4 and 6 on the second (CPUs 4 to 7), so every hand-off between the loop and the client or the SQPOLL thread crosses the two |
| Conditions | idle machine (no desktop session), 5 repetitions, run started once the CPU was back to its rated clock (3700 MHz); spread across repetitions below 2% for 80 of 86 throughput benchmarks and below 5% for 85; the exception is Asio epoll post, burst of 1 (18.5%), whose repetitions fall into two groups (1.1 and 1.6 µs) depending on how often its loop sleeps between posts; next come Join SQPOLL pump, 64 KiB (3.5%) and Asio io_uring post, burst of 1000 (3.2%) |

## Results

Measured on the machine above. Re-run `scripts/run_bench.sh` to reproduce on other hardware; results are not portable across machines (`-march=native`). In every chart, the left column is the reactor model and the right column the proactor model.

### Ping-pong

![Ping-pong](plots/performance_pingpong.png)

![Ping-pong latency](plots/latency_pingpong.png)

**Reactor**: every library makes the same socket syscalls (the scenario does them). With one connection, ACE, libev, libevent and libuv are within 2% of each other: 49 to 50 k/s TCP, 63 to 64 k/s UDP, TCP p50 19.9 to 20.2 µs, p99 25.0 to 25.3 µs. **Join** reaches 65 k/s TCP and 88 k/s UDP (TCP p50 15.1 µs, p99 19.5 µs), but its loop never sleeps at that rate: it spins 10 µs before sleeping, and the next request comes sooner, so it uses a full core (`cpu_loop` 1.00) where the others use 0.64 to 0.66. With 128 connections the loops are saturated and **Join**, **libev**, **libevent** and **libuv** are within 1% (121 to 122 k/s TCP, 165 to 167 k/s UDP). **ACE** trails by 15 to 17% (103 k/s TCP, 138 k/s UDP): it registers with `EPOLLONESHOT` and makes one extra `epoll_ctl` per round trip to re-arm (`strace -c`), the likely cause: an extra syscall is hidden while the loop has idle time, with one connection, and shows once it is saturated.

**Proactor**: with one connection, **Join** leads, again from a loop that does not sleep between requests: SQPOLL 80 k/s TCP and 103 k/s UDP (TCP p50 12.4 µs, p99.9 17.8 µs), with a second core for its submission thread, then epoll, default and hybrid (62 to 65 k/s TCP, 84 to 89 k/s UDP, TCP p50 15.2 to 15.9 µs). **Asio** sleeps between requests: 50 k/s TCP on epoll (p50 19.9 µs), 46 k/s on io_uring (21.5 µs). With 128 connections, **Asio** epoll and **Join** epoll are on par (121 to 122 k/s TCP, 164 to 165 k/s UDP), **Join** default and hybrid 2% ahead in TCP and 9% in UDP (124 k/s, 179 k/s), **Join** SQPOLL ahead by 20% (147 k/s TCP, 199 k/s UDP) with its second core, **Asio** io_uring 4% behind epoll in TCP (117 k/s).

**Across models**: on epoll, with many connections, the best proactors (Asio and Join, 121 to 122 k/s TCP) match the reactors; the model itself costs nothing measurable here. io_uring lets a proactor go beyond a readiness loop when it has a core to spare for SQPOLL.

**What these figures can and cannot separate**: once saturated, 94 to 99% of the loop time is spent in the kernel (Join SQPOLL aside), so the throughput of a loop is set by the syscalls it makes per operation; its own user-space cost hides in the remaining few percent. Libraries that tie here make the same syscalls; this says nothing of their timers, connection setup or teardown, which these scenarios do not exercise.

### Pump

![Pump](plots/performance_pump.png)

**Reactor**: 0.53 GiB/s with 4 KiB chunks and 3.13 to 3.23 GiB/s with 64 KiB chunks, within 3% of each other. The application sends until the socket is full and reads until it is drained, so the loop only pays one notification per burst.

**Proactor**: one operation per chunk, so every proactor stays below the reactors: 0.32 to 0.35 GiB/s with 4 KiB writes and 2.40 to 2.50 GiB/s with 64 KiB writes.

### Post

![Post](plots/performance_post.png)

**Burst of 1**: **Join** answers in 0.45 µs (io_uring) to 0.52 µs (epoll, both models): its loop spins between posts (`cpu_loop` 1.00) and never sleeps. The other loops differ mostly in how often they sleep between two posts (`ctxsw` per post): **Asio** epoll 1.1 to 1.6 µs (sleeps on 1 to 7% of posts, hence its two groups of repetitions), **Asio** io_uring 2.5 µs (21%), **libevent** 4.1 µs (50%), **libuv** 7.0 µs, **libev** 8.5 µs, **ACE** 9.0 µs (all three on every post). Once every loop has been quiet for a while, that difference goes away (see Idle).

**Burst of 1000** (native mechanisms only): **Join** 8.0 to 8.7 M/s in both models, **Asio** 2.4 to 2.6 M/s, **libevent** 2.2 M/s, **ACE** 0.23 M/s. No library allocates per post.

### Idle

![Idle](plots/idle.png)

**TCP ping-pong after a quiet gap**: every loop that sleeps, **Join** epoll and default included, answers in 20 to 22 µs at p50 (p99 25 to 27 µs) 0.1 ms after the last reply, 22 to 24 µs (p99 26 to 28 µs) after 0.3 ms, and 46 to 50 µs (p99 202 to 210 µs) after 1 ms: the deeper the core has gone to sleep, the longer it takes to wake up, and these figures are those of this machine (see CPU idle in Test machine). **Join**'s back-to-back lead is gone from 0.1 ms on: a request that comes later than its 10 µs spin finds it asleep like the others, and the spin doubles its CPU at that rate (20 to 21% of a core, against 11 to 14%). **Join** hybrid and SQPOLL never sleep and keep close to their back-to-back latency at every gap (p50 16 to 17 µs and 13 to 14 µs, p99 21 and 16 to 18 µs), for a full core, two with SQPOLL.

**Post after a quiet gap**, for the loops that sleep: 5.0 to 7.2 µs at p50 after 0.1 ms and 21.6 to 26.7 µs (p99 171 to 179 µs) after 1 ms, with **ACE** the slowest at every gap (8.5 µs and 28.5 µs, p99 183 µs). **Join** hybrid and SQPOLL answer in 0.8 µs (p99 1.2 µs).

**No activity**: every loop that sleeps uses no measurable CPU and is not woken once in 5 s. **Join** hybrid and SQPOLL keep their loop thread on a full core and are switched out about 8 times a second; the SQPOLL kernel thread itself goes to sleep after 2 s (`cpu_aux` 0).

### Resources

![Resources](plots/resources.png)

**CPU under back-to-back posts** (burst of 1): **Join** uses a full core in every configuration (its loops do not sleep at that rate), **Asio** 71 to 86%, the other loops 52 to 65%. **Kernel share** (TCP ping-pong, 128 connections): 94 to 99% of the loop CPU is kernel time everywhere, except **Join** SQPOLL (73%), whose submissions run on the SQPOLL thread; the counter has the resolution of a clock tick, so differences of a few percent are not significant. **Allocations**: none per round trip in ping-pong, none per task in post. **Heap per socket**: the growth from 1 to 128 connections, which includes the adapter's own registration structure, alike in every adapter: a reactor only keeps a registration (48 bytes for **Join**, 96 for **ACE**, 183 for **libev**, 238 to 239 for **libevent** and **libuv**), a proactor also keeps its operations (464 bytes for **Join**, 576 for **Asio** epoll, 784 for **Asio** io_uring). **Resident memory mapped by the loop** (one connection): **ACE** 12 MiB, allocated with the reactor whatever the number of sockets, **Asio** io_uring 1540 KiB, **Join** 112 to 148 KiB, the others under 30 KiB.

### Conclusion

Summary per library, with the limitations measured for each:

- **Join**: two models. With many connections, its reactor and its epoll proactor are on par with the best of each model, its io_uring default and hybrid loops slightly ahead, SQPOLL ahead by 20% with a second core; it keeps the smallest heap per socket (48 bytes in the reactor). It has the lowest back-to-back latency and the fastest post (0.45 to 0.52 µs, 8.0 to 8.7 M/s), from loops that spin for 10 µs before sleeping. Limitations: that lead costs a full core while requests keep coming back to back, and is gone once they are 0.1 ms apart, where Join epoll and default answer like every other sleeping loop for twice their CPU; its hybrid and SQPOLL loops never sleep, a full core even with no activity (two with SQPOLL under load).
- **Asio**: proactor only (no public reactor). Its epoll proactor is on par with Join's and with the reactors once saturated; second in post throughput (2.4 to 2.6 M/s) once its handlers are given the task storage. Limitations: its io_uring backend is 4% slower than epoll in TCP and maps the most memory after ACE (1540 KiB).
- **libuv**: reactor model only, through `uv_poll_t`; same throughput and latency as libev and libevent in these scenarios. Limitations: no cross-thread post of its own.
- **libev**: reactor only; same throughput and latency as libevent and libuv in these scenarios. Limitations: no cross-thread post of its own.
- **libevent**: reactor only; same throughput and latency as libev and libuv in these scenarios. Limitations: post throughput 2.2 M/s, behind Join and Asio.
- **ACE**: reactor model, on par with one connection. Limitations: 15 to 17% behind the other reactors once saturated, with one extra `epoll_ctl` per round trip to re-arm its `EPOLLONESHOT` registrations, the likely cause; the slowest post (9.0 µs back to back, 28.5 µs after 1 ms of quiet, 0.23 M/s); 12 MiB allocated with the reactor.

## License

[MIT](LICENSE)
