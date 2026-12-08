import json
from pathlib import Path
import subprocess
import tempfile
import unittest


SUMMARIZER = Path(__file__).with_name("Summarize-Backends.ps1")
METRICS = (
    "unique_fps delivered_fps cpu_core_percent private_commit_mean_mib private_commit_peak_mib "
    "bridge_rtt_p50_ms bridge_rtt_p95_ms frame_interval_p95_ms unique_interval_p95_ms "
    "consumer_copy_p95_ms gpu_engine_sum_mean_percent processes"
).split()


class DesktopSummaryTests(unittest.TestCase):
    def summarize(self, schema, mutate=None):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            metadata = dict(repetitions=2, heights=[1440], backends=["webview2"], coldOpen=False,
                            lifecycle=False, started="fixture", cpu=[{"Name": "fixture"}],
                            os={"Caption": "fixture"}, hashes=[], measureSeconds=2, warmupSeconds=1)
            (root / "metadata.json").write_text(json.dumps(metadata), encoding="utf-8")
            for repeat in (1, 2):
                phases = []
                for name in ("idle", "canvas", "dom", "three_views", "mixed10", "mixed30"):
                    phase = dict.fromkeys(METRICS, 1)
                    phase.update(name=name, bridge_replies=8, invalid_markers=0)
                    if schema in ("accounted", "current"):
                        phase.update(bridge_sent=8, bridge_missing=0, bridge_replies_after_window=repeat)
                    if schema == "current":
                        phase.update(bridge_rtt_p99_ms=3, bridge_rtt_max_ms=4,
                                     bridge_rtt_threshold_ms=5, bridge_replies_over_threshold=0)
                    if name.startswith("mixed"):
                        phase["layers"] = [dict(name=layer, invalid_markers=0, unique_fps=1, unique_interval_p95_ms=1)
                                           for layer in ("menu", "hud", "static_overlay")]
                    phases.append(phase)
                if mutate and repeat == 2:
                    mutate(phases[-1])
                run = root / f"webview2-1440p-r{repeat}"
                run.mkdir()
                data = dict(status="passed", shutdown_clean=True, exit_code=0, height=1440, diagnostic_no_output=False,
                            runtime="test", startup_ms={"first_content": 1}, shutdown_ms=1, adapter="test", phases=phases)
                (run / "result.json").write_text(json.dumps(data), encoding="utf-8")
            result = subprocess.run(["pwsh", "-NoProfile", "-File", str(SUMMARIZER), "-RunDir", str(root)],
                                    capture_output=True, text=True)
            if result.returncode:
                self.assertFalse((root / "summary.json").exists())
                return result.stderr, None, None
            return "", json.loads((root / "summary.json").read_bytes()), (root / "comparison.html").read_text(encoding="utf-8")

    def test_summary_preserves_receipts_across_consumer_versions(self):
        for schema in ("legacy", "accounted", "current"):
            with self.subTest(schema=schema):
                error, summary, html = self.summarize(schema)
                self.assertFalse(error, error)
                phase = summary["phases"][-1]
                self.assertEqual(phase["bridge_replies_total"], 16)
                self.assertEqual("bridge_rtt_p99_ms" in phase, schema == "current")
                if schema == "legacy":
                    self.assertNotIn("bridge_replies_after_window", phase)
                    self.assertNotIn("Replies after phase end", html)
                else:
                    self.assertEqual(phase["bridge_sent_total"], 16)
                    self.assertEqual(phase["bridge_replies_after_window"], 3)
                    self.assertIn("Replies after phase end", html)
                    self.assertRegex(html, r"<td>mixed30</td><td>webview2</td>(?:<td[^>]*>[^<]*</td>){3}<td>3</td></tr>")

    def test_partial_or_inconsistent_phase_receipts_are_rejected(self):
        for key, value in (("bridge_sent", None), ("bridge_missing", 1), ("bridge_sent", 9),
                           ("bridge_replies_after_window", 9), ("bridge_replies_after_window", -1)):
            with self.subTest(key=key, value=value):
                def mutate(phase):
                    if value is None:
                        del phase[key]
                    else:
                        phase[key] = value
                error, _, _ = self.summarize("current", mutate)
                self.assertIn("bridge", error)
                self.assertIn("mixed30", error)


if __name__ == "__main__":
    unittest.main()
