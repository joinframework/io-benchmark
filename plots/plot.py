#!/usr/bin/env python3

import json
import sys
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
import pandas as pd
from matplotlib.colors import to_rgb


MODELS = [
    ("Reactor", "Reactor: readiness, the application performs the I/O"),
    ("Proactor", "Proactor: completion, the library performs the I/O"),
]

LIBRARY_ORDER = [
    "ace/epoll",
    "ace/posix_aio",
    "asio/epoll",
    "asio/io_uring",
    "join/epoll",
    "join/io_uring_default",
    "join/io_uring_hybrid",
    "join/io_uring_sqpoll",
    "libev/epoll",
    "libevent/epoll",
    "libuv/epoll",
]

_PALETTE = [c for c in plt.rcParams["axes.prop_cycle"].by_key()["color"] if c != "#7f7f7f"]
_FAMILY_COLORS = {
    "ace":      "#8c564b",
    "asio":     "#2ca02c",
    "join":     "#1f77b4",
    "libev":    "#ff7f0e",
    "libevent": "#9467bd",
    "libuv":    "#d62728",
}
def _lib_color(name: str, column: list[str]) -> tuple:
    """Family hue, lightened by the rank of the variant among the variants of its family shown in the column."""
    family   = name.split("/")[0]
    families = list(dict.fromkeys(lib.split("/")[0] for lib in LIBRARY_ORDER))
    idx      = families.index(family) if family in families else len(families)
    order    = [lib for lib in LIBRARY_ORDER if lib in column] + sorted(lib for lib in column if lib not in LIBRARY_ORDER)
    variants = [lib for lib in order if lib.split("/")[0] == family]
    rank     = variants.index(name) if name in variants else 0
    r, g, b  = to_rgb(_FAMILY_COLORS.get(family, _PALETTE[idx % len(_PALETTE)]))
    t        = 0.6 * rank / max(len(variants), 1)
    return (r + (1 - r) * t, g + (1 - g) * t, b + (1 - b) * t)


def load_results(paths: list[str]) -> pd.DataFrame:
    """One row per benchmark run: Proactor/PingPong/Tcp/<Adapter>/conns:16/real_time -> model, scenario, variant, arg."""
    rows = []
    for path in paths:
        with open(path) as f:
            data = json.load(f)
        for b in data.get("benchmarks", []):
            if b.get("run_type") != "iteration" or b.get("error_occurred"):
                continue
            parts = b["name"].split("/")
            if len(parts) < 5:
                continue
            rows.append({
                "model":        parts[0],
                "scenario":     parts[1],
                "variant":      parts[2],
                "arg":          int(parts[4].split(":")[1]),
                "library":      b.get("label", parts[3]),
                "adapter":      parts[3],
                "run":          path,
                "items":        b.get("items_per_second", 0.0),
                "bytes":        b.get("bytes_per_second", 0.0),
                "cpu_loop":     b.get("cpu_loop", 0.0),
                "cpu_loop_sys": b.get("cpu_loop_sys", 0.0),
                "cpu_aux":      b.get("cpu_aux", 0.0),
                "ctxsw":        b.get("ctxsw", 0.0),
                "ctxsw_rate":   b.get("ctxsw_rate", 0.0),
                "allocs":       b.get("allocs", 0.0),
                "mem_heap":     b.get("mem_heap", 0.0),
                "mem_rss":      b.get("mem_rss", 0.0),
                "lat_p50":      b.get("lat_p50_ns", 0.0),
                "lat_p99":      b.get("lat_p99_ns", 0.0),
                "lat_p999":     b.get("lat_p999_ns", 0.0),
                "bg_posts":     b.get("bg_posts", 0.0),
                "bg_timers":    b.get("bg_timers", 0.0),
            })
    return pd.DataFrame(rows)


KEYS = ["model", "scenario", "variant", "arg", "library"]


