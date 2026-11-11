"""M7 Task 15a: the phase-D timing case without a scope or a device (Gate D's two tiers, Decision 36).

The verdict is fail-closed: hil_measure.validate_timing is the only constructor of a TimingEvidence and judge_timing the
only source of a pass. RULES below is one table with a fixture per rule that violates only that rule (none may pass);
EvidenceRemoved drops every required field in turn (each must give "incomplete").

Run: cd scripts/hil && python3 -m unittest -q test_hil_timing (pytest collects the same TestCase classes).
"""

import copy
import datetime
import gzip
import json
import math
import os
import sys
import tempfile
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # run as a file too

import hil_cases
import hil_host
import hil_measure as hm
import run

HERE = os.path.dirname(os.path.abspath(__file__))
SAMPLE = os.path.join(HERE, "fixtures", "timing-live-sample.json.gz")
S = 1_000_000_000


def load_raw():
    with gzip.open(SAMPLE, "rt") as f:
        return json.load(f)["raw"]


def trimmed(raw=None):
    """The sample after Gate D's trim step: the device trim moves every edge by commonDelay - measured mean."""
    r = copy.deepcopy(raw or load_raw())
    mean = sum(r["offsetsMs"]) / len(r["offsetsMs"])
    step = hm.device_trim_after_measurement(0.0, mean, r["snapshots"][-1]["bridge"]["commonDelayMs"])
    r["offsetsMs"] = [x + step for x in r["offsetsMs"]]
    r["config"]["deviceTrimMs"] = step
    return r


def bump(r, k_from, dotted, delta, k_to=None):
    """Adds delta to a cumulative counter (a dotted path in the snapshot) in snapshots k_from .. k_to."""
    for snap in r["snapshots"][k_from:k_to]:
        node = snap
        keys = dotted.split(".")
        for key in keys[:-1]:
            node = node[key]
        node[keys[-1]] += delta


def setv(r, k_from, dotted, value, k_to=None):
    for snap in r["snapshots"][k_from:k_to]:
        node = snap
        keys = dotted.split(".")
        for key in keys[:-1]:
            node = node[key]
        node[keys[-1]] = value


def loss(r, k, reason="dropout", n=1):
    bump(r, k, "timeline.losses", n)
    bump(r, k, "timeline.locks", n)
    bump(r, k, "timeline.lossesBy." + reason, n)


EPOCH = 1_800_000_000 * S   # the scope path's wall clock (snapshots.log stamps)


