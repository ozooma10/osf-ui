import csv
import json
import tempfile
import unittest
from pathlib import Path

from summarize_capture import summarize


class CaptureTraceTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.run_dir = Path(temp.name)
        result = {"status": "passed", "shutdown_clean": True, "phases": [
            {"name": "canvas", "timing_file": "timing-canvas.json", "frames": 2}]}
        (self.run_dir / "result.json").write_text(json.dumps(result))
        self.timing = {
            "phase": "canvas", "qpc_begin_seconds": 1, "duration_us": 50000,
            "frame_columns": ["serial", "received_us", "dispatch_us"],
            "frames": [[41, 3000, 3500], [42, 38000, 39000]], "samples": []}
        self.columns = ["kind", "outcome", "serial", "source_100ns", "start_qpc", "end_qpc",
                        "enqueued_qpc", "qpc_frequency", "dropped_rows"]
        # A 1 kHz synthetic QPC clock and a WGC source clock in 100 ns ticks.
        # Serial 40 was published before the phase. The second captured paint
        # is deferred and gains serial 42 only when the retry succeeds.
        self.rows = [
            ["capture", "published", 40, 9950000, 990, 992, 991, 1000, 0],
            ["capture", "published", 41, 10060000, 1001, 1003, 1002, 1000, 0],
            ["capture", "paced", 0, 10260000, 1021, 1022, 0, 1000, 0],
            ["retry", "published", 42, 10260000, 1031, 1033, 1032, 1000, 0]]

    def analyze(self):
        (self.run_dir / "timing-canvas.json").write_text(json.dumps(self.timing))
        with (self.run_dir / "wgc-timing.csv").open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(self.columns)
            writer.writerows(self.rows)
        return summarize(self.run_dir)["canvas"]

    def test_matches_published_serials_and_counts_each_source_capture_once(self):
        phase = self.analyze()
        self.assertEqual((phase["captured_frames"], phase["delivered_frames"]), (2, 2))
        self.assertEqual(phase["outcomes"], {"published": 1, "paced": 1})
        self.assertEqual(phase["source_gap"]["p95_ms"], 20)
        self.assertEqual(phase["callback_gap"]["p95_ms"], 20)
        self.assertEqual(phase["delivery_gap"]["p95_ms"], 35)
        self.assertEqual(phase["callback_minus_source_timestamp"]["p50_ms"], -5)
        self.assertEqual(phase["publish_to_pipe_reader"],
                         {"n": 2, "p50_ms": 1, "p95_ms": 6, "max_ms": 6})

    def test_rejects_unmatched_consumer_serial(self):
        self.rows.pop()
        with self.assertRaisesRegex(ValueError, "Missing WGC publication"):
            self.analyze()

    def test_rejects_duplicate_host_publication(self):
        self.rows.append(self.rows[-1].copy())
        with self.assertRaisesRegex(ValueError, "duplicate WGC publication"):
            self.analyze()

    def test_rejects_dropped_host_rows(self):
        self.rows[-1][-1] = 1
        with self.assertRaisesRegex(ValueError, "truncated WGC trace"):
            self.analyze()

    def test_rejects_truncated_consumer_trace(self):
        self.timing["frames"].pop()
        with self.assertRaisesRegex(ValueError, "Incomplete or mismatched consumer timing"):
            self.analyze()


if __name__ == "__main__":
    unittest.main()
