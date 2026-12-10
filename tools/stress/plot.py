#!/usr/bin/env python3
"""Render the session capacity and throughput charts from recorded stress runs."""

import argparse
from collections import Counter, defaultdict
import csv
from dataclasses import dataclass
import json
import math
from pathlib import Path
import statistics
import sys


REPORT_DIR = Path(__file__).resolve().parents[2] / "docs" / "report" / "stress"
MIB = 1024**2
COLORS = ("#155e75", "#a13f1c")
STYLE = {"svg.hashsalt": "proxysocks5-stress", "svg.fonttype": "none",
         "font.family": "DejaVu Sans"}
VARIANTS = ("A-idle", "A-active")
BULK = ("bulk-down", "bulk-up")
TITLES = {"A-idle": "A-idle: sesiones casi inactivas (64 B cada 10 s)",
          "A-active": "A-active: sesiones activas (1 KiB cada 62,5 ms)"}


@dataclass(frozen=True)
class Point:
    x: int
    median: float
    lo: float
    hi: float


def load_runs(dirs: list[Path], include_invalid: bool = False) -> tuple[list[dict], list[dict]]:
    """Read valid CSV rows and their corresponding environment snapshots.

    include_invalid keeps every row of development runs, re-marked valid, so a host that is
    itself the bottleneck still gets a chart; reference-platform runs refuse it.
    """
    rows, envs = [], []
    platform = None
    for directory in sorted(map(Path, dirs)):
        label = str(directory)
        try:
            env = json.loads((directory / "env.json").read_text(encoding="utf-8"))
            host_os = env["host"]["os"].lower()
            proxy = env.get("proxy", {})
            if not isinstance(proxy, dict) or any(
                not isinstance(proxy.get(key, {}), dict) for key in ("settings", "rlimit_nofile")
            ):
                raise ValueError("invalid proxy metadata in env.json")
            if not isinstance(env.get("topology", {}), (dict, str)):
                raise ValueError("invalid topology in env.json")
            arch = env["host"].get("arch", "x86_64")
            reference = host_os == "linux" and arch in ("x86_64", "amd64")
            current = "reference" if reference and not env.get("development") else "development"
            if platform is None:
                platform = current
            elif current != platform:
                raise ValueError(f"{current} run mixed with {platform} run {envs[0]['_run']}")
            with (directory / "summary.csv").open(encoding="utf-8", newline="") as file:
                reader = csv.DictReader(file)
                required = {"valid", "test", "variant", "workload", "sessions_target", "proxied"}
                if not required.issubset(reader.fieldnames or ()):
                    raise ValueError("summary.csv is missing required columns")
                if include_invalid and current != "development":
                    raise ValueError("--include-invalid is only for development runs")
                run_rows = [dict(row, _run=label, _valid=row["valid"], **({"valid": "true"} if include_invalid else {}))
                            for row in reader if include_invalid or row["valid"] == "true"]
            if not run_rows:
                raise ValueError("no valid rows")
        except (OSError, ValueError, KeyError, TypeError, AttributeError, csv.Error) as exc:
            raise ValueError(f"{label}: {exc}") from exc
        rows.extend(run_rows)
        envs.append(dict(env, _run=label))
    return rows, envs


def _metric(row, name):
    value = row.get(name)
    if value in ("", None):
        return None
    try:
        number = float(value)
        if not math.isfinite(number) or number < 0:
            raise ValueError
        return number
    except (TypeError, ValueError) as exc:
        raise ValueError(f"{row.get('_run', 'run')}: invalid {name} ({value!r})") from exc


def _sessions(row):
    value = _metric(row, "sessions_target")
    if value is None or value <= 0 or not value.is_integer():
        raise ValueError(f"{row.get('_run', 'run')}: invalid sessions_target")
    return int(value)


def aggregate(rows, key: tuple[str, ...], metric: str) -> list[Point]:
    """Aggregate repetitions within each key, returning points sorted by target."""
    groups = defaultdict(list)
    for row in rows:
        if row.get("valid") != "true":
            continue
        value = _metric(row, metric)
        if value is not None:
            groups[(_sessions(row), tuple(row[k] for k in key))].append(value)
    return [
        Point(x, statistics.median(values), min(values), max(values))
        for (x, _), values in sorted(groups.items())
    ]


def _series(rows, metric):
    return aggregate(rows, ("sessions_target",), metric)