def stamp(t_ns):
    d = datetime.datetime.fromtimestamp(t_ns / 1e9, datetime.timezone(datetime.timedelta(hours=-8)))
    return d.strftime("%Y-%m-%dT%H:%M:%S.") + "%03d" % (d.microsecond // 1000) + d.strftime("%z")


def log_lines(r, shift, label="smoke-clock"):
    out = ["%s dispose main=1 editorOpen=0" % stamp(shift)]
    for s in r["snapshots"]:
        snap = {"instance": {"label": label}, "bridge": s["bridge"], "timeline": s["timeline"]}
        out.append("%s %s" % (stamp(s["t_ns"] + shift), json.dumps(snap)))
        other = {"instance": {"label": "other"}, "bridge": s["bridge"], "timeline": s["timeline"]}
        out.append("%s %s" % (stamp(s["t_ns"] + shift), json.dumps(other)))
    return out


def as_scope(r):
    """The same run on the --timing-scope path: the snapshots from the plug-in's snapshots log, no host."""
    s = copy.deepcopy(r)
    shift = EPOCH - r["startNs"]
    s.update(path="scope", host=None, startNs=r["startNs"] + shift,
             offsetTimesNs=[t + shift for t in r["offsetTimesNs"]],
             snapshots=hm.snapshots_from_log(log_lines(r, shift), "smoke-clock"))
    return s


def verdicts(res):
    return res["ship"]["verdict"], res["diagnostic"]["verdict"]


def has(res, tier, text):
    return any(text in x for x in res[tier]["reasons"])


def both(r):
    """The live and the scope path's results for one run."""
    return hm.evaluate_timing(r), hm.evaluate_timing(as_scope(r))


class SampleReplay(unittest.TestCase):
    def test_sample_stats_and_the_untrimmed_residual(self):
        res = hm.evaluate_timing(load_raw())
        self.assertEqual(res["evidence"], "complete")
        self.assertAlmostEqual(res["stats"]["meanMs"], 1.30, places=9)
        self.assertAlmostEqual(res["stats"]["rmsMs"], 0.010, places=9)
        self.assertAlmostEqual(res["stats"]["p2pMs"], 0.020, places=9)
        self.assertEqual(res["stats"]["n"], 200)
        self.assertAlmostEqual(res["residualMs"], 0.30, places=9)
        self.assertFalse(has(res, "diagnostic", "jitter"))   # diagnostic jitter met
        self.assertEqual(verdicts(res), ("fail", "fail"))   # |offset - commonDelay| 0.30 ms fails both until the trim
        self.assertTrue(has(res, "ship", "residual +0.30 ms"))
        self.assertEqual(len(res["ship"]["reasons"]), 1)

    def test_after_the_trim_both_tiers_pass_on_both_paths(self):
        r = trimmed()
        self.assertAlmostEqual(r["config"]["deviceTrimMs"], -0.30, places=9)
        for res in both(r):
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
            self.assertAlmostEqual(res["residualMs"], 0.0, places=9)
            self.assertEqual(res["counters"]["maxBlocksPerCycle"], 1)

    def test_04_ms_peak_to_peak_passes_ship_and_misses_diagnostic(self):
        r = trimmed()
        r["offsetsMs"] = [1.0 + (0.2 if i % 2 else -0.2) for i in range(200)]
        for res in both(r):
            self.assertAlmostEqual(res["stats"]["p2pMs"], 0.4, places=9)
            self.assertEqual(verdicts(res), ("pass", "fail"))
            self.assertTrue(has(res, "diagnostic", "jitter"))

    def test_a_loss_and_relock_fails_both_tiers_although_no_snapshot_is_held(self):
        r = trimmed()
        loss(r, 60)
        for res in both(r):
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertTrue(has(res, "ship", "relocked"))
            self.assertEqual(res["losses"][0]["reasons"], {"dropout": 1})

    def test_a_loss_inside_the_warm_up_is_the_baseline(self):
        r = trimmed()
        loss(r, 1)
        self.assertEqual(verdicts(hm.evaluate_timing(r)), ("pass", "pass"))

    def test_the_snapshots_log_keeps_only_the_label_and_the_window(self):
        r = trimmed()
        shift = EPOCH - r["startNs"]
        lines = log_lines(r, shift)
        self.assertEqual(len(hm.snapshots_from_log(lines, "smoke-clock")), 121)
        within = hm.snapshots_from_log(lines, "smoke-clock", EPOCH + 10 * S, EPOCH + 20 * S)
        self.assertEqual([round((s["t_ns"] - EPOCH) / S) for s in within], list(range(10, 21)))
        self.assertEqual(hm.parse_stamp_ns("2026-11-11T14:02:03.125-0800"),
                         int(datetime.datetime(2026, 11, 11, 22, 2, 3, 125000, datetime.timezone.utc).timestamp() * 1e9))
        self.assertIsNone(hm.parse_stamp_ns("not a stamp"))


class CodexGate(unittest.TestCase):
    """The Codex gate's reproductions on 8f1378a (scratchpad codexGate15a.md), one test each."""

    def test_1_missing_timeline_counters_are_incomplete_not_zero(self):
        for key in ("losses", "lossesBy", "liveBreaks", "liveGeneration", "maxBlocksPerCycle"):
            r = trimmed()
            for s in r["snapshots"]:
                del s["timeline"][key]
            res = hm.evaluate_timing(r)
            self.assertEqual(res["ship"]["verdict"], "incomplete", key)
        r = trimmed()   # a mismatch hidden by removing snapshot 60's losses and lossesBy.mismatch
        loss(r, 60, "mismatch")
        del r["snapshots"][60]["timeline"]["losses"]
        del r["snapshots"][60]["timeline"]["lossesBy"]["mismatch"]
        res = hm.evaluate_timing(r)
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        self.assertTrue(has(res, "ship", "timeline.losses"))
        self.assertTrue(has(res, "ship", "timeline.lossesBy.mismatch"))

    def test_2_a_failed_native_host_cannot_pass(self):
        for host, text in (({"exit": 1}, "rb_hil exited 1"), ({"faults": ["generation changed"]}, "rb_hil fault"),
                           ({"errors": ["not ready"]}, "rb_hil error"), ({"completed": False}, "done event")):
            r = trimmed()
            r["host"].update(host)
            res = hm.evaluate_timing(r)
            self.assertEqual(verdicts(res), ("fail", "fail"), host)
            self.assertTrue(has(res, "ship", text))
        r = trimmed()
        r["host"]["exit"] = 1
        del r["offsetsMs"][5:]   # incomplete evidence too: still a fail, not "incomplete"
        r["offsetTimesNs"] = r["offsetTimesNs"][:5]
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "fail")

    def test_2_the_runner_keeps_rb_hil_s_faults_and_exit(self):
        r = trimmed()
        host = FakeTimingHost(r, exit_code=1, extra=[{"ev": "fault", "t_ns": 0, "what": "generation changed"}])
        args = run.parse_args(["--timing-live", "--edges", "30"])
        with tempfile.TemporaryDirectory() as d:
            res = run.timing_live_one(args, FakeTimingScope(r["offsetsMs"][:30]), lambda: host, d, 256, 48000.0, -0.3,
                                      sleep=lambda s: None, log=lambda *a: None, now_ns=FakeClock(r).now)
        self.assertEqual(res["ship"]["verdict"], "fail")
        self.assertTrue(has(res, "ship", "rb_hil fault: generation changed"))
        self.assertTrue(has(res, "ship", "rb_hil exited 1"))

    def test_3_a_clock_missing_every_other_pulse_fails(self):
        scope = FakeTimingScope([1.0], missing_every=2)
        cap = run.capture_edges(scope, 20, 1.0, sleep=lambda s: None)
        self.assertEqual(cap["missing"], 10)
        self.assertEqual(len(cap["offsetsMs"]), 10)
        r = trimmed()
        r["offsetsMs"], r["offsetTimesNs"] = r["offsetsMs"][:10], r["offsetTimesNs"][:10]
        r["edgesRequested"], r["pulses"] = 10, {"missing": 10, "duplicate": 0}
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("fail", "fail"))
        self.assertTrue(has(res, "ship", "missing clock pulses: 10"))

    def test_3_an_extra_clock_edge_is_a_duplicate_not_ignored(self):
        ch1 = pulse_wave(-0.001, 0.011, 6000, [(0.0, 0.001)], level=2.0)
        ch2 = pulse_wave(-0.001, 0.011, 6000, [(0.001, 0.0015), (0.004, 0.002)])
        self.assertEqual(hm.classify_capture(ch1, ch2)["kind"], "duplicate")
        offs, missing, dups, strays = hm.pair_clicks([0.0], [0.001, 0.004])
        self.assertEqual((offs, missing, dups), ([], 0, 1))

    def test_4_an_undersized_capture_is_incomplete(self):
        scope = FakeTimingScope([1.0], fail_after=1)
        cap = run.capture_edges(scope, 200, 1.0, sleep=lambda s: None)
        self.assertEqual(len(cap["offsetsMs"]), 1)
        self.assertEqual(cap["requested"], 200)
        self.assertGreater(len(cap["acquisitionFailures"]), 0)
        r = trimmed()
        r["offsetsMs"], r["offsetTimesNs"] = r["offsetsMs"][:1], r["offsetTimesNs"][:1]
        r["acquisitionFailures"] = ["did not arm"] * 419
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("incomplete", "incomplete"))
        self.assertTrue(has(res, "ship", "1 of 200 requested edges measured"))

    def test_5_scope_mode_corroborates_by_adjacent_intervals_too(self):
        r = trimmed()
        bump(r, 10, "timeline.liveBreaks", 1)   # a break at 10 s ...
        loss(r, 60)                              # ... does not corroborate a loss at 60 s
        live, scope = both(r)
        self.assertTrue(has(live, "ship", "relocked"))
        self.assertTrue(has(scope, "ship", "relocked"))
        self.assertEqual(verdicts(live), verdicts(scope))

    def test_6_scope_mode_checks_the_held_fraction(self):
        r = trimmed()
        setv(r, 40, "timeline.held", True, 50)   # held in 10 of 120 snapshots, recovered afterwards
        for res in both(r):
            self.assertTrue(has(res, "ship", "held in 8.3% of the steady snapshots"), res["ship"]["reasons"])

    def test_7_corroboration_is_a_maximum_matching(self):
        r = trimmed()
        loss(r, 60)
        loss(r, 61)
        bump(r, 59, "timeline.liveBreaks", 1)
        bump(r, 60, "timeline.liveBreaks", 1)
        for res in both(r):
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
            self.assertEqual(res["genuineBreaks"], 2)

    def test_8_non_finite_inputs_are_rejected(self):
        with self.assertRaises(SystemExit):
            quiet(run.parse_args, ["--timing-scope", "--label", "x", "--common-delay-ms", "nan"])
        for v in ("inf", "-inf", "nan"):
            with self.assertRaises(SystemExit):
                quiet(run.parse_args, ["--timing-live", "--device-trim-ms", v])
        r = trimmed()
        r["offsetsMs"][17] = float("nan")
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete")
        r = trimmed()
        setv(r, 30, "bridge.commonDelayMs", float("nan"), 31)
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete")
        r = trimmed()
        r["offsetsMs"] = [6.0] * 200
        setv(r, 0, "bridge.commonDelayMs", float("nan"))
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete")

    def test_8_edges_from_with_a_nan_is_incomplete(self):
        with tempfile.TemporaryDirectory() as d:
            res = run_scope_cli(d, edges={"offsetsMs": [1.0, float("nan")]})
        self.assertEqual(res["ship"]["verdict"], "incomplete")

    def test_9_a_late_first_snapshot_never_becomes_the_baseline(self):
        r = trimmed()
        r["snapshots"] = r["snapshots"][2:]   # the first snapshot at 2 s ...
        bump(r, 0, "bridge.late", 1)          # ... already holding a late increment, a mismatch and a tap restart
        loss(r, 0, "mismatch")
        bump(r, 0, "timeline.liveGeneration", 1)
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("incomplete", "incomplete"))
        self.assertTrue(has(res, "ship", "no snapshot in the warm-up"))

    def test_10_a_deliberate_buffer_change_is_a_restart_with_a_relock(self):
        r = restart_run()
        r["operations"] = [{"t_s": 60.5, "what": "buffer"}]
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
        self.assertEqual(len(res["segments"]), 2)
        self.assertTrue(any("restarted once" in n for n in res["notes"]))
        self.assertEqual(res["counters"]["late"], 0)   # the bridge's counters restart with the engine: no wrap read

    def test_10_the_same_restart_without_its_operation_fails(self):
        res = hm.evaluate_timing(restart_run())
        self.assertTrue(has(res, "ship", "engine restarted (bridge.generation changed)"))
        self.assertTrue(has(res, "ship", "liveGeneration changed"))

    def test_10_an_operation_without_its_restart_or_its_relock_fails(self):
        r = trimmed()
        r["operations"] = [{"t_s": 60.5, "what": "buffer"}]
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "the engine restarted 0 times"))
        r = restart_run()
        r["operations"] = [{"t_s": 60.5, "what": "buffer"}]
        setv(r, 61, "timeline.held", True)
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "not locked again"))
        r = restart_run()
        r["operations"] = [{"t_s": 60.5, "what": "buffer"}]
        bump(r, 90, "bridge.generation", 1)   # a second, unexpected restart later still fails
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "engine restarted (bridge.generation changed) at 90.0 s"))

    def test_10_the_cli_records_timed_operations(self):
        a = run.parse_args(["--timing-scope", "--label", "x", "--operation", "62.5=buffer", "--operation",
                            "14:02:03=freeze,20"])
        start = int(datetime.datetime(2026, 11, 11, 14, 1, 0).timestamp() * 1e9)
        ops = run.timed_operations(a.operation, start)
        self.assertEqual(ops[0], {"t_s": 62.5, "what": "buffer"})
        self.assertEqual(ops[1], {"t_s": 63.0, "what": "freeze", "duration_s": 20.0})
        with self.assertRaises(SystemExit):
            quiet(run.parse_args, ["--timing-scope", "--label", "x", "--operation", "62.5=dance"])

    def test_11_counters_are_unsigned_32_bit(self):
        r = trimmed()
        setv(r, 0, "timeline.losses", 4294967295)
        setv(r, 60, "timeline.losses", 0)   # one uncorroborated loss across the wrap
        setv(r, 60, "timeline.locks", 2)
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "relocked: 1"))
        r = trimmed()
        setv(r, 0, "timeline.liveBreaks", 4294967295)
        setv(r, 60, "timeline.liveBreaks", 0)   # the break counter wraps during a corroborated loss
        loss(r, 60)
        self.assertEqual(verdicts(hm.evaluate_timing(r)), ("pass", "pass"))
        r = trimmed()
        setv(r, 0, "bridge.pushFailures", 4294967295)
        setv(r, 50, "bridge.pushFailures", 0)
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "push failures: 1"))
        r = trimmed()
        setv(r, 50, "bridge.cuts", -1)   # not a uint32: invalid evidence
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete")


