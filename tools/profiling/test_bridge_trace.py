import unittest

from summarize_bridge import analyze, attach_chromium, HostWaits


# Use different epochs for QPC and each document's clock. All synthetic times
# within a probe are exact multiples of 100 microseconds.
def probe(number, origin=12_345_678, offset=7_000_000, delay=None, counted=1):
    sequence = ("send", "read", "dispatch", "post", "js_receive", "js_send",
                "callback", "enqueue", "write", "received", "drained")
    now = 10_000_000_000 + number * 100_000
    times = {}
    for stage in sequence:
        now += 200 + (50_000 if stage == delay else 0)
        times[stage] = now
    client = {k: times[k] for k in ("send", "received", "drained")}
    client.update(id=number, phase="canvas", qpc_hz=1_000_000, written=times["send"] + 50,
                  page_origin_ms=origin, page_received_ms=times["js_receive"] / 1000 - offset,
                  page_sent_ms=times["js_send"] / 1000 - offset, in_budget_window=counted)
    hosts = [{"id": number, "stage": k, "qpc": times[k]}
             for k in ("read", "dispatch", "post", "callback", "enqueue", "write")]
    hosts.append({"id": number, "stage": "post_returned", "qpc": times["post"] + 50})
    return client, hosts


class BridgeTraceTests(unittest.TestCase):
    def test_renderer_send_and_native_wait_share_clock(self):
        host = [dict(id=7, stage="post", qpc=10_000), dict(id=7, stage="callback", qpc=70_000)]
        sample = dict(id=7, qpc_hz=1_000_000)
        def event(name, ts, cat):
            return dict(pid=4, tid=5, ph="I", name=name, ts=ts, cat=cat)
        events = [event("osfui.pong.7.begin", 11_000, "blink.user_timing"),
                  event("Send mojo message", 11_050, "toplevel.flow"),
                  event("osfui.pong.7", 11_150, "blink.user_timing")]
        trace = {"metadata":{"clock-domain":"WIN_QPC"}, "traceEvents":events}
        waits = HostWaits([dict(start_qpc=11_000, end_qpc=69_000, dropped_rows=0),
                           dict(start_qpc=71_000, end_qpc=72_000, dropped_rows=0)])
        self.assertEqual(attach_chromium([sample], host, trace, {4}, waits), 1)
        self.assertAlmostEqual(sample["chromium_ms"]["renderer_mojo_send_to_callback"], 58.95)
        self.assertAlmostEqual(sample["chromium_ms"]["host_wait_after_renderer_mojo_send"], 57.95)
        events.append(event("Send mojo message", 11_080, "toplevel.flow"))
        attach_chromium([sample], host, trace, {4}, waits)
        self.assertNotIn("renderer_mojo_send_to_callback", sample["chromium_ms"])
        with self.assertRaises(ValueError): attach_chromium([sample], host, trace, {6})
        trace["metadata"]["clock-domain"] = "unknown"
        with self.assertRaises(ValueError): attach_chromium([sample], host, trace, {4})

    def test_message_wait_intersection(self):
        rows = [dict(start_qpc=b, end_qpc=e, dropped_rows=0) for b,e in [(100,140),(150,170),(200,230)]]
        waits = HostWaits(rows)
        self.assertEqual(waits.overlap(130,205),35)
        self.assertEqual(waits.overlap(140,150),0)
        self.assertIsNone(waits.overlap(50,140))
        prefix = HostWaits([dict(rows[0], dropped_rows=2)])
        self.assertEqual(prefix.dropped, 2)
        self.assertIsNone(prefix.overlap(139,141))
        for invalid in ([], list(reversed(rows)), [dict(rows[0], dropped_rows=-1)]):
            with self.assertRaises(ValueError):
                HostWaits(invalid)

    def test_each_delay_is_assigned_to_its_boundary(self):
        endpoints = {"read": "send_to_read", "dispatch": "read_to_dispatch",
                     "post": "dispatch_to_post", "js_receive": "post_to_js_estimate",
                     "js_send": "js_echo", "callback": "js_to_callback_estimate",
                     "enqueue": "callback_to_enqueue", "write": "enqueue_to_write",
                     "received": "write_to_received", "drained": "received_to_drained"}
        fixtures = [probe(1)]
        fixtures.extend(probe(i, delay=stage) for i, stage in enumerate(endpoints, 2))
        # A new document can have a completely different page clock offset.
        fixtures += [probe(20, 98_765_432, 3_000_000), probe(21, 98_765_432, 3_000_000, "callback")]
        clients, hosts = zip(*fixtures)
        summary, rows = analyze(clients, sum(hosts, []))
        self.assertEqual(summary["phases"]["canvas"]["complete"], len(rows))
        self.assertEqual(len(summary["page_clock_half_interval_ms"]), 2)
        for row, raised in zip(rows[1:len(endpoints)+1], endpoints.values()):
            with self.subTest(stage=raised):
                for span in endpoints.values():
                    self.assertAlmostEqual(row["spans_ms"][span], 50.2 if span == raised else .2, places=5)
                self.assertAlmostEqual(row["page_clock_half_interval_ms"], .2, places=5)
        self.assertAlmostEqual(rows[-1]["spans_ms"]["js_to_callback_estimate"], 50.2, places=5)

    def test_late_and_missing_replies_remain_visible(self):
        on_time, first_stages = probe(1)
        late, second_stages = probe(2, counted=0)
        missing, _ = probe(3, counted=0)
        missing.update(received=0, drained=0, page_origin_ms=0, page_received_ms=0, page_sent_ms=0)
        summary, rows = analyze([on_time, late, missing], first_stages + second_stages)
        phase = summary["phases"]["canvas"]
        self.assertEqual((phase["sent"], phase["complete"], phase["late_echoes"], phase["missing_echoes"]),
                         (3, 2, 1, 1))
        self.assertIn("received", rows[-1]["missing"])
        self.assertNotIn("send_to_received", rows[-1]["spans_ms"])

    def test_missing_required_instrumentation_fails(self):
        client, stages = probe(1)
        with self.assertRaisesRegex(ValueError, "No matched"):
            analyze([client], [])
        client["page_origin_ms"] = 0
        with self.assertRaisesRegex(ValueError, "No matched"):
            analyze([client], stages)

    def test_long_task_uses_page_clock_and_discloses_missing_coverage(self):
        baseline, hosts = probe(1)
        stalled, stalled_hosts = probe(2, delay="js_receive")
        later, later_hosts = probe(3, delay="js_receive")
        received = stalled["page_received_ms"]
        report = {"time_origin_ms": stalled["page_origin_ms"], "supported": True, "dropped": 0,
                  "from_ms": received-51, "through_ms": received+1,
                  "entries": [[received-49.5, 50, "self"]],
                  "post_returns": [[2, stalled["page_sent_ms"]+.1]]}
        summary, rows = analyze([baseline, stalled, later], hosts + stalled_hosts + later_hosts, [report])
        comparisons = [r["page_long_tasks_during_delivery"] for r in rows]
        self.assertEqual([c["covered"] for c in comparisons], [False, True, False])
        self.assertAlmostEqual(comparisons[1]["entries"][0]["overlap_ms"], 49.5)
        self.assertAlmostEqual(rows[1]["spans_ms"]["js_send_to_post_returned"], .1)
        self.assertAlmostEqual(rows[1]["spans_ms"]["page_post_returned_to_callback_estimate"], .1)
        self.assertEqual(summary["phases"]["canvas"]["page_long_tasks"],
                         {"probes_with_coverage": 1, "probes_overlapping_reported_task": 1})


if __name__ == "__main__":
    unittest.main()
