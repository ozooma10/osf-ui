import copy
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from check_budgets import cache_checks, core_checks, desktop_checks, game_checks, load


ROOT = Path(__file__).resolve().parent
BUDGETS = load(ROOT / "budgets.json")


class BudgetTests(unittest.TestCase):
    def test_incomplete_or_nonfinite_measurements(self):
        for samples in ([1] * 20, [float("nan")] * 21, [None] * 21):
            with self.subTest(samples=samples), self.assertRaises(ValueError):
                list(core_checks({"tick": {"batch_mean_us": samples, "iterations_per_batch": 100}}, {"tick": 5}))

    def test_desktop_matrix(self):
        data = load(ROOT.parent.parent / "docs/benchmarks/d876e932-to-a1ea8bf6/desktop/summary.json")
        limits = dict(BUDGETS["desktop"], active_unique_fps_min=30)
        checks = list(desktop_checks(data, limits))
        self.assertIn(("webview2.1080p.idle.unique_fps", 0, "<=", 0), checks)
        self.assertTrue(any(op == ">=" and value < limit for _, value, op, limit in checks))
        high_peak = copy.deepcopy(data)
        high_peak["phases"][0]["private_commit_peak_mib"]["max"] = limits["private_commit_peak_mib"] + 1
        self.assertTrue(any(name.endswith(".private_commit_peak_mib") and value > threshold
                            for name, value, _, threshold in desktop_checks(high_peak, limits)))
        traced = copy.deepcopy(data)
        traced["metadata"]["sampleTransitionMemory"] = True
        with self.assertRaises(KeyError):
            list(desktop_checks(traced, limits))
        for row in traced["phases"]:
            row["phase_private_commit_peak_mib"] = dict(row["private_commit_peak_mib"], max=901)
        self.assertTrue(any(name.endswith(".phase_private_commit_peak_mib") and value > threshold
                            for name, value, _, threshold in desktop_checks(traced, limits)))
        for invalid in ("duplicate", "missing", "no_samples"):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                altered = copy.deepcopy(data)
                if invalid == "duplicate":
                    altered["phases"][1] = altered["phases"][0]
                elif invalid == "missing":
                    altered["phases"].pop()
                else:
                    altered["phases"][0]["bridge_rtt_p95_ms"]["n"] = 0
                list(desktop_checks(altered, limits))

    def test_every_run_detects_healthy_medians_masking_slow_repetitions(self):
        data = load(ROOT.parent.parent / "docs/benchmarks/d876e932-to-a1ea8bf6/desktop/summary.json")
        phase = next(row for row in data["phases"] if row["phase"] == "mixed10")
        phase["bridge_rtt_p95_ms"].update(median=1, max=999)
        phase["unique_fps"].update(median=60, min=1)
        hud = next(layer for layer in phase["layers"] if layer["name"] == "hud")
        hud["unique_fps"].update(median=10, min=0)
        prefix = f"{phase['backend']}.{phase['height']}p.mixed10."
        for strict, expected in [(False, [1, 60, 10]), (True, [999, 1, 0])]:
            values = {key: value for key, value, _, _ in desktop_checks(data, BUDGETS["desktop"], every_run=strict)}
            self.assertEqual([values[prefix + key] for key in ("bridge_rtt_p95_ms", "unique_fps", "hud_fps")], expected)

    def test_game_requires_frame_samples(self):
        data = {"label": "HUD", "manifest": {"status": "complete"}, "presentMon": None}
        with self.assertRaises(ValueError):
            list(game_checks(data, BUDGETS["game_frame_ms"]))
        for metric in ("FrameTime", "MsBetweenPresents"):
            samples = {"count": 250, "p95": 18.5, "p99": 31}
            data["presentMon"] = {"metricsMilliseconds": {metric: samples}}
            self.assertEqual(list(game_checks(data, {"p95": 20, "p99": 25})),
                             [("game.HUD.frame_ms.p95", 18.5, "<=", 20),
                              ("game.HUD.frame_ms.p99", 31, "<=", 25)])
            samples["count"] = 1
            with self.assertRaises(ValueError):
                list(game_checks(data, BUDGETS["game_frame_ms"]))

    def test_cache_retries_and_missing_warm_trials(self):
        phases = ["empty-cache"] + ["warm"] * 7 + ["one-changed", "one-stale"]
        rows = [dict(entries=1, phase=p, repeat=i if p == "warm" else 0, reused=int(p == "warm"),
                     profiled=0, failed=0, elapsed_ms=2.0) for i, p in enumerate(phases)]
        limits = {"1": dict.fromkeys(phases, 3)}
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "samples.csv"
            for mode in ("valid", "missing", "retry"):
                with path.open("w", newline="", encoding="utf-8") as file:
                    writer = csv.DictWriter(file, fieldnames=rows[0])
                    writer.writeheader()
                    if mode == "missing":
                        writer.writerows(rows[:1] + rows[2:])
                    else:
                        writer.writerows(rows)
                    if mode == "retry":
                        writer.writerow(dict(rows[0], phase="partial-retry"))
                if mode == "valid":
                    checks = list(cache_checks(path, limits))
                    self.assertEqual(len(checks), 4)
                    self.assertIn(("cache.1.warm_ms", 2, "<=", 3), checks)
                else:
                    with self.assertRaises(ValueError):
                        list(cache_checks(path, limits))

    def test_exit_status_including_equal_limit_and_invalid_evidence(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "core.json"
            data = {name: {"batch_mean_us": [limit] * 21, "iterations_per_batch": 1}
                    for name, limit in BUDGETS["core_median_us"].items()}
            for expected in (0, 1, 2):
                if expected == 1:
                    data["mouse_wire_encode"]["batch_mean_us"] = [BUDGETS["core_median_us"]["mouse_wire_encode"] + 1] * 21
                if expected == 2:
                    del data["mouse_wire_encode"]
                path.write_text(json.dumps(data), encoding="utf-8")
                result = subprocess.run([sys.executable, ROOT / "check_budgets.py", "--core", path],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