def restart_run():
    """The sample with an engine restart at 61 s: the bridge's generation and counters restart, the tap restarts, the
    frame lock is lost at 61 s (new timeline) and locked again at 62 s."""
    r = trimmed()
    setv(r, 61, "bridge.generation", 4)
    bump(r, 0, "bridge.late", 7, 61)   # counters of the old start; the new start counts from 0
    bump(r, 61, "timeline.liveGeneration", 1)
    loss(r, 61, "newTimeline")
    setv(r, 61, "timeline.held", True, 62)
    return r


def quiet(fn, *a):
    with open(os.devnull, "w") as devnull:
        old, sys.stderr = sys.stderr, devnull
        try:
            return fn(*a)
        finally:
            sys.stderr = old


def run_scope_cli(d, edges=None, extra=(), label="smoke-clock"):
    """run.py --timing-scope --edges-from on a scratch snapshots log of the trimmed sample; the run's result."""
    r = trimmed()
    shift = EPOCH - r["startNs"]
    logp = os.path.join(d, "snapshots.log")
    with open(logp, "w") as f:
        f.write("\n".join(log_lines(r, shift)) + "\n")
    saved = {"offsetsMs": r["offsetsMs"], "offsetTimesNs": [t + shift for t in r["offsetTimesNs"]],
             "edgesRequested": 200, "pulses": {"missing": 0, "duplicate": 0}, "acquisitionFailures": [],
             "startNs": EPOCH, "endNs": EPOCH + 102 * S}
    saved.update(edges or {})
    ep = os.path.join(d, "edges.json")
    with open(ep, "w") as f:
        json.dump(saved, f)
    out = os.path.join(d, "out")
    argv = ["--timing-scope", "--edges-from", ep, "--snapshots-log", logp, "--label", label, "--out", out,
            "--live-buffer", "256"] + list(extra)
    with open(os.devnull, "w") as devnull:
        old, sys.stdout = sys.stdout, devnull
        try:
            run.main(argv)
        finally:
            sys.stdout = old
    with open(os.path.join(out, "timing-report.json")) as f:
        return json.load(f)["runs"][0]


