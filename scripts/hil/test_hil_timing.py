"""M7 Task 15a: the phase-D timing case without a scope or a device (Gate D's two tiers, Decision 36).

The verdict is fail-closed: hil_measure.validate_timing is the only producer of a (sealed, frozen) TimingEvidence and
judge_timing the only source of a pass. Three tables make a missing rule visible:
  RULES        one fixture per rule, violating only that rule: none may pass (both paths);
  ADVERSARIAL  every input field in every invalid form (absent, null, wrong type, non-finite, negative, out of order,
               duplicated, out of bounds, from another instance): the expected verdict per row;
  RESTART      checklist T7's evaluator, one row per rule.

Run: cd scripts/hil && python3 -m unittest -q test_hil_timing (pytest collects the same TestCase classes).
"""

import bisect
import copy
import dataclasses
import datetime
import gzip
import json
import math
import os
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # run as a file too

import hil_cases
import hil_host
import hil_measure as hm
import hil_scope
import run

HERE = os.path.dirname(os.path.abspath(__file__))
SAMPLE = os.path.join(HERE, "fixtures", "timing-live-sample.json.gz")
S = 1_000_000_000
CLOSE = 102   # the sample's capture ends at 102 s: snapshot 102 closes the window, 103 lends breaks only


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


def node_of(snap, dotted):
    keys = dotted.split(".")
    node = snap
    for key in keys[:-1]:
        node = node[key]
    return node, keys[-1]


def bump(r, k_from, dotted, delta, k_to=None):
    """Adds delta to a cumulative counter (a dotted path in the snapshot) in snapshots k_from .. k_to."""
    for snap in r["snapshots"][k_from:k_to]:
        node, key = node_of(snap, dotted)
        node[key] += delta


def setv(r, k_from, dotted, value, k_to=None):
    for snap in r["snapshots"][k_from:k_to]:
        node, key = node_of(snap, dotted)
        node[key] = value


def loss(r, k, reason="dropout", n=1):
    bump(r, k, "timeline.losses", n)
    bump(r, k, "timeline.locks", n)
    bump(r, k, "timeline.lossesBy." + reason, n)


# ---- Task 15c: the cut record (bridge.cutRecord) moves with its totals (bridge.dropped, cuts, cutFenced, unanchored) ----

def _snaps(r):
    return r["snapshots"] if isinstance(r, dict) else r


def fix_totals(snap):
    """The bridge's totals as the cut record gives them (io_core.h CutRecord: dropped(), cuts(), unanchored())."""
    b = snap["bridge"]
    c = b["cutRecord"]
    c.setdefault("untrackedCuts", 0)
    c.setdefault("untrackedDiscards", 0)
    b["unanchored"] = (c["unanchoredOther"] + c["eligibleDiscards"] + c["failingDiscards"] + c["undecidedDiscards"]
                       + c["untrackedDiscards"])
    b["dropped"] = c["rendererDropped"] + c["mismatched"] + c["rewindDropped"] + b["unanchored"]
    b["cuts"] = c["eligibleCuts"] + c["failingCuts"] + c["undecidedCuts"] + c["untrackedCuts"]
    b["cutFenced"] = c["cutFenced"]


def recbump(r, k_from, field, delta=1, k_to=None):
    """Adds delta to a cut-record field ("failingBy.unplaceable" included) in snapshots k_from .. k_to, totals with it."""
    for snap in _snaps(r)[k_from:k_to]:
        node, key = node_of(snap, "bridge.cutRecord." + field)
        node[key] += delta
        fix_totals(snap)


def recset(r, k_from, field, value, k_to=None):
    for snap in _snaps(r)[k_from:k_to]:
        node, key = node_of(snap, "bridge.cutRecord." + field)
        node[key] = value
        fix_totals(snap)


def failcut(r, k_from, cause, n=1, discards=0, k_to=None):
    """n failing cuts of `cause` (and their discards) from snapshot k_from on."""
    recbump(r, k_from, "failingCuts", n, k_to)
    recbump(r, k_from, "failingBy." + cause, n, k_to)
    if cause == "overBound":
        recbump(r, k_from, "overBound", n, k_to)
    if discards:
        recbump(r, k_from, "failingDiscards", discards, k_to)


def destination_break(r, k_from, cuts=1, discards=0):
    """One eligible event (a break of the destination device) from snapshot k_from on: its cuts and their discards."""
    recbump(r, k_from, "events", 1)
    recbump(r, k_from, "eligibleCuts", cuts)
    recbump(r, k_from, "eligibleDiscards", discards)


EPOCH = 1_800_000_000 * S   # the scope path's wall clock (snapshots.log stamps)


def stamp(t_ns):
    d = datetime.datetime.fromtimestamp(t_ns / 1e9, datetime.timezone(datetime.timedelta(hours=-8)))
    return d.strftime("%Y-%m-%dT%H:%M:%S.") + "%03d" % (d.microsecond // 1000) + d.strftime("%z")


def log_lines(r, shift, label="smoke-clock", others=()):
    out = ["%s dispose main=1 editorOpen=0" % stamp(shift)]
    for s in r["snapshots"]:
        snap = {"instanceId": s["instanceId"], "instance": {"label": label}, "bridge": s["bridge"], "timeline": s["timeline"]}
        out.append("%s %s" % (stamp(s["t_ns"] + shift), json.dumps(snap)))
        for other_id, other_label in others or [(9, "other")]:
            o = dict(snap, instanceId=other_id, instance={"label": other_label})
            out.append("%s %s" % (stamp(s["t_ns"] + shift), json.dumps(o)))
    return out


def as_scope(r, others=()):
    """The same run on the --timing-scope path: the snapshots from the plug-in's snapshots log, no host."""
    s = copy.deepcopy(r)
    shift = EPOCH - r["startNs"]
    s.update(path="scope", host=None, startNs=r["startNs"] + shift, endNs=r["endNs"] + shift,
             offsetTimesNs=[t + shift for t in r["offsetTimesNs"]],
             pulseSweeps=[dict(sw, timeNs=sw["timeNs"] + shift) for sw in r["pulseSweeps"]],
             snapshots=hm.snapshots_from_log(log_lines(r, shift, others=others), "smoke-clock"))
    return s


def verdicts(res):
    return res["ship"]["verdict"], res["diagnostic"]["verdict"]


def has(res, tier, text):
    return any(text in x for x in res[tier]["reasons"])


def both(r):
    return hm.evaluate_timing(r), hm.evaluate_timing(as_scope(r))


def long_run(minutes):
    """The trimmed sample stretched to `minutes` of snapshots one a second, its edges spread over the run."""
    r = trimmed()
    tmpl = r["snapshots"][1]
    n = int(minutes * 60) + 1
    r["snapshots"] = [r["snapshots"][0]] + [dict(copy.deepcopy(tmpl), t_ns=r["startNs"] + k * S) for k in range(1, n + 3)]
    for k, s in enumerate(r["snapshots"]):
        s["timeline"]["filter"]["liveOutliers"] = k // 17
    r["endNs"] = r["startNs"] + n * S
    r["offsetTimesNs"] = [r["startNs"] + 2 * S + i * (n - 3) * S // 200 for i in range(200)]
    r["pulseSweeps"] = [dict(r["pulseSweeps"][0], timeNs=r["startNs"] + t * S) for t in range(10, n - 5, 60)]
    return r


class SampleReplay(unittest.TestCase):
    def test_sample_stats_and_the_untrimmed_residual(self):
        res = hm.evaluate_timing(load_raw())
        self.assertEqual(res["evidence"], "complete")
        self.assertAlmostEqual(res["stats"]["meanMs"], 1.30, places=9)
        self.assertAlmostEqual(res["stats"]["rmsMs"], 0.010, places=9)
        self.assertAlmostEqual(res["stats"]["p2pMs"], 0.020, places=9)
        self.assertAlmostEqual(res["residualMs"], 0.30, places=9)
        self.assertFalse(has(res, "diagnostic", "jitter"))
        self.assertEqual(verdicts(res), ("fail", "fail"))
        self.assertEqual(res["ship"]["reasons"], [r for r in res["ship"]["reasons"] if "residual +0.30 ms" in r])

    def test_after_the_trim_both_tiers_pass_on_both_paths(self):
        for res in both(trimmed()):
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])

    def test_04_ms_peak_to_peak_passes_ship_and_misses_diagnostic(self):
        r = trimmed()
        r["offsetsMs"] = [1.0 + (0.2 if i % 2 else -0.2) for i in range(200)]
        for res in both(r):
            self.assertEqual(verdicts(res), ("pass", "fail"))

    def test_a_loss_and_relock_fails_although_no_snapshot_is_held(self):
        r = trimmed()
        loss(r, 60)
        for res in both(r):
            self.assertTrue(has(res, "ship", "relocked"))
            self.assertEqual(res["losses"][0]["reasons"], {"dropout": 1})

    def test_a_loss_inside_the_warm_up_is_the_baseline(self):
        r = trimmed()
        loss(r, 1)
        self.assertEqual(verdicts(hm.evaluate_timing(r)), ("pass", "pass"))


class CodexRound2(unittest.TestCase):
    """The Codex confirmation's reproductions on ae01be5 (scratchpad codexGate15ab.md). Items 5-7 (operations and
    segments) went with the feature: a deliberate restart is checked by evaluate_restart (RestartCheck)."""

    def test_2_identically_labelled_instances_are_never_merged(self):
        r = trimmed()
        setv(r, 50, "timeline.held", True, 52)   # 1.7 % held: fails alone
        res = hm.evaluate_timing(as_scope(r, others=[(9, "smoke-clock")]))   # a healthy instance with the same label
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        r = trimmed()
        setv(r, 60, "instanceId", 8)   # an identity change during the run
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "more than one instance"))

    def test_3_missing_snapshots_never_widen_corroboration(self):
        r = trimmed()
        bump(r, 10, "timeline.liveBreaks", 1)
        loss(r, 60)
        r["snapshots"] = [r["snapshots"][k] for k in (0, 1, CLOSE, CLOSE + 1)]
        for res in both(r):
            self.assertEqual(res["ship"]["verdict"], "incomplete")
            self.assertTrue(has(res, "ship", "no snapshot from 1.0 s to 102.0 s"))

    def test_4_capture_times_must_be_inside_the_run_ordered_and_unique(self):
        r = trimmed()
        r["offsetTimesNs"] = [r["startNs"] - (200 - i) * S for i in range(199)] + [r["startNs"] + 50 * S]
        res = hm.evaluate_timing(r)
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        self.assertTrue(has(res, "ship", "capture 0: captured before the warm-up ended"))
        r = trimmed()
        r["offsetTimesNs"] = [r["startNs"] + 50 * S] * 200
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "capture 1: not after the capture before it"))

    def test_8_activity_after_the_capture_is_not_run_evidence(self):
        for k, verdict in ((CLOSE + 3, "pass"), (CLOSE + 1, "pass"), (CLOSE, "fail")):
            r = trimmed()
            bump(r, k, "bridge.late", 1)
            for res in both(r):
                self.assertEqual(res["ship"]["verdict"], verdict, k)
        r = trimmed()   # the snapshot after the closing one still lends its break to a loss in the closing interval
        loss(r, CLOSE)
        bump(r, CLOSE + 1, "timeline.liveBreaks", 1)
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "pass")

    def test_9_measure_trim_needs_a_clean_run(self):
        r = load_raw()
        r["mode"] = "calibration"
        t, why = hm.trim_recommendation(hm.evaluate_timing(r))
        self.assertAlmostEqual(t, -0.30, places=9)
        r = load_raw()
        r["mode"] = "calibration"
        r["host"].update(exit=1, faults=["generation changed"])
        t, why = hm.trim_recommendation(hm.evaluate_timing(r))
        self.assertIsNone(t)
        self.assertIn("rb_hil exited 1", why)
        r = load_raw()
        r["mode"] = "calibration"
        r["offsetsMs"] = [x + (0.6 if i == 3 else 0.0) for i, x in enumerate(r["offsetsMs"])]   # 0.61 ms peak-to-peak
        self.assertIsNone(hm.trim_recommendation(hm.evaluate_timing(r))[0])
        r = load_raw()
        del r["pulses"]
        self.assertIsNone(hm.trim_recommendation(hm.evaluate_timing(r))[0])

    def test_11_evidence_cannot_be_built_or_altered_outside_validation(self):
        ev, inc, definite = hm.validate_timing(trimmed())
        self.assertEqual((inc, definite), ([], []))
        self.assertEqual(hm.judge_timing(ev)["ship"]["verdict"], "pass")
        with self.assertRaises(dataclasses.FrozenInstanceError):
            ev.raw = "{}"
        bad = json.loads(ev.raw)
        bad["offsetsMs"][5] = 1e308 * 10   # inf: not even JSON; judge_timing validates what it is given, in full
        with self.assertRaises(ValueError):
            hm.judge_timing(hm.TimingEvidence(json.dumps(bad)))
        bad = json.loads(ev.raw)
        del bad["snapshots"][60]["timeline"]["losses"]
        with self.assertRaises(ValueError):
            hm.judge_timing(hm.TimingEvidence(json.dumps(bad)))
        failing = json.loads(ev.raw)
        failing["host"]["exit"] = 1   # a constructed record is judged by the same rules: it fails
        self.assertEqual(hm.judge_timing(hm.TimingEvidence(json.dumps(failing)))["ship"]["verdict"], "fail")
        r = trimmed()
        ev2, _, _ = hm.validate_timing(r)
        r["snapshots"][60]["bridge"]["late"] = 99   # the record is a deep copy: the raw input no longer matters
        self.assertEqual(hm.judge_timing(ev2)["ship"]["verdict"], "pass")
        self.assertFalse(hasattr(hm, "_seal"))

    def test_12_rb_hil_s_outcome_is_typed(self):
        r = trimmed()
        r["host"] = {"exit": False, "completed": True, "faults": None, "errors": None}
        res = hm.evaluate_timing(r)
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        r = trimmed()
        r["host"] = {"completed": True, "faults": ["render order changed"], "errors": []}   # exit missing: fault still seen
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "fail")


class CodexRound1(unittest.TestCase):
    """The first gate's reproductions (codexGate15a.md) that still apply."""

    def test_missing_counters_are_incomplete(self):
        for key in ("losses", "lossesBy", "liveBreaks", "liveGeneration", "maxBlocksPerCycle"):
            r = trimmed()
            for s in r["snapshots"]:
                del s["timeline"][key]
            self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete", key)

    def test_a_clock_missing_every_other_pulse_fails(self):
        cap = run.capture_edges(FakeTimingScope([1.0], missing_every=2), 20, (0.0, 4.0), sleep=lambda s: None)
        self.assertEqual((cap["missing"], len(cap["offsetsMs"])), (10, 10))
        r = trimmed()
        r["pulses"]["missing"] = 10
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "missing clock pulses: 10"))

    def test_an_extra_clock_edge_is_a_duplicate(self):
        ch1 = pulse_wave(-0.001, 0.011, 6000, [(0.0, 0.001)], level=2.0)
        ch2 = pulse_wave(-0.001, 0.011, 6000, [(0.001, 0.0015), (0.004, 0.002)])
        self.assertEqual(hm.classify_capture(ch1, ch2)["kind"], "duplicate")

    def test_an_undersized_capture_is_incomplete(self):
        cap = run.capture_edges(FakeTimingScope([1.0], fail_after=1), 200, (0.0, 4.0), sleep=lambda s: None)
        self.assertEqual((len(cap["offsetsMs"]), cap["requested"]), (1, 200))
        r = trimmed()
        r["offsetsMs"], r["offsetTimesNs"] = r["offsetsMs"][:1], r["offsetTimesNs"][:1]
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "1 of 200 requested edges"))

    def test_scope_mode_corroborates_by_adjacent_intervals(self):
        r = trimmed()
        bump(r, 10, "timeline.liveBreaks", 1)
        loss(r, 60)
        for res in both(r):
            self.assertTrue(has(res, "ship", "relocked"))

    def test_scope_mode_checks_the_held_fraction(self):
        r = trimmed()
        setv(r, 40, "timeline.held", True, 50)
        for res in both(r):
            self.assertTrue(has(res, "ship", "held in 9.8% of the snapshots"), res["ship"]["reasons"])

    def test_corroboration_is_a_maximum_matching(self):
        r = trimmed()
        loss(r, 60)
        loss(r, 61)
        bump(r, 59, "timeline.liveBreaks", 1)
        bump(r, 60, "timeline.liveBreaks", 1)
        for res in both(r):
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])

    def test_non_finite_cli_values_are_refused(self):
        for argv in (["--timing-scope", "--label", "x", "--common-delay-ms", "nan"], ["--timing-live", "--device-trim-ms", "inf"]):
            with self.assertRaises(SystemExit):
                quiet(run.parse_args, argv)

    def test_a_late_first_snapshot_never_becomes_the_baseline(self):
        r = trimmed()
        r["snapshots"] = r["snapshots"][2:]
        bump(r, 0, "bridge.late", 1)
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "no baseline"))

    def test_counters_are_unsigned_32_bit(self):
        r = trimmed()
        setv(r, 0, "timeline.losses", 4294967295)
        setv(r, 60, "timeline.losses", 0)
        setv(r, 60, "timeline.locks", 2)
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "relocked: 1"))
        r = trimmed()
        setv(r, 0, "timeline.liveBreaks", 4294967295)
        setv(r, 60, "timeline.liveBreaks", 0)
        loss(r, 60)
        self.assertEqual(verdicts(hm.evaluate_timing(r)), ("pass", "pass"))


def quiet(fn, *a):
    with open(os.devnull, "w") as devnull:
        old, sys.stderr = sys.stderr, devnull
        try:
            return fn(*a)
        finally:
            sys.stderr = old


# ---- RULES: every rule, a fixture that violates only it; none may pass ----

def _offsets(r, f):
    r["offsetsMs"] = [f(i, x) for i, x in enumerate(r["offsetsMs"])]


RULES = [
    ("ship jitter", lambda r: _offsets(r, lambda i, x: 1.0 + (0.26 if i % 2 else -0.26)), "jitter 0.520 ms"),
    ("ship residual", lambda r: _offsets(r, lambda i, x: x + 0.25), "residual +0.25 ms"),
    ("diagnostic jitter", lambda r: _offsets(r, lambda i, x: 1.0 + (0.03 if i % 2 else -0.03)), "jitter 30.0 us RMS"),
    ("diagnostic residual", lambda r: _offsets(r, lambda i, x: x + 0.15), "beyond +-0.1 ms"),
    ("late", lambda r: bump(r, 40, "bridge.late", 2), "late: 2"),
    ("pushFailures", lambda r: bump(r, 40, "bridge.pushFailures", 1), "push failures: 1"),
    # Task 15c: each failing count of the cut record, alone (its totals with it), fails, named.
    ("failing discards", lambda r: recbump(r, 40, "failingDiscards", 3), "failing discards: 3"),
    ("unanchored drops (no cut)", lambda r: recbump(r, 40, "unanchoredOther", 1), "unanchored drops: 1"),
    ("cutFenced", lambda r: recbump(r, 40, "cutFenced", 2), "cutFenced: 2"),
    ("renderer drops", lambda r: recbump(r, 40, "rendererDropped", 3), "renderer drops: 3"),
    ("mismatched", lambda r: recbump(r, 40, "mismatched", 1), "mismatched: 1"),
    ("rewind drops", lambda r: recbump(r, 40, "rewindDropped", 1), "rewind drops: 1"),
    ("the three-plus-one: one event, three eligible cuts, A's second OverBound",
     lambda r: (setv(r, 0, "bridge.instances", 3), destination_break(r, 40, 3), failcut(r, 40, "overBound", discards=2)),
     "failing cuts: 1 (overBound 1)"),
    ("Codex's counter-example: a ContinuousReanchor cut beside an overload in the next interval",
     lambda r: (failcut(r, 40, "continuousReanchor", discards=1), bump(r, 41, "bridge.overloads", 1)),
     "failing cuts: 1 (continuousReanchor 1)"),
    ("uncorroborated loss", lambda r: loss(r, 60), "relocked: 1"),
    ("corroborated rewind", lambda r: (loss(r, 60, "rewind"), bump(r, 60, "timeline.liveBreaks", 1)), "rewind: 1"),
    ("corroborated mismatch", lambda r: (loss(r, 60, "mismatch"), bump(r, 60, "timeline.liveBreaks", 1)), "mismatch: 1"),
    ("tap restart", lambda r: bump(r, 60, "timeline.liveGeneration", 1), "liveGeneration changed"),
    ("engine restart", lambda r: bump(r, 60, "bridge.generation", 1), "engine restarted"),
    ("held over 1 %", lambda r: setv(r, 50, "timeline.held", True, 52), "held in 2.0%"),
    ("not locked at the end", lambda r: setv(r, CLOSE, "timeline.held", True, CLOSE + 1), "not locked at the end"),
    ("missing pulses", lambda r: r["pulses"].update(missing=1), "missing clock pulses: 1"),
    ("duplicate edges", lambda r: r["pulses"].update(duplicate=1), "duplicate clock edges: 1"),
    ("rb_hil exit", lambda r: r["host"].update(exit=2), "rb_hil exited 2"),
    ("rb_hil fault", lambda r: r["host"].update(faults=["render order changed"]), "rb_hil fault"),
    ("rb_hil error", lambda r: r["host"].update(errors=["timeout"]), "rb_hil error"),
    ("rb_hil without done", lambda r: r["host"].update(completed=False), "done event"),
    ("a missing pulse in a sweep", lambda r: r["pulseSweeps"][1]["edgesS"].pop(8), "pulse count, sweep 1"),
    ("the final edge missing inside the derivable boundary", lambda r: r["pulseSweeps"][2]["edgesS"].pop(),
     "pulse count, sweep 2"),
    ("an extra clock edge in a sweep", lambda r: r["pulseSweeps"][1]["edgesS"].insert(3, 1.3), "pulse count, sweep 1"),
    ("a doubled pulse in a sweep", lambda r: r["pulseSweeps"][0]["edgesS"].insert(5, 2.25), "pulse count, sweep 0"),
    ("a clock edge far from its click in a sweep",
     lambda r: r["pulseSweeps"][0].update(edgesS=[e + (0.3 if k == 4 else 0) for k, e in enumerate(r["pulseSweeps"][0]["edgesS"])]),
     "pulse count, sweep 0"),
]


RULES += [("failing cut: " + c, (lambda c: lambda r: failcut(r, 40, c, discards=2))(c), "failing cuts: 1 (%s 1)" % c)
          for c in hm.FAILING_BY]


class RuleTable(unittest.TestCase):
    def test_every_rule_violated_alone_never_passes_on_either_path(self):
        for name, mutate, text in RULES:
            r = trimmed()
            mutate(r)
            tier = "diagnostic" if name.startswith("diagnostic") else "ship"
            results = [hm.evaluate_timing(r)] + ([] if name.startswith("rb_hil") else [hm.evaluate_timing(as_scope(r))])
            for res in results:
                self.assertNotEqual(res[tier]["verdict"], "pass", name)
                self.assertTrue(has(res, tier, text), (name, res[tier]["reasons"]))


# ---- ADVERSARIAL: every input field in every invalid form ----

INC, FAIL = "incomplete", "fail"
MISSING = object()


def _set(r, dotted, value):
    """Sets (or with MISSING removes) a dotted key; numeric parts index lists ("snapshots.60.bridge.late")."""
    node = r
    parts = dotted.split(".")
    for p in parts[:-1]:
        node = node[int(p)] if isinstance(node, list) else node[p]
    last = parts[-1]
    if isinstance(node, list):
        node[int(last)] = value
    elif value is MISSING:
        node.pop(last, None)
    else:
        node[last] = value


def _forms(kind):
    """The invalid forms of a value of `kind`: (form name, value)."""
    common = [("absent", MISSING), ("null", None), ("wrong type", "1"), ("list", [1])]
    if kind == "u32":
        return common + [("bool", True), ("float", 1.5), ("negative", -1), ("non-finite", float("nan")),
                         ("over 32 bits", 1 << 32)]
    if kind == "bool":
        return common + [("integer", 0)]
    if kind == "number":
        return common + [("bool", False), ("non-finite", float("inf")), ("NaN", float("nan"))]
    if kind == "nonneg":
        return _forms("number") + [("negative", -1.0)]
    return common


ADVERSARIAL = []
for key in hm.SNAPSHOT_REQUIRED:
    kind = "bool" if key in ("timeline.held", "bridge.foreign") else "nonneg" if key == "bridge.commonDelayMs" else "u32"
    for form, value in _forms(kind):
        ADVERSARIAL.append(("snapshots.60." + key, form, value, INC))
ADVERSARIAL += [("snapshots.60.bridge.foreign", "false", False, INC),
                ("snapshots.60.t_ns", "absent", MISSING, INC), ("snapshots.60.t_ns", "null", None, INC),
                ("snapshots.60.t_ns", "wrong type", "x", INC), ("snapshots.60.t_ns", "non-finite", float("nan"), INC),
                ("snapshots.60.t_ns", "duplicated", "dup", INC), ("snapshots.60.t_ns", "out of order", "early", INC),
                ("snapshots.60", "null", None, INC), ("snapshots.60", "wrong type", "x", INC),
                ("snapshots.60.instanceId", "another instance", 8, INC),
                ("snapshots", "gap", "gap", INC), ("snapshots", "empty", [], INC)]