def _capacity_rows(rows):
    groups = {variant: [] for variant in VARIANTS}
    confirmations = {variant: [] for variant in VARIANTS}
    for row in rows:
        if row["proxied"] != "true" or row["workload"] != "hold" or row["test"] != "A2":
            continue
        variant = row["variant"]
        confirmation = variant.endswith("-confirm")
        if confirmation:
            variant = variant.removesuffix("-confirm")
        if variant in ("idle", "active"):
            variant = f"A-{variant}"
        if variant not in groups:
            continue
        if confirmation:
            confirmations[variant].append(row)
            continue
        established = _metric(row, "sessions_established")
        if established is None:
            established = _metric(row, "sessions_established_min")
        if established is None:
            raise ValueError(f"{row['_run']}: missing sessions_established")
        scheduled = _metric(row, "sessions_scheduled")
        if scheduled is None:
            scheduled = _metric(row, "opens_attempted")
        if scheduled is None:
            scheduled = _sessions(row)
        fails = sum(_metric(row, key) or 0 for key in row if key.startswith("fail_"))
        rejected = _metric(row, "rejected_by_cap") or 0
        closed = _metric(row, "closed_unexpected") or 0
        echo = _metric(row, "echo_us_p99")
        if echo is None:
            echo = _metric(row, "latency_us_p99")
        groups[variant].append(dict(
            row, sessions_established=established, failed=max(scheduled - established, fails + rejected) + closed,
            echo_us_p99=echo,
        ))
    return groups, confirmations


def _maximum(rows):
    grouped = defaultdict(list)
    for row in rows:
        grouped[_sessions(row)].append(row)
    highest = None
    for x, group in sorted(grouped.items()):
        failed = [row for row in group if row.get("pass") == "false"]
        if failed and len(failed) * 2 >= len(group):
            notes = Counter(row.get("notes") or "cause unavailable" for row in failed)
            return highest, x, notes.most_common(1)[0][0]
        if any(row.get("pass") == "true" for row in group):
            highest = x
    return highest, None, ""


def _thresholds(rows):
    """Use recorded thresholds when available. Legacy runs use the spec defaults."""
    limits = set()
    for label in sorted({row["_run"] for row in rows}):
        path = Path(label) / "params.json"
        if not path.exists():
            limits.add((1000, 100))
            continue
        try:
            params = json.loads(path.read_text(encoding="utf-8"))
            nested = params.get("thresholds", {})
            hand = float(params.get("handshake_p99_ms", nested.get("handshake_p99_ms", 1000)))
            echo = float(params.get("echo_p99_ms", nested.get("echo_p99_ms", 100)))
            if not all(math.isfinite(v) and v > 0 for v in (hand, echo)):
                raise ValueError("P5 and P6 must be positive and finite")
        except (OSError, TypeError, ValueError, AttributeError) as exc:
            raise ValueError(f"{label}: invalid params.json: {exc}") from exc
        limits.add((hand, echo))
    if len(limits) > 1:
        raise ValueError(f"{_run_labels(rows)}: mixed P5/P6 thresholds")
    return next(iter(limits), (1000, 100))


def _run_labels(rows):
    return ", ".join(sorted({row["_run"] for row in rows}))


def _caption(envs, rows):
    labels = {row["_run"] for row in rows}
    captions = set()
    for env in envs:
        if env["_run"] not in labels:
            continue
        host = env["host"]
        proxy = env.get("proxy", {})
        settings = proxy.get("settings", {})
        limits = proxy.get("rlimit_nofile", {})
        topology = env.get("topology", {})
        if isinstance(topology, dict):
            topology = "/".join(str(topology[key]) for key in ("kind", "link") if topology.get(key))
        maximum = settings.get("max_clients", settings.get("max-clients", "unavailable"))
        captions.add(f"{host.get('cpu_model', 'CPU unavailable')} · kernel {host.get('kernel', 'unavailable')}"
                     f" · RLIMIT_NOFILE {limits.get('soft', '?')}/{limits.get('hard', '?')}"
                     f" · max-clients {maximum} · {topology or 'topology unavailable'}")
    text = "\n".join(sorted(captions))
    invalid = sum(1 for row in rows if row.get("_valid") == "false")
    if invalid:
        text += f"\nCorrida de desarrollo: incluye {invalid} {'punto marcado inválido' if invalid == 1 else 'puntos marcados inválidos'} (la máquina fue el cuello de botella)"
    return text


def _plot(ax, points, label, color, *, scale=1, style="-", positive=False):
    if positive:
        points = [point for point in points if point.median > 0]
    if not points:
        return
    medians = [p.median / scale for p in points]
    lo = [(p.median - p.lo) / scale if not positive or p.lo > 0 else 0 for p in points]
    hi = [(p.hi - p.median) / scale for p in points]
    ax.errorbar([p.x for p in points], medians, yerr=[lo, hi], label=label,
                color=color, linestyle=style, marker="o", markersize=3, capsize=3)