# ---- One table: every rule, a fixture that violates only it; none may pass ----

def _offsets(r, f):
    r["offsetsMs"] = [f(i, x) for i, x in enumerate(r["offsetsMs"])]


RULES = [
    ("ship jitter", lambda r: _offsets(r, lambda i, x: 1.0 + (0.26 if i % 2 else -0.26)), "jitter 0.520 ms"),
    ("ship residual", lambda r: _offsets(r, lambda i, x: x + 0.25), "residual +0.25 ms"),
    ("diagnostic jitter", lambda r: _offsets(r, lambda i, x: 1.0 + (0.03 if i % 2 else -0.03)), "jitter 30.0 us RMS"),
    ("diagnostic residual", lambda r: _offsets(r, lambda i, x: x + 0.15), "beyond +-0.1 ms"),
    ("late", lambda r: bump(r, 40, "bridge.late", 2), "late: 2"),
    ("dropped", lambda r: bump(r, 40, "bridge.dropped", 3), "dropped: 3"),
    ("pushFailures", lambda r: bump(r, 40, "bridge.pushFailures", 1), "push failures: 1"),
    ("cuts with nothing dropped", lambda r: bump(r, 40, "bridge.cuts", 1), "cuts: 1"),
    ("cutFenced", lambda r: bump(r, 40, "bridge.cutFenced", 2), "cutFenced: 2"),
    ("uncorroborated loss", lambda r: loss(r, 60), "relocked: 1"),
    ("corroborated rewind", lambda r: (loss(r, 60, "rewind"), bump(r, 60, "timeline.liveBreaks", 1)), "rewind: 1"),
    ("corroborated mismatch", lambda r: (loss(r, 60, "mismatch"), bump(r, 60, "timeline.liveBreaks", 1)), "mismatch: 1"),
    ("tap restart", lambda r: bump(r, 60, "timeline.liveGeneration", 1), "liveGeneration changed"),
    ("engine restart", lambda r: bump(r, 60, "bridge.generation", 1), "engine restarted"),
    ("held over 1 %", lambda r: setv(r, 50, "timeline.held", True, 52), "held in 1.7%"),
    ("not locked at the end", lambda r: setv(r, 120, "timeline.held", True), "not locked at the end"),
    ("missing pulses", lambda r: r["pulses"].update(missing=1), "missing clock pulses: 1"),
    ("duplicate edges", lambda r: r["pulses"].update(duplicate=1), "duplicate clock edges: 1"),
    ("rb_hil exit", lambda r: r["host"].update(exit=2), "rb_hil exited 2"),
    ("rb_hil fault", lambda r: r["host"].update(faults=["render order changed"]), "rb_hil fault"),
    ("rb_hil error", lambda r: r["host"].update(errors=["timeout"]), "rb_hil error"),
    ("rb_hil without done", lambda r: r["host"].update(completed=False), "done event"),
    ("restart operation without a restart", lambda r: r.update(operations=[{"t_s": 60.5, "what": "latency"}]),
     "restarted 0 times"),
    ("short capture", lambda r: (r["offsetsMs"].pop(), r["offsetTimesNs"].pop()), "199 of 200"),
    ("no warm-up baseline", lambda r: r.update(snapshots=r["snapshots"][2:]), "no snapshot in the warm-up"),
    ("no snapshot after the last edge", lambda r: r.update(snapshots=r["snapshots"][:100]), "no snapshot after the last edge"),
    ("non-finite offset", lambda r: r["offsetsMs"].__setitem__(3, float("inf")), "not a finite number"),
    ("commonDelay changes in a segment", lambda r: setv(r, 70, "bridge.commonDelayMs", 1.5), "commonDelay changed"),
    ("not foreign", lambda r: setv(r, 70, "bridge.foreign", False, 71), "not foreign"),
    ("unknown operation", lambda r: r.update(operations=[{"t_s": 3.0, "what": "dance"}]), "operation 1"),
]


