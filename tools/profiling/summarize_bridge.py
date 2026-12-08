"""Attribute the desktop bench's opt-in WebView2 ping/echo timing."""
import argparse
import csv
import json
import math
from bisect import bisect_left, bisect_right
from collections import defaultdict
from pathlib import Path


STAGES = ("send", "read", "dispatch", "post", "callback", "enqueue", "write", "received")
ADJACENT = tuple(zip(STAGES, STAGES[1:]))


def read_rows(path):
    with path.open(newline="", encoding="utf-8-sig") as source:
        return list(csv.DictReader(source))


def distribution(values):
    ordered = sorted(values)
    if not ordered:
        return None
    return {key: ordered[math.floor((len(ordered) - 1) * q)]
            for key, q in (("p50_ms", .5), ("p95_ms", .95), ("max_ms", 1))} | {"samples": len(ordered)}


def read_task_reports(path):
    if path.exists():
        with path.open(encoding="utf-8-sig") as events:
            for line in events:
                if "bridge_long_tasks" in line:
                    message = json.loads(line).get("message", {})
                    if message.get("view") == "bench/main" and message.get("type") == "webMessage":
                        packet = json.loads(message["json"])
                        if packet.get("name") == "bench.stats" and "bridge_long_tasks" in packet["payload"]:
                            yield packet["payload"]["bridge_long_tasks"] | {
                                "post_returns": packet["payload"].get("bridge_post_returns", [])}


class PageTasks:
    def __init__(self, reports):
        ordered = sorted(reports, key=lambda r: r["from_ms"])
        self.start = ordered[0]["from_ms"]
        self.end = ordered[-1]["through_ms"]
        self.supported = all(r["supported"] for r in ordered)
        self.gaps = [(a["through_ms"], b["from_ms"]) for a, b in zip(ordered, ordered[1:])
                     if a["through_ms"] < b["from_ms"]]
        self.gaps.extend((r["from_ms"], r["through_ms"]) for r in ordered if r["dropped"])
        self.entries = sorted((start, start + duration, context)
                              for r in ordered for start, duration, context in r["entries"])
        # Report overlapping entries even if a different report was dropped.
        self.starts = [entry[0] for entry in self.entries]
        self.max_duration = max((end-start for start, end, _ in self.entries), default=0)
        self.post_returns = {int(i): t for r in ordered for i, t in r.get("post_returns", [])}

    def compare(self, begin, end):
        covered = (self.supported and self.start <= begin and end <= self.end and
                   not any(a < end and begin < b for a, b in self.gaps))
        # PerformanceLongTaskTiming duration is rounded to whole milliseconds.
        # These overlaps use the estimated page clock and retain the raw bounds.
        entries = []
        for i in range(bisect_left(self.starts, begin - self.max_duration), bisect_right(self.starts, end)):
            start, finish, context = self.entries[i]
            overlap = min(end, finish) - max(begin, start)
            if overlap > 0:
                entries.append({"start_ms": start, "duration_ms": finish - start,
                                "context": context, "overlap_ms": overlap})
        return {"covered": covered, "entries": entries}