# Task 15c: a broken record (its identities with the totals, the events) is incomplete evidence, never a pass.
ADVERSARIAL += [("snapshots.60.bridge.dropped", "not the record's drops", "rec-dropped", INC),
                ("snapshots.60.bridge.cuts", "not the record's cuts", "rec-cuts", INC),
                ("snapshots.60.bridge.cutFenced", "not the record's", "rec-fenced", INC),
                ("snapshots.60.bridge.cutRecord.failingBy", "not adding up to failingCuts", "rec-by", INC),
                ("snapshots.60.bridge.cutRecord.overBound", "not failingBy.overBound", "rec-over", INC),
                ("snapshots.60.bridge.cutRecord.eligibleCuts", "without an event", "rec-noevent", INC),
                ("snapshots.60.bridge.cutRecord.events", "without an eligible cut", "rec-nocut", INC),
                ("snapshots.%d.bridge.cutRecord.undecidedCuts" % CLOSE, "undecided at the closing snapshot", "rec-undecided", INC)]
ADVERSARIAL += [("mode", f, v, INC) for f, v in _forms("x")] + [("mode", "other", "trim", INC)]
ADVERSARIAL += [("config.deviceTrimMs", "absent in a timing run", MISSING, INC)]
for key in ("deviceTrimMs", "trimMs"):   # the trims in force (Task 15a fixes 9), in every mode
    ADVERSARIAL += [("config." + key, f, v, INC) for f, v in (("absent", MISSING), ("null", None), ("out of range", 50.5),
                                                               ("out of range, negative", -51.0), ("list", [0.0]))]
for key, kind in (("path", "str"), ("startNs", "number"), ("endNs", "number"), ("edgesRequested", "u32"),
                  ("offsetsMs", "list"), ("offsetTimesNs", "list"), ("pulses", "dict"), ("acquisitionFailures", "list"),
                  ("snapshots", "list"), ("host", "dict")):
    for form, value in _forms("u32" if kind == "u32" else "number" if kind == "number" else "x"):
        if key == "acquisitionFailures" and form == "list":
            value = [1]   # a list, but not of texts
        if key in ("offsetsMs", "offsetTimesNs", "snapshots") and form == "list":
            continue      # a one-element list: covered by the length and edge rows
        ADVERSARIAL.append((key, form, value, INC))
ADVERSARIAL += [("path", "other", "studio", INC), ("edgesRequested", "zero", 0, INC), ("edgesRequested", "more", 201, INC),
                ("endNs", "before start", "before", INC), ("endNs", "equal to start", "equal", INC),
                ("offsetsMs.17", "non-finite", float("nan"), INC), ("offsetsMs.17", "null", None, INC),
                ("offsetsMs.17", "wrong type", "1.0", INC), ("offsetsMs", "shorter", "short", INC),
                ("offsetTimesNs.17", "duplicated", "dup", INC), ("offsetTimesNs.17", "out of order", "early", INC),
                ("offsetTimesNs.17", "before start", "before", INC), ("offsetTimesNs.17", "after end", "after", INC),
                ("offsetTimesNs.17", "null", None, INC), ("offsetTimesNs.17", "non-finite", float("inf"), INC),
                ("offsetTimesNs.17", "from another run", "epoch", INC)]
for key in ("missing", "duplicate"):
    for form, value in _forms("u32"):
        if form != "non-finite":
            ADVERSARIAL.append(("pulses." + key, form, value, INC))
    ADVERSARIAL.append(("pulses." + key, "positive", 1, FAIL))
ADVERSARIAL += [("host.exit", f, v, INC) for f, v in _forms("number") if f != "bool"] + [
    ("host.exit", "bool", False, INC), ("host.exit", "float", 0.0, INC), ("host.exit", "nonzero", 1, FAIL),
    ("host.exit", "negative", -11, FAIL)]
ADVERSARIAL += [("host.completed", f, v, INC) for f, v in _forms("bool")] + [("host.completed", "false", False, FAIL)]
for key in ("faults", "errors"):
    ADVERSARIAL += [("host." + key, "absent", MISSING, INC), ("host." + key, "null", None, INC),
                    ("host." + key, "wrong type", "x", INC), ("host." + key, "list of numbers", [1], INC),
                    ("host." + key, "an entry", ["x"], FAIL)]
for key in ("liveBuffer", "engineBuffer"):
    ADVERSARIAL += [("config." + key, f, v, INC) for f, v in (("zero", 0), ("negative", -1), ("wrong type", "256"),
                                                               ("float", 1.5), ("bool", True))]
for key in ("rate", "deviceTrimMs", "trimMs"):
    ADVERSARIAL += [("config." + key, f, v, INC) for f, v in (("non-finite", float("nan")), ("wrong type", "x"), ("bool", True))]
ADVERSARIAL += [("config", "wrong type", "x", INC)]
for key in ("timeNs", "startS", "spanS", "dtS"):
    ADVERSARIAL += [("pulseSweeps.0." + key, f, v, INC) for f, v in _forms("number")]
ADVERSARIAL += [("pulseSweeps.0.spanS", "zero", 0.0, INC), ("pulseSweeps.0.dtS", "negative", -0.01, INC),
                ("pulseSweeps.0.spanS", "short", 7.0, INC), ("pulseSweeps.0.timeNs", "before the warm-up", "sw-early", INC),
                ("pulseSweeps.0.timeNs", "after the run", "sw-late", INC), ("pulseSweeps.1.timeNs", "repeated", "sw-dup", INC)]
for key in ("clicksS", "edgesS"):
    ADVERSARIAL += [("pulseSweeps.0." + key, f, v, INC) for f, v in (("absent", MISSING), ("null", None), ("wrong type", "x"))]
    ADVERSARIAL += [("pulseSweeps.0." + key, "unsorted", "sw-unsorted", INC),
                    ("pulseSweeps.0." + key, "non-finite entry", "sw-nan", INC),
                    ("pulseSweeps.0." + key, "outside the sweep", "sw-outside", INC)]
ADVERSARIAL += [("pulseSweeps.0", "empty extraction", "sw-empty", INC), ("pulseSweeps.0", "sparse", "sw-sparse", INC),
                ("pulseSweeps.0", "truncated", "sw-truncated", INC),
                ("pulseSweepFailures", "a failed scheduled sweep", ["pulse-count sweep: did not arm"], INC)]
ADVERSARIAL += [("pulseSweepFailures", f, v, INC) for f, v in _forms("x")] + [("pulseSweepFailures", "list of numbers", [1], INC)]
ADVERSARIAL += [("pulseSweeps", f, v, INC) for f, v in _forms("x")] + [("pulseSweeps", "empty", [], INC),
                ("pulseSweeps.0", "null", None, INC), ("pulseSweeps", "coverage", "sw-coverage", INC)]
ADVERSARIAL += [("config.tempo", f, v, INC) for f, v in (("text", "120"), ("zero", 0), ("negative", -120.0),
                                                          ("non-finite", float("inf")), ("bool", True), ("list", [120]))]


def apply_adversarial(r, field, form, value):
    t = r["snapshots"]
    if isinstance(value, str) and value.startswith("rec-"):   # Task 15c
        if value == "rec-dropped":
            bump(r, 60, "bridge.dropped", 1)
        elif value == "rec-cuts":
            bump(r, 60, "bridge.cuts", 1)
        elif value == "rec-fenced":
            bump(r, 60, "bridge.cutFenced", 1)
        elif value == "rec-by":
            recbump(r, 60, "failingCuts", 1)
        elif value == "rec-over":
            failcut(r, 60, "overBound")
            bump(r, 60, "bridge.cutRecord.overBound", -1)
        elif value == "rec-noevent":
            recbump(r, 60, "eligibleCuts", 1)
        elif value == "rec-nocut":
            recbump(r, 60, "events", 1)
        elif value == "rec-undecided":
            recbump(r, CLOSE, "undecidedCuts", 1)
        return
    if value == "dup" and field.startswith("snapshots"):
        t[60]["t_ns"] = t[59]["t_ns"]
    elif value == "early" and field.startswith("snapshots"):
        t[60]["t_ns"] = t[58]["t_ns"] - 1
    elif isinstance(value, str) and value.startswith("sw-"):
        sw = r["pulseSweeps"][int(field.split(".")[1])] if field.count(".") >= 1 and field.split(".")[1].isdigit() else None
        key = field.split(".")[-1]
        if value == "sw-early":
            sw["timeNs"] = r["startNs"] + S // 2
        elif value == "sw-late":
            sw["timeNs"] = r["endNs"] + S
        elif value == "sw-dup":
            sw["timeNs"] = r["pulseSweeps"][0]["timeNs"]
        elif value == "sw-unsorted":
            sw[key] = list(reversed(sw[key]))
        elif value == "sw-nan":
            sw[key][3] = float("nan")
        elif value == "sw-outside":
            sw[key].append(sw["startS"] + sw["spanS"] + 1.0)
        elif value == "sw-coverage":
            del r["pulseSweeps"][1:]
        elif value == "sw-empty":
            sw.update(clicksS=[], edgesS=[])
        elif value == "sw-sparse":
            sw.update(clicksS=sw["clicksS"][:2], edgesS=sw["edgesS"][:2])
        elif value == "sw-truncated":
            sw.update(clicksS=sw["clicksS"][:9], edgesS=sw["edgesS"][:9])
    elif value == "gap":
        del t[40:44]
    elif value == "before" and field == "endNs":
        r["endNs"] = r["startNs"] - S
    elif value == "equal":
        r["endNs"] = r["startNs"]
    elif value == "short":
        r["offsetsMs"].pop()
    elif value == "dup":
        r["offsetTimesNs"][17] = r["offsetTimesNs"][16]
    elif value == "early":
        r["offsetTimesNs"][17] = r["offsetTimesNs"][15]
    elif value == "before":
        r["offsetTimesNs"][17] = r["startNs"] - 1
    elif value == "after":
        r["offsetTimesNs"][17] = r["endNs"] + 1
    elif value == "epoch":
        r["offsetTimesNs"][17] += EPOCH
    else:
        _set(r, field, value)


class Adversarial(unittest.TestCase):
    def test_the_base_passes(self):
        self.assertEqual(verdicts(hm.evaluate_timing(trimmed())), ("pass", "pass"))

    def test_every_field_in_every_invalid_form(self):
        self.assertGreater(len(ADVERSARIAL), 200)
        for field, form, value, want in ADVERSARIAL:
            r = trimmed()
            apply_adversarial(r, field, form, value)
            res = hm.evaluate_timing(r)
            self.assertEqual(res["ship"]["verdict"], want, (field, form, res["ship"]["reasons"]))
            self.assertEqual(res["diagnostic"]["verdict"], want, (field, form))

    def test_the_scope_path_s_rows(self):
        for field, form, value, want in ADVERSARIAL:
            if field.startswith("host") or field == "path":
                continue
            r = trimmed()
            apply_adversarial(r, field, form, value)
            s = copy.deepcopy(r)
            s.update(path="scope", host=None)
            self.assertNotEqual(hm.evaluate_timing(s)["ship"]["verdict"], "pass", (field, form))

    def test_judge_takes_only_validated_evidence(self):
        with self.assertRaises(TypeError):
            hm.judge_timing({"payload": "{}"})


class Losses(unittest.TestCase):
    def test_corroborated_in_the_previous_same_or_following_interval_passes(self):
        for k_break in (59, 60, 61):
            r = trimmed()
            loss(r, 60, "stale" if k_break == 59 else "dropout")
            bump(r, k_break, "timeline.liveBreaks", 1)
            self.assertEqual(verdicts(hm.evaluate_timing(r)), ("pass", "pass"), k_break)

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
        r = long_run(15)   # 15 minutes at Live buffer 256: mean 0.885, threshold 5
        for k in (100, 200, 300, 400, 500):
            loss(r, k)
            bump(r, k, "timeline.liveBreaks", 1)
        res = hm.evaluate_timing(r)
        self.assertEqual((res["reviewThreshold"], res["genuineBreaks"], res["reviewFlag"]), (5, 5, True))
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])


