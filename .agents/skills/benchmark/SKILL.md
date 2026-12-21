---
name: benchmark
description: Run the io-benchmark campaign on a quiet machine and refresh the published plots and README. Use to produce or refresh the published numbers.
---

# Run the campaign

## 1. Machine

Native Linux only: under a hypervisor (WSL2 included) pinning and io_uring timing are not representative. Read the state first: `cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor`, `cat /sys/devices/system/cpu/cpufreq/boost` (Intel: `/sys/devices/system/cpu/intel_pstate/no_turbo`), `uptime`, and that no build, test or benchmark runs (`pgrep -fa 'bench_|run_bench|cmake|ninja|make|ctest'`). Expected: governor `performance`, boost off, load average below 1. Note the original values. The disk scenario needs 1 GiB free where `IO_BENCH_FILE` points (default `/var/tmp`), on the drive to measure, not a tmpfs (`df`), and no other I/O on it.

```bash
echo performance | sudo tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor
echo 0 | sudo tee /sys/devices/system/cpu/cpufreq/boost              # AMD / acpi-cpufreq
echo 1 | sudo tee /sys/devices/system/cpu/intel_pstate/no_turbo    # Intel intel_pstate
```

Run them with `sudo` only when justified, else give them to the user to run (`! ` prefix in Claude Code). On `intel_pstate`, `run_bench.sh` reads boost as `unknown` and refuses to run: report it as a script defect, never work around it with `ALLOW_NOISY` for published numbers. Remind the user of the original values at the end.

Pinning: `LOOP_CPU`, `BENCH_CPU` and `POSTER_CPU` from the environment (`LOOP_CPU=<a> BENCH_CPU=<b> POSTER_CPU=<d> ./scripts/run_bench.sh`), `SQPOLL_CPU` at configure time (`cmake -B build -DSQPOLL_CPU=<c>`, kept in the cache), on four distinct physical cores, no SMT siblings (`lscpu -e=CPU,CORE`); the defaults 2, 4, 6 and 7 only fit the README machine.

## 2. Run

```bash
grep FETCHCONTENT_SOURCE_DIR_JOIN build/CMakeCache.txt    # empty for published numbers, unless the user says otherwise
REPETITIONS=5 ./scripts/run_bench.sh
```

The script rebuilds, refuses a wrong governor or boost (`ALLOW_NOISY=1` never for published numbers), waits for the clock to settle, runs every binary `REPETITIONS` times in separate processes into `results/runs/`, then `plots/plot.py` writes the PNGs and prints the spread of each benchmark. `results/runs/` is wiped at start, unless `LIBRARIES` or `SCENARIOS` (space-separated lists) restrict the run: then only those binaries are rerun and their results overwritten, with the same `REPETITIONS` as the campaign they join. Each process gets `BENCH_TIMEOUT` seconds (default 600): a failure or a timeout prints `FAILED`, drops that JSON and makes the script exit non-zero. The scenarios with one operation in flight (ping-pong, churn and mixed with one connection, disk at depth 1, timer delay, idle) write raw latency samples to `results/runs/samples/<repetition>/` (`IO_BENCH_SAMPLES_DIR`), pooled across repetitions for the percentiles; a binary rerun by hand must set it. Extra Google Benchmark flags go through `BENCH_ARGS`.

Record the Join commit and its date: `git -C build/_deps/join-src log -1 --format='%h %cs'` (or the `FETCHCONTENT_SOURCE_DIR_JOIN` checkout).

## 3. Check and report

- The script exited 0 with no `FAILED` line; every binary produced every configuration, no `error_occurred`.
- A spread above about 5% points to a noisy machine: rerun before concluding, name the outliers as the README Conditions row does. A gap smaller than the spread of the two figures is not a result.
- Spinning loops (`cpu_loop` near 1) are read next to their latency, SQPOLL with `cpu_aux`; `cpu_aux` also holds the glibc AIO and ACE timer threads (`ace/posix_aio`) and the mixed poster.

Update the README: test machine table (frequency, CPU idle driver, governor and states, kernel, mitigations, toolchain, liburing, storage of the test file, Join commit, pinning, conditions), then the prose of every Results section and the conclusion. Never keep a sentence the new numbers contradict, and never claim a gain or a mechanism the numbers do not show.