def median_runs(df: pd.DataFrame) -> pd.DataFrame:
    """Keep the median repetition of every case, with the counters measured in that same run."""
    df = df.assign(rate=df["items"].where(df["items"] > 0, df["bytes"]))
    rows = []
    for _, case in df.groupby(KEYS):
        case = case.sort_values("rate")
        rows.append(case.iloc[(len(case) - 1) // 2].copy())
    return pd.DataFrame(rows).reset_index(drop=True)


def pooled_latency(samples_dir: Path, adapters: dict) -> pd.DataFrame:
    """Latency percentiles of every case that dumped its samples, every repetition pooled."""
    pooled = {}
    for path in samples_dir.rglob("*.u32"):
        model, scenario, variant, adapter, arg = path.name.split(".")[0].split("_")
        if adapter in adapters:
            pooled.setdefault((model, scenario, variant, int(arg), adapters[adapter]), []).append(
                np.fromfile(path, dtype=np.uint32))
    rows = []
    for (model, scenario, variant, arg, library), chunks in sorted(pooled.items()):
        samples = np.concatenate(chunks)
        p50, p99, p999 = np.percentile(samples, [50, 99, 99.9])
        rows.append({"model": model, "scenario": scenario, "variant": variant, "arg": arg, "library": library,
                     "samples": len(samples), "lat_p50": p50, "lat_p99": p99, "lat_p999": p999})
        print(f"  Latency samples: {model}/{scenario}/{variant}/{arg}/{library}: {len(samples)} from {len(chunks)} repetitions")
    return pd.DataFrame(rows)


def report_spread(df: pd.DataFrame) -> None:
    """Print the coefficient of variation of the rate across repetitions: the noise floor of every case."""
    df = df.assign(rate=df["items"].where(df["items"] > 0, df["bytes"]))
    stats = df.groupby(KEYS)["rate"].agg(["mean", "std", "count"])
    stats = stats[(stats["count"] > 1) & (stats["mean"] > 0)]
    if stats.empty:
        return
    cv = (stats["std"] / stats["mean"] * 100).sort_values(ascending=False)
    print(f"  Spread across repetitions: cv < 2% for {(cv < 2).sum()} of {len(cv)} cases, < 5% for {(cv < 5).sum()}")
    for key, value in cv[cv >= 5].items():
        print(f"    {'/'.join(map(str, key))}: {value:.1f}%")


def _style_ax(ax: plt.Axes) -> None:
    ax.grid(axis="x", alpha=0.3, linestyle="--")
    ax.set_axisbelow(True)
    ax.spines["top"].set_visible(False)
    ax.spines["right"].set_visible(False)


def _ordered(series: pd.Series) -> pd.Series:
    order = [lib for lib in LIBRARY_ORDER if lib in series.index] + \
            sorted(lib for lib in series.index if lib not in LIBRARY_ORDER)
    return series.reindex(order[::-1])


def _barh_ax(ax: plt.Axes, values: pd.Series, title: str, xlabel: str, fmt: str, xmax: float,
             xmin: float = 0) -> None:
    _style_ax(ax)
    ax.set_title(title, fontsize=10, fontweight="bold", loc="left", pad=6)
    ax.set_xlabel(xlabel, fontsize=9)
    ax.set_xlim(xmin, xmax)
    if values.empty:
        ax.set_yticks([])
        ax.text(0.5, 0.5, "no data", transform=ax.transAxes, ha="center", va="center", color="grey")
        return
    values = _ordered(values)
    libs   = values.index.tolist()
    ax.barh(libs, values.tolist(), color=[_lib_color(lib, libs) for lib in libs],
            alpha=0.87, height=0.65, edgecolor="white")
    for y, v in enumerate(values):
        ax.annotate(fmt.format(v), xy=(v, y), xytext=(4, 0), textcoords="offset points",
                    va="center", fontsize=8)


def _figure (rows: list, suptitle: str, out: Path, columns: list = MODELS) -> None:
    """One row per case, one column per model (or per given column), each column on its own x scale."""
    if not rows:
        return
    n_libs = max((len(values) for row in rows for values in row[3].values()), default=1)
    row_h  = max(2.6, n_libs * 0.32 + 1.0)
    fig, axes = plt.subplots(len(rows), len(columns), figsize=(16, row_h * len(rows)), squeeze=False)
    fig.suptitle(suptitle, fontsize=14, fontweight="bold")
    for c, (model, header) in enumerate(columns):
        axes[0][c].annotate(header, xy=(0.5, 1.0), xycoords="axes fraction", xytext=(0, 26),
                            textcoords="offset points", ha="center", fontsize=12, fontweight="bold",
                            color="#444444")
    for r, (title, xlabel, fmt, values) in enumerate(rows):
        for c, (model, _) in enumerate(columns):
            column = values.get(model, pd.Series(dtype=float))
            peak = column.max () if not column.empty else 0
            low  = column.min () if not column.empty else 0
            xmax = max(peak * 1.25, 1)
            xmin = min(low * 1.25, 0)
            _barh_ax(axes[r][c], column, title, xlabel, fmt, xmax, xmin)
    fig.tight_layout(rect=[0, 0, 1, 0.97])
    fig.savefig(out, dpi=130, bbox_inches="tight")
    print(f"  Saved: {out}")
    plt.close(fig)


def _per_model(df: pd.DataFrame, scenario: str, variant: str, arg: int, column) -> dict:
    """Values of a case for each model, indexed by library."""
    out = {}
    for model, _ in MODELS:
        case = df[(df["model"] == model) & (df["scenario"] == scenario) & (df["variant"] == variant) &
                  (df["arg"] == arg)].set_index("library")
        out[model] = column(case) if not case.empty else pd.Series(dtype=float)
    return out


def plot_pingpong(df: pd.DataFrame, output_dir: Path) -> None:
    sub = df[df["scenario"] == "PingPong"]
    rows = []
    for variant in ["Tcp", "Udp"]:
        for conns in sorted(sub[sub["variant"] == variant]["arg"].unique()):
            label = "connection" if conns == 1 else "connections"
            column = lambda c: c["items"] / 1e3
            rows.append((f"{variant.upper()}, {conns} {label}", "Round trips (k/s, higher is better)", "{:.0f}",
                         _per_model(sub, "PingPong", variant, conns, column)))
    _figure(rows, "I/O Benchmark: Ping-pong (64 B)", output_dir / "performance_pingpong.png")


def plot_latency(df: pd.DataFrame, output_dir: Path) -> None:
    sub = df[(df["scenario"] == "PingPong") & (df["lat_p50"] > 0)]
    rows = []
    for variant in ["Tcp", "Udp"]:
        for column, label in [("lat_p50", "p50"), ("lat_p99", "p99"), ("lat_p999", "p99.9")]:
            rows.append((f"{variant.upper()}, 1 connection: {label}", "Round trip (µs, lower is better)", "{:.1f}",
                         _per_model(sub, "PingPong", variant, 1, lambda c, col=column: c[col] / 1e3)))
    _figure(rows, "I/O Benchmark: Ping-pong latency (64 B)", output_dir / "latency_pingpong.png")


def plot_pump(df: pd.DataFrame, output_dir: Path) -> None:
    sub = df[df["scenario"] == "Pump"]
    rows = []
    for chunk in sorted(sub["arg"].unique()):
        column = lambda c: c["bytes"] / 2**30
        rows.append((f"TCP, {chunk // 1024} KiB writes", "Throughput (GiB/s, higher is better)", "{:.2f}",
                     _per_model(sub, "Pump", "Tcp", chunk, column)))
    _figure(rows, "I/O Benchmark: Pump", output_dir / "performance_pump.png")


DISK_COLUMNS = [
    ("Cached", "Page cache: the cost of the library"),
    ("Direct", "O_DIRECT: the device (NVMe)"),
]


def plot_disk(df: pd.DataFrame, latency: pd.DataFrame, output_dir: Path) -> None:
    disk = df[(df["model"] == "Proactor") & (df["scenario"] == "Disk")]
    if disk.empty:
        return

    def per_variant(frame: pd.DataFrame, depth: int, column) -> dict:
        out = {}
        for variant, _ in DISK_COLUMNS:
            case = frame[(frame["model"] == "Proactor") & (frame["scenario"] == "Disk") & (frame["variant"] == variant) &
                         (frame["arg"] == depth)].set_index("library")
            out[variant] = column(case) if not case.empty else pd.Series(dtype=float)
        return out

    depths = sorted(disk["arg"].unique())
    rows = []
    for depth in depths:
        rows.append((f"Random 4 KiB reads, {depth} in flight", "Reads (k/s, higher is better)", "{:.0f}",
                     per_variant(df, depth, lambda c: c["items"] / 1e3)))
    for column, pct in [("lat_p50", "p50"), ("lat_p99", "p99")]:
        rows.append((f"Read latency, {depths[0]} in flight: {pct}", "Latency (µs, lower is better)", "{:.1f}",
                     per_variant(latency, depths[0], lambda c, col=column: c[col] / 1e3)))
    rows.append((f"CPU of the loop and its helper threads per read, {depths[-1]} in flight",
                 "CPU (µs per read, lower is better)", "{:.2f}",
                 per_variant(df, depths[-1], lambda c: (c["cpu_loop"] + c["cpu_aux"]) / c["items"].where(c["items"] > 0) * 1e6)))
    rows.append((f"Heap allocations per read, {depths[-1]} in flight", "Allocations (lower is better)", "{:.2f}",
                 per_variant(df, depths[-1], lambda c: c["allocs"])))
    _figure(rows, "I/O Benchmark: Disk (proactor)", output_dir / "disk.png", DISK_COLUMNS)


def plot_post(df: pd.DataFrame, output_dir: Path) -> None:
    sub = df[df["scenario"] == "Post"]
    rows = []
    for burst in sorted(sub["arg"].unique()):
        if burst == 1:
            column = lambda c: 1e6 / c["items"]
            rows.append(("Burst of 1: post and wait", "Round trip (µs, lower is better)", "{:.2f}",
                         _per_model(sub, "Post", "Burst", burst, column)))
        else:
            column = lambda c: c["items"] / 1e6
            rows.append((f"Burst of {burst}", "Tasks (M/s, higher is better)", "{:.1f}",
                         _per_model(sub, "Post", "Burst", burst, column)))
    _figure(rows, "I/O Benchmark: Cross-thread post", output_dir / "performance_post.png")


def plot_mixed(df: pd.DataFrame, latency: pd.DataFrame, output_dir: Path) -> None:
    mixed = df[(df["scenario"] == "Mixed") & (df["variant"] == "Tcp")]
    if mixed.empty:
        return
    load = "10k posts/s and a 1 ms timer on the same loop"
    args = sorted(mixed["arg"].unique())
    rows = []
    for conns in args:
        label = "connection" if conns == 1 else "connections"
        rows.append((f"TCP ping-pong, {conns} {label}, with {load}", "Round trips (k/s, higher is better)", "{:.0f}",
                     _per_model(df, "Mixed", "Tcp", conns, lambda c: c["items"] / 1e3)))
        plain = _per_model(df, "PingPong", "Tcp", conns, lambda c: c["items"])
        busy = _per_model(df, "Mixed", "Tcp", conns, lambda c: c["items"])
        rows.append((f"Throughput with the background load, {conns} {label}, against the plain ping-pong",
                     "% of the plain ping-pong (100 = no effect, higher is better)", "{:.0f}",
                     {m: (busy[m] / plain[m] * 100).dropna() for m in busy}))
    for column, pct in [("lat_p50", "p50"), ("lat_p99", "p99")]:
        rows.append((f"Round trip with {load}, 1 connection: {pct}", "Round trip (µs, lower is better)", "{:.1f}",
                     _per_model(latency, "Mixed", "Tcp", 1, lambda c, col=column: c[col] / 1e3)))
        plain = _per_model(latency, "PingPong", "Tcp", 1, lambda c, col=column: c[col] / 1e3)
        busy = _per_model(latency, "Mixed", "Tcp", 1, lambda c, col=column: c[col] / 1e3)
        rows.append((f"Round trip with the background load, 1 connection: {pct}, against the plain ping-pong",
                     "% of the plain ping-pong (100 = no effect, lower is better)", "{:.0f}",
                     {m: (busy[m] / plain[m] * 100).dropna() for m in busy}))
    for conns in args:
        label = "connection" if conns == 1 else "connections"
        rows.append((f"CPU of the loop and its helper threads with {load}, {conns} {label}",
                     "CPU (% of one core, lower is better)", "{:.0f}",
                     _per_model(df, "Mixed", "Tcp", conns, lambda c: (c["cpu_loop"] + c["cpu_aux"]) * 100)))
    rows.append((f"Background posts run, {args[-1]} connections", "Posts per second (10 000 requested)", "{:.0f}",
                 _per_model(df, "Mixed", "Tcp", args[-1], lambda c: c["bg_posts"])))
    rows.append((f"Background timer expiries, {args[-1]} connections", "Expiries per second (1 000 at most)", "{:.0f}",
                 _per_model(df, "Mixed", "Tcp", args[-1], lambda c: c["bg_timers"])))
    _figure(rows, "I/O Benchmark: Mixed load", output_dir / "mixed.png")


def plot_idle(runs: pd.DataFrame, latency: pd.DataFrame, output_dir: Path) -> None:
    cpu = runs[runs["scenario"] == "Idle"].groupby(KEYS)[["cpu_loop", "cpu_aux", "ctxsw_rate"]].median().reset_index()
    total = lambda c: (c["cpu_loop"] + c["cpu_aux"]) * 100
    rows = []
    for variant, label in [("PingPong", "TCP ping-pong"), ("Post", "Post and wait")]:
        for gap in sorted(cpu[cpu["variant"] == variant]["arg"].unique()):
            for column, pct in [("lat_p50", "p50"), ("lat_p99", "p99")]:
                rows.append((f"{label}, {gap / 1000:g} ms after the last reply: {pct}", "Round trip (µs, lower is better)",
                             "{:.1f}", _per_model(latency, "Idle", variant, gap, lambda c, col=column: c[col] / 1e3)))
    for gap in sorted(cpu[cpu["variant"] == "PingPong"]["arg"].unique()):
        rows.append((f"CPU of the loop and its helper threads, TCP ping-pong, {gap / 1000:g} ms after the last reply",
                     "CPU (% of one core, lower is better)", "{:.0f}", _per_model(cpu, "Idle", "PingPong", gap, total)))
    for window in sorted(cpu[cpu["variant"] == "Loop"]["arg"].unique()):
        rows.append(("CPU of the loop and its helper threads, no activity", "CPU (% of one core, lower is better)",
                     "{:.0f}", _per_model(cpu, "Idle", "Loop", window, total)))
        rows.append(("Loop wakeups, no activity", "Context switches per second (lower is better)",
                     "{:.0f}", _per_model(cpu, "Idle", "Loop", window, lambda c: c["ctxsw_rate"])))
    _figure(rows, "I/O Benchmark: Idle loop", output_dir / "idle.png")


def plot_churn(df: pd.DataFrame, latency: pd.DataFrame, output_dir: Path) -> None:
    rows = []
    churn = df[(df["scenario"] == "Churn") & (df["variant"] == "Tcp")]
    args = sorted(churn["arg"].unique())
    for conns in args:
        rows.append((f"Short-lived TCP connections, {conns} in flight: accept, echo, close",
                     "Connections (k/s, higher is better)", "{:.1f}",
                     _per_model(df, "Churn", "Tcp", conns, lambda c: c["items"] / 1e3)))
    if args:
        for column, pct in [("lat_p50", "p50"), ("lat_p99", "p99")]:
            rows.append((f"Connection lifetime seen by the client, one in flight: {pct}", "Latency (µs, lower is better)",
                         "{:.1f}", _per_model(latency, "Churn", "Tcp", args[0], lambda c, col=column: c[col] / 1e3)))
    for conns in args:
        rows.append((f"CPU of the loop and its helper threads per connection, {conns} in flight",
                     "CPU (µs per connection, lower is better)", "{:.1f}",
                     _per_model(df, "Churn", "Tcp", conns,
                                lambda c: (c["cpu_loop"] + c["cpu_aux"]) / c["items"].where(c["items"] > 0) * 1e6)))
    if args:
        rows.append((f"Heap allocations per connection, {args[-1]} in flight", "Allocations (lower is better)", "{:.2f}",
                     _per_model(df, "Churn", "Tcp", args[-1], lambda c: c["allocs"])))
    _figure(rows, "I/O Benchmark: Connection churn", output_dir / "churn.png")


def plot_timers(df: pd.DataFrame, latency: pd.DataFrame, output_dir: Path) -> None:
    rows = []
    delays = latency[(latency["scenario"] == "Timer") & (latency["variant"] == "Delay")]
    for delay in sorted(delays["arg"].unique()):
        for column, pct in [("lat_p50", "p50"), ("lat_p99", "p99")]:
            rows.append((f"Lateness of a {delay / 1000:g} ms timer on a quiet loop: {pct}", "Lateness (µs, lower is better)",
                         "{:.1f}", _per_model(latency, "Timer", "Delay", delay,
                                              lambda c, col=column, d=delay: c[col] / 1e3 - d)))
    for delay in sorted(df[(df["scenario"] == "Timer") & (df["variant"] == "Delay")]["arg"].unique()):
        rows.append((f"CPU of the loop and its helper threads while a {delay / 1000:g} ms timer runs",
                     "CPU (% of one core, lower is better)", "{:.0f}",
                     _per_model(df, "Timer", "Delay", delay, lambda c: (c["cpu_loop"] + c["cpu_aux"]) * 100)))
    timers = df[df["scenario"] == "Timer"]
    for count in sorted(timers[timers["variant"] == "Cancel"]["arg"].unique()):
        rows.append((f"Arm then cancel, {count} timers per round", "Pairs (M/s, higher is better)", "{:.1f}",
                     _per_model(df, "Timer", "Cancel", count, lambda c: c["items"] / 1e6)))
        rows.append((f"Heap allocations per arm and cancel", "Allocations (lower is better)", "{:.2f}",
                     _per_model(df, "Timer", "Cancel", count, lambda c: c["allocs"])))
    for conns in sorted(timers[timers["variant"] == "Rearm"]["arg"].unique()):
        rows.append((f"TCP ping-pong, {conns} connections, idle timeout re-armed by every message",
                     "Round trips (k/s, higher is better)", "{:.0f}",
                     _per_model(df, "Timer", "Rearm", conns, lambda c: c["items"] / 1e3)))
        plain = _per_model(df, "PingPong", "Tcp", conns, lambda c: c["items"])
        rearm = _per_model(df, "Timer", "Rearm", conns, lambda c: c["items"])
        rows.append((f"Throughput with the re-arm, against the plain TCP ping-pong",
                     "% of the plain ping-pong (100 = no effect, higher is better)", "{:.1f}",
                     {m: (rearm[m] / plain[m] * 100).dropna() for m in rearm}))
    _figure(rows, "I/O Benchmark: Timers", output_dir / "timers.png")


def plot_resources(df: pd.DataFrame, output_dir: Path) -> None:
    rows = []
    rows.append(("CPU of the loop and its helper threads (post, burst of 1)", "CPU (% of one core, lower is better)",
                 "{:.0f}", _per_model(df, "Post", "Burst", 1, lambda c: (c["cpu_loop"] + c["cpu_aux"]) * 100)))

    tcp = df[(df["scenario"] == "PingPong") & (df["variant"] == "Tcp")]
    if not tcp.empty:
        args = sorted(tcp["arg"].unique())
        mid = args[len(args) // 2]
        rows.append((f"Kernel share of the loop CPU (TCP ping-pong, {mid} connections)", "Kernel time (% of loop CPU)",
                     "{:.0f}", _per_model(df, "PingPong", "Tcp", mid, lambda c: (
                         c["cpu_loop_sys"] / c["cpu_loop"].where(c["cpu_loop"] > 0)).fillna(0) * 100)))
        rows.append((f"Heap allocations per round trip (TCP ping-pong, {mid} connections)",
                     "Allocations (lower is better)", "{:.2f}",
                     _per_model(df, "PingPong", "Tcp", mid, lambda c: c["allocs"])))
        if len(args) > 1:
            low = _per_model(df, "PingPong", "Tcp", args[0], lambda c: c["mem_heap"])
            high = _per_model(df, "PingPong", "Tcp", args[-1], lambda c: c["mem_heap"])
            # one server socket per connection is handed to the library.
            per_socket = {m: ((high[m] - low[m]) / (args[-1] - args[0])).clip(lower=0).dropna () for m in low}
            rows.append(("Heap per socket (TCP ping-pong)", "Bytes (lower is better)", "{:.0f}", per_socket))
            rows.append(("Resident memory mapped by the loop, one connection (rings, stacks)",
                         "RSS growth (KiB, lower is better)", "{:.0f}",
                         _per_model(df, "PingPong", "Tcp", args[0], lambda c: c["mem_rss"] / 1024)))

    _figure(rows, "I/O Benchmark: Resources", output_dir / "resources.png")


def main() -> None:
    if len(sys.argv) < 2:
        sys.exit(1)

    output_dir = Path(__file__).parent
    print(f"Generating plots in: {output_dir}")

    df = load_results(sys.argv[1:])
    if df.empty:
        print("No results.")
        return
    report_spread(df)
    adapters = dict(zip(df["adapter"], df["library"]))
    runs = df
    df = median_runs(df)
    latency = pooled_latency(Path(sys.argv[1]).parent / "samples", adapters)
    if latency.empty:
        latency = df

    plot_pingpong(df, output_dir)
    plot_latency(latency, output_dir)
    plot_pump(df, output_dir)
    plot_churn(df, latency, output_dir)
    plot_disk(df, latency, output_dir)
    plot_post(df, output_dir)
    plot_timers(df, latency, output_dir)
    plot_mixed(df, latency, output_dir)
    plot_idle(runs, latency, output_dir)
    plot_resources(df, output_dir)

    print("Done.")


if __name__ == "__main__":
    main()
