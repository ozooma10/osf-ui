"""Check measured OSF UI costs. Exit 1 for a budget miss, 2 for unusable evidence."""

import argparse
import csv
import json
import math
from pathlib import Path
from statistics import median
import sys


def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def number(value):
    if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
        raise ValueError(f"Expected a finite nonnegative measurement, got {value!r}")
    return value


def core_checks(data, limits):
    for name, limit in limits.items():
        samples = [number(x) for x in data[name]["batch_mean_us"]]
        if len(samples) != 21 or data[name]["iterations_per_batch"] < 1:
            raise ValueError(f"{name} has an incomplete run")
        yield name + ".median_us", median(samples), "<=", limit


def cache_checks(path, limits):
    with path.open(encoding="utf-8-sig", newline="") as file:
        rows = list(csv.DictReader(file))
    if any(row["phase"] == "partial-retry" or int(row["failed"]) or int(row["profiled"]) for row in rows):
        raise ValueError("Cache preparation retried, failed or used instrumentation. Inspect samples.csv and failures.txt")
    for count, thresholds in limits.items():
        matching = [r for r in rows if r["entries"] == count]
        warm = [r for r in matching if r["phase"] == "warm"]
        if (sorted(int(r["repeat"]) for r in warm) != list(range(1, 8)) or
                any(int(r["reused"]) != int(count) for r in warm) or
                sorted(r["phase"] for r in matching if r["phase"] != "warm") !=
                ["empty-cache", "one-changed", "one-stale"]):
            raise ValueError(f"Incomplete synthetic cache workload for {count} providers")
        for phase in ("warm", "empty-cache", "one-changed", "one-stale"):
            durations = [number(float(r["elapsed_ms"])) for r in matching if r["phase"] == phase]
            yield f"cache.{count}.{phase}_ms", median(durations), "<=", thresholds[phase]


def desktop_checks(data, limits, every_run=False):
    meta = data["metadata"]
    repeats = meta["repetitions"]
    groups = {(height, backend) for height in meta["heights"] for backend in meta["backends"]}
    phases = ("idle", "canvas", "dom", "three_views", "mixed10", "mixed30")
    if not groups or repeats < 1 or data["runs"] != repeats * len(groups):
        raise ValueError("Incomplete desktop run matrix")

    def measured(row, key, statistic=None, lower_bound=False):
        stats = row[key]
        if not stats or stats["n"] != repeats:
            raise ValueError(f"Missing desktop samples for {key}")
        if statistic is None:
            statistic = ("min" if lower_bound else "max") if every_run else "median"
        return number(stats[statistic])

    def index(rows, keys, expected):
        indexed = {tuple(row[k] for k in keys): row for row in rows}
        if set(indexed) != expected or len(indexed) != len(rows):
            raise ValueError(f"Unexpected or missing desktop rows for {keys}")
        return indexed

    startup = index(data["startup"], ("height", "backend"), groups)
    matrix = index(data["phases"], ("height", "backend", "phase"),
                   {(*group, phase) for group in groups for phase in phases})
    for (height, backend), row in startup.items():
        prefix = f"{backend}.{height}p"
        for metric in ("first_content_ms", "shutdown_ms"):
            yield f"{prefix}.{metric}", measured(row, metric), "<=", limits[metric]
        for phase in phases:
            row = matrix[height, backend, phase]
            name = f"{prefix}.{phase}"
            yield name + ".bridge_rtt_p95_ms", measured(row, "bridge_rtt_p95_ms"), "<=", limits["bridge_rtt_p95_ms"]
            # A single observed process-tree peak counts against the memory ceiling.
            yield name + ".private_commit_peak_mib", measured(row, "private_commit_peak_mib", "max"), "<=", limits["private_commit_peak_mib"]
            if meta.get("sampleTransitionMemory"):
                peak = measured(row, "phase_private_commit_peak_mib", "max")
                yield name + ".phase_private_commit_peak_mib", peak, "<=", limits["private_commit_peak_mib"]
            idle = phase == "idle"
            cpu_limit = limits["idle_cpu_core_percent" if idle else "active_cpu_core_percent"]
            yield name + ".cpu_core_percent", measured(row, "cpu_core_percent"), "<=", cpu_limit
            if idle:
                yield name + ".unique_fps", measured(row, "unique_fps", "max"), "<=", 0
            else:
                yield name + ".unique_fps", measured(row, "unique_fps", lower_bound=True), ">=", limits["active_unique_fps_min"]
                for metric in ("consumer_copy_p95_ms", "unique_interval_p95_ms"):
                    yield f"{name}.{metric}", measured(row, metric), "<=", limits[metric]
            if phase.startswith("mixed"):
                layers = index(row["layers"], ("name",), {("menu",), ("hud",), ("static_overlay",)})
                yield name + ".hud_fps", measured(layers["hud",], "unique_fps", lower_bound=True), ">=", limits[phase + "_hud_fps_min"]
                yield name + ".static_fps", measured(layers["static_overlay",], "unique_fps", "max"), "<=", 0