class RuleTable(unittest.TestCase):
    def test_the_base_fixture_passes(self):
        self.assertEqual(verdicts(hm.evaluate_timing(trimmed())), ("pass", "pass"))

    def test_every_rule_violated_alone_never_passes(self):
        diagnostic_only = ("diagnostic jitter", "diagnostic residual")
        for name, mutate, text in RULES:
            r = trimmed()
            mutate(r)
            res = hm.evaluate_timing(r)
            tier = "diagnostic" if name in diagnostic_only else "ship"
            self.assertNotEqual(res[tier]["verdict"], "pass", name)
            self.assertTrue(has(res, tier, text), (name, res[tier]["reasons"]))

    def test_every_rule_on_the_scope_path_too(self):
        for name, mutate, text in RULES:
            if name.startswith("rb_hil"):
                continue   # no host on the scope path
            r = trimmed()
            mutate(r)
            res = hm.evaluate_timing(as_scope(r))
            tier = "diagnostic" if name.startswith("diagnostic") else "ship"
            self.assertNotEqual(res[tier]["verdict"], "pass", name)


class EvidenceRemoved(unittest.TestCase):
    """Dropping any single required field from a passing fixture gives "incomplete"."""

    def test_each_snapshot_field(self):
        for key in hm.SNAPSHOT_REQUIRED:
            r = trimmed()
            node = r["snapshots"][60]
            parts = key.split(".")
            for p in parts[:-1]:
                node = node[p]
            del node[parts[-1]]
            res = hm.evaluate_timing(r)
            self.assertEqual(verdicts(res), ("incomplete", "incomplete"), key)
            self.assertTrue(has(res, "ship", key), (key, res["ship"]["reasons"]))

    def test_each_run_field(self):
        for key in ("path", "startNs", "edgesRequested", "offsetsMs", "offsetTimesNs", "pulses", "acquisitionFailures",
                    "snapshots", "host"):
            r = trimmed()
            del r[key]
            self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete", key)
        for key in hm.HOST_REQUIRED:
            r = trimmed()
            del r["host"][key]
            self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete", key)
        for key in ("missing", "duplicate"):
            r = trimmed()
            del r["pulses"][key]
            self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete", key)

    def test_judge_takes_only_validated_evidence(self):
        with self.assertRaises(TypeError):
            hm.judge_timing({"segments": []})
        with self.assertRaises(TypeError):
            hm.TimingEvidence(object(), path="live")


class Losses(unittest.TestCase):
    """Gate D's rule for genuine breaks of Live's device (previous, same or following interval; one break, one loss)."""

    def test_corroborated_in_the_same_previous_or_following_interval_passes(self):
        for k_break in (59, 60, 61):
            r = trimmed()
            loss(r, 60, "stale" if k_break == 59 else "dropout")
            bump(r, k_break, "timeline.liveBreaks", 1)
            res = hm.evaluate_timing(r)
            self.assertEqual(verdicts(res), ("pass", "pass"), (k_break, res["ship"]["reasons"]))
            self.assertEqual(res["genuineBreaks"], 1)

    def test_two_intervals_away_gaps_and_reanchors_do_not_corroborate(self):
        for mutate in (lambda r: bump(r, 62, "timeline.liveBreaks", 1), lambda r: bump(r, 60, "timeline.liveGaps", 3),
                       lambda r: bump(r, 60, "timeline.filter.liveReanchors", 1)):
            r = trimmed()
            loss(r, 60)
            mutate(r)
            self.assertTrue(has(hm.evaluate_timing(r), "ship", "relocked"))

    def test_one_break_corroborates_one_loss(self):
        r = trimmed()
        loss(r, 60, n=2)
        bump(r, 60, "timeline.liveBreaks", 1)
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "relocked: 1"))

    def test_a_count_at_the_review_threshold_passes_with_the_flag(self):
        r = trimmed()   # 15 minutes at Live buffer 256: mean 0.885, threshold 5
        for k, snap in enumerate(r["snapshots"]):
            snap["t_ns"] = r["startNs"] + (int(k * 7.5 * S) if k > 1 else k * S // 2)
        r["offsetTimesNs"] = [r["startNs"] + 2 * S + i * 4 * S for i in range(200)]
        for k in (20, 40, 60, 80, 100):
            loss(r, k)
            bump(r, k, "timeline.liveBreaks", 1)
        res = hm.evaluate_timing(r)
        self.assertEqual(res["reviewThreshold"], 5)
        self.assertEqual(res["genuineBreaks"], 5)
        self.assertTrue(res["reviewFlag"])
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])

    def test_a_freeze_excuses_its_hold(self):
        r = trimmed()
        loss(r, 60)
        setv(r, 60, "timeline.held", True, 63)
        r["operations"] = [{"t_s": 59.5, "what": "freeze", "duration_s": 5.0}]
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
        self.assertEqual(res["losses"][0]["by"], ["operation: freeze"])


