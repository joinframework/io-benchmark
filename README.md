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
  - [Resource counters](#resource-counters)
- [Fairness](#fairness)
- [Notes](#notes)
- [Test machine](#test-machine)
- [Results](#results)
  - [Ping-pong](#ping-pong-1)
  - [Pump](#pump-1)
  - [Post](#post-1)
  - [Resources](#resources)
  - [Conclusion](#conclusion)
- [License](#license)

## Libraries

| Library | Version | Reactor | Proactor | Backend selection |
|---------|---------|---------|----------|-------------------|
| [ACE](https://github.com/DOCGroup/ACE_TAO) | 8.0.6 | `ACE_Reactor` (`ACE_Dev_Poll_Reactor`): epoll | `ACE_Proactor`: POSIX AIO | runtime (implementation object) |
| [Boost.Asio](https://www.boost.org/doc/libs/release/doc/html/boost_asio.html) | 1.92.0 | — | `async_receive` / `async_send`: epoll, io_uring | compile time |
| [Join](https://github.com/joinframework/join) | `main` | `Reactor`: epoll | `Proactor`: epoll, io_uring_default, io_uring_hybrid, io_uring_sqpoll | compile time (backend), template (io_uring policy) |
| [libev](http://software.schmorp.de/pkg/libev.html) | 4.33 | `ev_io`: epoll, poll, io_uring | — | runtime (`ev_loop_new` flags) |
| [libevent](https://libevent.org/) | 2.1.13-stable | `event`: epoll, poll | — | runtime (`event_config_avoid_method`) |
| [libuv](https://libuv.org/) | 1.53.0 | `uv_poll_t`: epoll | streams (`uv_read_start` / `uv_write`): epoll | — |

All dependencies are fetched automatically via CMake FetchContent, pinned to their latest release (Join is taken from its main branch); ACE, which has no CMake build, is built with its own GNU makefiles (static library, `-O3 -march=native`). liburing (>= 2.3) must be installed (`sudo apt install liburing-dev`).

ACE, where the Reactor and Proactor patterns come from, is benchmarked in both models:
- **Reactor** (`ace/epoll`): `ACE_Reactor` over `ACE_Dev_Poll_Reactor`, its epoll implementation; tasks are posted with `ACE_Reactor::notify`.
- **Proactor** (`ace/posix_aio`): `ACE_Proactor` with its default Linux implementation, `ACE_POSIX_SIG_Proactor`: POSIX AIO, completions signalled with real-time signals. glibc runs POSIX AIO on its own threads with blocking syscalls, so the adopted sockets are switched back to blocking mode, and the AIO thread count is raised from 20 to 1024 (`aio_init`): with fewer threads, the pending reads of 128 connections hold all of them and the echoes never get written. ACE has no cross-thread post on its proactor: tasks are posted as zero-delay timers, run by ACE's timer thread.

Boost.Asio is benchmarked as a proactor, in two configurations:
- **epoll**: the default reactor.
- **io_uring**: `BOOST_ASIO_HAS_IO_URING` and `BOOST_ASIO_DISABLE_EPOLL`, so that socket operations go through io_uring.

The `io_context` is created with a concurrency hint of 1, as a single thread runs it. Asio has no public reactor: its epoll reactor is internal, and `async_wait` is a one-shot operation of its proactor, re-armed after every notification, so it is left out of the reactor model.

Join's proactor is benchmarked in four configurations. The backend is chosen at compile time (`JOIN_HAS_IO_URING`), so the core library is built twice:
- **epoll**: the proactor emulated on top of the epoll reactor.
- **io_uring_default**: `IoDefaultPolicy`, spins briefly then sleeps in `io_uring_wait_cqe`.
- **io_uring_hybrid**: `IoHybridPolicy`, spins then yields, never sleeps.
- **io_uring_sqpoll**: `IoSqpollPolicy`, adds a kernel submission thread (`IORING_SETUP_SQPOLL`) that busy-polls the submission queue, so that the loop no longer calls `io_uring_enter`. This thread needs a whole core of its own, on top of the loop's: its CPU is reported in `cpu_aux`.

Join's reactor (`join::Reactor`, one `EventHandler` per socket) runs on epoll.

libev is benchmarked with its **epoll**, **poll** and **io_uring** backends; the io_uring one only uses io_uring to poll for readiness (`IORING_OP_POLL_ADD`), the I/O itself stays plain syscalls.

libevent is benchmarked with its **epoll** and **poll** backends.

libuv drives sockets with epoll only: its io_uring support covers file operations, not sockets. Its stream API reads and writes for the application, so it sits with the proactors, with one difference: a write is one request (`uv_write`), but reading is continuous (`uv_read_start`, then one callback per arrival), not one operation per read. `uv_poll_t` is its readiness API.

libev and libevent have no completion API, so they only appear in the reactor model.

`select` is left out everywhere: it only differs from `poll` beyond the descriptor counts used here.

## Models

| | Reactor | Proactor |
|---|---|---|
| The library | reports that a socket is readable or writable | performs the `recv` / `send` and reports the result |
| The application | performs the `recv` / `send` itself, loops until `EAGAIN` | provides the buffers and a completion callback per operation |
| Per-operation state | none: one registration per socket | kept by the library (operation object, handler, cancellation, timeouts) |
| Adapter interface | `watch`, `want` (`benchmarks/common/reactor_scenarios.hpp`) | `open`, `read`, `write`, `flush` (`benchmarks/common/proactor_scenarios.hpp`) |
| Adapters | `benchmarks/adapters/reactor/` | `benchmarks/adapters/proactor/` |

The post scenario and the ping-pong client are shared by both models (`benchmarks/common/scenarios.hpp`).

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
> Default: 5 repetitions per binary (`REPETITIONS`), each in a new process, best reported; `plot.py` prints the coefficient of variation across repetitions. Extra Google Benchmark flags go through `BENCH_ARGS`, e.g. `BENCH_ARGS="--benchmark_min_time=2s"`. Raw per-repetition results are written to `results/runs/`. The script refuses to run unless the governor is `performance` and boost is disabled; `ALLOW_NOISY=1` overrides it.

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

Bars show the best repetition. Its resource counters come from that same run. Every chart has two columns, reactor on the left and proactor on the right, with the same scale on a row.

PNGs are written to `plots/`:
- `performance_pingpong.png`: round trips per second, TCP and UDP, 1, 16 and 128 connections
- `latency_pingpong.png`: round-trip latency with one connection, p50, p99 and p99.9, TCP and UDP
- `performance_pump.png`: TCP throughput, 4 KiB and 64 KiB writes
- `performance_post.png`: post-and-wait round trip (burst of 1) and posting throughput (burst of 1000)
- `resources.png`: loop CPU while mostly idle, kernel share of the loop CPU, allocations per round trip, heap per socket, resident memory mapped by the loop

## What the benchmarks measure

The event loop runs on its own pinned thread for the whole benchmark, as it would in an application. A Google Benchmark iteration is one batch. In pump and post, the benchmark thread starts it with a single post and waits for the loop to signal its end (a short spin, then a futex): the cross-thread hand-off costs one wakeup per batch, amortised over thousands of operations, except in the post scenario where it is the point. In ping-pong, the benchmark thread is the client itself. A warm-up batch runs before timing starts. Times are wall-clock (`UseRealTime`).

### Ping-pong

`N` loopback client/server pairs (`N` = 1, 16, 128). The servers run on the event loop under test and echo every message. The clients run on the benchmark thread, on another core, with plain non-blocking syscalls busy-polled through `epoll_wait` with a zero timeout: the same client for every library of both models, so that only the server side changes. Each client sends a 64-byte message and the next one once the whole echo is back. A batch is 16384 round trips in total, spread evenly across the connections. The same scenario runs over TCP (`TCP_NODELAY`) and over connected UDP sockets.

- **Reactor**: each server socket is watched for reading; when it is readable, the server receives the message and sends it back right away.
- **Proactor**: each server keeps one read in flight; its completion issues one write, whose completion issues the next read.

This measures the per-operation overhead of the loop: completion dispatch, submission, and the syscalls the backend needs per I/O. With 1 connection every round trip is serial and the client times each one (`steady_clock`), which gives the latency distribution of a request served by an otherwise idle loop; with 16 and 128 connections the loop is saturated and can batch completions per wakeup, the figure is throughput.

### Pump

One TCP connection, both ends on the event loop. Chunks are 4 KiB or 64 KiB; a batch is 64 MiB received by the server.

- **Reactor**: while the client end is writable, the client sends chunks until the socket is full (`EAGAIN`) or the batch is sent; while the server end is readable, the server reads chunks until it is drained. The client is only watched for writing during a batch.
- **Proactor**: the client streams writes of one chunk, one in flight at a time; the server reads into a buffer of the same size, one read in flight at a time.

This measures throughput when the loop is never idle. With 64 KiB writes the kernel copy dominates; with 4 KiB writes the per-operation cost of the loop shows.

### Post

The benchmark thread posts a burst of tasks to the loop and waits for the last one to run. Each task increments a counter on the loop thread.

- **Burst of 1**: a post-and-wait round trip, i.e. the cost of waking an idle loop from another thread (and of the loop signalling back).
- **Burst of 1000**: posting throughput, the producer and the loop running concurrently.

The scenario is the same in both models; only the loop differs. Native mechanisms are used where they exist: `boost::asio::post`, Join `Proactor::invoke (fn, false)` and `Reactor::invoke (fn, false)`, ACE `ACE_Reactor::notify` (reactor) and zero-delay `ACE_Proactor::schedule_timer` (proactor), libevent `event_active` on a pre-assigned event (with `evthread_use_pthreads`). libuv and libev have no cross-thread post: they share the same lock-free intrusive MPSC queue, drained by a `uv_async_t` / `ev_async` watcher.

### Resource counters

Every benchmark reports, next to its time:

| Counter | Meaning |
|---------|---------|
| `cpu_loop` | CPU time of the loop thread / wall time (1 = one full core) |
| `cpu_loop_sys` | kernel part of `cpu_loop` (from `/proc/self/task/<tid>/stat`, clock-tick resolution) |
| `cpu_aux` | CPU of the other threads of the process / wall time, the benchmark thread excluded: io_uring SQPOLL and io-wq threads, libuv thread pool |
| `ctxsw` | voluntary + involuntary context switches of the loop thread, per operation |
| `allocs` | heap allocations per operation, all threads (malloc is interposed) |
| `mem_heap` | live heap after setup, relative to before the loop was created: loop plus sockets |
| `mem_rss` | resident set growth over the same span: includes mappings outside the heap (io_uring rings, thread stack); heap pages reused from a previous benchmark in the same process do not show |
| `lat_*_ns` | ping-pong only: round-trip latency seen by the client, min, mean, p50, p90, p99, p99.9 and max, over every timed round trip |

Ping-pong and post count one operation per round trip / task; pump counts one per chunk.

## Fairness

Within a model, every library runs the same scenario code. Across models, the scenarios do the same work, but the application side differs by design; compare the two columns as two contracts, not as a ranking.

- **Same sockets**: every connected pair is created by the same code (`benchmarks/common/net.hpp`). A proactor adopts the server side (both sides in pump), and closes it; Join cannot adopt a UDP descriptor, so its proactor adapter reopens a socket on the same addresses (setup only). A reactor only watches the descriptors, which stay owned by the scenario.
- **Same buffers and message flow**: buffers belong to the scenario, the libraries transfer them in place.
- **Proactor rules**: at most one read and one write in flight per socket, completions always delivered from the loop and never inline. libuv's stream API keeps reading between reads (`uv_read_start`) and is only stopped when data shows up with no read pending.
- **Reactor rules**: level-triggered notifications, an error or hang-up reported as both readable and writable, interest changed only when it differs (`want`).
- **Explicit submission** (proactor): the scenarios call the adapter's `flush ()` once they have issued everything an action needs (end of a callback, start of a batch). Join queues its operations with `flush = false` and `flush ()` submits them right away: one `io_uring_enter` per callback that queued work, where Asio submits once per batch of completions. With many connections this costs Join extra syscalls; it is left visible on purpose. The other libraries submit on their own and ignore it.
- **Library defaults**: every library otherwise runs with its default settings beyond the backend choice; Asio uses its default io_uring setup.
- **Busy polling is visible, not hidden**: Join's io_uring loops spin before they sleep (hybrid never sleeps). `cpu_loop` and `cpu_aux` show what that costs; read them next to the latency figures.
- **Join's `Rdtsc` is calibrated** (`join::Rdtsc::calibrate`) before the loop starts: its backoff times the spin and yield phases with it, and an uncalibrated clock would keep the loop spinning forever.

## Notes

- Everything runs over loopback, so the figures measure the event loop and the kernel socket path, not a NIC.
- Join's io_uring SQPOLL thread needs a whole core: it is pinned to its own one (`SQPOLL_CPU`), apart from the loop and the client, and its CPU shows in `cpu_aux`. Its throughput lead is paid with that extra core.
- libev's io_uring backend is flagged experimental by libev: it uses io_uring for readiness notification only.
- WSL2 kernels support io_uring but their timing is not representative; use a native Linux host for published figures.

## Test machine

All figures below come from a single run on this machine (5 repetitions, each in its own process). They are not portable: `-march=native` alone makes them specific to this CPU.

| | |
|---|---|
| CPU | AMD Ryzen 7 2700X, 8 cores / 16 threads (Zen+), 1 socket, 1 NUMA node |
| Frequency | 3700 MHz, `performance` governor, boost disabled |
| Caches | L1d 8 × 32 KiB, L1i 8 × 64 KiB, L2 8 × 512 KiB, L3 2 × 8 MiB |
| SMT pairing | logical CPU `n` and `n+8` share one physical core |
| RAM | 16 GiB |
| OS | Ubuntu 26.04.1 LTS, kernel 7.0.0-44-generic |
| Mitigations | Spectre v2: retpolines; Retbleed: untrained return thunk. Every syscall pays them, which favours the backends that make fewer |
| Toolchain | GCC 15.2.0, glibc 2.43, CMake 4.2.3, liburing 2.14 |
| Compile flags | `-O3 -DNDEBUG -march=native -std=c++20` |
| Join | `main` at `cfec563` (2026-11-23) |
| Pinning | event loop on CPU 2, benchmark thread and ping-pong client on CPU 4, Join SQPOLL thread on CPU 6: three physical cores |
| Conditions | idle machine, 5 repetitions, run started once the CPU was back to its rated clock (3700 MHz); spread across repetitions below 2% for 93 of 140 benchmarks and below 5% for 136; the outliers are all proactor posts: Asio epoll (21.1% with a burst of 1, 9.5% with 1000), Join epoll and Asio io_uring, burst of 1 (9.0% and 8.0%) |

## Results

Measured on the machine above. Re-run `scripts/run_bench.sh` to reproduce on other hardware; results are not portable across machines (`-march=native`). In every chart, the left column is the reactor model and the right column the proactor model.

### Ping-pong

![Ping-pong](plots/performance_pingpong.png)

![Ping-pong latency](plots/latency_pingpong.png)

**Reactor**: every library makes the same syscalls (the scenario does them), so the loops end up within a few percent of each other: 50 to 52 k/s TCP and 65 to 67 k/s UDP with one connection, 116 to 126 k/s TCP and 159 to 175 k/s UDP with 16 and 128, libev's io_uring backend being the lowest. Latency is the same everywhere: TCP p50 19.0 to 19.6 µs, p99.9 25.8 to 29.0 µs.

**Proactor**: the implementations spread much more. **Join** io_uring leads with one connection (TCP p50 12.0 µs with SQPOLL, 16.1 to 16.2 µs with the default and hybrid loops, against 19.2 to 20.7 µs for Asio and libuv), and **Join** SQPOLL leads in throughput (152 k/s TCP, 201 to 206 k/s UDP), with a second core taken by its submission thread; its loops never sleep during the run (`cpu_loop` 1.00). **Asio** epoll follows (124 k/s TCP, 166 to 168 k/s UDP), ahead of **Join** default and hybrid (109 to 111 k/s TCP, 152 to 154 k/s UDP), which submit once per callback (see [Fairness](#fairness)). **libuv** reaches 107 to 108 k/s TCP and 131 to 133 k/s UDP. **Join** epoll is the slowest (74 to 75 k/s TCP, 92 to 95 k/s UDP) with the worst tail (p99.9 57.8 µs TCP).

**Across models**: on epoll, the best proactor (Asio, 124 k/s TCP) matches the best reactors (123 to 126 k/s); the cost of a proactor shows in the slower implementations, not in the model itself. io_uring lets a proactor go beyond what a readiness loop can do (Join SQPOLL, 152 k/s TCP).

### Pump

![Pump](plots/performance_pump.png)

**Reactor**: 0.53 to 0.56 GiB/s with 4 KiB chunks and 3.20 to 3.28 GiB/s with 64 KiB chunks, within 6% of each other. The application sends until the socket is full and reads until it is drained, so the loop only pays one notification per burst.

**Proactor**: one operation per chunk. With 4 KiB writes **libuv** leads (0.46 GiB/s), then **Asio** and **Join** io_uring (0.34 to 0.35 GiB/s) and **Join** epoll (0.24 GiB/s); with 64 KiB writes the kernel copy dominates and they stay between 2.49 and 2.56 GiB/s, **Join** epoll 2.03.

### Post

![Post](plots/performance_post.png)

**Burst of 1**: **Join** io_uring answers in 0.89 µs, because its loop spins instead of sleeping; every other loop sleeps and pays a wakeup: **Asio** 3.00 to 3.54 µs, **libevent** 4.41 to 4.54, **libev** 5.09 to 5.93, **Join** epoll 5.74 (reactor) and 5.23 (proactor), **libuv** 6.14 to 6.46 µs.

**Burst of 1000**: **libuv** (19.5 to 19.8 M/s) and **libev** (8.2 to 12.8 M/s) drain the benchmark's lock-free intrusive queue, not a mechanism of their own. Among native mechanisms, **Join** io_uring leads (6.1 to 8.4 M/s), then **Join** epoll (4.3 to 4.5 M/s), **libevent** (2.5 to 2.6 M/s) and **Asio** (1.6 to 1.7 M/s).

### Resources

![Resources](plots/resources.png)

**CPU while mostly idle** (post, burst of 1): **Join** io_uring hybrid and SQPOLL use a full core and the default loop 84%, against 58 to 69% for the loops that sleep between posts. **Kernel share**: 89 to 97% of the loop CPU is kernel time everywhere, except **Join** SQPOLL (47%), whose submissions run on the SQPOLL thread. **Allocations**: none per round trip, except the **Join** epoll proactor, which makes 2. **Heap per socket**: a reactor only keeps a registration (88 bytes for **Join**, 177 to 182 for **libev**, 238 to 267 for **libevent** and **libuv**), a proactor also keeps its operations (440 bytes for **Join** io_uring, 512 for **Join** epoll, 576 to 784 for **Asio**, 879 for **libuv**). **Resident memory mapped by the loop**: **Asio** io_uring 1540 KiB, **Join** 464 to 672 KiB, the others under 30 KiB.

### Conclusion

Summary per library, with the limitations measured for each:

- **Join**: two models. The reactor is on par with libev and libevent, with the smallest heap per socket (88 bytes). The io_uring proactor gives the lowest latency (TCP p50 12.0 µs with SQPOLL) and the fastest post round trip (0.89 µs); SQPOLL leads in throughput, at the cost of a second core for its submission thread. Limitations: its io_uring loops spin (84 to 100% of a core while mostly idle); the default and hybrid loops trail Asio epoll by about 10% with many connections, from submitting once per callback; the epoll proactor is the slowest proactor, with the worst latency tail (p99.9 57.8 µs) and 2 heap allocations per round trip.
- **Asio**: proactor only (no public reactor). The epoll proactor is the fastest proactor on epoll (124 k/s TCP), on par with the reactors. Limitations: the slowest post throughput (1.6 to 1.7 M/s); its io_uring backend maps the most memory (1540 KiB).
- **libuv**: two models. Its readiness API (`uv_poll_t`) is on par with the other reactors. Limitations: no cross-thread post of its own; its stream API reads continuously rather than one operation per read, trails Asio in ping-pong (107 to 108 k/s TCP) and keeps the largest heap per socket (879 bytes).
- **libev**: reactor only, on par with libevent. Limitations: no cross-thread post of its own; its io_uring backend only replaces readiness notification.
- **libevent**: reactor only, on par with libev. Limitations: post throughput 2.5 to 2.6 M/s.

## License

[MIT](LICENSE)