def analyze(clients, hosts, task_reports=()):
    reports_by_origin = defaultdict(list)
    for report in task_reports:
        reports_by_origin[float(report["time_origin_ms"])].append(report)
    tasks_by_origin = {origin: PageTasks(reports) for origin, reports in reports_by_origin.items()}
    host_times = defaultdict(dict)
    for h in hosts:
        stage_times = host_times[int(h["id"])]
        if h["stage"] in stage_times:
            raise ValueError(f"Duplicate host stage for probe {h['id']}: {h['stage']}")
        stage_times[h["stage"]] = int(h["qpc"])

    probes = []
    clock_bounds = {}
    for c in clients:
        probe_id = int(c["id"])
        times = {k: int(c[k]) for k in ("send", "written", "received", "drained")} | host_times[probe_id]
        hz = int(c["qpc_hz"])
        if hz <= 0 or not times["send"]:
            raise ValueError("Missing native timing data")
        # Both Windows processes use the same QPC. 'written' and 'post_returned'
        # can legitimately overlap work on the receiving threads.
        spans = {}
        for a, b in ADJACENT + (("send", "received"), ("send", "written"), ("post", "post_returned"), ("received", "drained")):
            if times.get(a) and times.get(b):
                spans[f"{a}_to_{b}"] = (times[b] - times[a]) * 1000 / hz
        origin = float(c["page_origin_ms"])
        recv, reply = float(c["page_received_ms"]), float(c["page_sent_ms"])
        web = bool(origin and times.get("post") and times.get("callback"))
        if web:
            spans["js_echo"] = reply - recv
            # The listener ran after the host posted the message and finished
            # before the host observed the echo. Use the tightest observed
            # interval for this document to bound its monotonic clock offset.
            lo = times["post"] * 1000 / hz - recv
            hi = times["callback"] * 1000 / hz - reply
            if hi >= lo and (origin not in clock_bounds or hi - lo < clock_bounds[origin][1] - clock_bounds[origin][0]):
                clock_bounds[origin] = (lo, hi)
        probes.append(({"id": probe_id, "phase": c["phase"], "send_qpc": times["send"], "qpc_hz": hz,
                        "in_budget_window": bool(int(c["in_budget_window"])), "missing": [k for k in STAGES if not times.get(k)],
                        "spans_ms": spans}, times, origin, recv, reply, web))
    if len({p[0]["id"] for p in probes}) != len(probes):
        raise ValueError("Duplicate client probe ID")
    if not clock_bounds:
        raise ValueError("No matched host and page timestamps. Rebuild the consumer and WebView2 host and use the matching fixture.")

    phases = defaultdict(list)
    for probe, times, origin, recv, reply, web in probes:
        if web and origin in clock_bounds:
            lo, hi = clock_bounds[origin]
            offset = (lo + hi) / 2
            # Preserve negative values within clock uncertainty rather than clamping them.
            probe["spans_ms"]["post_to_js_estimate"] = recv + offset - times["post"] * 1000 / probe["qpc_hz"]
            probe["spans_ms"]["js_to_callback_estimate"] = times["callback"] * 1000 / probe["qpc_hz"] - (reply + offset)
            probe["page_clock_half_interval_ms"] = (hi - lo) / 2
            if origin in tasks_by_origin:
                page = tasks_by_origin[origin]
                post_in_page = recv - probe["spans_ms"]["post_to_js_estimate"]
                probe["page_long_tasks_during_delivery"] = page.compare(post_in_page, recv)
                posted = page.post_returns.get(probe["id"])
                if posted is not None:
                    span = probe["spans_ms"]
                    span["js_send_to_post_returned"] = posted-reply
                    span["page_post_returned_to_callback_estimate"] = span["js_to_callback_estimate"] - (posted-reply)
        phases[probe["phase"]].append(probe)

    summary = {}
    for phase, rows in phases.items():
        complete = [r for r in rows if not r["missing"] and "js_echo" in r["spans_ms"]]
        if not complete:
            raise ValueError(f"No complete bridge trace in {phase}")
        names = sorted({k for r in rows for k in r["spans_ms"]})
        summary[phase] = {
            "sent": len(rows), "complete": len(complete), "missing_echoes": sum("received" in r["missing"] for r in rows),
            "late_echoes": sum("received" not in r["missing"] and not r["in_budget_window"] for r in rows),
            "spans": {name: distribution([r["spans_ms"][name] for r in rows if name in r["spans_ms"]]) for name in names},
            "slowest": sorted(complete, key=lambda r: r["spans_ms"]["send_to_received"], reverse=True)[:5],
        }
        comparisons = [r["page_long_tasks_during_delivery"] for r in rows if "page_long_tasks_during_delivery" in r]
        if comparisons:
            summary[phase]["page_long_tasks"] = {
                "probes_with_coverage": sum(c["covered"] for c in comparisons),
                "probes_overlapping_reported_task": sum(bool(c["entries"]) for c in comparisons),
            }
    return {"phases": summary, "page_clock_half_interval_ms": {str(k): (hi-lo)/2 for k,(lo,hi) in clock_bounds.items()}}, [p[0] for p in probes]


class HostWaits:
    """Time inside the host STA's message wait, in the same QPC as its callbacks."""
    def __init__(self, rows):
        dropped = {int(r["dropped_rows"]) for r in rows}
        if len(dropped) != 1 or min(dropped) < 0:
            raise ValueError("Empty or inconsistent host wait trace")
        self.dropped = dropped.pop()
        self.begins = [int(r["start_qpc"]) for r in rows]
        self.ends = [int(r["end_qpc"]) for r in rows]
        if any(b > e for b, e in zip(self.begins, self.ends)) or any(
                e > b for e, b in zip(self.ends, self.begins[1:])):
            raise ValueError("Overlapping or reversed host waits")

    def overlap(self, start, end):
        if start < self.begins[0] or end > self.ends[-1] or end < start:
            return None
        first = bisect_right(self.ends, start)
        last = bisect_left(self.begins, end)
        return sum(min(end, e) - max(start, b) for b, e in zip(
            self.begins[first:last], self.ends[first:last]))


def attach_host_waits(probes, hosts, waits):
    stages = defaultdict(dict)
    for row in hosts:
        stages[int(row["id"])][row["stage"]] = int(row["qpc"])
    for probe in probes:
        ticks = stages[probe["id"]]
        if "post" not in ticks or "callback" not in ticks:
            continue
        hz = probe["qpc_hz"]
        intervals = {"post_to_callback": ticks["post"]}
        return_ms = probe["spans_ms"].get("page_post_returned_to_callback_estimate")
        if return_ms is not None and return_ms >= 0:
            intervals["page_post_returned_to_callback_estimate"] = ticks["callback"] - return_ms * hz / 1000
        probe["host_wait_ms"] = {}
        for name, start in intervals.items():
            overlap = waits.overlap(start, ticks["callback"])
            if overlap is not None:
                probe["host_wait_ms"][name] = overlap * 1000 / hz


