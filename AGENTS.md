# AGENTS.md

**io-benchmark**: compares C and C++ asynchronous I/O libraries on Linux (ACE, Boost.Asio, Join, libev, libevent, libuv) in two models, reactor (readiness) and proactor (completion): TCP/UDP ping-pong, TCP pump, connection churn, random file reads (proactor only; ACE there for files only), cross-thread post, timers, mixed load (posts and a timer during ping-pong), idle loop (latency and CPU of a quiet loop), plus the CPU, context switches, allocations and memory of each loop. Adapter contract in `README.md`, scenarios in `benchmarks/common/{scenarios,reactor_scenarios,proactor_scenarios}.hpp`, one adapter per library and model (`benchmarks/adapters/<reactor|proactor>/<library>.hpp`), one Google Benchmark binary per model, scenario and library (`bench_<model>_<scenario>_<library>[_<backend>]`, declared by `add_io_benches` in `benchmarks/performance/CMakeLists.txt`). Dependencies are fetched by `cmake/deps.cmake` (Join from `main`); `FETCHCONTENT_SOURCE_DIR_<NAME>` points one to a local checkout. Raw results in `results/runs/` (gitignored), plots in `plots/` (committed), README tables and prose written from them.

## Build and run

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j$(nproc)
./scripts/run_bench.sh
```

Requires liburing >= 2.3. The binaries pin their own threads (`LOOP_CPU`, `BENCH_CPU` and `POSTER_CPU` from the environment, `SQPOLL_CPU` at configure time): never wrap them in `taskset`. The disk scenario reads `IO_BENCH_FILE` (default `/var/tmp/io-benchmark.dat`, 1 GiB, written on its first run).

## Agent files

Skills in `.agents/skills/<name>/SKILL.md`: compile, benchmark, add-library, create-pr; `<scratchpad>` in them is a temporary directory outside the repository. Run `clang-format-19` on changed C++ files.

Changes to `AGENTS.md` and `.agents/` keep them tool-agnostic and short; `CLAUDE.md` and `.claude/` are Claude Code only.

## Definition of done

- **Dev loop**: build, then one short run of each binary concerned under `timeout` (e.g. `timeout 300`; `--benchmark_filter`, `--benchmark_min_time=0.1s`, `--benchmark_repetitions=3`); every adapter answers every configuration, no `error_occurred`, no hang, `allocs` unchanged where the change should not allocate.
- **Closing** (once, when the user says ready to merge): full campaign on a quiet machine (skill `benchmark`); plots regenerated; README (tables, rankings, ratios, notes, conclusion, test machine, Join commit) checked against the new numbers.

Report machine state, pinning, Join commit, repetitions, skipped configurations and the spread `plot.py` prints; never call a noisy or partial run done. A missing tool or wrong version: ask before installing (`sudo` if justified), else give the user the command to run (`! ` prefix in Claude Code), and report the item **not verified**.

## Working agreements

- English for code, comments, commits, PRs, docs and branches.
- Brief answers. Change only what was requested; extras as separate proposals.
- Fairness first: within a model every library runs the same scenario code on the same sockets and buffers; a change that favours one library is a bug. The two models are two contracts, not a ranking.
- Never claim a result the numbers do not support: a gap within the spread is noise; a mechanism is a hypothesis until measured (`perf stat`, `strace -c`).
- The harness is Google Benchmark (`benchmark::State`, counters, `UseRealTime`, repetitions): use its features before writing your own.
- Never measure while a build, a test or another benchmark runs on the machine, including the user's: check first.
- Show one diff at a time; edit only after an explicit yes covering that diff ("ok" after an either/or question is not a choice). Reading, building, measuring and scratchpad work need no approval.
- Never edit the measured libraries from here, Join included: report their defects instead.
- Ask before any state-changing git command and each PR (skill `create-pr`); read-only ones are fine. Never force-push, push to `main` or merge.
- Never edit `build*/`.