class Numbers(unittest.TestCase):
    def test_the_trim_function_on_test_alignment_cpp_s_procedure_vectors(self):
        self.assertAlmostEqual(hm.device_trim_after_measurement(0.0, 9.13, 8.83), -0.30, places=9)
        for u in (0.30, -0.25, 1.7):
            measure = lambda trim: 8.83 + trim + u   # noqa: E731
            t = hm.device_trim_after_measurement(0.0, measure(0.0), 8.83)
            self.assertAlmostEqual(measure(t), 8.83, places=9)
            self.assertAlmostEqual(hm.device_trim_after_measurement(0.4, measure(0.4), 8.83), -u, places=9)
        self.assertEqual(hm.device_trim_after_measurement(0.0, 200.0, 8.83), -50.0)
        self.assertEqual(hm.device_trim_after_measurement(0.2, float("nan"), 8.83), 0.2)

    # Gate D's four configurations, commonDelay from engine/src/alignment.cpp with test_alignment.cpp's latencies at
    # fa3bbd5 (the plan's Task 15a text still names 8.83, 20.83, 9.21, 21.92 ms; the code's values are used).
    GATE_D = (6.000, 16.833, 6.310, 18.322)

    def gate_d_runs(self, residual_of=lambda i: 0.0):
        out = []
        for i, cd in enumerate(self.GATE_D):
            r = trimmed()
            setv(r, 0, "bridge.commonDelayMs", cd)
            r["offsetsMs"] = [cd + residual_of(i) + (0.01 if j % 2 else -0.01) for j in range(200)]
            for sw in r["pulseSweeps"]:
                sw["edgesS"] = [c + cd / 1000.0 for c in sw["clicksS"] if c + cd / 1000.0 <= sw["startS"] + sw["spanS"]]
            out.append(hm.evaluate_timing(r))
        return out

    def test_the_set(self):
        self.assertEqual(hm.evaluate_timing_runs(self.gate_d_runs())["ship"]["verdict"], "pass")
        bad = hm.evaluate_timing_runs(self.gate_d_runs(lambda i: 0.30 if i == 2 else 0.0))
        self.assertIn("residuals differ by 0.30 ms (more than 0.2 ms)", bad["ship"]["reasons"])
        self.assertEqual(hm.evaluate_timing_runs(self.gate_d_runs(lambda i: 0.15 if i == 1 else 0.0))["ship"]["verdict"], "pass")
        self.assertEqual(hm.evaluate_timing_runs([])["ship"]["verdict"], "incomplete")

    def test_the_poisson_review_threshold(self):
        self.assertEqual(hm.poisson_review_threshold(0.15 * 15), 7)
        self.assertEqual(hm.poisson_review_threshold(0.059 * 15), 5)
        lam = 2.25
        tail = lambda n: 1 - sum(math.exp(-lam) * lam ** k / math.factorial(k) for k in range(n))   # noqa: E731
        self.assertLess(tail(7), 0.01)
        self.assertGreaterEqual(tail(6), 0.01)

    def test_the_late_anchor_margin_net_of_trims(self):
        self.assertAlmostEqual(hm.late_anchor_margin_ms(64, 48000, -0.5, 0.0), 2.0, places=9)
        self.assertAlmostEqual(hm.late_anchor_margin_ms(256, 48000, -0.3, -0.2), 256 / 48.0 - 0.5, places=9)
        self.assertAlmostEqual(hm.evaluate_timing(trimmed())["lateAnchorMarginMs"], 256 / 48.0 - 0.30, places=9)

    def test_notes_never_verdicts(self):
        r = trimmed()
        setv(r, CLOSE, "timeline.maxBlocksPerCycle", 3)
        bump(r, 30, "timeline.filter.deviceReanchors", 1)
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("pass", "pass"))
        self.assertTrue(any("maxBlocksPerCycle 3" in n for n in res["notes"]))
        self.assertTrue(any("deviceReanchors" in n for n in res["notes"]))
        self.assertEqual(res["filter"]["liveOutliers"], CLOSE // 17)


# ---- checklist T7: a deliberate restart ----

def restart_snaps(change=61, relock=62):
    """Snapshots 0..120 of instance 7, a buffer change at 60.5 s: the engine restarts between 60 and `change` (the new
    start's counters from 0), the tap restarts, the frame lock is lost and locked again at `relock`."""
    r = trimmed()
    bump(r, 0, "bridge.late", 7, change)
    setv(r, change, "bridge.generation", 4)
    bump(r, change, "timeline.liveGeneration", 1)
    bump(r, change, "timeline.losses", 1)            # the loss when the new timeline arrives ...
    bump(r, change, "timeline.lossesBy.newTimeline", 1)
    bump(r, relock, "timeline.locks", 1)             # ... and the new lock when it relocks
    setv(r, change, "timeline.held", True, relock)
    return r["snapshots"], r["startNs"] + int(60.5 * S)


def _restart(**over):
    snaps, op = restart_snaps(**{k: v for k, v in over.items() if k in ("change", "relock")})
    for mutate in over.get("mutate", ()):
        mutate(snaps)
    op = over.get("op", op)
    return hm.evaluate_restart(snaps, op, over.get("end", op + 50 * S))   # judged to 110.5 s: closing 111, support 112


def _bumps(k, dotted, delta):
    def f(snaps):
        for s in snaps[k:]:
            node, key = node_of(s, dotted)
            node[key] += delta
    return f


RESTART = [
    ("restart and relock", {}, "pass", None),
    ("recovery's cuts and late are not judged",
     {"mutate": [lambda s: failcut(s, 61, "invalidContinuous", 2, discards=4), _bumps(61, "bridge.late", 3)]}, "pass", None),
    ("a failing cut after the relock (Task 15c: the same rule)", {"mutate": [lambda s: failcut(s, 80, "pendingFull")]}, "fail",
     "failing cuts: 1 (pendingFull 1)"),
    ("a destination break after the relock is recorded, not failed", {"mutate": [lambda s: destination_break(s, 80, 1, 6)]},
     "pass", None),
    ("a cut still undecided at the end", {"mutate": [lambda s: recset(s, 108, "undecidedCuts", 1)]}, "incomplete",
     "a cut still undecided at the end"),
    ("no restart", {"change": 200, "relock": 201}, "fail", "restarted 0 times"),
    ("a second restart", {"mutate": [_bumps(90, "bridge.generation", 1)]}, "fail", "restarted 2 times"),
    # Codex on 1b9c24f #2: the deadline is derived (RELOCK_MAX_S = 6 s): a start-up whose fast-down restarts it (ready at
    # up to 3 s) seen 4 s after the last old snapshot passes, as does 6 s; 7 s is too late.
    ("relocked 4 s after (a restarted start-up)", {"relock": 64}, "pass", None),
    ("relocked at the deadline", {"relock": 66}, "pass", None),
    ("relocked too late", {"relock": 67}, "fail", "not locked again within 6 s"),
    ("a lock before the restart does not count", {"change": 65, "relock": 67,
                                                    "mutate": [_bumps(61, "timeline.locks", 1)]}, "fail", "unexplained relock"),
    ("the restart's own uncounted reset (Live re-activates the plug-in)", {"mutate": [_bumps(62, "timeline.locks", 1)]},
     "pass", None),
    ("a rewind after the operation", {"mutate": [_bumps(61, "timeline.lossesBy.rewind", 1)]}, "fail", "rewind: 1"),
    ("a mismatch after the relock", {"mutate": [_bumps(66, "timeline.lossesBy.mismatch", 1),
                                                _bumps(66, "timeline.losses", 1), _bumps(66, "timeline.locks", 1)]},
     "fail", "mismatch: 1"),
    ("an extra lock after the recovery", {"mutate": [_bumps(80, "timeline.locks", 1)]}, "fail", "unexplained relock"),
    ("a reason counter going down while held", {"change": 61, "relock": 63,
                                                "mutate": [_bumps(0, "timeline.lossesBy.rewind", 5), _bumps(62, "timeline.lossesBy.rewind", -1)]},
     "fail", "timeline.lossesBy.rewind went down"),
    ("a reason without its loss during the recovery", {"mutate": [_bumps(62, "timeline.lossesBy.dropout", 1)]}, "fail",
     "loss accounting"),
    ("late after the relock, at the boundary", {"mutate": [_bumps(63, "bridge.late", 1)]}, "fail", "late: 1"),
    ("a loss after the relock, uncorroborated", {"mutate": [_bumps(80, "timeline.losses", 1),
                                                            _bumps(80, "timeline.locks", 1)]}, "fail", "relocked: 1"),
    ("no snapshot before the operation", {"op": 0}, "incomplete", "no baseline"),
    ("the snapshots end before the requested end", {"end": 1_000 * S}, "incomplete", "no snapshot after the baseline"),
    ("a gap in the snapshots", {"mutate": [lambda s: s.__delitem__(slice(70, 75))]}, "incomplete", "no snapshot from"),
    ("another instance", {"mutate": [lambda s: s[80].update(instanceId=8)]}, "incomplete", "more than one instance"),
    ("a missing field", {"mutate": [lambda s: s[61]["timeline"].pop("held")]}, "incomplete", "timeline.held"),
    ("the operation's time", {"op": float("nan")}, "incomplete", "time and the end after it not given"),
]


class RestartCheck(unittest.TestCase):
    def test_the_rule_table(self):
        for name, over, want, text in RESTART:
            res = _restart(**over)
            self.assertEqual(res["verdict"], want, (name, res["reasons"]))
            if text:
                self.assertTrue(any(text in x for x in res["reasons"]), (name, res["reasons"]))

    def test_the_restart_and_the_relock_times(self):
        res = _restart()
        self.assertAlmostEqual(res["restartS"], 0.5, places=9)
        self.assertAlmostEqual(res["relockS"], 2.0, places=9)   # from the last snapshot before the restart

    def test_the_cli_reads_the_log(self):
        snaps, op = restart_snaps()
        r = {"snapshots": snaps, "startNs": 0}
        with tempfile.TemporaryDirectory() as d:
            logp = os.path.join(d, "snapshots.log")
            with open(logp, "w") as f:
                f.write("\n".join(log_lines(r, EPOCH)) + "\n")
            at = datetime.datetime.fromtimestamp((EPOCH + op) / 1e9)
            out = os.path.join(d, "out")
            argv = ["--restart-check", "--label", "smoke-clock", "--snapshots-log", logp, "--at",
                    at.strftime("%Y-%m-%dT%H:%M:%S.%f"), "--for", "50", "--out", out]   # the log runs to 120 s
            with open(os.devnull, "w") as devnull:
                old, sys.stdout = sys.stdout, devnull
                try:
                    code = run.main(argv)
                finally:
                    sys.stdout = old
            with open(os.path.join(out, "restart-report.json")) as f:
                rep = json.load(f)
        self.assertEqual(rep["result"]["verdict"], "pass", rep["result"]["reasons"])
        self.assertEqual(code, run.EXIT_OK)


def pulse_wave(t0, t1, n, highs, level=5.0):
    dt = (t1 - t0) / (n - 1)
    times = [t0 + i * dt for i in range(n)]
    return {"times_s": times, "voltages_v": [level if any(s <= t < s + w for s, w in highs) else 0.0 for t in times]}


def peak_wave(t0, t1, n, highs, level=5.0):
    """An ideal peak-detect trace: a point is high when a pulse overlaps its sample interval. The real scope is not ideal
    (Gate D T1 lost every other 1 ms click: GateDSweepClicks); the clicks here are rb_hil's, hm.HOST_CLICK_S wide."""
    dt = (t1 - t0) / (n - 1)
    times = [t0 + i * dt for i in range(n)]
    return {"times_s": times,
            "voltages_v": [level if any(s < t + dt and s + w > t for s, w in highs) else 0.0 for t in times]}


class Capture(unittest.TestCase):
    def test_a_capture_s_kinds(self):
        click = pulse_wave(-0.002, 0.022, 6000, [(0.0, 0.001)], level=2.0)
        ok = hm.classify_capture(click, pulse_wave(-0.002, 0.022, 6000, [(0.00683, 0.005)]))
        self.assertAlmostEqual(ok["offset_s"], 0.00683, delta=6e-6)
        self.assertEqual(hm.classify_capture(click, pulse_wave(-0.002, 0.022, 6000, []))["kind"], "missing")
        two = pulse_wave(-0.002, 0.022, 6000, [(0.0, 0.001), (0.01, 0.001)], level=2.0)
        self.assertEqual(hm.classify_capture(two, pulse_wave(-0.002, 0.022, 6000, [(0.005, 0.003)]))["kind"], "acquisition")

    def test_pairing_is_one_to_one(self):
        self.assertEqual(hm.pair_clicks([0.1, 0.6], [0.11, 0.609])[1:], (0, 0, 0))
        self.assertEqual(hm.pair_clicks([0.1], [0.4])[1:], (1, 0, 1))
        self.assertEqual(hm.pair_clicks([0.0], [0.001, 0.004])[1:], (0, 1, 0))

    def test_acquisition_failures_are_retried_and_bounded(self):
        cap = run.capture_edges(FakeTimingScope([1.0], fail_every=3), 30, (0.0, 4.0), sleep=lambda s: None)
        self.assertEqual(len(cap["offsetsMs"]), 30)
        cap = run.capture_edges(FakeTimingScope([1.0], fail_after=0), 30, (0.0, 4.0), sleep=lambda s: None)
        self.assertEqual((cap["offsetsMs"], cap["attempts"]), ([], 80))

    def test_an_empty_scope_record_is_a_failed_capture_retried_not_a_crash(self):
        for reads in ({1}, {2}, {1, 2, 3}):   # CH1's read, CH2's read, three in a row
            scope = FakeTimingScope([1.0], empty_jitter=reads)
            cap = run.capture_edges(scope, 30, (0.0, 4.0), sleep=lambda s: None)
            self.assertEqual(len(cap["offsetsMs"]), 30, reads)
            self.assertEqual(len(cap["acquisitionFailures"]), len(reads) if reads != {1, 2, 3} else 3, reads)
            self.assertTrue(all("scope record" in f and ":WAV:PRE?" in f for f in cap["acquisitionFailures"]), reads)
            self.assertEqual(cap["attempts"], 30 + len(cap["acquisitionFailures"]))
        scope = FakeTimingScope([1.0], empty_always="jitter")   # persistent: the shared budget runs out, no traceback
        cap = run.capture_edges(scope, 30, (0.0, 4.0), sleep=lambda s: None)
        self.assertEqual((cap["offsetsMs"], cap["attempts"], len(cap["acquisitionFailures"])), ([], 80, 80))

    def test_a_scope_that_is_gone_is_not_a_failed_capture(self):
        with self.assertRaises(hil_scope.ScopeMissing):
            run.capture_edges(FakeTimingScope([1.0], lost_after=3), 30, (0.0, 4.0), sleep=lambda s: None)

    def test_a_reconnect_that_finds_no_scope_is_scope_missing_not_a_runtime_error(self):
        """GD-3 rerun, Codex minor: after an I/O fault _op reconnects through the backend's get_scope, which raises
        RuntimeError when no USB scope remains; that must be hil_scope.ScopeMissing (a scope failure, so Part 1 and Part 2
        write their abort reports), while a RuntimeError of the command itself stays one."""
        log = []

        class Dev:
            def write(self, cmd):
                log.append(("write", cmd))
                raise OSError("pipe error")

        def get_scope():
            log.append("get_scope")
            if len([x for x in log if x == "get_scope"]) > 1:
                raise RuntimeError("No Rigol scope found on USB")
            return Dev()

        sc = types.SimpleNamespace(get_scope=get_scope, invalidate_scope=lambda: log.append("invalidate"))
        scope = hil_scope.Scope(sc=sc, sleep=lambda s: None, clock=lambda: 0.0)
        with self.assertRaises(hil_scope.ScopeMissing) as cm:
            scope._op(lambda d: d.write(":RUN"))
        self.assertIn("No Rigol scope found", str(cm.exception))
        self.assertEqual(log, ["get_scope", ("write", ":RUN"), "invalidate", "get_scope"])
        self.assertIsInstance(cm.exception, run.scope_failures(scope))
        # The command's own RuntimeError (a SCPI error, memory depth refused) is not turned into a missing scope
        sc2 = types.SimpleNamespace(get_scope=lambda: object(), invalidate_scope=lambda: None)
        scope2 = hil_scope.Scope(sc=sc2, sleep=lambda s: None, clock=lambda: 0.0)

        def refuse(d):
            raise RuntimeError("ES-5 memory depth not accepted")
        with self.assertRaises(RuntimeError) as cm:
            scope2._op(refuse)
        self.assertNotIsInstance(cm.exception, hil_scope.ScopeMissing)
        # A reconnect that fails the way an I/O fault does is still retried (three attempts), then raised as that fault
        attempts = []

        def flaky():
            attempts.append(1)
            raise OSError("usb busy")
        scope3 = hil_scope.Scope(sc=types.SimpleNamespace(get_scope=flaky, invalidate_scope=lambda: None),
                                 sleep=lambda s: None, clock=lambda: 0.0)
        with self.assertRaises(OSError):
            scope3._op(lambda d: None)
        self.assertEqual(len(attempts), 3)

    def test_the_timebase(self):
        self.assertEqual([hm.timing_timebase(x - 10, x + 10)[0] for x in (6.0, 18.322, 40.0)], [0.002, 0.005, 0.005])


class Case(unittest.TestCase):
    def test_the_timing_case_and_its_config(self):
        c = hil_cases.timing_live_case(-0.3, click_out=2)
        self.assertEqual(c["config"], {"deviceTrimMs": {"dev1": -0.3}, "liveDevice": {"channel": 2}})
        with tempfile.TemporaryDirectory() as d:
            cfg = hil_host.seed_config(c, d, owner={"version": 2, "deviceName": "Clarett"}, repo=hil_cases.REPO)
        self.assertEqual(cfg["liveDevice"], {"uid": "", "name": "Clarett 8Pre", "channel": 2})
        self.assertNotIn("deviceName", cfg)
        self.assertEqual(cfg["trimMs"], 0.0)
        # Task 15b: rb_hil sets the engine's buffer per run (--engine-buffer); a deviceBufferFrames key in the scratch
        # config would override it in the same process, so the fixture carries none.
        self.assertNotIn("deviceBufferFrames", cfg)


class Cli(unittest.TestCase):
    def test_options_and_exclusions(self):
        a = run.parse_args(["--timing-live", "--buffers", "64,256", "--rates", "44100,48000", "--device-trim-ms", "0"])
        self.assertEqual(run.timing_configurations(a), [(64, 44100.0), (64, 48000.0), (256, 44100.0), (256, 48000.0)])
        for argv in (["--timing-live", "--timing-scope"], ["--timing-live", "--case", "pitch"], ["--timing-scope", "--ch2"],
                     ["--measure-trim"], ["--timing-scope"], ["--timing-live", "--label", "x"], ["--operation", "1=buffer"],
                     ["--timing-live", "--rates", "nan"], ["--timing-live", "--edges", "0"], ["--restart-check"],
                     ["--restart-check", "--label", "x"], ["--restart-check", "--timing-live", "--label", "x", "--at",
                                                           "2026-11-11T14:00:00"]):
            with self.assertRaises(SystemExit, msg=argv):
                quiet(run.parse_args, argv)


class FakeClock:
    """One capture a beat (0.5 s at 120 BPM) from 2 s after go."""

    def __init__(self, r):
        self.t = r["startNs"] + 2 * S

    def now(self):
        t = self.t
        self.t += S // 2
        return t


class FakeTimingScope:
    def __init__(self, offsets_ms, missing_every=0, fail_every=0, fail_after=None, fail_sweeps=False, empty_jitter=(),
                 empty_sweep=(), empty_always=None, lost_after=None):
        """empty_jitter / empty_sweep: 1-based indexes of the waveform reads (of that kind) answered with the scope's
        zero-point preamble (ScopeReplyError); empty_always "jitter" | "sweep": every such read; lost_after: every
        waveform read after that many raises ScopeMissing (the scope gone)."""
        self.offsets, self.k, self.arms, self.calls = list(offsets_ms), 0, 0, []
        self.empty_jitter, self.empty_sweep, self.empty_always, self.lost_after = set(empty_jitter), set(empty_sweep), empty_always, lost_after
        self.reads = {"jitter": 0, "sweep": 0}
        self.total_reads = 0
        self.missing_every, self.fail_every, self.fail_after = missing_every, fail_every, fail_after
        self.fail_sweeps = fail_sweeps

    def channel(self, ch, s, o):
        self.calls.append(("channel", ch, s, o))

    def arm(self, timebase, position, source, slope, level, free_running=False, points=None, acq_type="NORM"):
        self.arms += 1
        self.position = position
        self.calls.append(("arm", timebase, position, source, slope, level, free_running, points, acq_type))
        if self.fail_sweeps and timebase >= hm.PULSE_TIMEBASES[0]:
            return {"state": "invalid", "why": "did not arm"}
        if (self.fail_every and self.arms % self.fail_every == 0) or (self.fail_after is not None and self.arms > self.fail_after):
            return {"state": "invalid", "why": "did not arm"}
        return {"state": "armed", "why": None}

    def wait_stop(self, timeout):
        return True

    def waveform(self, ch, timebase=None, points=None):
        kind = "sweep" if timebase >= hm.PULSE_TIMEBASES[0] else "jitter"
        self.reads[kind] += 1
        self.total_reads += 1
        if self.lost_after is not None and self.total_reads > self.lost_after:
            raise hil_scope.ScopeMissing("the scope went away")
        if self.empty_always == kind or self.reads[kind] in (self.empty_jitter if kind == "jitter" else self.empty_sweep):
            raise hil_scope.ScopeReplyError("malformed scope reply to :WAV:PRE? after 2 attempts: "
                                            "'2,2,0,1,0.000000,0.000000,0,0.000000,0,0' (invalid waveform point count or spacing)")
        t0 = getattr(self, "position", (hm.DIVS_H / 2.0 - 1) * timebase) - hm.DIVS_H / 2.0 * timebase
        if timebase >= hm.PULSE_TIMEBASES[0]:   # a pulse-count sweep: a click and its edge every beat (peak detect)
            beats = [0.5 * k for k in range(-int(timebase / 0.5), int(11 * timebase / 0.5) + 1)]   # the whole window
            highs = [(b, hm.HOST_CLICK_S) for b in beats] if ch == 1 else [(b + 0.001, 0.005) for b in beats]
            return dict(peak_wave(t0, t0 + hm.DIVS_H * timebase, points or hm.POINTS, highs, 2.0 if ch == 1 else 5.0), invalid=None)
        if ch == 1:
            return dict(pulse_wave(t0, t0 + hm.DIVS_H * timebase, points, [(0.0, hm.HOST_CLICK_S)], level=2.0), invalid=None)
        off = self.offsets[self.k % len(self.offsets)] / 1000.0
        self.k += 1
        highs = [] if self.missing_every and self.k % self.missing_every == 0 else [(off, 0.005)]
        return dict(pulse_wave(t0, t0 + hm.DIVS_H * timebase, points, highs), invalid=None)


class FakeTimingHost:
    """rb_hil --hardware on the timing case: `stall` empty polls first, then hello, a snapshot, ready; go; the
    snapshots; done after stop."""

    def __init__(self, r, exit_code=0, extra=(), ready=None, stall=0):
        self.r, self.exit_code, self.extra, self.ready, self.stall = r, exit_code, list(extra), ready, stall
        self.started, self.sent, self.k, self.stopped, self.queue = None, [], 0, False, []

    def start(self, path, env, args=(), case_dir=None):
        self.started = list(args)
        snaps = self.r["snapshots"]
        ready = {"ev": "ready", "t_ns": snaps[0]["t_ns"], "generation": 3, "sampleRate": 48000.0, "bufferFrames": 256,
                 "renderOrder": "unknown", "foreign": True, "commonDelayMs": 1.0, "liveBlocksHeld": 14, "hostBlock": 256}
        ready.update(self.ready or {})
        self.queue = [{"ev": "hello", "t_ns": 1}, dict(snaps[0]), ready]

    def next_event(self, timeout):
        if self.stall:
            self.stall -= 1
            return None
        if self.queue:
            return self.queue.pop(0)
        if self.stopped:
            raise hil_host.HostExited()
        if 0 < self.k < len(self.r["snapshots"]):
            ev = dict(self.r["snapshots"][self.k])
            self.k += 1
            return ev
        return None

    def go(self):
        self.sent.append("go")
        self.queue += [{"ev": "go", "t_ns": self.r["startNs"]}] + self.extra
        self.k = 1

    def stop(self):
        self.sent.append("stop")
        self.stopped = True
        self.queue.append({"ev": "done", "t_ns": 0, "blocks": 1})

    def finish(self, timeout=30.0):
        return self.exit_code


def live_one(r, host, edges=30, click_out=None, buffer=256, clock=None):
    argv = ["--timing-live", "--edges", str(edges), "--device-trim-ms", "-0.3"] + (["--click-out", str(click_out)] if click_out else [])
    args = run.parse_args(argv)
    with tempfile.TemporaryDirectory() as d:
        res = run.timing_live_one(args, FakeTimingScope(r["offsetsMs"][:edges]), lambda: host, d, buffer, 48000.0, -0.3,
                                  sleep=lambda s: None, log=lambda *a: None, now_ns=(clock or FakeClock(r)).now,
                                  clock=FakeMonotonic().now)
        saved = None
        p = os.path.join(d, "timing-live-%d-48000" % buffer, "timing.json")
        if os.path.exists(p):
            with open(p) as f:
                saved = json.load(f)
    return res, saved


class FakeMonotonic:
    """The readiness deadline's clock: 0.5 s per poll."""

    def __init__(self):
        self.t = 0.0

    def now(self):
        self.t += 0.5
        return self.t


class Runners(unittest.TestCase):
    def test_the_live_run_collects_its_evidence_and_passes_a_good_run(self):
        r = trimmed()
        host = FakeTimingHost(r)
        res, saved = live_one(r, host)
        self.assertEqual(saved["edgesRequested"], 30)
        self.assertEqual(saved["host"], {"exit": 0, "completed": True, "faults": [], "errors": []})
        self.assertGreater(saved["endNs"], saved["offsetTimesNs"][-1] - 1)
        self.assertEqual(host.started[host.started.index("--device-rate") + 1], "48000")
        self.assertEqual(host.sent, ["go", "stop"])
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])

    def test_1_readiness_waits_out_empty_polls_until_its_deadline(self):
        r = trimmed()
        res, _ = live_one(r, FakeTimingHost(r, stall=10))   # 5 s of silence before hello and ready
        self.assertEqual(res["ship"]["verdict"], "pass", res["ship"]["reasons"])
        host = FakeTimingHost(r, stall=10 ** 6)
        res, _ = live_one(r, host)
        self.assertEqual(res["ship"]["verdict"], "invalid")
        self.assertIn("stop", host.sent)

    def test_faults_and_exit_reach_the_verdict(self):
        r = trimmed()
        res, _ = live_one(r, FakeTimingHost(r, exit_code=1, extra=[{"ev": "fault", "t_ns": 0, "what": "generation changed"}]))
        self.assertTrue(has(res, "ship", "rb_hil fault: generation changed"))
        self.assertTrue(has(res, "ship", "rb_hil exited 1"))

    def test_a_configuration_that_did_not_apply_is_invalid(self):
        r = trimmed()
        host = FakeTimingHost(r)
        res, _ = live_one(r, host, edges=5, buffer=64)
        self.assertEqual(res["ship"]["verdict"], "invalid")
        self.assertTrue(has(res, "ship", "bridge.bufferFrames 256, not 64"))
        self.assertIn("stop", host.sent)

    def test_the_scope_run_from_saved_edges_reads_one_instance_from_the_log(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(verdicts(run_scope_cli(d)), ("pass", "pass"))
            self.assertEqual(run_scope_cli(d, label="nobody")["ship"]["verdict"], "incomplete")
            self.assertEqual(run_scope_cli(d, edges={"edgesRequested": 400})["ship"]["verdict"], "incomplete")
            self.assertEqual(run_scope_cli(d, edges={"offsetsMs": [1.0, float("nan")]})["ship"]["verdict"], "incomplete")
            self.assertEqual(run_scope_cli(d, others=[(9, "smoke-clock")])["ship"]["verdict"], "incomplete")
            late = run_scope_cli(d, late_at=CLOSE + 3)   # Codex 8: after the capture's end: not evidence
            self.assertEqual(late["ship"]["verdict"], "pass", late["ship"]["reasons"])

    def test_measure_trim_refuses_after_a_failed_native_run(self):
        r = load_raw()
        args = run.parse_args(["--timing-live", "--measure-trim", "--edges", "30"])
        host = FakeTimingHost(r, exit_code=1)
        with tempfile.TemporaryDirectory() as d:
            with open(os.devnull, "w") as devnull:
                old, sys.stdout = sys.stdout, devnull
                try:
                    code = run.timing_live_run(args, d, scope=FakeTimingScope(r["offsetsMs"][:30]),
                                               host_factory=lambda: host, preflight_fn=lambda a: None,
                                               now_ns=FakeClock(r).now, sleep=lambda s: None)
                finally:
                    sys.stdout = old
            with open(os.path.join(d, "timing-report.json")) as f:
                rep = json.load(f)
        self.assertEqual(code, run.EXIT_FAIL)
        self.assertNotIn("trim", rep)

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


def run_scope_cli(d, edges=None, label="smoke-clock", others=(), late_at=None, extra=(), trim="-0.3", expect_exit=False):
    r = trimmed()
    if late_at is not None:
        bump(r, late_at, "bridge.late", 1)
    shift = EPOCH - r["startNs"]
    logp = os.path.join(d, "snapshots.log")
    with open(logp, "w") as f:
        f.write("\n".join(log_lines(r, shift, others=others)) + "\n")
    saved = {"offsetsMs": r["offsetsMs"], "offsetTimesNs": [t + shift for t in r["offsetTimesNs"]],
             "pulseSweeps": [dict(sw, timeNs=sw["timeNs"] + shift) for sw in r["pulseSweeps"]], "pulseSweepFailures": [],
             "edgesRequested": 200, "pulses": {"missing": 0, "duplicate": 0}, "acquisitionFailures": [],
             "startNs": EPOCH, "endNs": r["endNs"] + shift}
    saved.update(edges or {})
    ep = os.path.join(d, "edges.json")
    with open(ep, "w") as f:
        json.dump(saved, f)
    out = os.path.join(d, "out")
    argv = ["--timing-scope", "--edges-from", ep, "--snapshots-log", logp, "--label", label, "--out", out,
            "--live-buffer", "256"] + (["--device-trim-ms", trim] if trim is not None else []) + list(extra)
    if "--config-file" not in argv:   # never the owner's file in a test: a scratch one with the same trim
        cfgp = os.path.join(d, "trim-config.json")
        with open(cfgp, "w") as f:
            json.dump({"version": 3, "trimMs": 0.0, "devices": [{"id": "dev1", "uid": "", "name": "ES-8"}],
                       "modules": [{"id": "es8", "type": "es8", "device": "dev1"}],
                       "deviceTrimMs": {"dev1": float(trim) if trim is not None else -0.3}}, f)
        argv += ["--config-file", cfgp]
    with open(os.devnull, "w") as devnull:
        old, olderr, sys.stdout, sys.stderr = sys.stdout, sys.stderr, devnull, devnull
        try:
            code = run.main(argv)
        finally:
            sys.stdout, sys.stderr = old, olderr
    if expect_exit:
        raise SystemExit(code)
    with open(os.path.join(out, "timing-report.json")) as f:
        return json.load(f)["runs"][0]



class CodexRound3(unittest.TestCase):
    """The third gate's reproductions on b87022c (scratchpad codexGate15ac.md), one test each."""

    def test_1_an_increment_a_later_reset_hides_still_fails(self):
        for key in ("late", "pushFailures", "rendererDropped", "failingCuts", "cutFenced", "eligibleCuts"):
            r = trimmed()
            if key in ("late", "pushFailures"):
                setv(r, 60, "bridge." + key, 1, 61)   # 1 at snapshot 60, back to 0 at 61
            else:   # Task 15c: through the cut record, its totals with it
                recset(r, 60, key, 1, 61)
                if key == "failingCuts":
                    recset(r, 60, "failingBy.invalidContinuous", 1, 61)
                if key == "eligibleCuts":
                    recset(r, 60, "events", 1, 61)
            for res in both(r):
                self.assertEqual(res["ship"]["verdict"], "fail", key)
                self.assertTrue(has(res, "ship", "went down at 61.0 s"), (key, res["ship"]["reasons"]))

    def test_1_a_counter_that_goes_down_fails(self):
        for key in ("bridge.late", "timeline.losses", "timeline.locks", "timeline.liveBreaks", "timeline.lossesBy.dropout"):
            r = trimmed()
            setv(r, 0, key, 5)
            setv(r, 60, key, 3)
            self.assertTrue(has(hm.evaluate_timing(r), "ship", key + " went down"), key)

    def test_2_any_invalid_capture_record_makes_the_evidence_incomplete(self):
        for t in ("dup", "before", "after"):
            r = trimmed()
            extra = {"dup": r["offsetTimesNs"][-1], "before": r["startNs"] - S, "after": r["endNs"] + S}[t]
            r["offsetsMs"].append(9.0)
            r["offsetTimesNs"].append(extra)
            if t == "before":   # keep the list in capture order
                r["offsetsMs"].insert(0, r["offsetsMs"].pop())
                r["offsetTimesNs"].insert(0, r["offsetTimesNs"].pop())
            for res in both(r):
                self.assertEqual(res["ship"]["verdict"], "incomplete", t)

    def test_3_a_run_without_a_judged_span_is_incomplete(self):
        r = trimmed()
        r.update(edgesRequested=1, offsetsMs=[1.0], offsetTimesNs=[r["startNs"] + S // 4], endNs=r["startNs"] + S // 2)
        res = hm.evaluate_timing(r)
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        self.assertTrue(has(res, "ship", "capture 0: captured before the warm-up ended"))
        r = trimmed()   # five edges after the warm-up, the capture over at 4.5 s: 4 s judged, less than 10 s
        r.update(edgesRequested=5, offsetsMs=r["offsetsMs"][:5], offsetTimesNs=r["offsetTimesNs"][:5],
                 endNs=r["startNs"] + 4 * S + S // 2,
                 pulseSweeps=[dict(r["pulseSweeps"][0], timeNs=r["startNs"] + 3 * S)])
        res = hm.evaluate_timing(r)
        self.assertTrue(has(res, "ship", "judged 4.0 s, less than 10.0 s"), res["ship"]["reasons"])
        r = trimmed()   # 30 edges, 0.5 s apart from 2 s, over at 17 s: 16 s judged, at least max(10, 0.9 x 29 x 0.5)
        r.update(edgesRequested=30, offsetsMs=r["offsetsMs"][:30], offsetTimesNs=r["offsetTimesNs"][:30],
                 endNs=r["startNs"] + 17 * S, pulseSweeps=r["pulseSweeps"][:1])
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "pass")

    def test_4_and_5_the_restart_check_covers_its_end_and_reads_one_support_interval(self):
        snaps, op = restart_snaps()
        early = [s for s in snaps if s["t_ns"] <= op + int(2.5 * S)]   # the log stops 2.5 s after the change
        self.assertEqual(hm.evaluate_restart(early, op, op + 60 * S)["verdict"], "incomplete")
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(run_restart_cli(d, early, op, 60)["verdict"], "incomplete")
            snaps, op = restart_snaps()
            for s in snaps[120:]:   # a loss at the closing snapshot (120 s), its break in the following interval
                s["timeline"]["losses"] += 1
                s["timeline"]["locks"] += 1
                s["timeline"]["lossesBy"]["dropout"] += 1
            extra = copy.deepcopy(snaps[-1])
            extra["t_ns"] += S
            extra["timeline"]["liveBreaks"] += 1
            snaps.append(extra)
            res = run_restart_cli(d, snaps, op, 59.5)   # the end at 120 s
            self.assertEqual(res["verdict"], "pass", res["reasons"])

    def test_6_activity_after_the_support_snapshot_does_not_matter(self):
        r = trimmed()
        setv(r, CLOSE + 3, "instanceId", 8)
        for res in both(r):
            self.assertEqual(res["ship"]["verdict"], "pass", res["ship"]["reasons"])

    def test_7_zero_identities_and_generations_are_refused(self):
        for key in ("instanceId", "bridge.generation", "timeline.liveGeneration"):
            r = trimmed()
            setv(r, 0, key, 0)
            self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete", key)
        snaps, op = restart_snaps()   # a held snapshot inside a restart may carry generation 0 (the engine starting)
        snaps[61]["bridge"]["generation"] = 0
        snaps[61]["timeline"]["held"] = True
        res = hm.evaluate_restart(snaps, op, op + 50 * S)
        self.assertEqual(res["verdict"], "pass", res["reasons"])   # 3 -> 0 -> 4 is one restart
        snaps[90]["bridge"]["generation"] = 0   # a locked snapshot with generation 0 is not evidence
        self.assertEqual(hm.evaluate_restart(snaps, op, op + 50 * S)["verdict"], "incomplete")


def run_restart_cli(d, snaps, op, for_s):
    logp = os.path.join(d, "restart.log")
    with open(logp, "w") as f:
        f.write("\n".join(log_lines({"snapshots": snaps}, EPOCH)) + "\n")
    at = datetime.datetime.fromtimestamp((EPOCH + op) / 1e9)
    out = os.path.join(d, "out-restart")
    argv = ["--restart-check", "--label", "smoke-clock", "--snapshots-log", logp, "--at", at.strftime("%Y-%m-%dT%H:%M:%S.%f"),
            "--for", str(for_s), "--out", out]
    with open(os.devnull, "w") as devnull:
        old, sys.stdout = sys.stdout, devnull
        try:
            run.main(argv)
        finally:
            sys.stdout = old
    with open(os.path.join(out, "restart-report.json")) as f:
        return json.load(f)["result"]


# ---- SEQUENCES: per-interval behaviour, for the timing evaluator and the T7 check ----

def _seq_reset(key, k):
    return lambda r: setv(r, k, key, 1, k + 1)


def _seq_down(key, k):
    def f(r):
        setv(r, 0, key, 5)
        setv(r, k, key, 3)
    return f


def _seq_rec_reset(key, k):
    return lambda r: recset(r, k, key, 1, k + 1)


def _seq_rec_down(key, k):
    def f(r):   # the events with their eligible cuts, so only the decrease is wrong
        for field in ("events", "eligibleCuts", "eligibleDiscards"):
            recset(r, 0, field, 5)
        recset(r, k, key, 3)
        if key == "events":
            recset(r, k, "eligibleCuts", 5)
    return f


TIMING_SEQUENCES = (
    [("increment then reset: " + key, _seq_reset("bridge." + key, 60), FAIL) for key in ("late", "pushFailures")]
    + [("increment then reset: cutRecord." + key, _seq_rec_reset(key, 60), FAIL)
       for key in ("rendererDropped", "unanchoredOther", "failingDiscards", "cutFenced", "mismatched", "rewindDropped")]
    + [("decrease: " + key, _seq_down(key, 60), FAIL) for key in
       ("bridge.late", "timeline.losses", "timeline.locks", "timeline.liveBreaks", "timeline.lossesBy.stale")]
    + [("decrease: cutRecord." + key, _seq_rec_down(key, 60), FAIL) for key in ("eligibleCuts", "eligibleDiscards", "events")]
    # Task 15c: the undecided gauges go up and down (never judged as counters) and are decided in the next snapshot.
    + [("an undecided cut decided eligible in the next snapshot",
        lambda r: (recset(r, 60, "undecidedCuts", 1, 61), recset(r, 60, "undecidedDiscards", 3, 61),
                   destination_break(r, 61, 1, 3)), "pass"),
       ("an undecided cut decided failing in the next snapshot",
        lambda r: (recset(r, 60, "undecidedCuts", 1, 61), recset(r, 60, "undecidedDiscards", 3, 61),
                   failcut(r, 61, "invalidContinuous", discards=3)), FAIL),
       ("an undecided cut still undecided at the closing snapshot",
        lambda r: (recset(r, 100, "undecidedCuts", 1), recset(r, 100, "undecidedDiscards", 3)), INC)]
    + [("loss counted then taken back", lambda r: (loss(r, 60), loss(r, 61, n=-1)), FAIL),
       ("an uncounted relock (FrameLock::reset)", lambda r: bump(r, 60, "timeline.locks", 1), FAIL),
       ("a reason without a loss", lambda r: bump(r, 60, "timeline.lossesBy.dropout", 1), FAIL),
       ("a loss without a reason", lambda r: (bump(r, 60, "timeline.losses", 1), bump(r, 60, "timeline.locks", 1)), FAIL),
       ("a loss held to the next snapshot, then the relock",
        lambda r: (bump(r, 60, "timeline.losses", 1), bump(r, 60, "timeline.lossesBy.dropout", 1),
                   setv(r, 60, "timeline.held", True, 61), bump(r, 61, "timeline.locks", 1),
                   bump(r, 60, "timeline.liveBreaks", 1)), "pass"),
       ("a late snapshot moved before the baseline", lambda r: move_snapshot(r, 60, 0.5, "bridge.late"), INC),
       ("a late snapshot moved beyond the support", lambda r: move_snapshot(r, 60, CLOSE + 5, "bridge.late"), INC),
       ("a duplicated snapshot", lambda r: r["snapshots"].insert(60, copy.deepcopy(r["snapshots"][60])), INC),
       ("an out-of-order snapshot after the window",
        lambda r: r["snapshots"].insert(110, copy.deepcopy(r["snapshots"][105])), INC),
       ("identity flip inside the window", lambda r: setv(r, 60, "instanceId", 8, 61), INC),
       ("identity flip at the baseline", lambda r: setv(r, 1, "instanceId", 8, 2), INC),
       ("identity flip at the support snapshot", lambda r: setv(r, CLOSE + 1, "instanceId", 8, CLOSE + 2), "pass"),
       ("identity flip after the support", lambda r: setv(r, CLOSE + 2, "instanceId", 8), "pass"),
       ("invalid support snapshot", lambda r: r["snapshots"][CLOSE + 1]["timeline"].pop("held"), "pass"),
       ("missing closing snapshot", lambda r: r.update(snapshots=r["snapshots"][:CLOSE]), INC),
       ("closing snapshot too late", lambda r: r.update(snapshots=r["snapshots"][:CLOSE] + r["snapshots"][CLOSE + 3:]), INC),
       ("support present for a loss at the close", lambda r: (loss(r, CLOSE), bump(r, CLOSE + 1, "timeline.liveBreaks", 1)),
        "pass"),
       ("support absent for a loss at the close", lambda r: (loss(r, CLOSE), r.update(snapshots=r["snapshots"][:CLOSE + 1])),
        FAIL),
       ("lead support lends its break to the first interval",
        lambda r: (loss(r, 2), bump(r, 1, "timeline.liveBreaks", 1)), "pass"),
       ("a break before the lead support does not", lambda r: (loss(r, 3), bump(r, 1, "timeline.liveBreaks", 1)), FAIL),
       ("generation 0 while locked", lambda r: setv(r, 60, "bridge.generation", 0, 61), INC),
       ("a sweep's last click with its edge due after the window (none recorded)",
        lambda r: r["pulseSweeps"][0].update(clicksS=r["pulseSweeps"][0]["clicksS"] + [8.4995]), "pass"),
       ("held with generation 0 (a transient) still fails as a restart",
        lambda r: (setv(r, 60, "bridge.generation", 0, 61), setv(r, 60, "timeline.held", True, 61)), FAIL)])


def move_snapshot(r, k, to_s, counter):
    """Codex round 4's crop: snapshot k carries a counter increment and is moved (its list position unchanged) to another
    time; the gap it leaves stays under 2.5 s."""
    snap = r["snapshots"][k]
    node, key = node_of(snap, counter)
    node[key] += 1
    snap["t_ns"] = r["startNs"] + int(to_s * S)


def _t7(k_from, key, value, k_to=None):
    def f(snaps):
        for snap in snaps[k_from:k_to]:
            node, last = node_of(snap, key)
            node[last] = value
    return f


RESTART_SEQUENCES = [
    ("increment then reset after the relock", {"mutate": [_t7(80, "bridge.late", 1, 81)]}, "fail"),
    ("an increment inside the recovery is not judged", {"mutate": [lambda s: failcut(s, 61, "invalidTimeout", 2)]}, "pass"),
    ("a decrease inside the recovery, generation stable",
     {"mutate": [lambda s: recset(s, 61, "failingCuts", 1, 62), lambda s: recset(s, 61, "failingBy.unplaceable", 1, 62)]},
     "fail"),
    ("decrease after the relock", {"mutate": [lambda s: recset(s, 80, "rendererDropped", 3),
                                              lambda s: recset(s, 90, "rendererDropped", 1)]}, "fail"),
    ("identity flip inside", {"mutate": [_t7(70, "instanceId", 8, 71)]}, "incomplete"),
    ("identity flip after the support", {"mutate": [_t7(113, "instanceId", 8)]}, "pass"),
    ("missing closing snapshot", {"mutate": [lambda s: s.__delitem__(slice(111, None))]}, "incomplete"),
    ("support present for a loss at the close",
     {"mutate": [_bumps(111, "timeline.losses", 1), _bumps(111, "timeline.lossesBy.dropout", 1),
                 _bumps(111, "timeline.locks", 1), _bumps(112, "timeline.liveBreaks", 1)]}, "pass"),
    ("support absent for a loss at the close",
     {"mutate": [_bumps(111, "timeline.losses", 1), _bumps(111, "timeline.lossesBy.dropout", 1),
                 _bumps(111, "timeline.locks", 1), lambda s: s.__delitem__(slice(112, None))]}, "fail"),
    ("restart before the operation", {"change": 59, "relock": 60}, "fail"),
    ("a stopped engine's generation 0 mid-restart is one restart",
     {"mutate": [_t7(61, "bridge.generation", 0, 62), _t7(61, "timeline.held", True, 62)]}, "pass"),
    ("a second restart after a generation 0", {"mutate": [_t7(80, "bridge.generation", 0, 81), _t7(80, "timeline.held", True, 81),
                                                          _t7(81, "bridge.generation", 5)]}, "fail"),
]


class Sequences(unittest.TestCase):
    def test_the_timing_evaluator(self):
        for name, mutate, want in TIMING_SEQUENCES:
            r = trimmed()
            mutate(r)
            for res in both(r):
                self.assertEqual(res["ship"]["verdict"], want, (name, res["ship"]["reasons"]))

    def test_the_restart_check(self):
        for name, over, want in RESTART_SEQUENCES:
            res = _restart(**over)
            self.assertEqual(res["verdict"], want, (name, res["reasons"]))


class ClickDev:
    """A DS1202Z-E backend on a virtual clock (hil_scope.Scope drives it): Live's click every beat; a single sweep armed
    at t triggers on the first click a division after it and stops once the post-trigger window has passed. Each query
    costs query_s, each waveform transfer transfer_s (Codex round 4's latencies)."""

    def __init__(self, clock, beat, query_s=0.025):
        self.clock, self.beat, self.query_s = clock, beat, query_s
        self.armed_at, self.trig, self._scal, self._offs = None, None, 0.001, 0.0

    def write(self, s):
        if s == ":SING":
            self.armed_at = self.clock()
            self.trig = math.ceil((self.armed_at + self._scal) / self.beat) * self.beat

    def query(self, q):
        self.clock.sleep(self.query_s)
        if q == ":TRIG:STAT?":
            if self.armed_at is None:
                return "STOP"
            return "STOP" if self.clock() >= self.trig + (hm.DIVS_H - 1) * self._scal else "WAIT"
        if q == ":TIM:OFFS?":
            return str(self._offs)
        if q == ":TIM:SCAL?":
            return str(self._scal)
        if q == ":ACQ:MDEP?":
            return str(hm.ES5_POINTS_DUAL)
        raise AssertionError(q)


def scope_flow(beat, transfer_s=0.1, emits=lambda k: True, double_once=False, edge_ms=1.0, double_gap=0.06):
    """The real Scope.arm / wait_stop flow on ClickDev; the traces generated from the clicks (every beat) and the clock's
    pulses (beat k when emits(k), 1 ms after the click; with double_once a second pulse on one beat of the first sweep)."""
    import hil_scope
    import test_hil_run as thr
    clock = thr.Clock()
    dev = ClickDev(clock, beat)
    scope = hil_scope.Scope(sc=thr.fake_sc(dev), sleep=clock.sleep, clock=clock)
    scope.dev = dev
    scope.channel = lambda ch, scale, offset: None   # the channel settings are not what this flow tests
    doubled = set()

    def waveform(ch, timebase=None, points=None):
        clock.sleep(transfer_s)
        long_sweep = timebase >= hm.PULSE_TIMEBASES[0]
        n = points
        k0 = int(round(dev.trig / beat))
        if long_sweep and double_once and not doubled:
            doubled.add(k0 + 3)
        ks = range(k0 - 1, k0 + int(hm.DIVS_H * timebase / beat) + 2)
        t0 = dev._offs - hm.DIVS_H / 2.0 * timebase   # the screen's left edge, from the position set
        if ch == 1:
            highs = [((k - k0) * beat, hm.HOST_CLICK_S) for k in ks]
        else:
            highs = [((k - k0) * beat + edge_ms / 1000.0, 0.002) for k in ks if emits(k)]
            # A second pulse double_gap after the first (60 ms, or 44 ms: the jitter window ends about 59 ms after the click).
            # Closer pulses merge at the sweep's resolution (hm.pulse_resolved_spacing_s); the jitter captures resolve them.
            highs += [((k - k0) * beat + double_gap, 0.002) for k in ks if k in doubled]
        make = peak_wave if long_sweep else pulse_wave   # a plain record: an ideal one for the sweep, as the jitter captures
        return dict(make(t0, t0 + hm.DIVS_H * timebase, n, highs, 2.0 if ch == 1 else 5.0), invalid=None)
    scope.waveform = waveform
    return scope, clock


def scope_run_evidence(beat, n=40, **flow):
    scope, clock = scope_flow(beat, **flow)
    start = int((clock() - 1.5) * S)
    cap = run.collect_timing(scope, n, hm.capture_window_ms("timing", 1.0, 0.0, 0.0), beat, sleep=clock.sleep,
                             now_ns=lambda: int(clock() * S), run_start_ns=start)
    end = int(clock() * S)
    tmpl = trimmed()["snapshots"][1]
    snaps, t = [], start - S // 2
    while t <= end + 3 * S:
        snaps.append(dict(copy.deepcopy(tmpl), t_ns=t))
        t += S
    for k, s in enumerate(snaps):
        s["timeline"]["filter"]["liveOutliers"] = k // 5
    return {"path": "scope", "mode": "timing", "host": None, "startNs": start, "endNs": end, "edgesRequested": n,
            "offsetsMs": cap["offsetsMs"], "offsetTimesNs": cap["offsetTimesNs"], "pulseSweeps": cap["pulseSweeps"],
            "pulseSweepFailures": cap["pulseSweepFailures"],
            "pulses": {"missing": cap["missing"], "duplicate": cap["duplicate"]},
            "acquisitionFailures": cap["acquisitionFailures"], "snapshots": snaps,
            "config": {"liveBuffer": 256, "tempo": 60.0 / beat, "deviceTrimMs": 0.0, "trimMs": 0.0}}


class CodexRound4(unittest.TestCase):
    """The fourth gate's reproductions (scratchpad codexGate15ad.md); items 1, 2 and 4 are rows in the tables."""

    def test_3_clean_scope_runs_pass_at_60_120_and_180_bpm_with_real_latencies(self):
        for bpm in (60, 120, 180):
            for transfer in (0.1, 0.05):
                raw = scope_run_evidence(60.0 / bpm, transfer_s=transfer)
                self.assertGreaterEqual(len(raw["pulseSweeps"]), 2, bpm)
                res = hm.evaluate_timing(raw)
                self.assertEqual(res["ship"]["verdict"], "pass", (bpm, transfer, res["ship"]["reasons"]))

    def test_1_a_clock_missing_every_other_pulse_fails_although_the_captures_see_no_gap(self):
        raw = scope_run_evidence(0.5, emits=lambda k: k % 2 == 0)
        self.assertEqual(hm.evaluate_timing(raw)["ship"]["verdict"], "fail")
        for sw in raw["pulseSweeps"]:   # every sweep shows it, whatever the jitter captures happened to sample
            self.assertTrue(hm.pulse_sweep_problems(sw, 0.5, 1.0, 10.0)[0])
        raw.update(pulses={"missing": 0, "duplicate": 0}, edgesRequested=len(raw["offsetsMs"]))   # Codex: captures on
        res = hm.evaluate_timing(raw)                                                           # odd beats only
        self.assertEqual(res["ship"]["verdict"], "fail")
        self.assertTrue(has(res, "ship", "pulse count, sweep 0"), res["ship"]["reasons"])

    def test_1_one_doubled_pulse_fails(self):
        for gap in (0.06, 0.044, 0.02, 0.012):
            res = hm.evaluate_timing(scope_run_evidence(0.5, double_once=True, double_gap=gap))
            self.assertEqual(res["ship"]["verdict"], "fail", gap)
            self.assertTrue(has(res, "ship", "pulse count, sweep 0"), (gap, res["ship"]["reasons"]))

    def test_1_a_doubled_pulse_in_a_jitter_capture_still_fails(self):
        cap = run.capture_edges(FakeTimingScope([1.0]), 10, (0.0, 4.0), sleep=lambda s: None)
        self.assertEqual(cap["duplicate"], 0)
        ch1 = pulse_wave(-0.001, 0.011, 6000, [(0.0, 0.001)], level=2.0)
        ch2 = pulse_wave(-0.001, 0.011, 6000, [(0.001, 0.0015), (0.003, 0.001)])
        self.assertEqual(hm.classify_capture(ch1, ch2)["kind"], "duplicate")

    def test_1_short_or_too_few_sweeps_are_incomplete(self):
        r = trimmed()
        r["pulseSweeps"][0]["spanS"] = 7.0   # 14 beats at 120 BPM
        r["pulseSweeps"][0]["clicksS"] = [x for x in r["pulseSweeps"][0]["clicksS"] if x <= 6.5]
        r["pulseSweeps"][0]["edgesS"] = [x for x in r["pulseSweeps"][0]["edgesS"] if x <= 6.5]
        res = hm.evaluate_timing(r)
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        self.assertTrue(has(res, "ship", "less than 16 beats"))
        r = trimmed()
        r["pulseSweeps"] = r["pulseSweeps"][:1]   # 9 s of 101 s judged: under 10 %
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "pulse-count sweeps cover 9.0 s"))
        r = trimmed()
        del r["pulseSweeps"]
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "no pulse-count sweeps"))


    def test_3_completion_timestamps_closer_than_a_beat_are_not_rejected(self):
        r = trimmed()   # Codex's 60 BPM case: triggers 1 s apart stamped 725 ms apart; no spacing rule any more
        r["config"]["tempo"] = 60.0
        r.update(edgesRequested=80, offsetsMs=r["offsetsMs"][:80],
                 offsetTimesNs=[r["startNs"] + 2 * S + i * S - (int(0.275 * S) if i % 2 else 0) for i in range(80)])
        r["pulseSweeps"] = [dict(sw, spanS=17.0, clicksS=[float(k) for k in range(17)],
                                 edgesS=[k + 0.001 for k in range(17)]) for sw in r["pulseSweeps"]]
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "pass", hm.evaluate_timing(r)["ship"]["reasons"])

    def test_5_a_mistyped_tempo_is_incomplete_not_a_crash(self):
        r = trimmed()
        r["config"]["tempo"] = "120"
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete")


