# io-benchmark

Comparative benchmarks of C and C++ asynchronous I/O libraries on Linux, measuring TCP and UDP ping-pong, TCP streaming, short-lived connections, random file reads, cross-thread posting, timers and a mixed load, together with the CPU, scheduling and memory cost of each event loop.

Libraries are compared within their programming model, side by side:
- **Reactor** (readiness): the library reports that a socket is readable or writable, the application performs the I/O itself.
- **Proactor** (completion): the application asks the library to receive or send, the library performs the I/O and reports the result.

Within a model, every library runs the exact same scenario code; only the event loop underneath changes. Both models run the same scenarios, except the disk one, which only the proactor model runs, and are plotted next to each other on the same scale, but they are two different contracts: a proactor carries per-operation state (buffers, completion handlers, cancellation, submission from any thread) that a reactor leaves to the application.

## Table of contents

- [Libraries](#libraries)
- [Models](#models)
- [Build](#build)
- [Running benchmarks](#running-benchmarks)
- [Plots](#plots)
- [What the benchmarks measure](#what-the-benchmarks-measure)
  - [Ping-pong](#ping-pong)
  - [Pump](#pump)
  - [Churn](#churn)
  - [Disk](#disk)
  - [Post](#post)
  - [Timer](#timer)
  - [Mixed](#mixed)
  - [Idle](#idle)
  - [Resource counters](#resource-counters)
- [Fairness](#fairness)
- [Notes](#notes)
- [Test machine](#test-machine)
- [Results](#results)
  - [Ping-pong](#ping-pong-1)
  - [Pump](#pump-1)
  - [Churn](#churn-1)
  - [Disk](#disk-1)
  - [Post](#post-1)
  - [Timer](#timer-1)
  - [Mixed](#mixed-1)
  - [Idle](#idle-1)
  - [Resources](#resources)
  - [Conclusion](#conclusion)
- [License](#license)

## Libraries

| Library | Version | Reactor | Proactor | Backend selection |
|---------|---------|---------|----------|-------------------|
| [ACE](https://github.com/DOCGroup/ACE_TAO) | 8.0.8 | `ACE_Reactor` (`ACE_Dev_Poll_Reactor`): epoll | `ACE_Proactor`: POSIX AIO, files only | runtime (implementation object) |
| [Boost.Asio](https://www.boost.org/doc/libs/release/doc/html/boost_asio.html) | 1.93.0 | — | `async_receive` / `async_send`: epoll, io_uring; `random_access_file`: io_uring | compile time |
| [Join](https://github.com/joinframework/join) | `main` | `Reactor`: epoll | `Proactor`: epoll, io_uring_default, io_uring_hybrid, io_uring_sqpoll; `BasicAsyncFile` | compile time (backend), template (io_uring policy) |
| [libev](http://software.schmorp.de/pkg/libev.html) | 4.33 | `ev_io`: epoll | — | runtime (`ev_loop_new` flags) |
| [libevent](https://libevent.org/) | 2.1.13-stable | `event`: epoll | — | runtime (`event_config_avoid_method`) |
| [libuv](https://libuv.org/) | 1.53.0 | `uv_poll_t`: epoll | — | — |

All dependencies are fetched automatically via CMake FetchContent, pinned to their latest release (Join is taken from its main branch); ACE, which has no CMake build, is built with its own GNU makefiles (static library, `-O3 -march=native`). liburing (>= 2.3) must be installed (`sudo apt install liburing-dev`).

ACE, where the Reactor and Proactor patterns come from, is benchmarked as a reactor (`ace/epoll`): `ACE_Reactor` over `ACE_Dev_Poll_Reactor`, its epoll implementation, which re-arms every descriptor (`EPOLLONESHOT`, `epoll_ctl`) after each upcall; tasks are posted with `ACE_Reactor::notify`. Its proactor is left out of the socket scenarios: on Linux, `ACE_Proactor` runs on POSIX AIO, which glibc implements with helper threads making blocking syscalls; it does not measure an event loop. POSIX AIO is its file API, so it runs the disk scenario only (`ace/posix_aio`: `ACE_Asynch_Read_File`, the default `ACE_POSIX_SIG_Proactor`, whose completions come as real-time signals, and glibc's default AIO thread pool of at most 20 threads); the helper threads show in `cpu_aux`. Tasks are posted through `ACE_Proactor::schedule_timer`, which goes through ACE's timer thread; the scenario only posts once per batch.

Boost.Asio is benchmarked as a proactor, in two configurations:
- **epoll**: the default reactor.
- **io_uring**: `BOOST_ASIO_HAS_IO_URING` and `BOOST_ASIO_DISABLE_EPOLL`, so that socket operations go through io_uring. Asynchronous files (`random_access_file`) exist only in this configuration, so Asio epoll does not run the disk scenario.

The `io_context` is created with a concurrency hint of 1, as a single thread runs it. Asio has no public reactor: its epoll reactor is internal, and `async_wait` is a one-shot operation of its proactor, re-armed after every notification, so it is left out of the reactor model.

Join's proactor is benchmarked in four configurations. The backend is chosen at compile time (`JOIN_HAS_IO_URING`), so the core library is built twice:
- **epoll**: the proactor emulated on top of the epoll reactor.
- **io_uring_default**: `IoDefaultPolicy`, spins for 10 µs, then sleeps in `io_uring_submit_and_wait`, woken by an eventfd for cross-thread commands.
- **io_uring_hybrid**: `IoHybridPolicy`, spins then yields, never sleeps.
- **io_uring_sqpoll**: `IoSqpollPolicy`, adds a kernel submission thread (`IORING_SETUP_SQPOLL`) that busy-polls the submission queue, so that the loop no longer calls `io_uring_enter`. This thread needs a whole core of its own, on top of the loop's: its CPU is reported in `cpu_aux`.

Join's files (`BasicAsyncFile`) go through Linux kernel AIO (`io_submit`) on its epoll proactor and through io_uring on the others. Join's reactor (`join::Reactor`, one `EventHandler` per socket) runs on epoll. Join's epoll loops, reactor and proactor, spin for 10 µs before sleeping in `epoll_wait`, like `io_uring_default`.

libev and libevent are benchmarked with their **epoll** backend. Their `poll` and `select` backends are left out: with at most 129 descriptors, they cannot differ from epoll. libev's io_uring backend is left out too: flagged experimental, it only uses io_uring to poll for readiness.

libuv drives sockets with epoll only: its io_uring support covers file operations, not sockets. It is benchmarked through `uv_poll_t`, its readiness API, which is not its usual socket API. Its stream API is left out of the proactor model: reading is continuous (`uv_read_start`, up to 32 reads per readiness event until `EAGAIN`), not one operation per read.

libev, libevent and libuv have no one-shot completion API, so they only appear in the reactor model.

## Models

| | Reactor | Proactor |
|---|---|---|
| The library | reports that a socket is readable or writable | performs the `recv` / `send` and reports the result |
| The application | performs the `recv` / `send` itself, loops until `EAGAIN` | provides the buffers and a completion callback per operation |
| Per-operation state | none: one registration per socket | kept by the library (operation object, handler, cancellation, timeouts) |
| Adapter interface | `watch`, `want`, `unwatch` (`benchmarks/common/reactor_scenarios.hpp`) | `open`, `read`, `write`, `flush`, `listen`, `accept`, `close`, `file` (`benchmarks/common/proactor_scenarios.hpp`) |
| Adapters | `benchmarks/adapters/reactor/` | `benchmarks/adapters/proactor/` |

The post, timer and mixed scenarios, the ping-pong client, the churn client and the background load are shared by both models (`benchmarks/common/scenarios.hpp`).

### Adapter contract

Every adapter, in both models, provides (`ace/posix_aio`, which only runs the disk scenario, provides these and its files):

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
| `void unwatch (Watch*)` | loop | stop watching; the scenario closes the descriptor afterwards |

Rules: notifications are level-triggered, a descriptor still ready is reported again at the next loop iteration; an error or hang-up is reported as both readable and writable, so that the syscall reports it; the scenario closes a descriptor after `unwatch`, or once the adapter is destroyed; watches given back by `unwatch` are reused, the adapter allocates nothing of its own per connection.

A proactor adapter adds:

| Member | Thread | Contract |
|---|---|---|
| `Stream` | | a socket driven by the loop |
| `Stream* open (int fd, Proto)` | loop | adopt a connected socket, closed by the adapter |
| `void read (Stream*, char*, size_t, IoCallback, void*)` | loop | one-shot receive |
| `void write (Stream*, const char*, size_t, IoCallback, void*)` | loop | one-shot send |
| `void flush ()` | loop | submit what `read` and `write` queued |
| `Listener` | | a listening socket driven by the loop |
| `Listener* listen (int fd)` | loop | adopt a listening socket, closed by the adapter |
| `void accept (Listener*, AcceptCallback<Stream>, void*)` | loop | one-shot accept: an adopted stream, or a negative errno |
| `void close (Stream*)` | loop | close an accepted stream that has no operation in flight |
| `File` | | a regular file driven by the loop (disk scenario only) |
| `File* file (int fd)` | loop | adopt an open file, closed by the adapter |
| `void read (File*, char*, size_t, uint64_t offset, IoCallback, void*)` | loop | one-shot positioned read, at most one in flight per file |

Rules: streams given back by `close` are reused, the adapter allocates nothing of its own per connection; `File` is only provided by the adapters with asynchronous files; at most one read and one write in flight per stream, the scenarios guarantee it; a read completes with the bytes of a single receive, a write with the bytes of a single send; completions are always delivered from the loop, never inline from `read` or `write`; `read` and `write` may only queue the operation, the scenario calls `flush` once it has issued everything an action needs; errors are reported as a negative errno and abort the benchmark.

Both models add the timers (every adapter but `ace/posix_aio`):

| Member | Thread | Contract |
|---|---|---|
| `Timer` | | a one-shot timer of the loop |
| `static constexpr std::chrono::nanoseconds timerResolution` | | optional: the finest delay the library can express, 1 ns if absent |
| `Timer* timer (TimerCallback, void*)` | loop | create a timer, owned by the adapter |
| `void arm (Timer*, std::chrono::nanoseconds)` | loop | expire once after the delay, replacing a pending expiry |
| `void cancel (Timer*)` | loop | no expiry reported afterwards |

Rules: the library's own timer only, never a timer of the harness; expiries are always delivered from the loop, never inline from `arm`.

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

The benchmarks pin their own threads: the event loop on `LOOP_CPU` (default 2), the benchmark thread, which is also the ping-pong client, on `BENCH_CPU` (default 4), the background poster of the mixed scenario on `POSTER_CPU` (default 7). Join's io_uring SQPOLL thread is pinned at compile time on `SQPOLL_CPU` (default 6, `-DSQPOLL_CPU=<cpu>` at configure time), through the `sqThreadCpu` of its policy. Pick four distinct physical cores (`lscpu -e=CPU,CORE`). Do not wrap the binaries in `taskset`.

> [!NOTE]
> Default: 5 repetitions per binary (`REPETITIONS`), each in a new process, the median reported; `plot.py` prints the coefficient of variation across repetitions. Every process gets `BENCH_TIMEOUT` seconds (default 600): one that fails or hangs is reported and its partial result dropped, and the script exits non-zero. The scenarios that record latencies with a single operation in flight (ping-pong, churn and mixed with one connection, disk at depth 1, timer delay, idle) also write their raw samples to `results/runs/samples/`, which `plot.py` pools across repetitions for the latency percentiles. Extra Google Benchmark flags go through `BENCH_ARGS`, e.g. `BENCH_ARGS="--benchmark_min_time=2s"`. Raw per-repetition results are written to `results/runs/`. A campaign starts from scratch; `LIBRARIES` and `SCENARIOS`, space-separated lists such as `LIBRARIES="join asio"` or `SCENARIOS="timer churn"`, rerun only those binaries, overwrite their results and keep the others, so keep the same `REPETITIONS`. Scenarios run in this order: ping-pong, pump, churn, disk, post, timer, mixed, idle. The disk scenario reads `IO_BENCH_FILE` (default `/var/tmp/io-benchmark.dat`): 1 GiB, written on the first run, on the drive to measure, not on a tmpfs. The script refuses to run unless the governor is `performance` and boost is disabled; `ALLOW_NOISY=1` overrides it.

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

Bars show the median repetition. Its resource counters come from that same run. Latency percentiles are computed over the samples of every repetition pooled. Every chart has two columns, reactor on the left and proactor on the right, with the same scale on a row; `disk.png`, proactor only, has page cache on the left and `O_DIRECT` on the right.

PNGs are written to `plots/`:
- `performance_pingpong.png`: round trips per second, TCP and UDP, 1 and 128 connections
- `latency_pingpong.png`: round-trip latency with one connection, p50, p99 and p99.9, TCP and UDP
- `performance_pump.png`: TCP throughput, 4 KiB and 64 KiB writes
- `churn.png`: short-lived TCP connections per second (1 and 128 in flight), lifetime of a connection seen by the client (p50 and p99), CPU of the loop and its helper threads and allocations per connection
- `disk.png`: random 4 KiB reads per second (1 and 32 in flight), read latency (p50 and p99), CPU of the loop and its helper threads and allocations per read, page cache and O_DIRECT
- `performance_post.png`: post-and-wait round trip (burst of 1) and posting throughput (burst of 1000, native mechanisms only)
- `timers.png`: lateness of a one-shot timer on a quiet loop (p50 and p99) and the CPU it costs, arm-and-cancel throughput and allocations, ping-pong throughput with an idle timeout re-armed by every message
- `mixed.png`: TCP ping-pong (1 and 128 connections) while the same loop runs 10k posts/s and a 1 ms timer: throughput and latency, also as a percentage of the plain ping-pong (100% = no effect), loop CPU, background load actually delivered
- `idle.png`: latency of a sporadic request (TCP ping-pong and post-and-wait after 0.1, 0.3 and 1 ms of quiet, p50 and p99), loop CPU at that load, loop CPU and wakeups with no activity
- `resources.png`: loop CPU under back-to-back posts (burst of 1), kernel share of the loop CPU, allocations per round trip, heap per socket, resident memory mapped by the loop

## What the benchmarks measure

The event loop runs on its own pinned thread for the whole benchmark, as it would in an application. A Google Benchmark iteration is one batch. In pump, disk, post and the timer delay and cancel cases, the benchmark thread starts it with a single post and waits for the loop to signal its end (a short spin, then a futex): the cross-thread hand-off costs one wakeup per batch, amortised over thousands of operations, except in the post scenario where it is the point, and in the timer delay case, one timer per batch. In ping-pong, churn, mixed and the timer re-arm case, the benchmark thread is the client itself. A warm-up batch runs before timing starts. Times are wall-clock (`UseRealTime`).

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

### Churn

Short-lived TCP connections, as a server sees them: the client connects, sends a 64-byte message and waits for the echo, then for the end of the connection; the server accepts the connection, echoes the message and closes it. `N` connections are in flight (`N` = 1, 128), 4096 per batch. The client runs on the benchmark thread with plain blocking syscalls, the same for every library: `socket`, `connect`, `send`, then `recv` through the same busy-polled `epoll_wait` as the ping-pong client, and `close` once the server has closed. The listening socket is created by the same code for every library (`SO_REUSEADDR`, backlog `SOMAXCONN`).

- **Reactor**: the listening socket is watched for reading; when it is readable, the server accepts every pending connection (`accept4`) and watches each one; when one is readable, it receives the message, sends it back, stops watching it and closes it.
- **Proactor**: the server keeps one accept in flight; each accepted connection gets one read, whose completion issues one write, whose completion closes the stream.

The server closes first, so the `TIME_WAIT` state stays on its side and the client never runs out of ephemeral ports. The kernel keeps at most `tcp_max_tw_buckets` sockets in that state and closes the next ones at once: the table fills within the first seconds of the scenario and stays full for every library. With 128 connections the loop is not saturated (its CPU stays below a core) and every library reaches the same throughput: the client and the kernel's connection setup are the likely bound, not yet profiled, so read the CPU per connection next to it. libuv watches each connection through `uv_poll_t`, whose setup costs three syscalls of its own per connection (`epoll_ctl` add and delete, `ioctl (FIONBIO)`); its native `uv_tcp_t` accept path is not measured. With one connection, the lifetime of a connection seen by the client is its latency, from `socket` to the end of the connection.

### Disk

Random 4 KiB reads from a 1 GiB file, proactor model only: the proactor libraries with an asynchronous file API, Join (kernel AIO on epoll, io_uring on the others), Asio io_uring (`random_access_file`) and ACE (POSIX AIO); libuv's file API (`uv_fs_read`) is left out with its proactor model. The file is `IO_BENCH_FILE`, by default `/var/tmp/io-benchmark.dat`, created once and filled with data; on the test machine it sits on the NVMe drive. `N` reads are in flight (`N` = 1, 32), each on its own descriptor of the file, at offsets drawn from a fixed pseudo-random sequence; a batch is 16384 reads. The loop issues each read and records its latency when it completes, then issues the next one.

- **Cached**: the file is read once into the page cache beforehand, so no read reaches the device: the figures are the cost of the library's submission and completion path. Linux kernel AIO only works asynchronously on `O_DIRECT` descriptors: on a cached file, `io_submit` performs the read before it returns.
- **Direct**: the descriptors are opened with `O_DIRECT`, so every read reaches the device: the figures are mostly those of the drive, and show how each library keeps 32 reads in flight. glibc runs POSIX AIO on at most 20 threads by default (`aio_init` is not called), which likely caps ACE below 32 reads at once.

### Post

The benchmark thread posts a burst of tasks to the loop and waits for the last one to run. Each task increments a counter on the loop thread.

- **Burst of 1**: a back-to-back post-and-wait round trip. A loop that has not gone back to sleep when the next post arrives pays no wakeup: `ctxsw` per post shows how often it does. The wakeup of a quiet loop is measured by the idle scenario.
- **Burst of 1000**: posting throughput, the producer and the loop running concurrently.

The scenario is the same in both models; only the loop differs. Native mechanisms are used where they exist, each with the task storage the library can take from the caller: `boost::asio::post` with the handler stored in the task (`bind_allocator`), Join `Proactor::invoke (fn, false)` and `Reactor::invoke (fn, false)`, ACE `ACE_Reactor::notify`, libevent `event_active` on a pre-assigned event (with `evthread_use_pthreads`). libuv and libev have no cross-thread post: they share the same lock-free intrusive MPSC queue, drained by a `uv_async_t` / `ev_async` watcher. They only run the burst of 1, which measures their native wakeup: a burst of 1000 would measure the shared queue, not the library.

### Timer

Every library uses its own timer: Join the timer wheel of its loop (`wheel ().setOneShot`, `cancel`), Asio `steady_timer` (`expires_after`, `async_wait`, `cancel`), libev `ev_timer` (`ev_timer_again`, `ev_timer_stop`), libevent a timer event (`event_add`, `event_del`), libuv `uv_timer_t` (`uv_timer_start`, `uv_timer_stop`), ACE the timer queue of its reactor (`schedule_timer`, `cancel_timer`). Every timer is armed and cancelled from the loop thread.

- **Delay**: the loop arms a one-shot timer of 0.1, 1 or 10 ms, then waits for it to expire; the delay from arming to expiry is recorded on the loop thread, and its excess over the requested delay is the lateness (p50 and p99). libuv takes whole milliseconds and does not run the 0.1 ms case. Join's loop lowers the timer slack of its thread to 1 ns; the others keep the kernel default (50 µs). libev, libevent and libuv arm a timer from the loop time cached at the start of the iteration, which may be stale, so a timer can expire before its delay; the adapters keep that default and do not refresh the cache before arming (`ev_now_update`, `event_base_update_cache_time`, `uv_update_time`). The loops also time their wait differently: libev and libevent round the `epoll_wait` timeout up to whole milliseconds, ACE (`ACE_Dev_Poll_Reactor`) truncates it to whole milliseconds and calls `epoll_wait` with a zero timeout, spinning, for the last fraction of a millisecond, while Join and Asio wait to the nanosecond. Below 1 ms the lateness mostly shows that granularity, and the loop CPU shows ACE's spin.
- **Cancel**: the loop arms 128 timers of 30 s, then cancels them all, 64 rounds per batch so that the post that starts the batch does not weigh; throughput of arm-and-cancel pairs and allocations per pair. 128 stays within the default capacity of Join's wheel (256 timers).
- **Re-arm**: the TCP ping-pong with 128 connections, where every received message re-arms a 30 s idle timeout on its connection, as a server does; its throughput as a percentage of the plain ping-pong (100% = no effect) shows the cost of the re-arm.

### Mixed

The TCP ping-pong (1 and 128 connections) while the same loop serves a fixed background load through the post and timer of each adapter (native, except libev and libuv, which post through the shared queue and their async watcher): a task posted every 100 µs (10k/s) from a fourth thread, pinned on `POSTER_CPU` (default 7), and a timer re-armed at every expiry with a 1 ms period. The poster sleeps until its next deadline (`clock_nanosleep`, timer slack of 1 ns), so its own CPU stays small; it cycles through 64 tasks and skips a tick only when all of them are still pending, 6.4 ms behind. Throughput and round-trip latency are also shown as a percentage of the plain ping-pong: 100% means the load costs nothing visible; `bg_posts` and `bg_timers` report the load actually delivered (posts and expiries per second), `bg_skipped` the ticks the poster skipped, `cpu_aux` includes the poster thread. With a 1 ms timer always pending, ACE's loop spins for the last fraction of every millisecond (see Timer): read its loop CPU next to its latency. The timer is re-armed from its own expiry, so a loop that serves it late gets fewer expiries per second: under load the libraries do not run the same timer work, and that count is part of the result, read it next to the throughput.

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
| `cpu_aux` | CPU of the other threads of the process / wall time, the benchmark thread excluded: io_uring SQPOLL and io-wq threads, libuv thread pool, glibc AIO and ACE timer threads (`ace/posix_aio`), the poster of the mixed scenario |
| `ctxsw` | voluntary + involuntary context switches of the loop thread, per operation |
| `ctxsw_rate` | the same context switches per second of wall time (wakeups of an idle loop) |
| `allocs` | heap allocations per operation, all threads (malloc is interposed) |
| `mem_heap` | live heap after setup, relative to before the loop was created: loop plus sockets |
| `mem_rss` | resident set growth over the same span: includes mappings outside the heap (io_uring rings, thread stack); heap pages reused from a previous benchmark in the same process do not show |
| `lat_*_ns` | min, mean, p50, p90, p99, p99.9 and max over every timed operation: round trip seen by the client (ping-pong, mixed, idle), connection lifetime seen by the client (churn), read latency and timer delay measured on the loop (disk, timer delay) |
| `bg_posts`, `bg_timers`, `bg_skipped` | mixed: background posts run, timer expiries and poster ticks skipped, per second |

Ping-pong, mixed and the timer re-arm case count one operation per round trip, post one per task, pump one per chunk, churn one per connection, disk one per read, timer delay one per expiry, timer cancel one per arm-and-cancel pair.

## Fairness

Within a model, every library runs the same scenario code. Across models, the scenarios do the same work, but the application side differs by design; compare the two columns as two contracts, not as a ranking.

- **Same sockets**: every connected pair is created by the same code (`benchmarks/common/net.hpp`). A proactor adopts the server side (both sides in pump), and closes it; Join cannot adopt a UDP descriptor or a listening socket, so its proactor adapter reopens them on the same addresses, a listening socket with the same options (setup only). A reactor only watches the descriptors, which stay owned by the scenario. Join's proactor adapter gives each accepted socket the operation storage of its stream (`join::Tcp::AsyncAllocator`), kept with the stream across connections; Join's default constructor would allocate one per socket.
- **Same buffers and message flow**: buffers belong to the scenario, the libraries transfer them in place.
- **Same files**: the disk scenario opens the same test file for every library, one descriptor per read in flight, reads the same offsets into the same aligned buffers, and hands the descriptors to the adapter.
- **Own timers**: every library uses its own timer with its defaults (timer slack, cached loop time, wait granularity), never one from the harness.
- **Proactor rules**: at most one read and one write in flight per socket, completions always delivered from the loop and never inline.
- **Reactor rules**: level-triggered notifications, an error or hang-up reported as both readable and writable, interest changed only when it differs (`want`).
- **Explicit submission** (proactor): the scenarios call the adapter's `flush ()` once they have issued everything an action needs (end of a callback, start of a batch). Join queues its operations with `flush = false`; while it dispatches a batch of completions, `flush ()` is deferred to the end of the batch, so it submits once per batch, as Asio does. The other libraries submit on their own and ignore it.
- **Out of the box**: every library runs as shipped, with its default settings beyond the backend choice, and none of its advanced features: no multishot operations, no provided buffer rings, no registered (fixed) buffers or files, no busy polling of the sockets. Asio uses its default io_uring setup; Join's hybrid and SQPOLL policies are shown as separate backends, not as tuning of the default one. Two settings follow from the scenarios: Asio's `io_context` gets a concurrency hint of 1, as it runs on one thread, and libevent enables its locks (`evthread_use_pthreads`), which its cross-thread `event_active` requires.
- **Busy polling is visible, not hidden**: Join's hybrid and SQPOLL loops spin and never sleep; its other loops spin for 10 µs before sleeping in the kernel, so a loop that gets a new event within 10 µs never sleeps. `cpu_loop` and `cpu_aux` show what that costs; read them next to the latency figures.
- **Join's `Rdtsc` is calibrated** (`join::Rdtsc::calibrate`) once, at process start, before any benchmark: its backoff times the spin and yield phases with it, and an uncalibrated clock would keep the loop spinning forever.

## Notes

- Every socket runs over loopback, so the figures measure the event loop and the kernel socket path, not a NIC. The disk scenario reads a file on a real drive.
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
| Join | `main` at `c3e1c32` (2026-12-21) |
| Storage | test file on a Samsung 970 PRO 512 GB NVMe drive, ext4, `/var/tmp`, I/O scheduler `none` |
| Pinning | event loop on CPU 2, benchmark thread and clients on CPU 4, Join SQPOLL thread on CPU 6, poster of the mixed scenario on CPU 7: four physical cores. CPU 2 is on the first L3 (CPUs 0 to 3), CPUs 4, 6 and 7 on the second (CPUs 4 to 7), so every hand-off between the loop and the client, the SQPOLL thread or the poster crosses the two |
| Conditions | idle machine (no desktop session), 5 repetitions, run started once the CPU was back to its rated clock (3700 MHz); spread across repetitions below 2% for 157 of 176 throughput benchmarks and below 5% for 174; the exceptions are churn with 128 connections for Join SQPOLL (54.9%), where a single repetition stalled for 3.7 s, as connections waiting for a SYN retransmission did in an earlier campaign (`TcpExtTCPSynRetrans`; the median excludes it), and the Asio epoll post-and-wait round trip (14.4%, 1.2 to 1.7 µs) |

## Results

Measured on the machine above. Re-run `scripts/run_bench.sh` to reproduce on other hardware; results are not portable across machines (`-march=native`). In every chart, the left column is the reactor model and the right column the proactor model, except the disk chart, proactor only, with the page cache on the left and `O_DIRECT` on the right.

### Ping-pong

A 64-byte echo between a client on the benchmark thread and servers on the loop, over TCP and UDP: round trips per second with 1 connection (each request served by an otherwise idle loop) and with 128 (a saturated loop), then the latency distribution of the 1-connection case ([scenario](#ping-pong)).

![Ping-pong](plots/performance_pingpong.png)

![Ping-pong latency](plots/latency_pingpong.png)

**Reactor**: every library makes the same socket syscalls (the scenario does them). With one connection, ACE, libev, libevent and libuv are within 3% of each other: 49.9 to 50.2 k/s TCP, 63.7 to 65.3 k/s UDP, TCP p50 19.7 to 19.9 µs, p99 24.4 to 24.7 µs. **Join** reaches 66 k/s TCP and 89 k/s UDP (TCP p50 15.0 µs, p99 19.0 µs), but its loop never sleeps at that rate: it spins 10 µs before sleeping, and the next request comes sooner, so it uses a full core (`cpu_loop` 1.00) where the others use 0.63 to 0.66. With 128 connections the loops are saturated and **Join**, **libev**, **libevent** and **libuv** are within 1% (122.7 to 123.6 k/s TCP, 166.8 to 168.3 k/s UDP). **ACE** trails by 14 to 16% (106 k/s TCP, 141 k/s UDP): it registers with `EPOLLONESHOT` and makes one extra `epoll_ctl` per round trip to re-arm (`strace -c`), the likely cause: an extra syscall is hidden while the loop has idle time, with one connection, and shows once it is saturated.

**Proactor**: with one connection, **Join** leads, again from a loop that does not sleep between requests: SQPOLL 81 k/s TCP and 106 k/s UDP (TCP p50 12.2 µs, p99.9 16.9 µs), with a second core for its submission thread, then epoll, default and hybrid (64 to 65 k/s TCP, 86 to 89 k/s UDP, TCP p50 15.2 to 15.6 µs). **Asio** sleeps between requests: 50 k/s TCP on epoll (p50 19.8 µs), 46 k/s on io_uring (21.5 µs). With 128 connections, **Asio** epoll and **Join** epoll are within 2% (122 to 124 k/s TCP, 165 to 168 k/s UDP), **Join** default and hybrid 2 to 3% ahead in TCP and 8 to 10% in UDP (126 k/s, 181 k/s), **Join** SQPOLL ahead by 20 to 23% (151 k/s TCP, 202 k/s UDP) with its second core, **Asio** io_uring 4% behind epoll in TCP (119 k/s) and 1% in UDP (166 k/s).

**Across models**: on epoll, with many connections, the best proactors (Asio and Join, 122 to 124 k/s TCP) match the reactors; the model itself costs nothing measurable here. io_uring lets a proactor go beyond a readiness loop when it has a core to spare for SQPOLL.

**What these figures can and cannot separate**: once saturated, 94 to 99% of the loop time is spent in the kernel (Join SQPOLL aside), so the throughput of a loop is set by the syscalls it makes per operation; its own user-space cost hides in the remaining few percent. Libraries that tie here make the same syscalls; connection setup and teardown, timers and a loop shared with other work have their own sections below.

### Pump

One TCP connection with both ends on the loop, streaming 4 KiB or 64 KiB chunks: the throughput of a loop that is never idle ([scenario](#pump)).

![Pump](plots/performance_pump.png)

**Reactor**: 0.52 to 0.54 GiB/s with 4 KiB chunks and 3.18 to 3.26 GiB/s with 64 KiB chunks, within 4% of each other. The application sends until the socket is full and reads until it is drained, so the loop only pays one notification per burst.

**Proactor**: one operation per chunk, so every proactor stays below the reactors: 0.32 to 0.36 GiB/s with 4 KiB writes and 2.41 to 2.51 GiB/s with 64 KiB writes.

### Churn

Short-lived TCP connections: the client on the benchmark thread connects, sends 64 bytes and reads the echo until the server closes, with 1 or 128 connections in flight; the loop accepts, echoes and closes ([scenario](#churn)).

![Churn](plots/churn.png)

**One connection**: the reactors, **Asio** and the **Join** epoll and default proactors complete 10.8 to 11.4 k connections per second, a lifetime of 86 to 91 µs at p50 (p99 132 to 141 µs), for 46 to 49% of a core, 58 to 61% for **Join**, its 10 µs spin included. **Join** hybrid and SQPOLL, which never sleep, reach 11.6 and 12.5 k/s (p50 84 and 78 µs), for a full core, two with SQPOLL. No library allocates.

**128 connections**: every library reaches 15.0 to 15.9 k/s while its loop stays below a full core (Join's loops that spin aside): the loop is not the bound, the client and the kernel's connection setup likely are. Compare the loop CPU per connection: 39 to 41 µs for **ACE**, **libev**, **libevent** and **Asio**, 44 µs for **libuv**, whose `uv_poll_t` costs three syscalls of its own per connection, 49 µs for the **Join** reactor and 53 to 54 µs for the **Join** epoll and default proactors, a CPU that includes their 10 µs spin before sleeping.

### Disk

Random 4 KiB reads of a 1 GiB file, from the page cache and with `O_DIRECT`, 1 or 32 in flight, proactor model only ([scenario](#disk)).

![Disk](plots/disk.png)

**Page cache**: a read is a memory copy, so the figures are those of the submission and completion path. With one read in flight, **Join** io_uring default and hybrid complete 617 to 627 k/s (p50 1.5 to 1.6 µs), **Asio** io_uring 549 k/s (1.8 µs), **Join** SQPOLL 487 k/s (2.0 µs), whose submissions go through a second thread; **Join** epoll, through kernel AIO, 244 k/s (4.0 µs); **ACE**, through glibc's POSIX AIO threads, 66 k/s (14.7 µs), with two thirds of a core in those threads (`cpu_aux` 0.66) and one allocation per read inside ACE. With 32 in flight: **Join** default and hybrid 792 to 818 k/s, **Asio** 745 k/s, **Join** SQPOLL 712 k/s, **Join** epoll 428 k/s, **ACE** 130 k/s.

**O_DIRECT**: every read reaches the drive. With one in flight, the drive sets the pace: 16.0 to 16.3 k/s (p50 65 to 66 µs) for the io_uring and kernel AIO loops that sleep, 17.4 to 17.6 k/s (p50 60 to 61 µs) for **Join** hybrid and SQPOLL, which never sleep, and 13.1 k/s for **ACE** (p50 79 µs). With 32 in flight, io_uring reaches 204 to 211 k/s (**Asio** and every **Join** io_uring loop within 5%), kernel AIO (**Join** epoll) 160 k/s and **ACE** 40 k/s, its reads in flight likely capped by glibc's pool of 20 threads.

### Post

The benchmark thread posts tasks to the loop: the post-and-wait round trip of a single task, and the throughput of bursts of 1000 where the library has a native cross-thread post ([scenario](#post)).

![Post](plots/performance_post.png)

**Burst of 1**: **Join** answers in 0.44 µs (io_uring) to 0.52 µs (epoll, both models): its loop spins between posts (`cpu_loop` 1.00) and never sleeps. The other loops differ mostly in how often they sleep between two posts (`ctxsw` per post): **Asio** 1.5 µs on epoll (sleeps on 6% of posts) and 4.5 µs on io_uring (54%), **libevent** 4.2 µs (50%), **libuv** 6.9 µs, **libev** 8.6 µs, **ACE** 8.8 µs (all three on every post). Once every loop has been quiet for a while, that difference goes away (see Idle).

**Burst of 1000** (native mechanisms only): **Join** 8.1 to 8.8 M/s in both models, **Asio** 3.4 to 3.7 M/s, **libevent** 2.1 M/s, **ACE** 0.22 M/s. No library allocates per post.

### Timer

A one-shot timer on a quiet loop (lateness at 0.1, 1 and 10 ms, and the CPU it costs), arming and cancelling 128 timers, and the TCP ping-pong with an idle timeout re-armed by every message ([scenario](#timer)).

![Timers](plots/timers.png)

**Lateness**: **Join** epoll and default and **Asio**, which wait to the nanosecond, fire 5.1 to 6.1 µs late at p50 at 0.1 and 1 ms (p99 5.9 to 10.7 µs). At 10 ms, Join stays at 7.6 to 8.3 µs and Asio, which keeps the default timer slack of its thread (50 µs, the likely cause), reaches 33 to 34 µs (p99 170 to 199 µs for both). **Join** hybrid and SQPOLL, which never sleep, fire 0.6 to 0.7 µs late (p99 1.0 to 1.1 µs) for a full core. **libev**, **libevent** and **libuv** round their wait up to whole milliseconds: 55 to 57 µs late at 1 ms (p99 217 to 223 µs), 80 to 83 µs at 10 ms (p99 258 µs for libev, 1.14 to 1.15 ms for libevent and libuv), and a 0.1 ms timer of libev or libevent fires after about 1.06 ms. **ACE** truncates its wait to whole milliseconds and spins the rest: 0.1 µs late at 0.1 ms for 97% of a core, 56 µs at 1 ms for 27%, 1.0 µs at 10 ms (p99 222 µs) for 7%. The other loops that sleep use 1 to 15% of a core at 0.1 ms and at most 4% beyond.

**Arm and cancel**: **libev** 86 M pairs per second, **libevent** 26 M/s, **Join** 20.6 to 20.8 M/s in both models, **libuv** 11.7 M/s, **Asio** 7.7 to 8.1 M/s, where every cancel queues an aborted completion that the loop runs later, **ACE** 4.9 M/s with one allocation per arm. No other library allocates.

**Re-arm per message**: against the plain ping-pong with 128 connections, the **Join** reactor, **libev**, **libevent** and **libuv** keep 99.5% of their throughput or more, within the spread, the **Join** proactors 98.7 to 99.7%, **Asio** 97.5 to 99.0% and **ACE** 94.3%, with one allocation per re-arm.

### Mixed

The TCP ping-pong while the same loop runs 10 000 posts per second from another thread and a timer re-armed every 1 ms, against the plain ping-pong ([scenario](#mixed)).

![Mixed](plots/mixed.png)

**One connection**: every loop runs the whole load (10 000 posts and 988 to 1000 expiries per second). Every library but ACE keeps 98 to 101% of its plain throughput and p50, so the load costs nothing visible. **ACE** goes from 50 to 65 k/s, 129% (p50 15.3 µs instead of 19.7 µs, 77%): with the 1 ms timer always pending, its loop spins (see Timer) and uses a full core, against 0.66 in the plain ping-pong.

**128 connections**: every library but **ACE** keeps 99 to 100% of its plain throughput, **ACE** 96%; the libraries differ in the load they deliver. Every library runs the 10 000 posts but **ACE**, which runs 939 per second and lets the poster skip the rest: its notifications likely wait behind the network traffic (not profiled). The timer, re-armed from its own expiry, fires 995 to 1000 times per second with **libevent**, **libuv**, **ACE** and **Join** SQPOLL, 909 to 965 with the other **Join** loops, 834 with **libev** and 621 to 644 with **Asio**: the later a loop serves it, the fewer expiries.

### Idle

A loop that has gone quiet: the round trip of a request sent 0.1, 0.3 or 1 ms after the previous reply, the loop CPU at that load, and the CPU and wakeups of a loop with no activity ([scenario](#idle)).

![Idle](plots/idle.png)

**TCP ping-pong after a quiet gap**: every loop that sleeps, **Join** epoll and default included, answers in 20 to 21.5 µs at p50 (p99 24 to 26 µs) 0.1 ms after the last reply, 22 to 24 µs (p99 26 to 28 µs) after 0.3 ms, and 46 to 50 µs (p99 203 to 216 µs) after 1 ms: the deeper the core has gone to sleep, the longer it takes to wake up, and these figures are those of this machine (see CPU idle in Test machine). **Join**'s back-to-back lead is gone from 0.1 ms on: a request that comes later than its 10 µs spin finds it asleep like the others, and the spin doubles its CPU at that rate (19 to 21% of a core, against 11 to 13%). **Join** hybrid and SQPOLL never sleep and keep close to their back-to-back latency at every gap (p50 16 to 17 µs and 12.6 to 13.5 µs, p99 20 to 21 µs and 16 to 17 µs), for a full core, two with SQPOLL.

**Post after a quiet gap**, for the loops that sleep: 5.0 to 7.2 µs at p50 after 0.1 ms and 21.5 to 26.6 µs (p99 173 to 181 µs) after 1 ms, with **ACE** the slowest at every gap (8.5 µs and 28.4 µs, p99 182 µs). **Join** hybrid and SQPOLL answer in 0.8 µs (p99 1.2 to 1.3 µs).

**No activity**: every loop that sleeps uses no measurable CPU and is not woken once in 5 s. **Join** hybrid and SQPOLL keep their loop thread on a full core and are switched out about 8 times a second; the SQPOLL kernel thread itself goes to sleep after 2 s (`cpu_aux` 0).

### Resources

What each loop costs besides its speed: CPU under back-to-back posts, the kernel share of that CPU, allocations per round trip, heap per socket and resident memory mapped by the loop ([counters](#resource-counters)).

![Resources](plots/resources.png)

**CPU under back-to-back posts** (burst of 1): **Join** uses a full core in every configuration (its loops do not sleep at that rate), **Asio** 87% on epoll and 60% on io_uring, which sleeps on half of the posts, the other loops 53 to 67%. **Kernel share** (TCP ping-pong, 128 connections): 94 to 98% of the loop CPU is kernel time everywhere, except **Join** SQPOLL (77%), whose submissions run on the SQPOLL thread; the counter has the resolution of a clock tick, so differences of a few percent are not significant. **Allocations**: none per round trip in ping-pong, none per task in post; in the other scenarios, only **ACE** allocates (once per timer arm, once per file read). **Heap per socket**: the growth from 1 to 128 connections, which includes the adapter's own registration structure, alike in every adapter: a reactor only keeps a registration (48 bytes for **Join**, 96 for **ACE**, 198 for **libev**, 238 to 239 for **libevent** and **libuv**), a proactor also keeps its operations (472 bytes for **Join**, 592 for **Asio** epoll, 800 for **Asio** io_uring). **Resident memory mapped by the loop** (one connection): **ACE** 12 MiB, allocated with the reactor whatever the number of sockets, **Asio** io_uring 1540 KiB, **Join** 112 to 148 KiB, the others under 30 KiB.

### Conclusion

Summary per library, with the limitations measured for each:

- **Join**: two models. With many connections, its reactor and its epoll proactor are on par with the best of each model, its io_uring default and hybrid loops slightly ahead, SQPOLL ahead by 20 to 23% with a second core; it keeps the smallest heap per socket (48 bytes in the reactor). It has the lowest back-to-back latency and the fastest post (0.44 to 0.52 µs, 8.1 to 8.8 M/s), from loops that spin for 10 µs before sleeping; the most precise timers of the loops that sleep (5 to 8 µs late at p50 up to 10 ms); the fastest reads from the page cache (617 to 627 k/s with one in flight on io_uring). Limitations: that lead costs a full core while requests keep coming back to back, and is gone once they are 0.1 ms apart, where Join epoll and default answer like every other sleeping loop for twice their CPU; its hybrid and SQPOLL loops never sleep, a full core even with no activity (two with SQPOLL under load); its loops that sleep use more CPU per short-lived connection (49 to 54 µs with 128 in flight, against 39 to 44 µs for the others).
- **Asio**: proactor only (no public reactor). Its epoll proactor is on par with Join's and with the reactors once saturated; second in post throughput (3.4 to 3.7 M/s) once its handlers are given the task storage; its io_uring file reads are on par with Join's from the drive, 6 to 12% behind from the page cache. Limitations: its io_uring backend is 4% slower than epoll in TCP, takes 4.5 µs for a back-to-back post (1.5 µs on epoll) and maps the most memory after ACE (1540 KiB); its timers fire 33 to 34 µs late at 10 ms (default timer slack), arm and cancel at 7.7 to 8.1 M/s, and under load its 1 ms timer is served late (621 to 644 expiries per second with 128 connections).
- **libuv**: reactor model only, through `uv_poll_t`; same throughput and latency as libev and libevent in these scenarios. Limitations: no cross-thread post of its own; timers in whole milliseconds (no 0.1 ms timer, 56 µs late at 1 ms); `uv_poll_t` costs about 10% more loop CPU per short-lived connection than libev and libevent.
- **libev**: reactor only; same throughput and latency as libevent and libuv in these scenarios; the fastest arm and cancel (86 M/s). Limitations: no cross-thread post of its own; its wait is rounded up to whole milliseconds (a 0.1 ms timer fires after 1.06 ms); under load its 1 ms timer is served late (834 expiries per second with 128 connections).
- **libevent**: reactor only; same throughput and latency as libev and libuv in these scenarios. Limitations: post throughput 2.1 M/s, behind Join and Asio; the same millisecond rounding of its wait as libev.
- **ACE**: reactor model, on par with one connection; a POSIX AIO proactor, measured on files only. Limitations: 14 to 16% behind the other reactors once saturated, with one extra `epoll_ctl` per round trip to re-arm its `EPOLLONESHOT` registrations, the likely cause; the slowest post (8.8 µs back to back, 28.4 µs after 1 ms of quiet, 0.22 M/s), and under load it runs 939 of the 10 000 tasks posted per second; one allocation per timer arm (4.9 M arm and cancel per second, 6% lost to a re-armed timeout); its loop spins whenever a timer is due within a millisecond (97% of a core with a 0.1 ms timer); its proactor reads files 3 to 10 times slower than the others, through glibc's AIO threads, except one read at a time from the drive (13 k/s against 16); 12 MiB allocated with the reactor.

## License

[MIT](LICENSE)