def _legend(ax, twin=None, *, loc="best"):
    handles, labels = ax.get_legend_handles_labels()
    if twin is not None:
        other_handles, other_labels = twin.get_legend_handles_labels()
        handles += other_handles
        labels += other_labels
    if handles:
        (ax if twin is None else twin).legend(handles, labels, loc=loc, fontsize=8, framealpha=1)


def _draw_caption(fig, cell, text):
    axis = fig.add_subplot(cell)
    axis.axis("off")
    axis.text(0, 0.5, text, va="center", fontsize=8)


def _save(fig, out, stem):
    fig.savefig(out / f"{stem}.svg", metadata={"Date": None})
    fig.savefig(out / f"{stem}.png", dpi=170)


def chart_max_sessions(points_idle, points_active, env, out: Path) -> None:
    """Plot capacity, latency thresholds and the first failed step per variant."""
    from matplotlib import rc_context
    from matplotlib.figure import Figure

    caption, (p5, p6), confirmations = env
    groups = zip(VARIANTS, (points_idle, points_active))
    with rc_context(STYLE):
        fig = Figure(figsize=(11, 7.7), layout="constrained")
        fig.suptitle("Máximo de sesiones SOCKS5 simultáneas")
        layout = fig.add_gridspec(3, 1, height_ratios=[1, 1, 0.1])
        for i, (variant, rows) in enumerate(groups):
            ax = fig.add_subplot(layout[i])
            right = ax.twinx()
            right.set_yscale("log")
            _plot(ax, _series(rows, "sessions_established"), "Establecidas", COLORS[0])
            _plot(ax, _series(rows, "failed"), "Fallidas", COLORS[1])
            _plot(right, _series(rows, "handshake_us_p99"), "Negociación p99", "#633d83",
                  scale=1000, style=":", positive=True)
            _plot(right, _series(rows, "echo_us_p99"), "Eco p99", "#387432",
                  scale=1000, style=":", positive=True)
            right.axhline(p5, color="#633d83", linestyle="--", alpha=0.6, label=f"P5 {p5:g} ms")
            right.axhline(p6, color="#387432", linestyle="--", alpha=0.6, label=f"P6 {p6:g} ms")
            for x, reason in ((500, "mínimo del enunciado"), (1000, "objetivo del equipo")):
                ax.axvline(x, color="#64748b", linestyle=":", linewidth=1, label=f"{x:,} {reason}")
            maximum, failed_at, cause = _maximum(rows)
            if maximum is not None:
                checks = [row for row in confirmations[variant] if _sessions(row) == maximum]
                confirmed = checks and all(row.get("pass") == "true" for row in checks)
                if confirmed and failed_at is not None:
                    label = f"Máximo medido {maximum:,}"
                else:
                    label = f"Mayor punto aprobado {maximum:,} (sin confirmar)"
                ax.axvline(maximum, color="#172554", linestyle="-.", linewidth=1.5, label=label)
            if failed_at is not None:
                x = maximum if maximum is not None else failed_at
                fraction = (x - ax.get_xlim()[0]) / (ax.get_xlim()[1] - ax.get_xlim()[0])
                offset = -8 if fraction > 0.5 else 8
                ax.annotate(f"Primera falla en {failed_at:,}\n{cause}", (x, 0.98),
                            xycoords=("data", "axes fraction"), xytext=(offset, 0),
                            textcoords="offset points", ha="right" if offset < 0 else "left",
                            va="top", fontsize=9)
            ax.set(title=TITLES[variant], xlabel="Sesiones simultáneas objetivo", ylabel="Sesiones")
            right.set_ylabel("Latencia (ms)")
            ax.grid(axis="y", alpha=0.2)
            _legend(ax, right, loc="center left")
        _draw_caption(fig, layout[-1], caption)
        _save(fig, out, "max-sessions")