class Numbers(unittest.TestCase):
    def test_the_trim_function_on_test_alignment_cpp_s_procedure_vectors(self):
        self.assertAlmostEqual(hm.device_trim_after_measurement(0.0, 9.13, 8.83), -0.30, places=9)
        common = 8.83
        for u in (0.30, -0.25, 1.7):
            measure = lambda trim: common + trim + u   # noqa: E731
            t = hm.device_trim_after_measurement(0.0, measure(0.0), common)
            self.assertAlmostEqual(t, -u, places=9)
            self.assertAlmostEqual(measure(t), common, places=9)
            self.assertAlmostEqual(hm.device_trim_after_measurement(0.4, measure(0.4), common), -u, places=9)
        self.assertEqual(hm.device_trim_after_measurement(0.0, 200.0, 8.83), -50.0)
        self.assertEqual(hm.device_trim_after_measurement(0.2, float("nan"), 8.83), 0.2)
        self.assertEqual(hm.device_trim_after_measurement(0.2, 9.0, float("nan")), 0.2)

    # Gate D's four configurations (ES-8 64 and 256 frames at 48 and 44.1 kHz, the host's buffer 256), commonDelay from
    # engine/src/alignment.cpp with test_alignment.cpp's latencies (Decision 33's table, at fa3bbd5). The plan's Task 15a
    # text (Codex item 84) still names 8.83, 20.83, 9.21 and 21.92 ms: the code's values are used.
    GATE_D = (6.000, 16.833, 6.310, 18.322)

    def gate_d_runs(self, residual_of=lambda i: 0.0):
        out = []
        for i, cd in enumerate(self.GATE_D):
            r = trimmed()
            setv(r, 0, "bridge.commonDelayMs", cd)
            r["offsetsMs"] = [cd + residual_of(i) + (0.01 if j % 2 else -0.01) for j in range(200)]
            out.append(hm.evaluate_timing(r))
        return out

    def test_four_common_delays_with_zero_residual_pass(self):
        total = hm.evaluate_timing_runs(self.gate_d_runs())
        self.assertEqual(total["ship"]["verdict"], "pass", total["ship"]["reasons"])

    def test_one_residual_at_0_30_ms_fails_on_the_spread(self):
        total = hm.evaluate_timing_runs(self.gate_d_runs(lambda i: 0.30 if i == 2 else 0.0))
        self.assertIn("residuals differ by 0.30 ms (more than 0.2 ms)", total["ship"]["reasons"])

    def test_residuals_within_0_2_ms_agree(self):
        self.assertEqual(hm.evaluate_timing_runs(self.gate_d_runs(lambda i: 0.15 if i == 1 else 0.0))["ship"]["verdict"],
                         "pass")

    def test_an_incomplete_run_keeps_the_set_from_passing(self):
        runs = self.gate_d_runs()
        r = trimmed()
        del r["pulses"]
        runs.append(hm.evaluate_timing(r))
        self.assertEqual(hm.evaluate_timing_runs(runs)["ship"]["verdict"], "incomplete")
        self.assertEqual(hm.evaluate_timing_runs([])["ship"]["verdict"], "incomplete")

    def test_the_poisson_review_threshold(self):
        self.assertEqual(hm.poisson_review_threshold(0.15 * 15), 7)
        self.assertEqual(hm.poisson_review_threshold(0.059 * 15), 5)
        self.assertEqual(hm.clarett_break_rate(64), 0.15)
        self.assertEqual(hm.clarett_break_rate(256), 0.059)
        lam = 2.25
        tail = lambda n: 1 - sum(math.exp(-lam) * lam ** k / math.factorial(k) for k in range(n))   # noqa: E731
        self.assertLess(tail(7), 0.01)
        self.assertGreaterEqual(tail(6), 0.01)

    def test_the_late_anchor_margin_net_of_trims(self):
        self.assertAlmostEqual(hm.late_anchor_margin_ms(64, 48000, -0.5, 0.0), 2.0, places=9)
        self.assertAlmostEqual(hm.late_anchor_margin_ms(64, 48000, 0.4, 0.0), 2.5, places=9)
        self.assertAlmostEqual(hm.late_anchor_margin_ms(256, 48000, -0.3, -0.2), 256 / 48.0 - 0.5, places=9)
        res = hm.evaluate_timing(trimmed())
        self.assertAlmostEqual(res["lateAnchorMarginMs"], 256 / 48.0 - 0.30, places=9)
        self.assertTrue(any("net of trims" in n for n in res["notes"]))

    def test_notes_never_verdicts(self):
        r = trimmed()
        setv(r, 120, "timeline.maxBlocksPerCycle", 3)
        bump(r, 30, "timeline.filter.deviceReanchors", 1)
        bump(r, 30, "timeline.filter.tapEarlyStarts", 2)
        bump(r, 51, "bridge.late", 0)
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("pass", "pass"))
        self.assertTrue(any("maxBlocksPerCycle 3" in n for n in res["notes"]))
        self.assertTrue(any("deviceReanchors" in n for n in res["notes"]))
        self.assertTrue(any("tapEarlyStarts" in n for n in res["notes"]))
        self.assertEqual(res["filter"]["liveOutliers"], 7)


def pulse_wave(t0, t1, n, highs, level=5.0):
    """A waveform dict: 0 V with pulses [(start, width)] at `level`."""
    dt = (t1 - t0) / (n - 1)
    times = [t0 + i * dt for i in range(n)]
    volts = [level if any(s <= t < s + w for s, w in highs) else 0.0 for t in times]
    return {"times_s": times, "voltages_v": volts}


