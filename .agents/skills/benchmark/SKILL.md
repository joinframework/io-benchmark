---
name: benchmark
description: Run the io-benchmark campaign on a quiet machine and refresh the published plots and README. Use to produce or refresh the published numbers.
---

# Run the campaign

## 1. Machine

Native Linux only: under a hypervisor (WSL2 included) pinning and io_uring timing are not representative. Read the state first: `cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor`, `cat /sys/devices/system/cpu/cpufreq/boost` (Intel: `/sys/devices/system/cpu/intel_pstate/no_turbo`), `uptime`, and that no build, test or benchmark runs (`pgrep -fa 'bench_|run_bench|cmake|ninja|make|ctest'`). Expected: governor `performance`, boost off, load average below 1. Note the original values.

```bash
echo performance | sudo tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor
echo 0 | sudo tee /sys/devices/system/cpu/cpufreq/boost              # AMD / acpi-cpufreq
echo 1 | sudo tee /sys/devices/system/cpu/intel_pstate/no_turbo    # Intel intel_pstate
```

Run them with `sudo` only when justified, else give them to the user with the `! ` prefix. Remind the user of the original values at the end.

Pinning: `LOOP_CPU`, `BENCH_CPU` and `SQPOLL_CPU` (configure time) on three distinct physical cores, no SMT siblings (`lscpu -e=CPU,CORE`); the defaults 2, 4 and 6 only fit the README machine.

## 2. Run

```bash
grep FETCHCONTENT_SOURCE_DIR_JOIN build/CMakeCache.txt    # empty for published numbers, unless the user says otherwise
REPETITIONS=5 ./scripts/run_bench.sh
```

The script rebuilds, refuses a wrong governor or boost (`ALLOW_NOISY=1` never for published numbers), waits for the clock to settle, runs every binary `REPETITIONS` times in separate processes into `results/runs/`, then `plots/plot.py` writes the PNGs and prints the spread of each benchmark.

Record the Join commit and its date: `git -C <join source> log -1 --format='%h %cs'`.

## 3. Check and report

- Every binary produced every configuration, no `error_occurred`.
- A spread above about 5% points to a noisy machine: rerun before concluding, name the outliers as the README Conditions row does. A gap smaller than the spread of the two figures is not a result.
- Spinning loops (`cpu_loop` near 1) are read next to their latency, SQPOLL with `cpu_aux`.

Update the README: test machine table (kernel, mitigations, toolchain, liburing, Join commit, pinning, conditions), then the prose of every Results section and the conclusion. Never keep a sentence the new numbers contradict, and never claim a gain or a mechanism the numbers do not show.