def sweep_at(bpm, cd_ms, span_beats=17.0, first=0.0, start=-0.25, drop_edges=(), extra_edges=(), clicks_upto=None):
    """A pulse-count sweep record: clicks every beat from `first`, each clock edge cd_ms after its click."""
    beat = 60.0 / bpm
    span = span_beats * beat
    hi = start + span
    clicks = []
    t = first
    while t <= hi + 1e-12 and (clicks_upto is None or t <= clicks_upto):
        clicks.append(round(t, 9))
        t += beat
    edges_s = sorted([round(c + cd_ms / 1000.0, 9) for k, c in enumerate(clicks)
                      if k not in drop_edges and c + cd_ms / 1000.0 <= hi] + list(extra_edges))
    return {"timeNs": 0, "acqType": "NORM", "points": hm.PULSE_SWEEP_POINTS, "startS": start, "spanS": span, "dtS": 0.005, "clicksS": clicks, "edgesS": edges_s}


SWEEP_ROWS = [   # (name, sweep, bpm, cd_ms, expected: "ok" | "fail" | "incomplete")
    ("clean", sweep_at(120, 1.0), 120, 1.0, "ok"),
    ("empty", dict(sweep_at(120, 1.0), clicksS=[], edgesS=[]), 120, 1.0, "incomplete"),
    ("sparse: two pairs", dict(sweep_at(120, 1.0), clicksS=[0.0, 0.5], edgesS=[0.001, 0.501]), 120, 1.0, "incomplete"),
    ("truncated: clicks stop half way", sweep_at(120, 1.0, clicks_upto=4.0), 120, 1.0, "incomplete"),
    ("first click more than a beat after the start", sweep_at(120, 1.0, first=0.6, start=-0.25), 120, 1.0, "incomplete"),
    ("a missing edge mid-sweep", sweep_at(120, 1.0, drop_edges=(7,)), 120, 1.0, "fail"),
    ("Codex: 170 BPM, commonDelay 20 ms, the last edge due inside the window is missing",
     sweep_at(170, 20.0, span_beats=34.3, drop_edges=(33,)), 170, 20.0, "fail"),
    ("the last click's edge falls after the window: unpaired is allowed",
     sweep_at(170, 20.0, span_beats=33.737), 170, 20.0, "ok"),   # the last click 10 ms before the end, its edge after it
    ("an extra clock edge", sweep_at(120, 1.0, extra_edges=(2.25,)), 120, 1.0, "fail"),
    ("an edge whose click would lie inside the window but is absent", sweep_at(120, 30.0, first=0.0, start=-0.02,
                                                                              extra_edges=(0.06,)), 120, 30.0, "fail"),
    ("an edge at the window's start whose click lies before it",
     dict(sweep_at(120, 30.0, first=0.0, start=-0.02), edgesS=[-0.005] + sweep_at(120, 30.0, first=0.0, start=-0.02)["edgesS"]),
     120, 30.0, "ok"),
    ("a doubled edge", sweep_at(120, 1.0, extra_edges=(3.04,)), 120, 1.0, "fail"),
]


SWEEP_ROWS += [
    ("Codex: two leading edges, only one click before the window",
     dict(sweep_at(60, 20.0, span_beats=17.0, start=-2.0, first=-1.0),
          edgesS=[-1.99, -1.95] + sweep_at(60, 20.0, span_beats=17.0, start=-2.0, first=-1.0)["edgesS"]), 60, 20.0, "fail"),
    ("one leading edge whose click precedes the window",
     dict(sweep_at(60, 20.0, span_beats=17.0, start=-2.0, first=-1.0),
          edgesS=[-1.99] + sweep_at(60, 20.0, span_beats=17.0, start=-2.0, first=-1.0)["edgesS"]), 60, 20.0, "ok"),
    ("two trailing clicks without edges", sweep_at(120, 1.0, drop_edges=(15, 16)), 120, 1.0, "fail"),
]


class SweepRules(unittest.TestCase):
    def test_the_sweep_table(self):
        for name, sw, bpm, cd, want in SWEEP_ROWS:
            fails, incomplete = hm.pulse_sweep_problems(sw, 60.0 / bpm, cd, hm.PULSE_EDGE_SLACK_S * 1000 + 2 * sw["dtS"] * 1000)
            got = "fail" if fails else "incomplete" if incomplete else "ok"
            self.assertEqual(got, want, (name, fails, incomplete))


class CodexRound5(unittest.TestCase):
    def test_3_a_scheduled_sweep_that_could_not_be_acquired_is_incomplete(self):
        r = trimmed()
        r["pulseSweepFailures"] = ["pulse-count sweep: did not arm"]
        res = hm.evaluate_timing(r)
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        self.assertTrue(has(res, "ship", "scheduled pulse-count sweep"))
        r = trimmed()
        del r["pulseSweepFailures"]
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "incomplete")

    def test_3_the_collector_records_a_sweep_it_could_not_acquire(self):
        scope = FakeTimingScope([1.0], fail_sweeps=True)
        cap = run.collect_timing(scope, 20, (0.0, 4.0), 0.5, sleep=lambda s: None, now_ns=FakeClock({"startNs": 0}).now,
                                 run_start_ns=0)
        self.assertTrue(cap["pulseSweepFailures"])
        self.assertEqual(cap["pulseSweeps"], [])

    def test_an_empty_scope_record_on_a_sweep_is_a_failed_attempt_retried(self):
        scope = FakeTimingScope([1.0], empty_sweep={1})
        cap = run.collect_timing(scope, 20, (0.0, 4.0), 0.5, sleep=lambda s: None, now_ns=FakeClock({"startNs": 0}).now,
                                 run_start_ns=0)
        self.assertTrue(cap["pulseSweeps"])
        self.assertEqual(cap["pulseSweepFailures"], [])
        self.assertEqual(len(cap["offsetsMs"]), 20)
        self.assertEqual(len(cap["acquisitionFailures"]), 1)
        self.assertIn("pulse-count sweep", cap["acquisitionFailures"][0])
        self.assertLessEqual(cap["attempts"], 2 * 20 + 20)

    def test_a_persistent_empty_record_exhausts_the_budget_and_is_incomplete_evidence(self):
        for always in ("sweep", "jitter"):
            scope = FakeTimingScope([1.0], empty_always=always)
            cap = run.collect_timing(scope, 20, (0.0, 4.0), 0.5, sleep=lambda s: None,
                                     now_ns=FakeClock({"startNs": 0}).now, run_start_ns=0)
            self.assertEqual(cap["attempts"], 2 * 20 + 20, always)
            self.assertTrue(cap["acquisitionFailures"], always)
            self.assertTrue(cap["pulseSweepFailures"], always)
            raw = trimmed()
            raw.update(offsetsMs=cap["offsetsMs"], offsetTimesNs=cap["offsetTimesNs"], pulseSweeps=cap["pulseSweeps"],
                       pulseSweepFailures=cap["pulseSweepFailures"], acquisitionFailures=cap["acquisitionFailures"],
                       pulses={"missing": cap["missing"], "duplicate": cap["duplicate"]}, edgesRequested=20)
            self.assertEqual(hm.evaluate_timing(raw)["ship"]["verdict"], "incomplete", always)

    def test_4_and_5_clean_runs_complete_at_60_120_180_bpm_with_100_to_300_ms_transfers(self):
        for bpm, transfer, n in ((60, 0.1, 40), (120, 0.3, 60), (180, 0.3, 200), (180, 0.1, 40)):
            raw = scope_run_evidence(60.0 / bpm, n=n, transfer_s=transfer)
            res = hm.evaluate_timing(raw)
            self.assertEqual(res["ship"]["verdict"], "pass", (bpm, transfer, n, res["ship"]["reasons"]))
            self.assertEqual(raw["pulseSweepFailures"], [])

    def test_5_one_attempt_budget_across_chunks_and_sweeps(self):
        scope = FakeTimingScope([1.0], fail_every=2)   # every other arm fails
        cap = run.collect_timing(scope, 100, (0.0, 4.0), 0.5, sleep=lambda s: None, now_ns=FakeClock({"startNs": 0}).now,
                                 run_start_ns=0)
        self.assertLessEqual(scope.arms, 2 * 100 + 20)
        self.assertLessEqual(cap["attempts"], 2 * 100 + 20)

    def test_6_a_zero_tempo_is_refused_at_the_command_line(self):
        for v in ("0", "-120", "nan"):
            with self.assertRaises(SystemExit):
                quiet(run.parse_args, ["--timing-scope", "--label", "x", "--tempo", v])