class Capture(unittest.TestCase):
    def test_a_capture_s_kinds(self):
        click = pulse_wave(-0.002, 0.022, 6000, [(0.0, 0.001)], level=2.0)
        ok = hm.classify_capture(click, pulse_wave(-0.002, 0.022, 6000, [(0.00683, 0.005)]))
        self.assertEqual(ok["kind"], "ok")
        self.assertAlmostEqual(ok["offset_s"], 0.00683, delta=6e-6)
        self.assertEqual(hm.classify_capture(click, pulse_wave(-0.002, 0.022, 6000, []))["kind"], "missing")
        two = pulse_wave(-0.002, 0.022, 6000, [(0.0, 0.001), (0.01, 0.001)], level=2.0)
        self.assertEqual(hm.classify_capture(two, pulse_wave(-0.002, 0.022, 6000, [(0.005, 0.003)]))["kind"], "acquisition")
        none = pulse_wave(-0.002, 0.022, 6000, [], level=2.0)
        self.assertEqual(hm.classify_capture(none, pulse_wave(-0.002, 0.022, 6000, [(0.005, 0.003)]))["kind"], "acquisition")

    def test_pairing_is_one_to_one(self):
        self.assertEqual(hm.pair_clicks([0.1, 0.6], [0.11, 0.609])[1:], (0, 0, 0))
        offs, missing, dups, strays = hm.pair_clicks([0.1, 0.6], [0.11])
        self.assertEqual((len(offs), missing, dups), (1, 1, 0))
        self.assertEqual(hm.pair_clicks([0.1], [0.4])[1:], (1, 0, 1))

    def test_a_timebase_that_holds_the_click_and_its_edge(self):
        self.assertEqual(hm.timing_timebase(6.0)[0], 0.001)
        self.assertEqual(hm.timing_timebase(18.322)[0], 0.002)
        self.assertEqual(hm.timing_timebase(40.0)[0], 0.005)

    def test_acquisition_failures_are_retried_and_bounded(self):
        scope = FakeTimingScope([1.0], fail_every=3)
        cap = run.capture_edges(scope, 30, 1.0, sleep=lambda s: None)
        self.assertEqual(len(cap["offsetsMs"]), 30)
        self.assertGreater(len(cap["acquisitionFailures"]), 0)
        scope = FakeTimingScope([1.0], fail_after=0)
        cap = run.capture_edges(scope, 30, 1.0, sleep=lambda s: None)
        self.assertEqual(cap["offsetsMs"], [])
        self.assertLessEqual(cap["attempts"], 2 * 30 + 20)


class Case(unittest.TestCase):
    def test_the_timing_case(self):
        c = hil_cases.timing_live_case(-0.3, click_out=2)
        self.assertEqual(c["envelope"]["clock"]["clockPort"], "es8.out1")
        self.assertEqual(c["params"], {"0": 0, "1": 5})
        self.assertEqual(c["transport"], {"playing": True, "tempo": 120, "ppq": 0})
        self.assertEqual(c["config"], {"deviceTrimMs": {"dev1": -0.3}, "liveDevice": {"channel": 2}})

    def test_its_config_is_topology_a_with_the_trim_and_the_click_s_reference_channel(self):
        owner = {"version": 2, "deviceName": "Clarett", "es5Enabled": True, "trimMs": 0.4}
        with tempfile.TemporaryDirectory() as d:
            cfg = hil_host.seed_config(hil_cases.timing_live_case(-0.3, click_out=2), d, owner=owner, repo=hil_cases.REPO)
        self.assertEqual(cfg["version"], 3)
        self.assertEqual(cfg["deviceTrimMs"], {"dev1": -0.3})
        self.assertEqual(cfg["trimMs"], 0.0)
        self.assertEqual(cfg["liveDevice"], {"uid": "", "name": "Clarett 8Pre", "channel": 2})
        for v2 in ("deviceName", "es8OutDeviceChannels", "es5Enabled"):
            self.assertNotIn(v2, cfg)


class Cli(unittest.TestCase):
    def test_timing_live_options(self):
        a = run.parse_args(["--timing-live", "--buffers", "64,256", "--rates", "44100,48000", "--device-trim-ms", "-0.3"])
        self.assertEqual(run.timing_configurations(a), [(64, 44100.0), (64, 48000.0), (256, 44100.0), (256, 48000.0)])
        self.assertEqual(run.timing_configurations(run.parse_args(["--timing-live", "--measure-trim"])), [(256, 48000.0)])

    def test_exclusions(self):
        for argv in (["--timing-live", "--timing-scope"], ["--timing-live", "--case", "pitch"], ["--timing-scope", "--ch2"],
                     ["--measure-trim"], ["--timing-scope"], ["--operation", "1=buffer"], ["--timing-live", "--label", "x"],
                     ["--timing-live", "--rates", "nan"], ["--timing-live", "--edges", "0"]):
            with self.assertRaises(SystemExit, msg=argv):
                quiet(run.parse_args, argv)


class FakeClock:
    """Monotonic time for the live runner's captures: one capture every 0.5 s from 2 s after go."""

    def __init__(self, r):
        self.t = r["startNs"] + 2 * S
        self.step = S // 2

    def now(self):
        t = self.t
        self.t += self.step // 4   # capture_edges reads the clock several times per capture
        return t


class FakeTimingScope:
    """Every capture holds one click and its edge offset_ms later; options: every k-th pulse missing, every k-th
    acquisition failing, every acquisition failing after the first n."""

    def __init__(self, offsets_ms, missing_every=0, fail_every=0, fail_after=None):
        self.offsets = list(offsets_ms)
        self.k = 0
        self.arms = 0
        self.calls = []
        self.missing_every, self.fail_every, self.fail_after = missing_every, fail_every, fail_after

    def channel(self, ch, s, o):
        self.calls.append(("channel", ch, s, o))

    def arm(self, timebase, position, source, slope, level, free_running=False, points=None):
        self.arms += 1
        self.calls.append(("arm", timebase, position, source, slope, level, free_running, points))
        if (self.fail_every and self.arms % self.fail_every == 0) or (
                self.fail_after is not None and self.arms > self.fail_after):
            return {"state": "invalid", "why": "did not arm"}
        return {"state": "armed", "why": None}

    def wait_stop(self, timeout):
        return True

    def waveform(self, ch, timebase=None, points=None):
        t0 = -timebase
        if ch == 1:
            return dict(pulse_wave(t0, t0 + hm.DIVS_H * timebase, points, [(0.0, 0.001)], level=2.0), invalid=None)
        off = self.offsets[self.k % len(self.offsets)] / 1000.0
        self.k += 1
        highs = [] if self.missing_every and self.k % self.missing_every == 0 else [(off, 0.005)]
        return dict(pulse_wave(t0, t0 + hm.DIVS_H * timebase, points, highs), invalid=None)