def game_checks(data, limits):
    if data["manifest"]["status"] != "complete" or not data["presentMon"]:
        raise ValueError("A complete in-game capture with PresentMon frame times is required")
    metrics = data["presentMon"]["metricsMilliseconds"]
    frame = metrics.get("FrameTime") or metrics.get("MsBetweenPresents")
    if not frame or frame["count"] < 100:
        raise ValueError("Need at least 100 observed game frame intervals")
    for quantile, limit in limits.items():
        yield f"game.{data['label']}.frame_ms.{quantile}", number(frame[quantile]), "<=", limit


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("core", "world", "web", "cache", "desktop", "game", "report"):
        parser.add_argument("--" + option, type=Path)
    parser.add_argument("--budgets", type=Path, default=Path(__file__).with_name("budgets.json"))
    parser.add_argument("--every-run", action="store_true",
                        help="Require every desktop repetition to pass each budget using the observed min/max")
    args = parser.parse_args()
    if args.every_run and not args.desktop:
        parser.error("--every-run requires --desktop")
    if not any((args.core, args.world, args.web, args.cache, args.desktop, args.game)):
        parser.error("Supply at least one measurement file")
    try:
        budgets = load(args.budgets)
        if not isinstance(budgets, dict):
            raise ValueError("Expected an object with budget sections")
    except (OSError, ValueError) as error:
        parser.error(f"Cannot read budgets from {args.budgets}: {error}")
    results, errors = [], []
    scopes = ((args.core, core_checks, "core_median_us"), (args.world, core_checks, "world_median_us"),
              (args.web, core_checks, "web_median_us"), (args.cache, cache_checks, "cache_ms"),
              (args.desktop, desktop_checks, "desktop"), (args.game, game_checks, "game_frame_ms"))
    for path, checks, key in scopes:
        if not path:
            continue
        try:
            limits = budgets[key]
            if not isinstance(limits, dict) or not limits:
                raise ValueError(f"Missing {key} budgets")
            data = path if checks == cache_checks else load(path)
            observations = checks(data, limits, every_run=args.every_run) if checks == desktop_checks else checks(data, limits)
            for name, value, op, limit in observations:
                limit = number(limit)
                passed = value <= limit if op == "<=" else value >= limit
                results.append(dict(metric=name, value=value, operator=op, limit=limit, passed=passed))
                if not passed:
                    print(f"FAIL {name} measured {value:.3f}, required {op} {limit:g}")
        except (KeyError, TypeError, ValueError, OSError) as error:
            errors.append(f"{path}: {error}")
            print(f"INVALID {errors[-1]}", file=sys.stderr)
    failed = sum(not row["passed"] for row in results)
    print(f"{len(results)} budget checks, {failed} outside budget, {len(errors)} invalid inputs")
    if args.report:
        args.report.write_text(json.dumps({"checks": results, "errors": errors, "every_desktop_run": args.every_run}, indent=2) + "\n", encoding="utf-8")
    return 2 if errors else int(failed > 0)


if __name__ == "__main__":
    sys.exit(main())