def scope_run_raw(beat, offset_ms, cd_ms, mode, device_trim_ms, n=40, transfer_s=0.1):
    """A scope-flow run whose clock edge lands offset_ms after each click, the snapshots saying commonDelay cd_ms."""
    scope, clock = scope_flow(beat, transfer_s=transfer_s, edge_ms=offset_ms)
    start = int((clock() - 1.5) * S)
    window = hm.capture_window_ms(mode, cd_ms, device_trim_ms, 0.0)
    cap = run.collect_timing(scope, n, window, beat, sleep=clock.sleep, now_ns=lambda: int(clock() * S), run_start_ns=start)
    end = int(clock() * S)
    tmpl = trimmed()["snapshots"][1]
    snaps, t = [], start - S // 2
    while t <= end + 3 * S:
        snap = dict(copy.deepcopy(tmpl), t_ns=t)
        snap["bridge"]["commonDelayMs"] = cd_ms
        snaps.append(snap)
        t += S
    for k, s in enumerate(snaps):
        s["timeline"]["filter"]["liveOutliers"] = k // 5
    return {"path": "scope", "mode": mode, "host": None, "startNs": start, "endNs": end, "edgesRequested": n,
            "offsetsMs": cap["offsetsMs"], "offsetTimesNs": cap["offsetTimesNs"], "pulseSweeps": cap["pulseSweeps"],
            "pulseSweepFailures": cap["pulseSweepFailures"], "pulses": {"missing": cap["missing"], "duplicate": cap["duplicate"]},
            "acquisitionFailures": cap["acquisitionFailures"], "snapshots": snaps,
            "config": {"liveBuffer": 256, "tempo": 60.0 / beat, "deviceTrimMs": device_trim_ms, "trimMs": 0.0}}


class CodexRound6(unittest.TestCase):
    def test_1_a_45_ms_unknown_latency_calibrates_and_the_trimmed_run_passes(self):
        raw = scope_run_raw(0.5, 45.0, 20.0, "calibration", 0.0)
        self.assertEqual((raw["pulses"]["missing"], raw["pulses"]["duplicate"]), (0, 0))
        res = hm.evaluate_timing(raw)
        self.assertEqual(res["ship"]["verdict"], "pass", res["ship"]["reasons"])
        self.assertAlmostEqual(res["calibration"]["meanMs"], 45.0, delta=0.05)
        trim, why = hm.trim_recommendation(res, 0.0)
        self.assertAlmostEqual(trim, -25.0, delta=0.05)
        # The trim applied: the device sounds 25 ms earlier; the normal run's window is centred on commonDelay.
        after = hm.evaluate_timing(scope_run_raw(0.5, 45.0 + trim, 20.0, "timing", trim))
        self.assertEqual(after["ship"]["verdict"], "pass", after["ship"]["reasons"])

    def test_1_an_unstable_offset_does_not_calibrate(self):
        raw = scope_run_raw(0.5, 45.0, 20.0, "calibration", 0.0)
        raw["offsetsMs"] = [o + (1.5 if k == 7 else 0.0) for k, o in enumerate(raw["offsetsMs"])]
        res = hm.evaluate_timing(raw)
        self.assertEqual(res["ship"]["verdict"], "fail")
        self.assertTrue(has(res, "ship", "jitter"))   # the ship tier's peak-to-peak rule, as in the gate
        self.assertIsNone(hm.trim_recommendation(res, 0.0)[0])

    def test_1_a_4_ms_residual_in_a_normal_run_fails_on_the_residual_with_no_missing_pulse(self):
        raw = scope_run_raw(0.5, 19.0 + 4.0, 19.0, "timing", 0.0)
        self.assertEqual((raw["pulses"]["missing"], raw["pulses"]["duplicate"]), (0, 0))
        res = hm.evaluate_timing(raw)
        self.assertEqual(res["ship"]["verdict"], "fail")
        self.assertTrue(has(res, "ship", "residual +4.0"))
        self.assertFalse(has(res, "ship", "pulse count"))
        self.assertFalse(has(res, "ship", "missing"))

    def test_1_calibration_ignores_the_residual_but_not_pulses_or_counters(self):
        r = load_raw()
        r["mode"] = "calibration"
        res = hm.evaluate_timing(r)
        self.assertEqual(res["ship"]["verdict"], "pass", res["ship"]["reasons"])   # the 0.30 ms residual is the point
        self.assertAlmostEqual(hm.trim_recommendation(res, 0.0)[0], -0.30, places=6)
        r["pulses"]["missing"] = 1
        self.assertEqual(hm.evaluate_timing(r)["ship"]["verdict"], "fail")
        r = load_raw()
        r["mode"] = "calibration"
        failcut(r, 40, "unplaceable")
        self.assertTrue(has(hm.evaluate_timing(r), "ship", "failing cuts: 1 (unplaceable 1)"))

    def test_1_a_normal_run_needs_the_trim_in_force(self):
        r = trimmed()
        del r["config"]["deviceTrimMs"]
        res = hm.evaluate_timing(r)
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        self.assertTrue(has(res, "ship", "--measure-trim"))
        with self.assertRaises(SystemExit):   # the native run writes the trim itself: the owner must give it
            quiet(run.parse_args, ["--timing-live"])
        run.parse_args(["--timing-scope", "--label", "x"])   # real Live: read from config.json (trim_in_force)
        run.parse_args(["--timing-live", "--measure-trim"])   # calibration needs none

    def test_the_capture_windows(self):
        self.assertEqual(hm.capture_window_ms("timing", 20.0, -0.3, 0.0), (20.0 - 10.3, 20.0 + 10.3))
        lo, hi = hm.capture_window_ms("calibration", 20.0, 0.0, 0.0)
        self.assertEqual((lo, hi), (20.0 - 51.0, 20.0 + 51.0))
        tb, pos = hm.timing_timebase(lo, hi)
        self.assertGreaterEqual(hm.DIVS_H * tb, (hi - lo + 4) / 1000.0)
        div = hm.DIVS_H / 2.0 - pos / tb   # the trigger's division from the left
        self.assertGreaterEqual(div * tb, (-lo + 1) / 1000.0 - 1e-12)   # room for an edge 31 ms before the click
        self.assertEqual(hm.timing_timebase(9.7, 30.3)[0], 0.005)   # 1 ms before the click to 33.3 ms after it


def offsets_run(offsets, cd=20.0, trim=0.0, mode="calibration"):
    """The trimmed sample with its offsets replaced (and its sweeps' edges at the offsets' mean), commonDelay cd."""
    r = trimmed()
    r["mode"] = mode
    r["config"]["deviceTrimMs"] = trim
    setv(r, 0, "bridge.commonDelayMs", cd)
    r["offsetsMs"] = list(offsets)
    mean = sum(offsets) / len(offsets)
    for sw in r["pulseSweeps"]:
        sw["edgesS"] = [round(c + mean / 1000.0, 9) for c in sw["clicksS"] if c + mean / 1000.0 <= sw["startS"] + sw["spanS"]]
    return r


class CodexRound7(unittest.TestCase):
    def test_1_calibration_keeps_the_jitter_limits(self):
        res = hm.evaluate_timing(offsets_run([44.1 if k % 2 else 45.9 for k in range(200)]))
        self.assertEqual(res["ship"]["verdict"], "fail")
        self.assertTrue(has(res, "ship", "jitter 1.800 ms peak-to-peak"))
        self.assertIsNone(hm.trim_recommendation(res)[0])

    def test_2_the_trim_comes_from_the_gate_s_estimator_and_passes_the_gate(self):
        offsets = [45.0] * 102 + [45.5] * 98
        res = hm.evaluate_timing(offsets_run(offsets))
        trim, why = hm.trim_recommendation(res)
        mean = sum(offsets) / len(offsets)
        self.assertAlmostEqual(trim, round(20.0 - mean, 2), places=9)   # -(mean - commonDelay - current), current 0
        after = [o + trim for o in offsets]
        res2 = hm.evaluate_timing(offsets_run(after, trim=trim, mode="timing"))
        self.assertLessEqual(abs(res2["residualMs"]), hm.SHIP_RESIDUAL_MS)
        self.assertEqual(res2["ship"]["verdict"], "pass", res2["ship"]["reasons"])
        self.assertAlmostEqual(res["calibration"]["predictedResidualMs"], mean + (trim - 0.0) - 20.0, places=9)

    def test_4_an_uncorrectable_offset_is_refused_with_the_required_trim(self):
        res = hm.evaluate_timing(offsets_run([70.5] * 200))
        trim, why = hm.trim_recommendation(res)
        self.assertIsNone(trim)
        self.assertIn("-50.50 ms", why)
        self.assertIn("outside", why)
        res = hm.evaluate_timing(offsets_run([69.0] * 200, trim=-10.0))   # current -10: required -59, out of range too
        self.assertIsNone(hm.trim_recommendation(res)[0])
        res = hm.evaluate_timing(offsets_run([69.0] * 200, trim=10.0))    # current +10: required -39, in range
        self.assertAlmostEqual(hm.trim_recommendation(res)[0], -39.0, places=9)

    def test_3_negative_offsets_are_paired_at_both_boundaries(self):
        for off in (-30.0, 30.0):
            for start in (-0.25, -0.02, -0.49):
                sw = sweep_at(120, off, start=start) if off > 0 else negative_sweep(120, off, start)
                fails, inc = hm.pulse_sweep_problems(sw, 0.5, off, 10.0)
                self.assertEqual((fails, inc), ([], []), (off, start))
        sw = negative_sweep(120, -30.0, -0.25)
        sw["edgesS"] = sorted(sw["edgesS"] + [sw["edgesS"][-1] + 0.04])   # a second unpaired trailing edge
        self.assertTrue(hm.pulse_sweep_problems(sw, 0.5, -30.0, 10.0)[0])
        sw = negative_sweep(120, -30.0, -0.02)
        sw["edgesS"] = [e for e in sw["edgesS"] if e > 1.0]   # two leading clicks without edges: only one may be clipped
        self.assertTrue(hm.pulse_sweep_problems(sw, 0.5, -30.0, 10.0)[0])

    def test_3_a_negative_offset_run_through_the_scope_flow_passes(self):
        # A device that sounds 30 ms before Live's click (commonDelay 0, a converter running early): calibration pairs
        # the sweeps around the measured -30 ms and recommends +30 ms.
        raw = scope_run_raw(0.5, -30.0, 0.0, "calibration", 0.0)
        res = hm.evaluate_timing(raw)
        self.assertEqual(res["ship"]["verdict"], "pass", res["ship"]["reasons"])
        self.assertAlmostEqual(hm.trim_recommendation(res)[0], 30.0, delta=0.02)


def negative_sweep(bpm, off_ms, start, span_beats=17.0):
    """Clicks every beat over the window, each clock edge off_ms (negative) before its click: an edge whose click lies
    after the window is inside it (trailing), a click whose edge lies before the window has none (leading)."""
    beat = 60.0 / bpm
    hi = start + span_beats * beat
    clicks = [round(k * beat, 9) for k in range(0, int(hi / beat) + 1) if k * beat <= hi]
    edges_s = [round(c + off_ms / 1000.0, 9) for c in clicks + [clicks[-1] + beat] if start <= c + off_ms / 1000.0 <= hi]
    return {"timeNs": 0, "acqType": "NORM", "points": hm.PULSE_SWEEP_POINTS, "startS": start, "spanS": span_beats * beat, "dtS": 0.005, "clicksS": clicks, "edgesS": edges_s}


STUB = """#!%s
import json, signal, sys, time
marker = sys.argv[sys.argv.index("--case") + 1] + ".teardown"
def teardown(*a):
    with open(marker, "w") as f:
        f.write("teardown")
    sys.exit(0)
signal.signal(signal.SIGTERM, teardown)
signal.signal(signal.SIGHUP, teardown)
try:
    print(json.dumps({"ev": "hello"}), flush=True)
except BrokenPipeError:   # rb_hil ignores SIGPIPE and failed writes alike
    pass
for line in sys.stdin:   # EOF (the runner gone) or "stop": the normal teardown
    if line.strip() == "stop":
        break
teardown()
"""

DRIVER = """
import sys, time
sys.path.insert(0, %r)
import hil_host, run
run.install_termination_handlers()
host = hil_host.RbHil(%r, "bundle")
host.start(%r, {"PATH": "/usr/bin:/bin"}, [], case_dir=%r)
try:
    host.next_event(timeout=10.0)   # the host's hello: it is running
    print("started", flush=True)
    while True:
        time.sleep(0.05)
finally:
    host.stop()
    host.finish(5.0)
"""


class RunnerTermination(unittest.TestCase):
    """Losing the runner ends rb_hil through its teardown (Codex round 7, item 5), with a stub standing in for rb_hil."""

    def spawn(self, d):
        import subprocess
        stub = os.path.join(d, "rb_hil_stub")
        with open(stub, "w") as f:
            f.write(STUB % sys.executable)
        os.chmod(stub, 0o755)
        case = os.path.join(d, "case.json")
        with open(case, "w") as f:
            f.write("{}")
        driver = subprocess.Popen([sys.executable, "-c", DRIVER % (HERE, stub, case, d)], stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, text=True)
        self.assertEqual(driver.stdout.readline().strip(), "started")
        return driver, case + ".teardown"

    def wait_for(self, path, seconds=10.0):
        import time as _t
        end = _t.monotonic() + seconds
        while _t.monotonic() < end and not os.path.exists(path):
            _t.sleep(0.05)
        return os.path.exists(path)

    def test_sigterm_to_the_runner_ends_the_host_through_its_teardown(self):
        import signal
        with tempfile.TemporaryDirectory() as d:
            driver, marker = self.spawn(d)
            driver.send_signal(signal.SIGTERM)
            self.assertTrue(self.wait_for(marker))
            driver.wait(timeout=10)

    def test_sighup_to_the_runner_too(self):
        import signal
        with tempfile.TemporaryDirectory() as d:
            driver, marker = self.spawn(d)
            driver.send_signal(signal.SIGHUP)
            self.assertTrue(self.wait_for(marker))
            driver.wait(timeout=10)

    def test_a_killed_runner_closes_the_host_s_stdin(self):
        with tempfile.TemporaryDirectory() as d:
            driver, marker = self.spawn(d)
            driver.kill()   # no handler runs: the pipe closes, the host reads EOF and tears down
            driver.wait(timeout=10)
            self.assertTrue(self.wait_for(marker))


class CodexRound8(unittest.TestCase):
    """The trim in force is explicit, finite and in the engine's range in every mode (codexGate15ai.md)."""

    def test_the_bound_is_the_engine_s(self):
        import re
        with open(os.path.join(hil_cases.REPO, "engine/include/rackbridge/config.h")) as f:
            m = re.search(r"kMaxTrimMs\s*=\s*([0-9.]+)", f.read())
        self.assertEqual(float(m.group(1)), hm.MAX_TRIM_MS)

    def test_a_calibration_without_the_trim_in_force_is_incomplete(self):
        for key in ("deviceTrimMs", "trimMs"):
            for form, value in (("missing", MISSING), ("null", None), ("non-finite", float("nan")), ("out of range", 51.0),
                                ("text", "10")):
                r = offsets_run([45.0] * 200, trim=10.0)
                _set(r, "config." + key, value)
                res = hm.evaluate_timing(r)
                self.assertEqual(res["ship"]["verdict"], "incomplete", (key, form))
                self.assertIsNone(hm.trim_recommendation(res)[0], (key, form))
        r = offsets_run([45.0] * 200, trim=10.0)   # the trim in force known: -15 ms, not -25 ms
        self.assertAlmostEqual(hm.trim_recommendation(hm.evaluate_timing(r))[0], -15.0, places=9)

    def test_out_of_range_trims_are_refused_at_the_command_line(self):
        for argv in (["--timing-live", "--device-trim-ms", "51"], ["--timing-live", "--measure-trim", "--device-trim-ms", "-50.01"],
                     ["--timing-scope", "--label", "x", "--trim-ms", "60"]):
            with self.assertRaises(SystemExit, msg=argv):
                quiet(run.parse_args, argv)
        run.parse_args(["--timing-live", "--device-trim-ms", "50"])   # the limit itself is admitted

    def test_the_trim_in_force_from_the_configuration(self):
        topo = {"version": 3, "trimMs": 0.0, "devices": [{"id": "dev1", "uid": "", "name": "ES-8"}],
                "modules": [{"id": "es8", "type": "es8", "device": "dev1"}], "deviceTrimMs": {"dev1": 10.0}}
        self.assertEqual(run.trim_in_force(topo, None, None), (10.0, 0.0))
        self.assertEqual(run.trim_in_force(topo, 10.0, 0.0), (10.0, 0.0))        # the CLI agreeing
        with self.assertRaises(run.Refused):
            run.trim_in_force(topo, 0.0, None)                                   # the CLI disagreeing
        with self.assertRaises(run.Refused):
            run.trim_in_force(dict(topo, trimMs=1.0), None, 0.0)
        self.assertEqual(run.trim_in_force(dict(topo, deviceTrimMs={}), None, None), (0.0, 0.0))   # absent: the engine's 0
        for bad in (dict(topo, deviceTrimMs={"dev1": 51.0}), dict(topo, deviceTrimMs={"dev1": None}),
                    dict(topo, trimMs="0"), {}):
            with self.assertRaises(run.Refused):
                run.trim_in_force(bad, None, None)

    def test_the_scope_run_takes_the_trim_from_the_configuration_file(self):
        with tempfile.TemporaryDirectory() as d:
            cfgp = os.path.join(d, "config.json")
            topo = {"version": 3, "trimMs": 0.0, "devices": [{"id": "dev1", "uid": "", "name": "ES-8"}],
                    "modules": [{"id": "es8", "type": "es8", "device": "dev1"}], "deviceTrimMs": {"dev1": -0.3}}
            with open(cfgp, "w") as f:
                json.dump(topo, f)
            res = run_scope_cli(d, extra=["--config-file", cfgp], trim=None)
            self.assertEqual(res["ship"]["verdict"], "pass", res["ship"]["reasons"])
            self.assertAlmostEqual(res["config"]["deviceTrimMs"], -0.3, places=9)
            with self.assertRaises(SystemExit) as cm:   # refused: the CLI disagrees with the configuration
                run_scope_cli(d, extra=["--config-file", cfgp], trim="0", expect_exit=True)
            self.assertEqual(cm.exception.code, run.EXIT_REFUSED)

    def test_the_live_run_records_the_trim_it_wrote(self):
        r = trimmed()
        res, saved = live_one(r, FakeTimingHost(r))
        self.assertEqual(saved["config"]["deviceTrimMs"], -0.3)
        self.assertEqual(saved["config"]["trimMs"], 0.0)


FIXTURES_7 = os.path.join(HERE, "..", "..", "RackBridge", "tests", "RackBridgeUICoreTests", "Fixtures")
TIMING_KEYS = tuple("bridge." + k for k in ("foreign", "commonDelayMs", "deltaMs", "liveBlocksHeld", "cuts", "cutFenced")) + tuple(
    "timeline." + k for k in ("held", "reason", "locks", "losses", "maxBlocksPerCycle", "lastLoss")) + tuple(
    "timeline.lossesBy." + r for r in hm.LOSS_REASONS) + ("timeline.tap.before", "timeline.tap.after") + tuple(
    "timeline." + k for k in ("liveBreaks", "liveGeneration", "liveGaps")) + tuple("timeline.filter." + k for k in hm.FILTER_KEYS)


class Schema7(unittest.TestCase):
    """M7 Task 16 (v9.13): snapshot schema 7 keeps every path Task 15a's evaluator and readers require."""

    def fixture(self, name):
        with open(os.path.join(FIXTURES_7, name)) as f:
            return json.load(f)

    def test_the_29_timing_keys(self):
        self.assertEqual(len(TIMING_KEYS), 29)
        snap = self.fixture("snapshot-foreign.json")
        self.assertEqual(snap["schema"], 7)
        for key in TIMING_KEYS:
            self.assertIsNotNone(hm._path(snap, key), key)
        # The foreign fixture's timeline is not the defaults: held after one corroborated dropout.
        self.assertIs(hm._path(snap, "timeline.held"), True)
        self.assertEqual(hm._path(snap, "timeline.reason"), "dropout")
        self.assertEqual(hm._path(snap, "timeline.lastLoss"), "dropout")
        for key in ("locks", "losses", "maxBlocksPerCycle", "lossesBy.dropout", "tap.before", "tap.after", "liveBreaks",
                    "liveGeneration", "liveGaps") + tuple("filter." + k for k in hm.FILTER_KEYS):
            self.assertGreater(hm._path(snap, "timeline." + key), 0, key)
        # The eight schema-6 era fixtures carry them too (at their defaults).
        for name in sorted(os.listdir(FIXTURES_7)):
            other = self.fixture(name)
            self.assertEqual(other["schema"], 7, name)
            for key in TIMING_KEYS + ("instanceId", "instance.label", "bridge.generation", "bridge.late", "bridge.dropped",
                                      "bridge.pushFailures"):
                self.assertIsNotNone(hm._path(other, key), "%s: %s" % (name, key))

    def test_a_schema_7_snapshot_line_passes_the_field_checks_as_the_schema_6_sample_does(self):
        snap = self.fixture("snapshot-foreign.json")
        label = snap["instance"]["label"]
        lines = ["%s dispose main=1 editorOpen=0" % stamp(EPOCH),
                 "%s %s" % (stamp(EPOCH + S), json.dumps(snap, separators=(",", ":"))),
                 "%s %s" % (stamp(EPOCH + 2 * S), json.dumps(dict(snap, instance=dict(snap["instance"], label="other"))))]
        got = hm.snapshots_from_log(lines, label)
        self.assertEqual(len(got), 1)
        self.assertEqual(got[0]["instanceId"], snap["instanceId"])
        c7, why7 = hm._compact(got[0], EPOCH)
        self.assertIsNone(why7)
        raw = load_raw()
        c6, why6 = hm._compact(raw["snapshots"][0], raw["startNs"])
        self.assertIsNone(why6)
        self.assertEqual(sorted(c7), sorted(c6), "the same fields, typed the same way")
        for key in hm.SNAPSHOT_REQUIRED:
            self.assertEqual(c7[key], hm._path(snap, key), key)
        # A required field removed from the schema-7 line is caught as on schema 6.
        for key in hm.SNAPSHOT_REQUIRED:
            broken = copy.deepcopy(got[0])
            node, leaf = node_of(broken, key)
            del node[leaf]
            self.assertIsNotNone(hm._compact(broken, EPOCH)[1], key)

class GateDRerunPeriod(unittest.TestCase):
    """Gate D rerun (2026-11-11): the tap filter's period (timeline.filter.livePeriodPpm) and the rule of its newest line
    (liveLastRestart) are reported, never judged; a period beyond PERIOD_REVIEW_PPM is a note (the 650 ppm loop)."""

    def test_an_older_build_without_the_fields_reports_none(self):
        res = hm.evaluate_timing(trimmed())
        self.assertEqual(verdicts(res), ("pass", "pass"))
        self.assertIsNone(res["filterPeriod"]["livePeriodPpm"])
        self.assertIsNone(res["filterPeriod"]["maxAbsPpm"])
        self.assertIsNone(res["filterPeriod"]["liveLastRestart"])
        self.assertFalse(any("livePeriodPpm" in n for n in res["notes"]))

    def test_a_healthy_period_is_reported_without_a_note(self):
        r = trimmed()
        setv(r, 0, "timeline.filter.livePeriodPpm", -3.25)
        setv(r, 0, "timeline.filter.liveLastRestart", "start")
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("pass", "pass"))
        self.assertEqual(res["filterPeriod"]["livePeriodPpm"], -3.25)
        self.assertEqual(res["filterPeriod"]["maxAbsPpm"], 3.25)
        self.assertEqual(res["filterPeriod"]["liveLastRestart"], "start")
        self.assertFalse(any("livePeriodPpm" in n for n in res["notes"]))

    def test_a_wrong_period_is_a_note_with_its_time_never_a_verdict(self):
        r = trimmed()
        setv(r, 0, "timeline.filter.livePeriodPpm", -3.25)
        setv(r, 0, "timeline.filter.liveLastRestart", "start")
        setv(r, 10, "timeline.filter.livePeriodPpm", -650.0, 40)
        setv(r, 10, "timeline.filter.liveLastRestart", "step", 40)
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("pass", "pass"))
        self.assertEqual(res["filterPeriod"]["maxAbsPpm"], 650.0)
        self.assertAlmostEqual(res["filterPeriod"]["maxAbsAtS"], r["snapshots"][10]["t_ns"] / 1e9 - r["startNs"] / 1e9,
                               places=6)
        self.assertEqual(res["filterPeriod"]["livePeriodPpm"], -3.25)   # the newest
        self.assertTrue(any("livePeriodPpm reached -650 ppm" in n for n in res["notes"]))

    def test_the_foreign_fixture_carries_them(self):
        with open(os.path.join(FIXTURES_7, "snapshot-foreign.json")) as f:
            snap = json.load(f)
        self.assertEqual(hm._path(snap, "timeline.filter.livePeriodPpm"), -12.5)
        self.assertEqual(hm._path(snap, "timeline.filter.liveLastRestart"), "step")