def chart_throughput(down, up, ref_down, ref_up, fairness, env, out: Path) -> None:
    """Plot aggregate goodput, per-session distribution and fairness."""
    from matplotlib import rc_context
    from matplotlib.figure import Figure

    with rc_context(STYLE):
        fig = Figure(figsize=(11, 7.5), layout="constrained")
        fig.suptitle("Goodput y equidad SOCKS5 según la concurrencia")
        layout = fig.add_gridspec(3, 1, height_ratios=[1, 1, 0.1])
        upper = fig.add_subplot(layout[0])
        lower = fig.add_subplot(layout[1], sharex=upper)
        jain = lower.twinx()
        for name, color, measured, reference in zip(BULK, COLORS, (down, up), (ref_down, ref_up)):
            _plot(upper, measured, name, color, scale=MIB)
            _plot(upper, reference, f"{name} referencia directa", color, scale=MIB, style="--")
            if name not in fairness:
                continue
            distribution = fairness[name]
            p10 = {point.x: point.median / MIB for point in distribution["per_session_bps_p10"]}
            p90 = {point.x: point.median / MIB for point in distribution["per_session_bps_p90"]}
            band = sorted(x for x in p10.keys() & p90.keys() if p10[x] <= p90[x])
            lower.fill_between(band, [p10[x] for x in band], [p90[x] for x in band],
                               alpha=0.16, color=color, label=f"{name} p10–p90")
            _plot(lower, distribution["per_session_bps_p50"], f"{name} p50", color, scale=MIB)
            _plot(jain, distribution["jain_index"], f"{name} Jain", color, style=":")
        upper.set(xscale="log", ylabel="Goodput total (MiB/s)")
        has_zero = any(point.lo == 0 for distribution in fairness.values()
                       for metric, points in distribution.items() if metric != "jain_index"
                       for point in points)
        if has_zero:
            lower.set_yscale("symlog", linthresh=1 / MIB)
            lower.set_ylim(bottom=0)
        else:
            lower.set_yscale("log")
        lower.set(xscale="log", xlabel="Sesiones simultáneas N",
                  ylabel="Goodput por sesión (MiB/s)")
        jain.set(ylabel="Índice de equidad de Jain", ylim=(0, 1.05))
        for axis in (upper, lower):
            axis.grid(alpha=0.2)
        _legend(upper)
        _legend(lower, jain)
        _draw_caption(fig, layout[-1], env)
        _save(fig, out, "throughput")


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run_dirs", nargs="+", type=Path, metavar="run-dir")
    parser.add_argument("--include-invalid", action="store_true",
                        help="development runs only: also plot points marked invalid")
    args = parser.parse_args(argv)
    try:
        rows, env = load_runs(args.run_dirs, args.include_invalid)
        for item in env:
            belonging = [row for row in rows if row["_run"] == item["_run"]]
            capacity_for_run, confirmations_for_run = _capacity_rows(belonging)
            if not any(capacity_for_run.values()) and not any(confirmations_for_run.values()) and not any(
                row["workload"] in BULK and row["proxied"] in ("true", "false")
                and _metric(row, "goodput_bps") is not None for row in belonging
            ):
                raise ValueError(f"{item['_run']}: no valid rows for either chart")

        capacity, confirmations = _capacity_rows(rows)
        cap_rows = capacity["A-idle"] + capacity["A-active"]
        bulk_rows = [row for row in rows if row["workload"] in BULK]
        missing = [name for name in VARIANTS if not capacity[name]]
        if missing:
            raise ValueError(f"{_run_labels(rows)}: missing valid A2 rows for {', '.join(missing)}")

        measured, reference, fairness = {}, {}, {}
        for name in BULK:
            group = [row for row in bulk_rows if row["workload"] == name]
            proxied = [row for row in group if row["proxied"] == "true"]
            measured[name] = _series(proxied, "goodput_bps")
            reference[name] = _series([row for row in group if row["proxied"] == "false"], "goodput_bps")
            if not proxied:
                raise ValueError(f"{_run_labels(rows)}: missing valid proxied {name} rows")
            fairness[name] = {key: _series(proxied, key) for key in (
                "per_session_bps_p10", "per_session_bps_p50", "per_session_bps_p90", "jain_index")}
            targets = {_sessions(row) for row in proxied}
            data = [measured[name], reference[name], *fairness[name].values()]
            if any(not targets <= {point.x for point in series} for series in data):
                raise ValueError(f"{_run_labels(group)}: incomplete {name} measurements or direct references")

        p5_p6 = _thresholds(cap_rows)
        REPORT_DIR.mkdir(parents=True, exist_ok=True)
        chart_max_sessions(*(capacity[name] for name in VARIANTS),
                           (_caption(env, cap_rows), p5_p6, confirmations), REPORT_DIR)
        chart_throughput(*(measured[name] for name in BULK), *(reference[name] for name in BULK),
                         fairness, _caption(env, bulk_rows), REPORT_DIR)
    except ImportError:
        print("Install chart dependencies with python -m pip install -r tools/stress/requirements.txt",
              file=sys.stderr)
        return 1
    except (OSError, ValueError) as exc:
        print(f"plot.py: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