class FakeTimingHost:
    """rb_hil --hardware on the timing case: hello, a snapshot before ready, ready, go, the snapshots, done after stop."""

    def __init__(self, r, exit_code=0, extra=(), ready=None):
        self.r = r
        self.exit_code = exit_code
        self.extra = list(extra)
        self.ready = ready
        self.started = None
        self.sent = []
        self.k = 0
        self.stopped = False
        self.queue = []

    def start(self, path, env, args=(), case_dir=None):
        self.started = list(args)
        snaps = self.r["snapshots"]
        ready = {"ev": "ready", "t_ns": snaps[0]["t_ns"], "generation": 3, "sampleRate": 48000.0, "bufferFrames": 256,
                 "renderOrder": "unknown", "foreign": True, "commonDelayMs": 1.0, "liveBlocksHeld": 14, "hostBlock": 256}
        ready.update(self.ready or {})
        self.queue = [{"ev": "hello", "t_ns": 1}, dict(snaps[0]), ready]

    def next_event(self, timeout):
        if self.queue:
            return self.queue.pop(0)
        if self.stopped:
            raise hil_host.HostExited()
        if self.k < len(self.r["snapshots"]):
            ev = dict(self.r["snapshots"][self.k])
            self.k += 1
            return ev
        return None

    def go(self):
        self.sent.append("go")
        self.queue.append({"ev": "go", "t_ns": self.r["startNs"]})
        self.queue += self.extra
        self.k = 1

    def stop(self):
        self.sent.append("stop")
        self.stopped = True
        self.queue.append({"ev": "done", "t_ns": 0, "blocks": 1})

    def finish(self, timeout=30.0):
        return self.exit_code


class Runners(unittest.TestCase):
    def test_the_live_run_collects_its_evidence_and_passes_a_good_run(self):
        r = trimmed()
        r["edgesRequested"] = 30
        host = FakeTimingHost(r)
        scope = FakeTimingScope(r["offsetsMs"][:30])
        args = run.parse_args(["--timing-live", "--edges", "30", "--device-trim-ms", "-0.3"])
        with tempfile.TemporaryDirectory() as d:
            res = run.timing_live_one(args, scope, lambda: host, d, 256, 48000.0, -0.3, sleep=lambda s: None,
                                      log=lambda *a: None, now_ns=FakeClock(r).now)
            with open(os.path.join(d, "timing-live-256-48000", "timing.json")) as f:
                saved = json.load(f)
        self.assertEqual(saved["edgesRequested"], 30)
        self.assertEqual(saved["host"], {"exit": 0, "completed": True, "faults": [], "errors": []})
        for flag, value in (("--click-out", "1"), ("--engine-buffer", "256"), ("--device-rate", "48000"),
                            ("--live-buffer", "256")):
            self.assertEqual(host.started[host.started.index(flag) + 1], value)
        self.assertEqual(host.sent, ["go", "stop"])
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
        self.assertEqual(res["stats"]["n"], 30)

    def test_a_configuration_that_did_not_apply_is_invalid(self):
        r = trimmed()
        host = FakeTimingHost(r)
        args = run.parse_args(["--timing-live", "--edges", "5"])
        with tempfile.TemporaryDirectory() as d:
            res = run.timing_live_one(args, FakeTimingScope([1.0]), lambda: host, d, 64, 48000.0, 0.0,
                                      sleep=lambda s: None, log=lambda *a: None, now_ns=FakeClock(r).now)
        self.assertEqual(res["ship"]["verdict"], "invalid")
        self.assertTrue(has(res, "ship", "bridge.bufferFrames 256, not 64"))
        self.assertIn("stop", host.sent)

    def test_the_scope_run_from_saved_edges_reads_the_snapshots_log(self):
        with tempfile.TemporaryDirectory() as d:
            res = run_scope_cli(d)
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
            self.assertEqual(res["counters"]["pushFailures"], 0)
            self.assertEqual(run_scope_cli(d, label="nobody")["ship"]["verdict"], "incomplete")
            self.assertEqual(run_scope_cli(d, edges={"edgesRequested": 400})["ship"]["verdict"], "incomplete")

    def test_the_scope_capture_records_its_times_and_the_request(self):
        r = trimmed()
        scope = FakeTimingScope(r["offsetsMs"][:20])
        cap = run.capture_edges(scope, 20, 1.0, sleep=lambda s: None, now_ns=FakeClock(r).now)
        self.assertEqual(len(cap["offsetsMs"]), 20)
        self.assertEqual(len(cap["offsetTimesNs"]), 20)
        self.assertEqual(cap["requested"], 20)
        self.assertEqual((cap["missing"], cap["duplicate"]), (0, 0))
        arm = [c for c in scope.calls if c[0] == "arm"][0]
        self.assertEqual(arm[3:8], ("CHAN1", "POS", hm.CLICK_LEVEL, True, hm.ES5_POINTS_DUAL))

    def test_the_suites_run_rb_hil_without_a_click(self):
        import test_hil_run as thr
        owner = dict(thr.OWNER_LIKE)
        case = hil_cases.all_cases(False, owner)[0]
        log = []
        scope = thr.FakeScope(log, {"zero": 0.0, "plus5": 5.02, "minus5": -4.98})
        host = thr.FakeHost(log, thr.script_for(case), scope)
        seen = []
        orig = host.start
        host.start = lambda path, env, args=(), case_dir=None: (seen.append(list(args)), orig(path, env, args, case_dir))
        saved = hil_host.read_owner_config
        hil_host.read_owner_config = lambda path=None: dict(owner)
        try:
            with tempfile.TemporaryDirectory() as d:
                run.CaseRunner(scope, lambda: host, thr.args(), d).run(case)
        finally:
            hil_host.read_owner_config = saved
        self.assertEqual(seen[0][-2:], ["--click-out", "0"])


if __name__ == "__main__":
    unittest.main()