class RelockDeadline(unittest.TestCase):
    """Codex on 1b9c24f #2: T7's deadline from its parts (named constants), not a bare 3 s."""

    def test_the_deadline_is_its_parts(self):
        self.assertEqual(hm.TAP_START_MAX_S, 3.0)   # timeline_filter.h: kFastDownSeconds + 2 x kReadySeconds
        self.assertAlmostEqual(hm.RELOCK_MAX_S, hm.TAP_START_MAX_S + hm.FRAMELOCK_ACQUIRE_S + 2 * hm.SNAPSHOT_INTERVAL_S
                               + hm.ENGINE_RESTART_S, places=9)
        self.assertAlmostEqual(hm.RELOCK_MAX_S, 6.0, places=9)


class DupScope(FakeTimingScope):
    """A clock with two edges after every click (a duplicate)."""
    def waveform(self, ch, timebase=None, points=None):
        w = super().waveform(ch, timebase, points)
        if ch == 2 and timebase < hm.PULSE_TIMEBASES[0]:
            t0 = w["times_s"][0]
            return dict(pulse_wave(t0, w["times_s"][-1], points, [(0.002, 0.001), (0.005, 0.001)]), invalid=None)
        return w


class FailedCaptures(unittest.TestCase):
    def test_missing_and_duplicate_captures_keep_their_evidence(self):
        for scope, kind, rises in ((FakeTimingScope([1.0], missing_every=2), "missing", 0), (DupScope([1.0]), "duplicate", 2)):
            cap = run.capture_edges(scope, 4, (0.0, 4.0), sleep=lambda s: None, now_ns=lambda: 123)
            fcs = cap["failedCaptures"]
            self.assertEqual(len(fcs), cap[kind])
            self.assertGreater(len(fcs), 0)
            fc = fcs[0]
            self.assertEqual((fc["kind"], fc["timeNs"], len(fc["clicksS"]), len(fc["risesS"])), (kind, 123, 1, rises))
            self.assertIn("clickWidthS", fc)   # None here: the 50 ms click's fall is beyond the short window
            self.assertEqual(len(fc["raw"]["ch1"]["times_s"]), len(fc["raw"]["ch2"]["voltages_v"]))

    def test_click_width_is_derived_when_the_fall_is_on_screen(self):
        c = hm.classify_capture(pulse_wave(-0.002, 0.022, 6000, [(0.0, 0.004)], level=2.0), pulse_wave(-0.002, 0.022, 6000, []))
        self.assertEqual(c["kind"], "missing")
        self.assertAlmostEqual(c["clickWidthS"], 0.004, delta=0.0005)

    def test_saved_files_and_report_list_them_and_an_old_edges_file_still_evaluates(self):
        cap = run.capture_edges(FakeTimingScope([1.0], missing_every=2), 4, (0.0, 4.0), sleep=lambda s: None)
        with tempfile.TemporaryDirectory() as d:
            slim = run.save_failed_captures(d, cap, log=lambda m: None)
            self.assertEqual(slim[0]["file"], "failed-capture-00.json.gz")
            self.assertNotIn("raw", slim[0])
            with gzip.open(os.path.join(d, slim[0]["file"]), "rt") as f:
                body = json.load(f)
            self.assertIn("times_s", body["ch1"])
            self.assertIn("voltages_v", body["ch2"])
            with_key = run_scope_cli(os.path.join(d, "a"), edges={"failedCaptures": slim}) if os.makedirs(os.path.join(d, "a")) is None else None
            self.assertEqual(with_key["failedCaptures"], slim)
            with open(os.path.join(d, "a", "out", "timing-report.md")) as f:
                md = f.read()
            self.assertIn("failed-capture-00.json.gz", md)
            self.assertIn("failed capture missing", md)
            os.makedirs(os.path.join(d, "b"))
            old = run_scope_cli(os.path.join(d, "b"))
            base = dict(with_key)
            base["failedCaptures"] = []
            self.assertEqual(old["failedCaptures"], [])
            self.assertEqual((old["ship"], old["diagnostic"]), (base["ship"], base["diagnostic"]))


if __name__ == "__main__":
    unittest.main()


class FakeSeconds:
    """A monotonic clock in seconds that only the fake scope's waits move."""

    def __init__(self):
        self.t = 100.0

    def now(self):
        return self.t


class SilentClickScope(FakeTimingScope):
    """CH1 triggers on the first `triggers` arms, then never again (the click gone: the monitor knob turned down); every
    wait takes its whole timeout on `secs`."""

    def __init__(self, offsets_ms, secs, triggers=0):
        FakeTimingScope.__init__(self, offsets_ms)
        self.secs, self.triggers, self.waits = secs, triggers, 0

    def wait_stop(self, timeout):
        self.waits += 1
        if self.waits <= self.triggers:
            self.secs.t += 0.5
            return True
        self.secs.t += timeout
        return False


class GateDTooling(unittest.TestCase):
    """GD-1, GD-2 (Gate D T1 run 1): no trigger on CH1 stops the capture within 3 beats + 5 s (6.5 s at 120 BPM) of the
    last trigger, a pre-flight capture checks CH1 before the long run, and rb_hil ending stops it at once; device-free."""

    def test_the_bound_and_its_text(self):
        self.assertEqual(run.no_trigger_bound_s(0.5), 6.5)
        text = run.no_trigger_text(6.5, 0.5)
        for part in ("no trigger on CH1 within 6.5 s", "--click-level 0.5 V", "monitor knob", "outs 1-2", "CH1 probe"):
            self.assertIn(part, text)

    def test_the_preflight_capture_finds_no_click_and_stops(self):
        r = trimmed()
        secs = FakeSeconds()
        scope = SilentClickScope(r["offsetsMs"], secs)
        with self.assertRaises(run.NoTrigger) as cm:
            run.collect_timing(scope, 200, (0.0, 30.0), 0.5, 0.5, sleep=lambda s: None, now_ns=FakeClock(r).now, clock=secs.now)
        self.assertIn("no trigger on CH1 within 6.5 s", str(cm.exception))
        self.assertIsInstance(cm.exception, run.Fatal)
        self.assertEqual(scope.arms, 1, "the pre-flight capture, not the 420-arm budget")
        self.assertEqual(secs.t - 100.0, 6.5, "it waited the bound once")

    def test_a_click_lost_mid_run_stops_within_the_bound(self):
        r = trimmed()
        secs = FakeSeconds()
        scope = SilentClickScope(r["offsetsMs"], secs, triggers=12)
        with self.assertRaises(run.NoTrigger):
            run.collect_timing(scope, 200, (0.0, 30.0), 0.5, 0.5, sleep=lambda s: None, now_ns=FakeClock(r).now, clock=secs.now)
        self.assertLessEqual(scope.waits - 12, 4, "a few waits after the last trigger, not the remaining budget")

    def test_rb_hil_ending_stops_the_capture_at_once(self):
        r = trimmed()
        reasons = iter([None, None, None, "rb_hil exited during the capture"])
        scope = FakeTimingScope(r["offsetsMs"])
        with self.assertRaises(run.HostStopped) as cm:
            run.collect_timing(scope, 200, (0.0, 30.0), 0.5, 0.5, sleep=lambda s: None, now_ns=FakeClock(r).now,
                               host_stopped=lambda: next(reasons, "rb_hil exited during the capture"))
        self.assertIn("rb_hil exited", str(cm.exception))
        self.assertLessEqual(scope.arms, 5)

    def test_the_live_run_stops_rb_hil_when_no_click_triggers(self):
        r = trimmed()
        host = FakeTimingHost(r)
        secs = FakeSeconds()
        args = run.parse_args(["--timing-live", "--edges", "200", "--device-trim-ms", "-0.3"])
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(run.NoTrigger):
                run.timing_live_one(args, SilentClickScope(r["offsetsMs"], secs), lambda: host, d, 256, 48000.0, -0.3,
                                    sleep=lambda s: None, log=lambda *a: None, now_ns=FakeClock(r).now, clock=secs.now)
        self.assertEqual(host.sent, ["go", "stop"], "rb_hil told to stop (its teardown restores the devices)")

    def test_the_live_run_completes_through_an_empty_scope_record(self):
        r = trimmed()
        for scope in (FakeTimingScope(r["offsetsMs"][:30], empty_jitter={3}), FakeTimingScope(r["offsetsMs"][:30], empty_sweep={1})):
            host = FakeTimingHost(r)
            args = run.parse_args(["--timing-live", "--edges", "30", "--device-trim-ms", "-0.3"])
            with tempfile.TemporaryDirectory() as d:
                res = run.timing_live_one(args, scope, lambda: host, d, 256, 48000.0, -0.3, sleep=lambda s: None,
                                          log=lambda *a: None, now_ns=FakeClock(r).now, clock=FakeMonotonic().now)
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
            self.assertEqual(len(res["acquisitionFailures"]), 1)
            self.assertIn("scope record", res["acquisitionFailures"][0])
            self.assertEqual(host.sent, ["go", "stop"])

    def test_the_live_run_with_a_persistent_empty_record_is_incomplete_not_a_traceback(self):
        r = trimmed()
        for always in ("jitter", "sweep"):
            host = FakeTimingHost(r)
            args = run.parse_args(["--timing-live", "--edges", "30", "--device-trim-ms", "-0.3"])
            with tempfile.TemporaryDirectory() as d:
                res = run.timing_live_one(args, FakeTimingScope(r["offsetsMs"][:30], empty_always=always), lambda: host, d,
                                          256, 48000.0, -0.3, sleep=lambda s: None, log=lambda *a: None,
                                          now_ns=FakeClock(r).now, clock=FakeMonotonic().now)
            self.assertEqual(res["ship"]["verdict"], "incomplete", (always, res["ship"]["reasons"]))
            self.assertEqual(host.sent, ["go", "stop"], always)

    def test_a_scope_lost_mid_run_ends_the_configuration_with_a_report_section_and_stops_rb_hil(self):
        r = trimmed()
        host = FakeTimingHost(r)
        args = run.parse_args(["--timing-live", "--edges", "30", "--device-trim-ms", "-0.3", "--buffers", "256", "--rates", "48000,44100"])
        scope = FakeTimingScope(r["offsetsMs"][:30], lost_after=4)
        started = []
        orig_start = host.start
        host.start = lambda *a, **k: (started.append(1), orig_start(*a, **k))
        with tempfile.TemporaryDirectory() as d:
            with open(os.devnull, "w") as devnull:
                old, sys.stdout = sys.stdout, devnull
                try:
                    code = run.timing_live_run(args, d, scope=scope, host_factory=lambda: host,
                                               preflight_fn=lambda a: None, now_ns=FakeClock(r).now, sleep=lambda s: None)
                finally:
                    sys.stdout = old
            with open(os.path.join(d, "timing-report.json")) as f:
                rep = json.load(f)
        self.assertEqual(code, run.EXIT_FAIL)
        self.assertEqual(len(rep["runs"]), 1, "the configuration in progress has its section")
        self.assertEqual(rep["runs"][0]["ship"]["verdict"], "invalid")
        self.assertTrue(any("scope" in x for x in rep["runs"][0]["ship"]["reasons"]))
        self.assertIn("scope", rep["abort"])
        self.assertEqual(host.sent, ["go", "stop"])
        self.assertEqual(len(started), 1, "no further configuration with the scope gone")
        self.assertNotEqual(rep["set"]["ship"]["verdict"], "pass")

    def test_the_live_run_stops_when_rb_hil_exits_mid_capture(self):
        r = trimmed()

        scope = FakeTimingScope(r["offsetsMs"])

        class ExitingHost(FakeTimingHost):
            def next_event(self, timeout):
                if scope.arms >= 4:   # rb_hil gone while the scope captures (its own timeout, a crash)
                    raise hil_host.HostExited()
                return FakeTimingHost.next_event(self, timeout)

        host = ExitingHost(r)
        args = run.parse_args(["--timing-live", "--edges", "200", "--device-trim-ms", "-0.3"])
        with tempfile.TemporaryDirectory() as d:
            res = run.timing_live_one(args, scope, lambda: host, d, 256, 48000.0, -0.3, sleep=lambda s: None,
                                      log=lambda *a: None, now_ns=FakeClock(r).now, clock=FakeMonotonic().now)
        self.assertEqual(res["ship"]["verdict"], "invalid")
        self.assertTrue(has(res, "ship", "rb_hil stopped while the scope captured: rb_hil exited during the capture"))
        self.assertLess(scope.arms, 30, "stopped at once, not after the 420-arm budget")
        # An error event stops it the same way, with the error's text.
        host = FakeTimingHost(r, extra=[{"ev": "error", "t_ns": 0, "message": "device lost"}])
        with tempfile.TemporaryDirectory() as d:
            res = run.timing_live_one(args, FakeTimingScope(r["offsetsMs"]), lambda: host, d, 256, 48000.0, -0.3,
                                      sleep=lambda s: None, log=lambda *a: None, now_ns=FakeClock(r).now,
                                      clock=FakeMonotonic().now)
        self.assertTrue(has(res, "ship", "rb_hil stopped while the scope captured: rb_hil error: device lost"))

    def test_the_scope_run_reports_why_it_stopped(self):
        from unittest import mock
        r = trimmed()
        secs = FakeSeconds()
        with tempfile.TemporaryDirectory() as d:
            cfgp = os.path.join(d, "trim-config.json")
            with open(cfgp, "w") as f:
                json.dump({"version": 3, "trimMs": 0.0, "devices": [{"id": "dev1", "uid": "", "name": "ES-8"}],
                           "modules": [{"id": "es8", "type": "es8", "device": "dev1"}], "deviceTrimMs": {"dev1": -0.3}}, f)
            args = run.parse_args(["--timing-scope", "--label", "timing-clock", "--edges", "200", "--config-file", cfgp,
                                   "--out", d])
            with mock.patch.object(run.time, "sleep", lambda s: None), open(os.devnull, "w") as devnull:
                old, sys.stdout = sys.stdout, devnull
                try:
                    with self.assertRaises(run.NoTrigger):
                        run.timing_scope_run(args, d, scope=SilentClickScope(r["offsetsMs"], secs), clock=secs.now)
                finally:
                    sys.stdout = old
            with open(os.path.join(d, "timing-report.json")) as f:
                rep = json.load(f)
            self.assertIn("no trigger on CH1", rep["abort"])
            self.assertFalse(os.path.exists(os.path.join(d, "edges.json")))
            with open(os.path.join(d, "timing-report.md")) as f:
                self.assertIn("**stopped:** no trigger on CH1", f.read())

    def test_the_scope_run_reports_a_scope_lost_mid_capture(self):
        from unittest import mock
        r = trimmed()
        with tempfile.TemporaryDirectory() as d:
            cfgp = os.path.join(d, "trim-config.json")
            with open(cfgp, "w") as f:
                json.dump({"version": 3, "trimMs": 0.0, "devices": [{"id": "dev1", "uid": "", "name": "ES-8"}],
                           "modules": [{"id": "es8", "type": "es8", "device": "dev1"}], "deviceTrimMs": {"dev1": -0.3}}, f)
            args = run.parse_args(["--timing-scope", "--label", "timing-clock", "--edges", "200", "--config-file", cfgp,
                                   "--out", d])
            with mock.patch.object(run.time, "sleep", lambda s: None), open(os.devnull, "w") as devnull:
                old, sys.stdout = sys.stdout, devnull
                try:
                    with self.assertRaises(run.ScopeLost):
                        run.timing_scope_run(args, d, scope=FakeTimingScope(r["offsetsMs"], lost_after=4))
                finally:
                    sys.stdout = old
            with open(os.path.join(d, "timing-report.json")) as f:
                rep = json.load(f)
            self.assertIn("scope failed while it captured", rep["abort"])
            self.assertFalse(os.path.exists(os.path.join(d, "edges.json")))



# ---- GD-3 (Gate D T1, 2026-11-11): the pulse-count sweeps lost every other 1 ms click ----

GD3 = os.path.join(HERE, "fixtures", "gate-d-t1-sweeps.json")
CLARETT_CLICK_V = 0.64   # CH1's Vmax in the run's pre-flight: the click through the Clarett's monitor knob
CLOCK_GATE_S = 0.005     # RackBridge's clock pulse (renderer.h pulseWidthMs), 5 V on CH2


def click_volts(t, starts, width, amp=CLARETT_CLICK_V, tau=None):
    """The click on CH1: a rectangular pulse of `width` at each start, or with tau the same pulse through an AC-coupled
    output (droop while high, the matching undershoot after it); 8-bit steps at 1 V/div (0.04 V)."""
    v = 0.0
    k = bisect.bisect_right(starts, t)
    for s in starts[max(0, k - 2):k]:   # sorted starts a beat or more apart: only the last two can still act
        if t < s or (tau is None and t >= s + width) or (tau is not None and t > s + width + 8 * tau):
            continue
        if tau is None:
            v += amp
        elif t < s + width:
            v += amp * math.exp(-(t - s) / tau)
        else:
            v += amp * (math.exp(-width / tau) - 1.0) * math.exp(-(t - s - width) / tau)
    return round(v / 0.04) * 0.04


def sweep_trace(t0, t1, n, volts, cover):
    """A sweep record of n points: each point the largest value within the first `cover` of its interval (0: a plain
    sample, no peak detect). cover 0.5 reproduces the run: a 1 ms click lost at some phases, a 5 ms gate never."""
    dt = (t1 - t0) / (n - 1)
    times = [t0 + i * dt for i in range(n)]
    steps = max(1, int(round(cover * dt / 0.00025)))   # looked at every 0.25 ms (a 1 ms click spans four)
    vals = [max(volts(t + j * cover * dt / steps) for j in range(steps + 1)) if cover else volts(t) for t in times]
    return {"times_s": times, "voltages_v": vals}


def gd3_sweep(click_width, phase=0.0, tau=None, cover=0.5, bpm=120.0, offset_s=0.0166, drop=(), extra=(), gate_cover=1.0):
    """One pulse-count sweep as run.py takes it (hm.pulse_sweep_timebase, 1200 points): clicks every beat at `phase`
    after the trigger, each clock gate offset_s after its click (beats in `drop` without one, `extra` gates added). CH1's
    points cover `cover` of their interval; CH2's `gate_cover` (1: every gate, as the run recorded them)."""
    beat = 60.0 / bpm
    tb, pos = hm.pulse_sweep_timebase(beat)
    t0 = pos - hm.DIVS_H / 2.0 * tb
    t1 = t0 + hm.DIVS_H * tb
    starts = [phase + k * beat for k in range(int(math.floor((t0 - 1.0) / beat)), int(t1 / beat) + 2)]
    gates = [s + offset_s for k, s in enumerate(starts) if k not in drop] + list(extra)
    w1 = sweep_trace(t0, t1, hm.POINTS, lambda t: click_volts(t, starts, click_width, tau=tau), cover)
    gates.sort()
    w2 = sweep_trace(t0, t1, hm.POINTS, lambda t: 5.0 if any(
        g <= t < g + CLOCK_GATE_S for g in gates[max(0, bisect.bisect_right(gates, t) - 2):bisect.bisect_right(gates, t)]) else 0.0, gate_cover)
    return hm.sweep_record(w1, w2, 2 * S), beat


def gd3_problems(sw, beat, expected_ms=16.6):
    return hm.pulse_sweep_problems(sw, beat, expected_ms, hm.pulse_edge_half_ms(hm.SHIP_P2P_MS, sw["dtS"]))


class GateDSweepClicks(unittest.TestCase):
    """GD-3: rb_hil clicked every beat (two sweeps show all 24 clicks, every sweep all 23-24 clock gates one beat apart),
    but seven of nine 1 s/div peak-detect sweeps held only every other 1 ms click: the scope's record, not the host or the
    rule. rb_hil's click is now 50 ms (five sweep points), the default click level 0.3 V; the rule is unchanged."""

    def test_the_run_s_sweeps_lost_clicks_not_clock_pulses(self):
        with open(GD3) as f:
            run_ = json.load(f)
        beat = 60.0 / run_["tempo"]
        tol = hm.PULSE_INTERVAL_TOLERANCE * beat
        verdicts_ = []
        for k, sw in enumerate(run_["pulseSweeps"]):
            fails, inc = gd3_problems(sw, beat, run_["meanMs"])
            self.assertEqual(fails, [], k)
            verdicts_.append("incomplete" if inc else "ok")
            # The clock: a gate every beat across every sweep (no skip, no double)
            self.assertGreaterEqual(len(sw["edgesS"]), 23, k)
            self.assertTrue(all(abs((b - a) - beat) <= tol for a, b in zip(sw["edgesS"], sw["edgesS"][1:])), k)
            # The clicks: every one beat or exactly two beats apart, at a constant phase: lost from the record
            gaps = [round((b - a) / beat) for a, b in zip(sw["clicksS"], sw["clicksS"][1:])]
            self.assertEqual(set(gaps), {1} if len(sw["clicksS"]) == 24 else {2}, k)
            if inc:
                self.assertIn("lost clicks between its points", inc[0], k)
        self.assertEqual(verdicts_, ["ok", "incomplete", "incomplete", "incomplete", "incomplete", "ok", "incomplete",
                                     "incomplete", "incomplete"])
        # Sweeps 3, 4, 6 and 8 triggered on a click at 0 s (CH1 rising through 0.3 V) that their record does not hold.
        for k in (3, 4, 6, 8):
            self.assertFalse([c for c in run_["pulseSweeps"][k]["clicksS"] if abs(c) < 0.4], k)

    def test_a_1_ms_click_is_lost_where_a_5_ms_clock_gate_is_not(self):
        sw, beat = gd3_sweep(0.001, phase=0.0072, gate_cover=0.5)
        self.assertLess(len(sw["clicksS"]), hm.PULSE_SWEEP_BEATS)
        self.assertGreaterEqual(len(sw["edgesS"]), 23)
        fails, inc = gd3_problems(sw, beat)
        self.assertEqual(fails, [])
        self.assertTrue(inc)

    def test_the_host_s_click_is_resolved_at_every_phase_with_or_without_peak_detect(self):
        for bpm in (60.0, 120.0, 180.0):
            for cover in (0.0, 0.5):
                for tau in (None, 0.05):
                    for i in range(0, 20, 3):
                        phase = 0.0005 * i
                        sw, beat = gd3_sweep(hm.HOST_CLICK_S, phase, tau=tau, cover=cover, bpm=bpm)
                        self.assertGreaterEqual(len(sw["clicksS"]), hm.PULSE_SWEEP_BEATS + 1, (bpm, cover, tau, phase))
                        self.assertEqual(gd3_problems(sw, beat), ([], []), (bpm, cover, tau, phase))

    def test_with_the_host_s_click_a_broken_clock_still_fails(self):
        for tau in (None, 0.05):
            sw, beat = gd3_sweep(hm.HOST_CLICK_S, 0.003, tau=tau, cover=0.0, drop=(9,))
            fails, inc = gd3_problems(sw, beat)
            self.assertEqual(inc, [])
            self.assertTrue(any("a missing pulse" in x for x in fails), fails)
            sw, beat = gd3_sweep(hm.HOST_CLICK_S, 0.003, tau=tau, cover=0.0, extra=(3.0 + 0.003 + 0.0166 + 0.06,))
            fails, inc = gd3_problems(sw, beat)
            self.assertEqual(inc, [])
            self.assertTrue(any("an extra pulse" in x for x in fails), fails)

    def test_the_sweep_resolves_the_host_click_and_the_level_fits_the_clarett(self):
        for bpm in (60.0, 120.0, 180.0):
            self.assertLessEqual(2 * hm.dt_of(hm.pulse_sweep_timebase(60.0 / bpm)[0]), hm.HOST_CLICK_S, bpm)
        self.assertEqual(hm.CLICK_LEVEL, 0.3)
        self.assertLessEqual(hm.CLICK_LEVEL + hm.CLICK_HYSTERESIS / 2.0, 0.7 * CLARETT_CLICK_V)
        self.assertEqual(run.parse_args(["--timing-live", "--measure-trim"]).click_level, 0.3)
        with open(os.path.join(hil_cases.REPO, "RackBridge", "tests", "hil", "hil_case.h")) as f:
            self.assertIn("constexpr double kClickMs = %g;" % (1000 * hm.HOST_CLICK_S), f.read())

    def test_a_jitter_capture_times_the_wide_click_s_rising_edge(self):
        for tau in (None, 0.05):
            n = hm.ES5_POINTS_DUAL
            t0, t1 = -0.001, 0.023
            dt = (t1 - t0) / (n - 1)
            times = [t0 + i * dt for i in range(n)]
            ch1 = {"times_s": times, "voltages_v": [click_volts(t, [0.0], hm.HOST_CLICK_S, tau=tau) for t in times]}
            ch2 = pulse_wave(t0, t1, n, [(0.0166, CLOCK_GATE_S)])
            c = hm.classify_capture(ch1, ch2)
            self.assertEqual(c["kind"], "ok", c)
            self.assertAlmostEqual(c["offset_s"], 0.0166, delta=2 * dt)


# ---- GD-3 rerun (Gate D T1, 2026-11-11): a peak-detect record is min/max pairs, so a rise can read twice ----

