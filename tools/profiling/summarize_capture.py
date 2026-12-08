"""Relate WGC source timestamps and host publication to the 1440p consumer timeline."""

import argparse
import csv
import json
import math
from collections import Counter
from pathlib import Path


def distribution(values):
    ordered = sorted(values)
    if not ordered:
        return None
    def quantile(q):
        return round(ordered[math.ceil(q * len(ordered)) - 1], 3)
    return {"n": len(ordered), "p50_ms": quantile(.5), "p95_ms": quantile(.95), "max_ms": quantile(1)}


def gaps(times):
    return distribution([later - earlier for earlier, later in zip(times, times[1:])])


def summarize(run):
    result = json.loads((run / "result.json").read_text(encoding="utf-8-sig"))
    if result.get("status") != "passed" or not result["shutdown_clean"] or (run / "contention.json").exists():
        raise ValueError("Incomplete or contended benchmark session")
    with (run / "wgc-timing.csv").open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if not rows or any(int(r["dropped_rows"]) for r in rows):
        raise ValueError("Empty or truncated WGC trace")
    frequencies = {int(r["qpc_frequency"]) for r in rows}
    if len(frequencies) != 1 or min(frequencies) <= 0:
        raise ValueError("Invalid QPC frequency")
    frequency = frequencies.pop()
    by_serial = {}
    for row in rows:
        if row["outcome"] == "published":
            serial = int(row["serial"])
            if serial <= 0 or serial in by_serial or not int(row["enqueued_qpc"]):
                raise ValueError("Missing or duplicate WGC publication data")
            by_serial[serial] = row
    phases = {}
    for phase in result["phases"]:
        trace = json.loads((run / phase["timing_file"]).read_text())
        begin = trace["qpc_begin_seconds"]
        end = begin + trace["duration_us"] / 1e6
        frames = [dict(zip(trace["frame_columns"], f, strict=True)) for f in trace["frames"]]
        if trace["phase"] != phase["name"] or len(frames) != phase["frames"]:
            raise ValueError(f"Incomplete or mismatched consumer timing in {phase['name']}")
        publications = [by_serial[f["serial"]] for f in frames if f["serial"] in by_serial]
        if len(publications) != len(frames):
            raise ValueError(f"Missing WGC publication in {phase['name']}")
        captured = [r for r in rows if r["kind"] == "capture" and int(r["source_100ns"])
                    and begin <= int(r["start_qpc"])/frequency < end]
        delivered = [f["received_us"]/1000 for f in frames]
        source = [int(r["source_100ns"]) / 10000 for r in captured]
        callback = [int(r["start_qpc"]) * 1000 / frequency for r in captured]
        wire = [(begin + f["received_us"]/1e6 - int(r["enqueued_qpc"])/frequency)*1000
                for f, r in zip(frames, publications)]
        # The reader and writer can complete concurrently. Large negative ages indicate
        # incompatible clock origins or a trace from a different helper session.
        if wire and min(wire) < -10:
            raise ValueError(f"Host and consumer clocks disagree in {phase['name']}")
        phases[phase["name"]] = {
            "captured_frames": len(captured), "delivered_frames": len(frames),
            "outcomes": dict(Counter(r["outcome"] for r in captured)),
            "source_gap": gaps(source), "callback_gap": gaps(callback), "delivery_gap": gaps(delivered),
            # The composition timestamp can be ahead of callback entry. This is a
            # signed clock offset; only consecutive source timestamps measure cadence.
            "callback_minus_source_timestamp": distribution([c-s for c, s in zip(callback, source)]),
            "callback_duration": distribution([(int(r["end_qpc"])-int(r["start_qpc"]))*1000/frequency for r in captured]),
            "publish_to_pipe_reader": distribution(wire),
            "reader_to_dispatch": distribution([(f["dispatch_us"]-f["received_us"])/1000 for f in frames]),
            "process_sample_duration": distribution([(s[-1]-s[0])/1000 for s in trace["samples"]]),
        }
    return phases


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path, help="A completed WebView2 session recorded with -TraceTiming")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    try:
        report = json.dumps(summarize(args.run), indent=2)
    except (OSError, KeyError, TypeError, ValueError) as exc:
        parser.exit(2, f"Invalid capture trace: {exc}\n")
    if args.out:
        args.out.write_text(report + "\n", encoding="utf-8")
    else:
        print(report)
