#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
BUILD_DIR="${1:-$PROJECT_DIR/build}"
RESULTS_DIR="$PROJECT_DIR/results"
PLOTS_DIR="$PROJECT_DIR/plots"

# the event loop, the benchmark thread and the background poster are pinned by the benchmarks themselves, on distinct physical cores.
export LOOP_CPU="${LOOP_CPU:-2}"
export BENCH_CPU="${BENCH_CPU:-4}"
export POSTER_CPU="${POSTER_CPU:-7}"

cmake -S "$PROJECT_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
rm -f "$BUILD_DIR"/benchmarks/performance/bench_*
cmake --build "$BUILD_DIR" --parallel $(( $(nproc) > 1 ? $(nproc) - 1 : 1 ))

governor=$(cat /sys/devices/system/cpu/cpu"$LOOP_CPU"/cpufreq/scaling_governor 2>/dev/null || echo unknown)
boost=$(cat /sys/devices/system/cpu/cpufreq/boost 2>/dev/null || echo unknown)
if [ "$governor" != performance ] || [ "$boost" != 0 ]; then
    echo "governor=$governor boost=$boost, expected performance and 0:" >&2
    echo "  echo performance | sudo tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor" >&2
    echo "  echo 0 | sudo tee /sys/devices/system/cpu/cpufreq/boost" >&2
    [ "${ALLOW_NOISY:-0}" = 1 ] || exit 1
fi

if [ -r /sys/devices/system/cpu/cpu"$LOOP_CPU"/cpufreq/scaling_max_freq ]; then
    target=$(( $(cat /sys/devices/system/cpu/cpu"$LOOP_CPU"/cpufreq/scaling_max_freq) * 98 / 100000 ))
    echo ""
    echo "=== Waiting for the CPU to settle (max core >= $target MHz) ==="
    for _ in $(seq 120); do
        mhz=$(awk '/cpu MHz/ { if ($4 > m) m = $4 } END { printf "%d", m }' /proc/cpuinfo)
        [ "$mhz" -ge "$target" ] && break
        sleep 5
    done
    echo "  starting at $mhz MHz"
    [ "$mhz" -ge "$target" ] || [ "${ALLOW_NOISY:-0}" = 1 ] || exit 1
fi

REPETITIONS="${REPETITIONS:-5}"
LIBRARIES="${LIBRARIES:-}"
SCENARIOS="${SCENARIOS:-}"

[ -n "$LIBRARIES$SCENARIOS" ] || rm -rf "$RESULTS_DIR/runs"

echo ""
echo "=== Running benchmarks ($REPETITIONS repetitions, loop on CPU $LOOP_CPU, benchmark thread on CPU $BENCH_CPU, poster on CPU $POSTER_CPU) ==="
failed=0
for rep in $(seq "$REPETITIONS"); do
    export IO_BENCH_SAMPLES_DIR="$RESULTS_DIR/runs/samples/$rep"
    mkdir -p "$IO_BENCH_SAMPLES_DIR"
    for scenario in ${SCENARIOS:-pingpong pump churn disk post timer mixed idle}; do
        for bench in "$BUILD_DIR"/benchmarks/performance/bench_{reactor,proactor}_"$scenario"_*; do
            [ -x "$bench" ] || continue
            name="$(basename "$bench")"
            name="${name#bench_}"
            library="${name#*_*_}"
            [ -z "$LIBRARIES" ] || [[ " $LIBRARIES " == *" ${library%%_*} "* ]] || continue
            echo "  repetition $rep/$REPETITIONS: $name"
            if ! timeout --signal=ABRT "${BENCH_TIMEOUT:-600}" "$bench" \
                --benchmark_format=json \
                --benchmark_out="$RESULTS_DIR/runs/${name}_$rep.json" \
                --benchmark_min_warmup_time=0.2 ${BENCH_ARGS:-} > /dev/null; then
                echo "  FAILED: $name, repetition $rep" >&2
                rm -f "$RESULTS_DIR/runs/${name}_$rep.json"
                failed=$((failed + 1))
            fi
        done
    done
done

echo ""
echo "=== Generating plots ==="
python3 "$PLOTS_DIR/plot.py" "$RESULTS_DIR"/runs/*.json

[ "$failed" -eq 0 ] || { echo "$failed runs failed or timed out" >&2; exit 1; }