GD3_RERUN = os.path.join(HERE, "fixtures", "gate-d-t1-rerun-sweeps.json")
GD3_RAW = os.path.join(HERE, "fixtures", "gate-d-t1-rerun-sweep-00.json.gz")
CLICK_TAU_S = 0.05 / math.log(CLARETT_CLICK_V / 0.13)   # the click droops from 0.64 V to 0.13 V by its end (AC-coupled)


def deep_sweep(phase, bpm=120.0, tau=CLICK_TAU_S, offset_s=0.0166, jitter=True, drop=(), extra=(), arrays=False, edit=None, width=hm.HOST_CLICK_S):
    """The pulse-count sweep as run.py now takes it: a plain (not peak-detect) record of hm.PULSE_SWEEP_POINTS points over
    the same window, so every point is an instantaneous sample. rb_hil's 50 ms click every beat from `phase` after the
    trigger (a 256-frame buffer's quantisation moves each by 0 .. 4 ms, period four beats at 120 BPM), its 5 ms clock gate
    offset_s after each; beats in `drop` have no gate, `extra` gates are added."""
    beat = 60.0 / bpm
    tb, pos = hm.pulse_sweep_timebase(beat)
    n = hm.PULSE_SWEEP_POINTS
    t0 = pos - hm.DIVS_H / 2.0 * tb
    dt = hm.dt_of(tb, n)
    times = [t0 + i * dt for i in range(n)]
    ks = range(int(math.floor((t0 - 1.0) / beat)), int(math.ceil((t0 + hm.DIVS_H * tb) / beat)) + 2)
    starts = [phase + k * beat + (((k * 24000) % 256) / 48000.0 if jitter else 0.0) for k in ks]
    gates = sorted([s_ + offset_s for k, s_ in zip(ks, starts) if k not in drop] + list(extra))
    ch1 = [click_volts(t, starts, width, tau=tau) for t in times]
    ch2 = [5.0 if any(g <= t < g + CLOCK_GATE_S for g in gates[max(0, bisect.bisect_right(gates, t) - 2):bisect.bisect_right(gates, t)])
           else 0.0 for t in times]
    if edit:
        edit(times, ch1, ch2)
    if arrays:
        return times, ch1, ch2
    return hm.sweep_record({"times_s": times, "voltages_v": ch1}, {"times_s": times, "voltages_v": ch2}, 2 * S), beat, starts, gates


DEEP_PHASES = [0.03 + 0.0275 * i for i in range(16)]   # 0.03 .. 0.44 s: 24 clicks at 120 BPM, every alignment against the points


class DeepSweep(unittest.TestCase):
    """GD-3 rerun: every one of the nine peak-detect sweeps (1200 points, 10 ms) was incomplete: every second click carried a
    second rising edge two points after its first, and the spacings alternated 0.489 / 0.511 s. The record interleaves
    minima and maxima (min/max zigzag, fixtures/gate-d-t1-rerun-sweep-00.json.gz), so a rise can read high, low, high; a
    running maximum hid that but also hid a real doubled gate up to 44 ms apart. The sweep is now a plain record of
    hm.PULSE_SWEEP_POINTS points (about 2 ms at 120 BPM): every point an instantaneous sample, a 5 ms gate several points,
    no smoothing."""

    def test_the_recorded_peak_detect_sweep_reads_twice_per_second_click(self):
        with gzip.open(GD3_RAW, "rt") as f:
            raw = json.load(f)
        times = [raw["startS"] + i * raw["dtS"] for i in range(len(raw["ch1V"]))]
        rises = [t for t, r in hm.edges(times, raw["ch1V"], raw["clickLevel"], hm.CLICK_HYSTERESIS) if r]
        gates = [t for t, r in hm.edges(times, raw["ch2V"], hm.GATE_LEVEL, hm.EDGE_HYSTERESIS) if r]
        self.assertEqual((len(rises), len(gates)), (36, 24))
        close = [b - a for a, b in zip(rises, rises[1:]) if b - a < 0.1]
        self.assertEqual(len(close), 12)
        self.assertTrue(all(abs(x - 2 * raw["dtS"]) < 0.002 for x in close), close)

    def test_the_sweep_is_a_plain_record_whose_points_hold_a_gate_at_every_tempo(self):
        for bpm in (60.0, 90.0, 120.0, 180.0):
            tb, _ = hm.pulse_sweep_timebase(60.0 / bpm)
            dt = hm.dt_of(tb, hm.PULSE_SWEEP_POINTS)
            self.assertLessEqual(dt, hm.CLOCK_GATE_S, bpm)
            self.assertLessEqual(dt, 0.004, bpm)
            self.assertEqual(hm.sweep_dt_problem(60.0 / bpm), None, bpm)
        self.assertIsNotNone(hm.sweep_dt_problem(60.0 / 40.0))   # 40 BPM: 10 ms points would lose a 5 ms gate

    def test_every_alignment_reads_24_clicks_and_24_gates_and_no_problems(self):
        for phase in DEEP_PHASES:
            for tau in (None, CLICK_TAU_S):
                for jitter in (True, False):
                    sw, beat, _, _ = deep_sweep(phase, tau=tau, jitter=jitter)
                    self.assertEqual((len(sw["clicksS"]), len(sw["edgesS"])), (24, 24), (phase, tau, jitter))
                    self.assertEqual(gd3_problems(sw, beat), ([], []), (phase, tau, jitter))
                    for pulses in (sw["clicksS"], sw["edgesS"]):
                        for a, b in zip(pulses, pulses[1:]):
                            self.assertAlmostEqual(b - a, beat, delta=2.2 * sw["dtS"], msg=(phase, tau))

    def test_other_tempos_read_every_beat_once(self):
        for bpm in (60.0, 90.0, 180.0):
            for phase in DEEP_PHASES[::3]:
                sw, beat, _, _ = deep_sweep(phase % (60.0 / bpm), bpm=bpm)
                self.assertGreaterEqual(len(sw["clicksS"]), hm.PULSE_SWEEP_BEATS + 1, (bpm, phase))
                self.assertLessEqual(abs(len(sw["clicksS"]) - len(sw["edgesS"])), 1, (bpm, phase))
                self.assertEqual(gd3_problems(sw, beat), ([], []), (bpm, phase))

    def test_a_doubled_gate_fails_at_every_spacing_the_sweep_resolves_44_and_60_ms_included(self):
        dt = hm.dt_of(hm.pulse_sweep_timebase(0.5)[0], hm.PULSE_SWEEP_POINTS)
        floor_ms = 1000 * hm.pulse_resolved_spacing_s(dt)
        self.assertAlmostEqual(floor_ms, 7.0, delta=1e-6)   # the gate's 5 ms and a point
        for spacing_ms in (floor_ms, 8.0, 12.0, 20.0, 30.0, 44.0, 60.0, 100.0, 250.0):
            for phase in DEEP_PHASES:
                sw, beat, starts, gates = deep_sweep(phase, extra=())
                k = 9
                first = [g for g in gates if abs(g - (starts[k + 3] + 0.0166)) < 1e-9][0]
                sw, beat, starts, gates = deep_sweep(phase, extra=(first + spacing_ms / 1000.0,))
                self.assertEqual(len(sw["edgesS"]), 25, (spacing_ms, phase))
                fails, inc = gd3_problems(sw, beat)
                self.assertEqual(inc, [], (spacing_ms, phase))
                self.assertTrue(any("a doubled pulse" in x or "an extra pulse" in x for x in fails), (spacing_ms, phase, fails))

    def test_a_truly_missing_gate_or_click_still_fails_or_is_incomplete(self):
        for phase in DEEP_PHASES[::3]:
            sw, beat, _, _ = deep_sweep(phase, drop=(9,))
            fails, inc = gd3_problems(sw, beat)
            self.assertEqual(inc, [], phase)
            self.assertTrue(any("a missing pulse" in x for x in fails), (phase, fails))
        sw, beat, starts, _ = deep_sweep(0.2)
        sw = dict(sw, clicksS=[c for c in sw["clicksS"] if abs(c - sw["clicksS"][9]) > 0.01])
        fails, inc = gd3_problems(sw, beat)
        self.assertTrue(inc or fails)

    def test_no_gap_between_what_the_sweep_resolves_and_what_the_jitter_window_covers(self):
        # A second gate closer to a gate than the sweep resolves (gate width plus a point) may merge with it there; the
        # jitter captures' window reaches past that, so on the beats they sample it is a duplicate. Farther: the sweep.
        for bpm in (60.0, 120.0, 180.0):
            dt = hm.dt_of(hm.pulse_sweep_timebase(60.0 / bpm)[0], hm.PULSE_SWEEP_POINTS)
            lo, hi = hm.capture_window_ms("timing", 16.146, -0.45, 0.0)
            self.assertGreaterEqual(hi - 16.6, 1000 * hm.pulse_resolved_spacing_s(dt), bpm)
            self.assertLessEqual(1000 * hm.pulse_resolved_spacing_s(dt), hm.RESIDUAL_WINDOW_MS, bpm)

    def test_the_rerun_s_nine_sweeps_as_recorded(self):
        with open(GD3_RERUN) as f:
            run_ = json.load(f)
        for k, sw in enumerate(run_["pulseSweeps"]):
            self.assertGreater(len(sw["clicksS"]), 24, k)   # 35 or 36 clicks for 24 beats
            close = [b - a for a, b in zip(sw["clicksS"], sw["clicksS"][1:]) if b - a < 0.1]
            self.assertTrue(close and all(abs(x - 2 * sw["dtS"]) < 0.0035 for x in close), (k, close))

    def test_the_sweep_arms_a_plain_deep_record_not_peak_detect(self):
        scope = FakeTimingScope([1.0])
        cap = run.collect_timing(scope, 20, (0.0, 4.0), 0.5, sleep=lambda s: None, now_ns=FakeClock({"startNs": 0}).now,
                                 run_start_ns=0)
        sweeps = [c for c in scope.calls if c[0] == "arm" and c[1] >= hm.PULSE_TIMEBASES[0]]
        self.assertTrue(sweeps)
        self.assertTrue(all(c[7] == hm.PULSE_SWEEP_POINTS and c[8] == "NORM" for c in sweeps), sweeps[:1])
        self.assertTrue(cap["pulseSweeps"])
        self.assertTrue(all(abs(sw["dtS"] - 0.002) < 1e-5 for sw in cap["pulseSweeps"]))

    def test_a_tempo_too_slow_for_the_points_is_refused_not_misread(self):
        rec, why = run.capture_pulse_sweep(FakeTimingScope([1.0]), 1.5)
        self.assertIsNone(rec)
        self.assertIn("5 ms", why)


GD3_T3_HEAD = os.path.join(HERE, "fixtures", "gate-d-t3-sweep-06-head.json")


def _splice_real_head(times, ch1, ch2):
    """The first points of Gate D T3's sweep 6 in place of the synthetic record's: a click begun before the window with a
    one-sample dip inside it (a break), its clock gate at -0.987 s."""
    with open(GD3_T3_HEAD) as f:
        head = json.load(f)
    assert abs(times[0] - head["startS"]) < 1e-9 and abs(times[1] - times[0] - head["dtS"]) < 1e-9
    n = len(head["ch1V"])
    ch1[:n], ch2[:n] = head["ch1V"], head["ch2V"]


def _dip_in_click(index_after_rise, k=9):
    """One sample at -1.0 V inside click k, index_after_rise points after its rise (a break's glitch)."""
    def edit(times, ch1, ch2):
        rises = [i for i in range(1, len(ch1)) if ch1[i] > 0.3 and ch1[i - 1] <= 0.3]
        ch1[rises[k] + index_after_rise] = -1.0
    return edit


class ClippedAndDippedClicks(unittest.TestCase):
    """Gate D T3, sweep 6: CH1 already high at the window's first sample (a click begun before the window) with a one-sample
    dip inside it; the extractor took the re-rise for a click, which has no clock edge: a false 'missing pulse'. Every rise
    is kept (no guard on a pulse's width: Codex found a clock gate's re-rise 20 ms after a clipped one, and a 490 ms Live
    pulse's next genuine click 8.3 ms after the window start, both erased by one), and the clicks must sit on one beat grid:
    a rise off it is a broken reference (a dip in a click, clipped or not), so the sweep is incomplete, never a pass and never
    a 'missing pulse'. CH2 is judged on its own, so a real missing or doubled clock edge fails whatever CH1 did."""

    def test_the_real_head_keeps_every_rise(self):
        with open(GD3_T3_HEAD) as f:
            head = json.load(f)
        times = [head["startS"] + i * head["dtS"] for i in range(len(head["ch1V"]))]
        rec = hm.sweep_record({"times_s": times, "voltages_v": head["ch1V"]}, {"times_s": times, "voltages_v": head["ch2V"]}, 1)
        self.assertEqual(len(rec["clicksS"]), 1)   # the dip's re-rise, -0.973 s
        self.assertAlmostEqual(rec["clicksS"][0], -0.973, delta=0.002)
        self.assertEqual(len(rec["edgesS"]), 1)
        self.assertAlmostEqual(rec["edgesS"][0], -0.987, delta=0.002)

    def test_sweep_6_is_incomplete_with_its_reference_broken_at_the_window_start_and_its_ch2_clean(self):
        times, ch1, ch2 = deep_sweep(-0.0036, arrays=True, edit=_splice_real_head)
        sw = hm.sweep_record({"times_s": times, "voltages_v": ch1}, {"times_s": times, "voltages_v": ch2}, 2 * S)
        self.assertAlmostEqual(sw["clicksS"][0], -0.973, delta=0.002)
        fails, inc = gd3_problems(sw, 0.5)
        self.assertEqual(fails, [])   # not a 'missing pulse'; CH2 is clean
        self.assertEqual(len(inc), 1)
        self.assertIn("beat grid", inc[0])
        self.assertIn("window's start", inc[0])
        self.assertIn("-0.973", inc[0])
        r = trimmed()
        sw6 = r["pulseSweeps"][2]
        sw6["clicksS"] = [-0.973, -0.5] + sw6["clicksS"]   # the dip's re-rise, then the sweep's own clicks from 0 s
        sw6["edgesS"] = [-0.499] + sw6["edgesS"]
        sw6.update(startS=-1.0, spanS=9.1)
        for res in both(r):   # one broken reference makes the run's evidence incomplete: never a pass, not a failure
            self.assertEqual(res["ship"]["verdict"], "incomplete", res["ship"]["reasons"])
            self.assertTrue(any("beat grid" in x and "pulse-count sweep 2" in x for x in res["ship"]["reasons"]))

    def test_a_clock_gate_re_rising_20_ms_after_a_clipped_one_is_kept_and_fails(self):
        # Codex: gate high at the window's start (its click before it), a second 5 ms gate 20 ms after the first's start
        bpm = 118.9124
        beat = 60.0 / bpm
        first = -1.0086
        counts = []
        for extra in ((), (first + 0.008146 + 0.02,)):
            sw, _, _, _ = deep_sweep(first, bpm=bpm, offset_s=0.008146, jitter=False, extra=extra)
            counts.append(len(sw["edgesS"]))
            fails, inc = gd3_problems(sw, beat, 8.146)
            if extra:
                self.assertTrue(fails and inc == [], (fails, inc))
            else:
                self.assertEqual((fails, inc), ([], []))
        self.assertEqual(counts[1], counts[0] + 1)   # the re-rise 20 ms after the clipped gate is kept in the record

    def test_a_genuine_click_8_ms_after_the_window_start_is_kept_and_its_missing_gate_fails(self):
        # Codex: 490 ms reference pulses at 121 BPM: a clipped pulse is high at the first sample, the next click 8.3 ms later
        bpm = 121.0
        beat = 60.0 / bpm
        phase = -0.9917
        sw, _, _, _ = deep_sweep(phase, bpm=bpm, tau=None, jitter=False, width=0.49)
        self.assertAlmostEqual(sw["clicksS"][0], phase, delta=0.003)
        self.assertEqual(gd3_problems(sw, beat), ([], []))
        sw, _, _, _ = deep_sweep(phase, bpm=bpm, tau=None, jitter=False, width=0.49, drop=(0,))
        fails, inc = gd3_problems(sw, beat)
        self.assertTrue(any("has no clock edge" in x for x in fails), (fails, inc))

    def test_the_beat_grid_is_tighter_than_the_interval_check_and_wide_enough_for_the_real_sweeps(self):
        sw, beat, _, _ = deep_sweep(0.2)
        late = dict(sw, clicksS=[c - 0.031 if k == 9 else c for k, c in enumerate(sw["clicksS"])])   # a 0.469 s beat
        tol = hm.PULSE_INTERVAL_TOLERANCE * beat
        self.assertTrue(all(abs((b - a) - beat) <= tol for a, b in zip(late["clicksS"], late["clicksS"][1:])))   # passed before
        fails, inc = gd3_problems(late, beat)
        self.assertTrue(inc and "beat grid" in inc[0], (fails, inc))
        self.assertEqual(fails, [])
        self.assertLess(hm.pulse_grid_tolerance_s(0.002, 12.0), 0.5 * tol)
        # the real sweeps: every one of Gate D T3's other eight keeps all its clicks within a point of its grid
        for phase in DEEP_PHASES:
            sw, beat, _, _ = deep_sweep(phase)
            self.assertEqual(gd3_problems(sw, beat), ([], []), phase)
        # a tempo that is 0.02 % off over the window is still on the grid
        sw, beat, _, _ = deep_sweep(0.2)
        drift = dict(sw, clicksS=[c * 1.0002 for c in sw["clicksS"]], edgesS=[c * 1.0002 for c in sw["edgesS"]])
        self.assertEqual(gd3_problems(drift, beat), ([], []))

    def test_a_dip_inside_a_click_makes_the_sweep_incomplete_never_a_pass(self):
        for after in (2, 4, 6):
            sw, beat, _, _ = deep_sweep(0.2, edit=_dip_in_click(after))
            self.assertEqual(len(sw["clicksS"]), 25, after)
            fails, inc = gd3_problems(sw, beat)
            self.assertEqual(fails, [], after)
            self.assertTrue(inc and "do not fill it" in inc[0], (after, inc))
        r = trimmed()
        r["pulseSweeps"][1] = dict(r["pulseSweeps"][1], clicksS=sorted(r["pulseSweeps"][1]["clicksS"] + [r["pulseSweeps"][1]["clicksS"][4] + 0.02]))
        for res in both(r):
            self.assertEqual(res["ship"]["verdict"], "incomplete", res["ship"]["reasons"])
            self.assertTrue(any("pulse-count sweep 1" in x for x in res["ship"]["reasons"]), res["ship"]["reasons"])

    def test_clock_edge_problems_are_still_failures_in_a_sweep_whose_clicks_are_in_doubt(self):
        for after in (3, 6):
            sw, beat, starts, gates = deep_sweep(0.2, edit=_dip_in_click(after), drop=(9 + 3,))   # a gate missing
            fails, inc = gd3_problems(sw, beat)
            self.assertTrue(inc, after)
            self.assertTrue(any("missing or doubled" in x for x in fails), (after, fails))
            first = deep_sweep(0.2)[3][12]
            sw, beat, _, _ = deep_sweep(0.2, edit=_dip_in_click(after), extra=(first + 0.044,))   # a doubled gate (44 ms)
            fails, inc = gd3_problems(sw, beat)
            self.assertTrue(inc and any("missing or doubled" in x for x in fails), (after, inc, fails))
        r = trimmed()
        sw = r["pulseSweeps"][1]
        sw["clicksS"] = sorted(sw["clicksS"] + [sw["clicksS"][4] + 0.02])
        sw["edgesS"] = sorted(sw["edgesS"] + [sw["edgesS"][6] + 0.044])
        for res in both(r):
            self.assertEqual(res["ship"]["verdict"], "fail", res["ship"]["reasons"])

    def test_an_unambiguous_clock_failure_is_not_made_up_by_an_ordinary_sweep(self):
        sw, beat, _, _ = deep_sweep(0.2)
        self.assertEqual(gd3_problems(sw, beat), ([], []))


class CleanClockAloneInDoubtfulSweeps(unittest.TestCase):
    """Codex on 34f11eb: with a broken click reference, a clock that omitted its first or last gate, or all of them, was only
    'incomplete' (CH2's intervals alone were judged). CH2 is judged for coverage as well when CH1's clicks reach both window
    boundaries (the extraction is whole, only the reference is broken). And a regular reference at another tempo than the
    configured beat is a wrong configuration: incomplete, no CH2 verdict against the wrong beat."""

    def off_grid(self, **kw):
        sw, beat, _, _ = deep_sweep(0.2, **kw)
        sw = dict(sw, clicksS=[c - 0.031 if k == 9 else c for k, c in enumerate(sw["clicksS"])])   # 0.469 s: passes the intervals
        return sw, beat

    def test_a_broken_reference_with_every_gate_present_is_incomplete_only(self):
        sw, beat = self.off_grid()
        fails, inc = gd3_problems(sw, beat)
        self.assertEqual(fails, [])
        self.assertTrue(inc and "beat grid" in inc[0], inc)

    def test_a_clock_omission_at_a_boundary_or_everywhere_fails_whatever_the_reference_did(self):
        cases = (("the last gate", lambda e: e[:-1], "last clock edge"),
                 ("the first gate", lambda e: e[1:], "first clock edge"),
                 ("the first and last", lambda e: e[1:-1], "clock edge"),
                 ("every gate", lambda e: [], "no clock edges"),
                 ("all but one", lambda e: e[10:11], "clock edge"))
        for name, cut, word in cases:
            sw, beat = self.off_grid()
            sw = dict(sw, edgesS=cut(sw["edgesS"]))
            fails, inc = gd3_problems(sw, beat)
            self.assertTrue(inc, name)
            self.assertTrue(any(word in x for x in fails), (name, fails))
            r = trimmed()
            sweep = r["pulseSweeps"][1]
            sweep["clicksS"] = [-0.25 + 0.001] + sweep["clicksS"]   # keep the sample's window; one click 31 ms off its grid
            sweep["clicksS"][5] -= 0.031
            sweep["edgesS"] = cut(sweep["edgesS"])
            for res in both(r):
                self.assertEqual(res["ship"]["verdict"], "fail", (name, res["ship"]["reasons"]))

    def test_the_gates_of_a_clipped_pulse_at_the_boundaries_are_not_omissions(self):
        sw, beat = self.off_grid()
        # the first gate (its click before the window) and the last (past the end) are not edges of the record
        self.assertGreater(sw["edgesS"][0] - sw["startS"], 0.0)
        self.assertEqual(gd3_problems(sw, beat)[0], [])
        sw = dict(sw, edgesS=sw["edgesS"][:3] + sw["edgesS"][4:])   # a gate lost mid-sweep: an interval two beats long
        self.assertTrue(any("apart" in x for x in gd3_problems(sw, beat)[0]))

    def test_one_isolated_glitch_on_the_nominal_grid_is_not_another_tempo(self):
        # Codex on b29df6e: a one-sample dip in the initially high click, one rise 8.65 ms off a grid every other rise is on
        sw, beat, _, _ = deep_sweep(0.3, jitter=False)
        glitch = dict(sw, clicksS=[sw["clicksS"][0] + 0.00865] + sw["clicksS"][1:])
        fails, inc = gd3_problems(glitch, beat)
        self.assertEqual(fails, [])
        self.assertTrue(inc and "beat grid" in inc[0] and "--tempo" not in inc[0], inc)
        # CH2's checks are intact: a missing middle gate, a 44 ms doubled one, the first or the last gate fail
        edges = sw["edgesS"]
        for name, cut in (("a missing middle gate", edges[:7] + edges[8:]),
                          ("a 44 ms doubled gate", sorted(edges + [edges[6] + 0.044])),
                          ("the first gate", edges[1:]), ("the last gate", edges[:-1]), ("every gate", [])):
            fails, inc = gd3_problems(dict(glitch, edgesS=cut), beat)
            self.assertTrue(inc and fails, (name, inc, fails))
            self.assertFalse(any("--tempo" in x for x in inc), name)

    def test_a_reference_with_no_supported_fit_is_a_broken_reference_with_ch2_judged(self):
        # Codex: alternating clicks that lose their first 25 ms: no line fits more than half of the rises (it used to report all)
        sw, beat, _, _ = deep_sweep(0.3, jitter=False)
        alt = dict(sw, clicksS=[c + (0.025 if k % 2 else 0.0) for k, c in enumerate(sw["clicksS"])])
        period, support = hm._fit_period(alt["clicksS"], hm.pulse_grid_tolerance_s(alt["dtS"], alt["spanS"]))
        self.assertLess(support, 0.9 * len(alt["clicksS"]))
        edges = sw["edgesS"]
        fails, inc = gd3_problems(alt, beat)
        self.assertEqual(fails, [])
        self.assertTrue(inc and "--tempo" not in inc[0] and "beat grid" in inc[0], inc)
        for name, cut in (("a missing middle gate", edges[:7] + edges[8:]), ("a 44 ms doubled gate", sorted(edges + [edges[6] + 0.044]))):
            fails, inc = gd3_problems(dict(alt, edgesS=cut), beat)
            self.assertTrue(inc and fails and not any("--tempo" in x for x in inc), (name, inc, fails))
        self.assertEqual(hm._fit_period([1.0, 1.0, 1.0, 1.0], 0.006)[1], 0)   # degenerate: no support, no division by zero

    def test_repeated_click_timestamps_are_incomplete_evidence_never_a_crash(self):
        r = trimmed()
        r["pulseSweeps"][1]["clicksS"] = [1.0, 1.0, 1.0, 1.0]
        for res in both(r):
            self.assertEqual(res["ship"]["verdict"], "incomplete", res["ship"]["reasons"])
            self.assertTrue(any("typed, ordered record" in x for x in res["ship"]["reasons"]))
        sw, beat, _, _ = deep_sweep(0.3)
        fails, inc = gd3_problems(dict(sw, clicksS=[1.0, 1.0, 1.0, 1.0] + sw["clicksS"][4:]), beat)   # direct call: no exception
        self.assertTrue(inc)

    def test_a_wrong_tempo_with_a_glitch_is_still_the_tempo_mismatch_incomplete_and_unjudged(self):
        # Expected verdict: incomplete naming --tempo, no CH2 failure: the fit takes nearly all rises (one stray allowed).
        sw, _, _, _ = deep_sweep(0.3, bpm=100.0, jitter=False)
        glitch = dict(sw, clicksS=[sw["clicksS"][0] + 0.00865] + sw["clicksS"][1:])
        for cut in (glitch["edgesS"], glitch["edgesS"][:7] + glitch["edgesS"][8:]):
            fails, inc = hm.pulse_sweep_problems(dict(glitch, edgesS=cut), 0.5, 16.6, hm.pulse_edge_half_ms(hm.SHIP_P2P_MS, sw["dtS"]))
            self.assertEqual(fails, [])
            self.assertTrue(inc and "--tempo" in inc[0], inc)

    def test_the_lost_click_diagnostic_names_the_hosts_click_width(self):
        sw, beat, _, _ = deep_sweep(0.2)
        sw = dict(sw, clicksS=sw["clicksS"][::2])   # every other click lost: steps of two beats
        fails, inc = gd3_problems(sw, beat)
        self.assertTrue(inc and "rb_hil's is 50 ms" in inc[0], inc)

    def test_a_sparse_or_truncated_extraction_stays_incomplete_not_a_failure(self):
        for name, sw, bpm, cd, want in SWEEP_ROWS:
            if name in ("empty", "sparse: two pairs", "truncated: clicks stop half way"):
                self.assertEqual(want, "incomplete", name)
                fails, inc = hm.pulse_sweep_problems(sw, 60.0 / bpm, cd, hm.pulse_edge_half_ms(hm.SHIP_P2P_MS, sw["dtS"]))
                self.assertTrue(inc and not fails, (name, fails))

    def test_a_regular_reference_at_another_tempo_is_a_wrong_configuration_not_clock_failures(self):
        sw, _, _, _ = deep_sweep(0.2, bpm=100.0)
        fails, inc = hm.pulse_sweep_problems(sw, 0.5, 16.6, hm.pulse_edge_half_ms(hm.SHIP_P2P_MS, sw["dtS"]))   # --tempo 120
        self.assertEqual(fails, [])
        self.assertTrue(inc and "100.0 BPM" in inc[0] and "120.0 BPM" in inc[0] and "--tempo" in inc[0], inc)
        sw, beat, _, _ = deep_sweep(0.2, bpm=100.0)   # configured right: it passes
        self.assertEqual(gd3_problems(sw, beat), ([], []))
        r = trimmed()   # a whole run configured for 120 BPM with a regular 100 BPM reference and clock: incomplete, no failure
        r["pulseSweeps"] = [dict(sweep_at(100, 1.0, span_beats=17.0), timeNs=sw["timeNs"]) for sw in r["pulseSweeps"]]
        for res in both(r):
            self.assertEqual(res["ship"]["verdict"], "incomplete", res["ship"]["reasons"])
            self.assertTrue(any("--tempo" in x for x in res["ship"]["reasons"]))
        sw, _, _, _ = deep_sweep(0.2, bpm=63.0)   # 952 ms: not whole 1 s multiples, whatever the 50 ms interval tolerance says
        fails, inc = hm.pulse_sweep_problems(sw, 0.5, 16.6, hm.pulse_edge_half_ms(hm.SHIP_P2P_MS, sw["dtS"]))
        self.assertEqual(fails, [])
        self.assertTrue(inc and "63.0 BPM" in inc[0] and "--tempo" in inc[0], inc)
        # the sweep over tempos near 60 and 40 BPM (whole multiples of the 120 BPM beat): always incomplete, a clock failure only on the multiple
        # (the message names --tempo unless the tempo is on the grid to its tolerance: whole beats lost, then, and CH2 is judged)
        for lo_bpm in (56.0, 36.0):
            for k in range(33):
                bpm = lo_bpm + 0.25 * k
                sw = sweep_at(bpm, 16.0, span_beats=17.0)
                fails, inc = hm.pulse_sweep_problems(sw, 0.5, 16.0, hm.pulse_edge_half_ms(hm.SHIP_P2P_MS, sw["dtS"]))
                whole = abs(bpm - lo_bpm - 4.0) < 0.01   # exactly every second (or third) beat: the clock skips beats: judged
                self.assertTrue(inc, bpm)
                self.assertEqual(bool(fails), whole, (bpm, fails))
                self.assertEqual("--tempo" in inc[0], not whole, (bpm, inc))
        # a regular reference at the right tempo with a clock fault is still judged
        sw, beat, _, _ = deep_sweep(0.2, drop=(9,))
        self.assertTrue(gd3_problems(sw, beat)[0])