def attach_chromium(probes, hosts, trace, renderer_pids, waits=None):
    """Join OSF page marks to Windows QPC. Accept partial startup recordings."""
    if trace.get("metadata", {}).get("clock-domain") != "WIN_QPC":
        raise ValueError("A Windows QPC Chromium trace is required")
    marks, sends = defaultdict(dict), defaultdict(list)
    for event in trace["traceEvents"]:
        if event["pid"] not in renderer_pids or event.get("ph") not in ("I", "i", "R"):
            continue
        thread = (event["pid"], event["tid"])
        if event["name"] == "Send mojo message":
            sends[thread].append(event["ts"])
        elif event["name"].startswith("osfui.pong.") and "blink.user_timing" in event.get("cat", ""):
            key = event["name"].removeprefix("osfui.pong.")
            identifier = key.removesuffix(".begin")
            if identifier.isdecimal():
                stage = "returned" if key == identifier else "begin"
                mark = marks[int(identifier)]
                if stage in mark or mark.get("thread", thread) != thread:
                    raise ValueError("Duplicate or cross-thread page mark")
                mark[stage] = event["ts"]
                mark["thread"] = thread
    for times in sends.values():
        times.sort()
    stages = defaultdict(dict)
    for row in hosts:
        stages[int(row["id"])][row["stage"]] = int(row["qpc"])
    matched = 0
    for probe in probes:
        identifier = probe["id"]
        mark, native = marks.get(identifier), stages[identifier]
        if not mark or "returned" not in mark or "post" not in native or "callback" not in native:
            continue
        hz = probe["qpc_hz"]
        post, callback = (native[k] * 1e6 / hz for k in ("post", "callback"))
        returned = mark["returned"]
        if returned < post - 10:
            raise ValueError("Renderer mark predates its native request")
        result = probe["chromium_ms"] = {"post_to_return_mark": (returned-post)/1000,
                                         "return_mark_to_callback": (callback-returned)/1000}
        matched += 1
        if "begin" not in mark:
            continue
        begin = mark["begin"]
        if begin < post - 10 or begin > returned or begin > callback + 10:
            raise ValueError("Renderer marks disagree with the host QPC interval")
        result["post_to_begin_mark"] = (begin-post)/1000
        result["page_send_bracket"] = (returned-begin)/1000
        times = sends[mark["thread"]]
        left, right = bisect_left(times, begin), bisect_right(times, returned)
        # Several sends in the same call cannot be distinguished by the trace.
        if right-left == 1:
            sent = times[left]
            result["renderer_mojo_send_to_callback"] = (callback-sent)/1000
            if waits:
                overlap = waits.overlap(sent*hz/1e6, native["callback"])
                if overlap is not None:
                    result["host_wait_after_renderer_mojo_send"] = overlap*1000/hz
    if not matched:
        raise ValueError("No matching renderer process and page marks in the Chromium trace")
    return matched


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("--chromium-trace", type=Path, help="Chromium JSON with blink.user_timing and toplevel.flow")
    args = parser.parse_args()
    root = args.run
    hosts = read_rows(root / "bridge-host.csv")
    summary, probes = analyze(read_rows(root / "bridge-client.csv"), hosts,
                              read_task_reports(root / "events.jsonl"))
    wait_file = root / "bridge-host-waits.csv"
    waits = None
    if wait_file.exists():
        waits = HostWaits(read_rows(wait_file))
        attach_host_waits(probes, hosts, waits)
        summary["host_wait_trace"] = {"rows": len(waits.begins), "dropped_rows": waits.dropped,
                                      "start_qpc": waits.begins[0], "end_qpc": waits.ends[-1]}
    if args.chromium_trace:
        result = json.loads((root / "result.json").read_text(encoding="utf-8-sig"))
        renderers = {int(pid) for phase in result["phases"] for key in ("process_baseline", "process_final")
                     for pid, process in phase[key].items() if process.get("role") == "renderer"}
        trace = json.loads(args.chromium_trace.read_text(encoding="utf-8-sig"))
        summary["chromium_marked_probes"] = attach_chromium(probes, hosts, trace, renderers, waits)
    (root / "bridge-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    with (root / "bridge-probes.jsonl").open("w", encoding="utf-8") as out:
        for probe in probes:
            print(json.dumps(probe, separators=(",", ":")), file=out)
    print(f"{len(probes)} bridge probes: {root / 'bridge-summary.json'}")


if __name__ == "__main__":
    main()