LEGACY_SWEEPS = (
    ("a record without its acquisition format (the smoothed 10 ms records of the GD-3 rerun)",
     lambda sw: (sw.pop("acqType"), sw.pop("points"), sw.update(dtS=0.01))),
    ("peak detect", lambda sw: sw.update(acqType="PEAK")),
    ("a 1200-point record", lambda sw: sw.update(points=1200)),
    ("a deep record whose points are too far apart for a gate", lambda sw: sw.update(dtS=0.01)),
    ("a non-integer point count", lambda sw: sw.update(points=6000.5)),
    ("a boolean point count", lambda sw: sw.update(points=True)),
)


class LegacySweepsAreIncomplete(unittest.TestCase):
    """GD-3 rerun, Codex major: the acquisition format is part of the evidence, so a saved legacy (peak-detect or coarser)
    sweep, whose smoothing can hide a doubled clock gate, is incomplete on every path, --edges-from included."""

    def test_the_sweep_record_says_how_it_was_acquired(self):
        sw, _, _, _ = deep_sweep(0.2)
        self.assertEqual((sw["acqType"], sw["points"]), ("NORM", hm.PULSE_SWEEP_POINTS))
        self.assertEqual(hm.sweep_record({"times_s": [0.0, 1.0], "voltages_v": [0.0, 0.0]},
                                         {"times_s": [0.0, 1.0], "voltages_v": [0.0, 0.0]}, 1, acq_type="PEAK")["acqType"], "PEAK")

    def test_the_evaluator_refuses_each_legacy_form_on_both_paths(self):
        for name, mutate in LEGACY_SWEEPS:
            r = trimmed()
            for sw in r["pulseSweeps"]:
                mutate(sw)
            for res in both(r):
                self.assertEqual(res["ship"]["verdict"], "incomplete", (name, res["ship"]["reasons"]))
                self.assertTrue(any("pulse-count sweep" in x for x in res["ship"]["reasons"]), (name, res["ship"]["reasons"]))
        for res in both(trimmed()):   # the regenerated sample, plain 6000-point records, still passes
            self.assertEqual(res["ship"]["verdict"], "pass", res["ship"]["reasons"])

    def test_a_replay_of_the_44_ms_counterexample_through_edges_from_is_not_a_pass(self):
        # The old smoothed record merged a second gate 44 ms after the first: its edge list looks clean and used to pass.
        for name, mutate in LEGACY_SWEEPS:
            r = trimmed()
            sweeps = copy.deepcopy(r["pulseSweeps"])
            for sw in sweeps:
                mutate(sw)
            with tempfile.TemporaryDirectory() as d:
                res = run_scope_cli(d, edges={"pulseSweeps": [dict(sw, timeNs=sw["timeNs"] + EPOCH - r["startNs"]) for sw in sweeps]})
            self.assertEqual(res["ship"]["verdict"], "incomplete", (name, res["ship"]["reasons"]))
        with tempfile.TemporaryDirectory() as d:   # and the same file with the plain records is the pass
            self.assertEqual(run_scope_cli(d)["ship"]["verdict"], "pass")
        with tempfile.TemporaryDirectory() as d:   # a plain record that does show the 44 ms gate fails
            r = trimmed()
            sweeps = [dict(sw, timeNs=sw["timeNs"] + EPOCH - r["startNs"]) for sw in copy.deepcopy(r["pulseSweeps"])]
            sweeps[0]["edgesS"] = sorted(sweeps[0]["edgesS"] + [sweeps[0]["edgesS"][5] + 0.044])
            res = run_scope_cli(d, edges={"pulseSweeps": sweeps})
            self.assertEqual(res["ship"]["verdict"], "fail", res["ship"]["reasons"])


class SweepRawSamples(unittest.TestCase):
    """GD-3 rerun: each sweep's raw CH1 and CH2 samples are kept beside the evidence (gzip JSON per sweep), not in it."""

    def test_collect_timing_keeps_one_raw_record_per_sweep_and_the_evidence_none(self):
        scope = FakeTimingScope([1.0])
        cap = run.collect_timing(scope, 20, (0.0, 4.0), 0.5, sleep=lambda s: None, now_ns=FakeClock({"startNs": 0}).now,
                                 run_start_ns=0)
        self.assertTrue(cap["pulseSweeps"])
        self.assertEqual(len(cap["sweepRaw"]), len(cap["pulseSweeps"]))
        for sw, raw in zip(cap["pulseSweeps"], cap["sweepRaw"]):
            self.assertEqual(raw["timeNs"], sw["timeNs"])
            self.assertEqual((len(raw["ch1V"]), len(raw["ch2V"])), (hm.PULSE_SWEEP_POINTS, hm.PULSE_SWEEP_POINTS))
            self.assertEqual(raw["startS"], sw["startS"])
        ev = run._evidence(cap, "live", 0, 1, [], {}, "timing")
        self.assertNotIn("ch1V", json.dumps(ev))
        self.assertNotIn("sweepRaw", ev)

    def test_a_sweep_that_was_not_acquired_leaves_no_raw_record(self):
        cap = run.collect_timing(FakeTimingScope([1.0], fail_sweeps=True), 20, (0.0, 4.0), 0.5, sleep=lambda s: None,
                                 now_ns=FakeClock({"startNs": 0}).now, run_start_ns=0)
        self.assertEqual(cap["sweepRaw"], [])

    def test_save_sweep_raw_writes_gzip_json_per_sweep(self):
        cap = {"sweepRaw": [{"timeNs": 5, "startS": -1.0, "dtS": 0.01, "ch1V": [0.0, 0.64], "ch2V": [5.0, 0.0]},
                            {"timeNs": 9, "startS": -1.0, "dtS": 0.01, "ch1V": [0.1], "ch2V": [0.2]}]}
        with tempfile.TemporaryDirectory() as d:
            run.save_sweep_raw(d, cap)
            self.assertEqual(sorted(os.listdir(d)), ["sweep-00.json.gz", "sweep-01.json.gz"])
            with gzip.open(os.path.join(d, "sweep-01.json.gz"), "rt") as f:
                self.assertEqual(json.load(f), cap["sweepRaw"][1])
            run.save_sweep_raw(os.path.join(d, "missing"), cap, log=lambda m: None)   # unwritable: logged, not raised

    def test_a_deep_sweep_s_raw_file_stays_small(self):
        n = hm.PULSE_SWEEP_POINTS
        dt = 12.0 / n
        starts = [0.03 + 0.5 * k for k in range(-2, 24)]
        ch1 = [click_volts(-1.0 + i * dt, starts, hm.HOST_CLICK_S, tau=CLICK_TAU_S) + 0.0123 * ((i * 7919) % 5 - 2) / 10 for i in range(n)]
        ch2 = [5.0 if (i * dt) % 0.5 < 0.005 else 0.0 for i in range(n)]
        cap = {"sweepRaw": [{"timeNs": 1, "startS": -1.0, "dtS": dt, "clickLevel": 0.3, "points": n,
                             "ch1V": [round(v, 4) for v in ch1], "ch2V": ch2}]}
        with tempfile.TemporaryDirectory() as d:
            run.save_sweep_raw(d, cap)
            self.assertLess(os.path.getsize(os.path.join(d, "sweep-00.json.gz")), 80000)

    def test_a_live_run_saves_its_sweeps_in_the_case_directory_and_not_in_timing_json(self):
        r = trimmed()
        args = run.parse_args(["--timing-live", "--edges", "30", "--device-trim-ms", "-0.3"])
        with tempfile.TemporaryDirectory() as d:
            run.timing_live_one(args, FakeTimingScope(r["offsetsMs"][:30]), lambda: FakeTimingHost(r), d, 256, 48000.0, -0.3,
                                sleep=lambda s: None, log=lambda *a: None, now_ns=FakeClock(r).now, clock=FakeMonotonic().now)
            cdir = os.path.join(d, "timing-live-256-48000")
            with open(os.path.join(cdir, "timing.json")) as f:
                saved = json.load(f)
            files = sorted(x for x in os.listdir(cdir) if x.startswith("sweep-"))
            self.assertEqual(len(files), len(saved["pulseSweeps"]))
            self.assertTrue(files)
            with gzip.open(os.path.join(cdir, files[0]), "rt") as f:
                raw = json.load(f)
            self.assertEqual(raw["timeNs"], saved["pulseSweeps"][0]["timeNs"])
            self.assertEqual(len(raw["ch1V"]), hm.PULSE_SWEEP_POINTS)
            self.assertNotIn("ch1V", json.dumps(saved))


# ---- M7 Task 15c (S12-B): the cut record in the evaluator, and the readers that carry it ----

HIL_CPP = os.path.join(HERE, "..", "..", "RackBridge", "tests", "hil")


def _cpp_strings(path, name):
    """The string literals of the C++ array `name` in `path` (its initializer, comments dropped)."""
    import re
    with open(path) as f:
        text = f.read()
    m = re.search(r"\b%s\[\]\s*=\s*\{(.*?)\};" % re.escape(name), text, re.S)
    if not m:
        raise AssertionError("%s not found in %s" % (name, path))
    body = re.sub(r"//[^\n]*", "", m.group(1))
    return re.findall(r'"([^"]*)"', body)


class CutRecordRules(unittest.TestCase):
    def test_step_12s_shape_passes_with_one_destination_break_recorded(self):
        # Two instances; the ES-8 broke once: one event, both instances cut, six discards each.
        r = trimmed()
        setv(r, 0, "bridge.instances", 2)
        destination_break(r, 60, cuts=2, discards=12)
        for res in both(r):
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
            self.assertEqual(res["destinationBreaks"], 1)
            self.assertEqual((res["counters"]["eligibleCuts"], res["counters"]["eligibleDiscards"]), (2, 12))
            self.assertAlmostEqual(res["destinationReferencePerMin"], 1 / 35.3)
            self.assertTrue(any(n.startswith("destination breaks: 1 in") for n in res["notes"]), res["notes"])

    def test_codex_counter_example_a_continuous_reanchor_beside_an_overload_fails(self):
        r = trimmed()
        failcut(r, 60, "continuousReanchor", discards=6)
        bump(r, 59, "bridge.overloads", 1)   # the neighbouring interval: corroborates nothing
        for res in both(r):
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertTrue(has(res, "ship", "failing cuts: 1 (continuousReanchor 1)"), res["ship"]["reasons"])
            self.assertTrue(has(res, "ship", "failing discards: 6"), res["ship"]["reasons"])

    def test_destination_breaks_at_the_review_threshold_are_flagged_never_failed(self):
        r = long_run(15)
        setv(r, 0, "bridge.instances", 1)
        n = hm.poisson_review_threshold(hm.DESTINATION_BREAK_RATE * 15.0)
        for k in range(n):
            destination_break(r, 100 + 60 * k, 1, 2)
        res = hm.evaluate_timing(r)
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
        self.assertEqual(res["destinationBreaks"], n)
        self.assertTrue(res["destinationReviewFlag"])
        self.assertTrue(any("for the owner's review" in x and x.startswith("destination") for x in res["notes"]))
        runs = hm.evaluate_timing_runs([res])
        self.assertEqual(runs["destinationBreaks"], n)

    def test_gauges_going_down_never_read_as_a_decrease(self):
        r = trimmed()
        for k in (30, 50, 70):   # three stretches without timestamps, each decided eligible in the next snapshot
            recset(r, k, "undecidedCuts", 1, k + 1)
            recset(r, k, "undecidedDiscards", 2, k + 1)
            destination_break(r, k + 1, 1, 2)
        for res in both(r):
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
            self.assertFalse(any("went down" in x for x in res["ship"]["reasons"]))

    def test_the_restart_check_uses_the_same_rule_after_the_relock(self):
        good = _restart(mutate=[lambda s: destination_break(s, 80, 1, 6)])
        self.assertEqual(good["verdict"], "pass", good["reasons"])
        bad = _restart(mutate=[lambda s: failcut(s, 80, "overBound")])
        self.assertEqual(bad["verdict"], "fail")


class EvaluatorReaders(unittest.TestCase):
    """Review fix 3 (Codex round 1 on v9.14): rb_hil's snapshotEvent carries every field the evaluator requires; the list
    lives once (hil_case_test.cpp's kEvaluatorRequired) and is checked here against SNAPSHOT_REQUIRED."""

    def test_k_evaluator_required_is_snapshot_required(self):
        listed = _cpp_strings(os.path.join(HIL_CPP, "hil_case_test.cpp"), "kEvaluatorRequired")
        self.assertEqual(listed, list(hm.SNAPSHOT_REQUIRED))

    def test_the_foreign_fixture_through_snapshot_event_s_field_selection_passes_the_field_checks(self):
        kept = _cpp_strings(os.path.join(HIL_CPP, "hil_case.cpp"), "kBridge")
        for key in ("instances", "unanchored", "cutRecord", "restarts", "overloads", "badCycles"):
            self.assertIn(key, kept)
        with open(os.path.join(FIXTURES_7, "snapshot-foreign.json")) as f:
            snap = json.load(f)
        bridge = snap["bridge"]
        ev = {"ev": "snapshot", "t_ns": 5 * S, "instanceId": snap["instanceId"],
              "bridge": {k: bridge[k] for k in kept if k in bridge}, "timeline": snap["timeline"]}
        c, why = hm._compact(ev, 0)
        self.assertIsNone(why)
        self.assertEqual(c["bridge.cutRecord.eligibleCuts"], 1)
        self.assertEqual(c["bridge.cutRecord.events"], 1)
        # As a run's snapshots: the trimmed sample's bridge replaced by the fixture's selection keeps the field checks.
        r = trimmed()
        for s7 in r["snapshots"]:
            s7["bridge"] = dict(ev["bridge"], generation=s7["bridge"]["generation"],
                                commonDelayMs=s7["bridge"]["commonDelayMs"])
            s7["instanceId"] = 7
        res = hm.evaluate_timing(r)
        self.assertNotIn("incomplete", res["ship"]["verdict"], res["ship"]["reasons"])



# ---- M7 Task 15c (GD-3): every observed generation change with the attempt that explains it ----

ATTEMPT = {"attempt": 4, "cause": "buffer", "device": "ES-8", "detail": "buffer 128 -> 256", "fromGeneration": 3,
           "toGeneration": 6, "result": "started"}


class RestartCauses(unittest.TestCase):
    def test_a_restart_still_fails_a_timing_run_and_names_its_attempt(self):
        r = trimmed()
        setv(r, 0, "bridge.restarts", [])
        setv(r, 60, "bridge.generation", 6)
        setv(r, 60, "bridge.restarts", [ATTEMPT])
        for res in both(r):
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertTrue(has(res, "ship", "engine restarted (bridge.generation changed) at 60.0 s: generation 3 -> 6, "
                                             "attempt 4: buffer, ES-8, buffer 128 -> 256; started"), res["ship"]["reasons"])
            self.assertEqual(res["counters"]["restarts"],
                             ["60.0 s: generation 3 -> 6, attempt 4: buffer, ES-8, buffer 128 -> 256; started"])

    def test_without_an_attempt_it_says_so(self):
        r = trimmed()
        setv(r, 60, "bridge.generation", 6)   # the sample records no attempt (restarts [])
        for res in both(r):
            self.assertTrue(has(res, "ship", "generation 3 -> 6, no attempt recorded"), res["ship"]["reasons"])

    def test_the_attempt_whose_to_generation_is_the_snapshot_s_is_named(self):
        later = dict(ATTEMPT, attempt=5, cause="restart audio", detail="", fromGeneration=6, toGeneration=0, result="")
        c = {"bridge.generation": 6, "restarts": [ATTEMPT, later]}
        self.assertEqual(hm.restart_attempt_text(c), "attempt 4: buffer, ES-8, buffer 128 -> 256; started")
        c["bridge.generation"] = 9   # Codex review of 43aee1c #5: no attempt reached it: never an unrelated older one
        self.assertEqual(hm.restart_attempt_text(c), "no attempt recorded")
        c["bridge.generation"] = 0   # a device-loss stop: the previous start does not explain it
        self.assertEqual(hm.restart_attempt_text({"bridge.generation": 0, "restarts": [ATTEMPT]}), "no attempt recorded")
        refused = dict(later, toGeneration=0, result="refused: device 'ES-8' not found")
        self.assertEqual(hm.restart_attempt_text({"bridge.generation": 0, "restarts": [ATTEMPT, refused]}),
                         "attempt 5: restart audio, ES-8; refused: device 'ES-8' not found")
        # Codex confirmation of 4870de7 #2: a refused attempt that a later successful start superseded never explains a
        # later stop to generation 0 (a device loss).
        old_refused = dict(refused, attempt=3)
        self.assertEqual(hm.restart_attempt_text({"bridge.generation": 0, "restarts": [old_refused, ATTEMPT]}),
                         "no attempt recorded")
        self.assertEqual(hm.restart_attempt_text({"bridge.generation": 3, "restarts": None}), "no attempt recorded")

    def test_t7_prints_the_cause_of_the_restart_it_judged(self):
        def tag(snaps):
            for s in snaps[61:]:
                s["bridge"]["restarts"] = [dict(ATTEMPT, fromGeneration=3, toGeneration=4)]
        res = _restart(mutate=[tag])
        self.assertEqual(res["verdict"], "pass", res["reasons"])
        self.assertEqual(res["attempt"], "attempt 4: buffer, ES-8, buffer 128 -> 256; started")
        self.assertEqual(_restart()["attempt"], "no attempt recorded")


# ---- Task 15c fixes (Codex review of 43aee1c) ----

class CutRecordFixes(unittest.TestCase):
    def test_1_eligible_discards_without_an_eligible_cut_are_a_broken_record(self):
        r = trimmed()
        recbump(r, 60, "eligibleDiscards", 12)   # dropped +12 with it; cuts and events unchanged
        for res in both(r):
            self.assertEqual(verdicts(res), ("incomplete", "incomplete"), res["ship"]["reasons"])
            self.assertTrue(has(res, "ship", "a broken record"), res["ship"]["reasons"])
        t7 = _restart(mutate=[lambda s: recbump(s, 80, "eligibleDiscards", 12)])
        self.assertEqual(t7["verdict"], "incomplete", t7["reasons"])
        self.assertTrue(any("a broken record" in x for x in t7["reasons"]), t7["reasons"])

    def test_1_undecided_discards_without_an_undecided_cut_are_a_broken_record(self):
        r = trimmed()
        recset(r, 60, "undecidedDiscards", 3, 61)
        for res in both(r):
            self.assertEqual(verdicts(res), ("incomplete", "incomplete"), res["ship"]["reasons"])

    def test_4_instances_that_join_a_break_between_snapshots_never_make_a_valid_record_incomplete(self):
        # One instance at both ends of the interval; a second joined, was cut by the same break, and left before the
        # closing snapshot: one event, two eligible cuts. The io thread's bound (OverBound) is the authority.
        r = trimmed()
        setv(r, 0, "bridge.instances", 1)
        destination_break(r, 60, cuts=2, discards=4)
        for res in both(r):
            self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])


class CutBookkeepingOverflow(unittest.TestCase):
    """Codex confirmation of 4870de7 #1: cuts the io thread's undecided table could not track (untrackedCuts) make the
    evidence incomplete: never a pass, never a failing cut of their own."""

    def test_an_untracked_cut_is_incomplete_on_both_paths_and_in_t7(self):
        r = trimmed()
        recbump(r, 60, "untrackedCuts", 2)
        recbump(r, 60, "untrackedDiscards", 2)
        for res in both(r):
            self.assertEqual(verdicts(res), ("incomplete", "incomplete"), res["ship"]["reasons"])
            self.assertTrue(has(res, "ship", "untracked"), res["ship"]["reasons"])
            self.assertFalse(has(res, "ship", "failing cuts"), res["ship"]["reasons"])
        t7 = _restart(mutate=[lambda s: recbump(s, 80, "untrackedCuts", 1)])
        self.assertEqual(t7["verdict"], "incomplete", t7["reasons"])

    def test_the_totals_include_them(self):
        r = trimmed()
        recbump(r, 60, "untrackedCuts", 1)
        self.assertEqual(r["snapshots"][60]["bridge"]["cuts"], 1)
