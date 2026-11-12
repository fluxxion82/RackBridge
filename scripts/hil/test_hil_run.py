import json
import contextlib
import io
from unittest.mock import patch
import os
import subprocess
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # run as a file too

import hil_cases
import hil_host
import hil_report
import hil_scope
import run

OWNER_LIKE = {"deviceName": "Clarett 8Pre", "es5Enabled": True, "es8OutDeviceChannels": list(range(11, 19)),
              "trimMs": 0.0, "version": 1}
DELTA0 = {"late": 0, "lateAnchors": 0, "dropped": 0, "pushFailures": 0, "overflow": 0, "overloads": 0}
READY = {"ev": "ready", "t_ns": 1, "generation": 2, "sampleRate": 44100.0, "bufferFrames": 512, "renderOrder": "after-host",
         "rateMismatch": False}


class FakeScope:
    """Records every call in a shared log; DC readings return the level the fake host set at the current mark."""

    def __init__(self, log, levels=None, arm_state="armed", probe_x=1.0):
        self.log = log
        self.probe_x = probe_x
        self.levels = levels or {}
        self.level = 0.0
        self.chan = {}
        self.arm_state = arm_state
        self.warnings = []

    def idn(self):
        return "RIGOL TECHNOLOGIES,DS1202Z-E,FAKE,00.06"

    def probe(self, ch):
        if isinstance(self.probe_x, Exception):
            raise self.probe_x
        return self.probe_x

    def baseline(self, channels):
        self.log.append(("baseline", tuple(channels)))
        return hil_scope.expected_baseline(channels)

    def channel(self, ch, s, o):
        self.chan[ch] = (s, o)
        self.log.append(("channel", ch, s, o))
        return s, o

    def hide(self, ch):
        self.log.append(("hide", ch))

    def dc_mode(self):
        self.log.append(("dc_mode",))

    def dc(self, ch, settle=0.0):
        s, o = self.chan[ch]
        self.log.append(("dc", ch, s, o, self.level))
        return {"value": self.level, "vmax": self.level, "vmin": self.level, "spread": 0.0, "invalid": None,
                "scale": s, "offset": o}

    def arm(self, tb, pos, src, slope, level, free_running=False, points=1200):
        self.log.append(("arm", tb))
        return {"state": "captured" if free_running else self.arm_state, "why": None}

    def wait_stop(self, timeout):
        self.log.append(("wait_stop",))
        return True

    def waveform(self, ch, tb=None, points=1200):
        self.log.append(("waveform", ch))
        n = points
        dt = 12 * tb / n
        t = [-6 * tb + i * dt for i in range(n)]
        v = [5.0 if 0 <= x < 0.1 else 0.0 for x in t]
        return {"times_s": t, "voltages_v": v, "invalid": None}

    def close(self):
        self.log.append(("close",))


class FakeHost:
    """Delivers a scripted event list; holds after a wait mark until resume(label)."""

    def __init__(self, log, script, scope, exit_code=0):
        self.log = log
        self.script = list(script)
        self.scope = scope
        self.exit_code = exit_code
        self.held = None
        self.started = False

    def start(self, path, env, args=(), case_dir=None):
        self.started = True
        self.log.append(("start", os.path.basename(os.path.dirname(path))))

    def _pop(self):
        if self.held is not None:
            return None
        if not self.script:
            raise hil_host.HostExited()
        ev = dict(self.script.pop(0))
        if ev["ev"] == "mark":
            self.scope.level = self.scope.levels.get(ev["label"], 0.0)
            if ev.get("wait"):
                self.held = ev["label"]
        return ev

    def next_event(self, timeout):
        return self._pop()

    def wait_event(self, kind, label=None, timeout=20.0):
        while True:
            ev = self._pop()
            if ev is None or ev["ev"] in (kind, "error", "done"):
                return ev

    def go(self):
        self.log.append(("go",))

    def resume(self, label):
        assert self.held == label, (self.held, label)
        self.held = None
        self.log.append(("resume", label))

    def stop(self):
        self.log.append(("stop",))

    def finish(self, timeout=30.0):
        return self.exit_code


def args(**kw):
    a = types.SimpleNamespace(ch2=False, tol_scale=1.0, rb_hil="/nonexistent", bundle="/nonexistent", stop_on_fail=False,
                              no_build=True, case=None, dry_run=False)
    a.__dict__.update(kw)
    return a


def mini_case(name="mini", extra_checks=(), timeline=None):
    tl = timeline or hil_cases.Timeline().mark(100, "a").mark(200, "b").mark(300, "c")
    checks = [hil_cases.dc("da", "a", 1.0, mode="fixed", scale=1.0, offset=0.0),
              hil_cases.dc_rel("rel", "a", "c", 1.0, 1.0, 0.5, offset=-1.5)] + list(extra_checks)
    return hil_cases._case(name, "test", hil_cases.cv_env({1: ("es8.out1", "pm10", 0)}), tl, checks, duration_ms=400)


def script_for(case, skips=(), done=True):
    evs = [{"ev": "hello", "t_ns": 0}, READY, {"ev": "go", "t_ns": 2}]
    t = 10
    for e in case["timeline"]:
        if "mark" in e:
            for s in skips:
                if s[0] == e["mark"]:
                    evs.append({"ev": "skip", "t_ns": t - 1, "frames": 512})
            evs.append({"ev": "mark", "t_ns": t, "label": e["mark"], "wait": e["wait"]})
            t += 10
    if done:
        evs.append({"ev": "done", "t_ns": t, "skips": len(skips), "delta": DELTA0, "final": {}})
    return evs


class Runner(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.out = self.tmp.name
        self.log = []

    def tearDown(self):
        self.tmp.cleanup()

    def runner(self, scope, script, exit_code=0, foreign=None):
        host = FakeHost(self.log, script, scope, exit_code)
        r = run.CaseRunner(scope, lambda: host, args(), self.out, foreign=foreign)
        return r, host

    def seeded(self, fn):
        orig = hil_host.read_owner_config
        hil_host.read_owner_config = lambda path=None: dict(OWNER_LIKE)
        try:
            return fn()
        finally:
            hil_host.read_owner_config = orig

    def test_resumes_each_wait_once_and_reads_before_resuming(self):
        case = mini_case()
        scope = FakeScope(self.log, {"a": 1.0, "c": 2.0})
        r, _ = self.runner(scope, script_for(case))
        res = self.seeded(lambda: r.run(case))
        resumes = [e[1] for e in self.log if e[0] == "resume"]
        self.assertEqual(resumes, ["a", "b", "c"])
        # Readings at a happen before resume a; the dc_rel baseline at a (0.5 V/div) is read too.
        i_resume_a = self.log.index(("resume", "a"))
        dcs_before = [e for e in self.log[:i_resume_a] if e[0] == "dc"]
        self.assertEqual([(e[2], e[3]) for e in dcs_before], [(1.0, 0.0), (0.5, -1.5)])
        self.assertEqual(res["status"], "pass", res)
        by = {c["id"]: c for c in res["checks"]}
        self.assertAlmostEqual(by["rel"]["measured"], 1.0)

    def test_foreign_baseline(self):
        ref = mini_case("ref")
        other = hil_cases._case("other", "test", hil_cases.cv_env({1: ("es8.out1", "pm10", 0)}),
                                hil_cases.Timeline().mark(100, "x"),
                                [hil_cases.dc_rel("fx", "ref:b", "x", 0.0, 0.5, 0.05, offset=0.0)], duration_ms=200)
        scope = FakeScope(self.log, {"b": 0.01, "x": 0.51})
        foreign = run.foreign_readings([ref, other])
        self.assertEqual(foreign, {"ref": [("b", 1, 0.05, 0.0)]})
        r, _ = self.runner(scope, script_for(ref), foreign=foreign)
        self.seeded(lambda: r.run(ref))
        r.host_factory = lambda: FakeHost(self.log, script_for(other), scope)
        res = self.seeded(lambda: r.run(other))
        self.assertEqual(res["status"], "pass", res)
        self.assertAlmostEqual(res["checks"][0]["measured"], 0.5)

    def test_skip_inside_capture_window_invalidates(self):
        cap = hil_cases.capture("cap", "a", "c", 0.02, ("CHAN1", "POS", 2.5), 1.0, -2.5, [{"pulse_width": 0.1, "tol": "host"}],
                                position=hil_cases.pos_at_div(0.02, 1))
        case = mini_case(extra_checks=[cap])
        scope = FakeScope(self.log, {"a": 1.0, "c": 2.0})
        r, _ = self.runner(scope, script_for(case))
        res = self.seeded(lambda: r.run(case))
        self.assertEqual({c["id"]: c["pass"] for c in res["checks"]}["cap"], True, res)
        # The same case with a skip between the arm (a) and read (c) marks.
        self.log.clear()
        r, _ = self.runner(FakeScope(self.log, {"a": 1.0, "c": 2.0}), script_for(case, skips=[("b",)]))
        res = self.seeded(lambda: r.run(case))
        by = {c["id"]: c for c in res["checks"]}
        self.assertIsNone(by["cap"]["pass"])
        self.assertIn("skip", by["cap"]["note"])
        self.assertEqual(res["status"], "invalid")
        # Capture order at a: dc readings first, then the arm; at c: wait_stop and waveform before the dc reading.
        kinds = [e[0] for e in self.log]
        self.assertLess(kinds.index("dc"), kinds.index("arm"))
        i_c = kinds.index("wait_stop")
        self.assertEqual(kinds[i_c + 1], "waveform")

    def test_exit4_is_error_and_exit3_aborts(self):
        case = mini_case()
        script = [{"ev": "hello", "t_ns": 0}, {"ev": "error", "code": 4, "message": "not ready: bridge.state is stopped"}]
        r, _ = self.runner(FakeScope(self.log), script, exit_code=4)
        res = self.seeded(lambda: r.run(case))
        self.assertEqual(res["status"], "error")
        self.assertIn("not ready", res["reason"])
        script = [{"ev": "error", "code": 3, "message": "the RackBridge hardware lock is held"}]
        r, _ = self.runner(FakeScope(self.log), script, exit_code=3)
        with self.assertRaises(run.AbortRun):
            self.seeded(lambda: r.run(case))

    def test_needs_ch2_skips(self):
        case = mini_case()
        case["needs"] = ["ch1", "ch2"]
        r, host = self.runner(FakeScope(self.log), [])
        res = r.run(case)
        self.assertEqual((res["status"], res["reason"]), ("skip", "needs --ch2"))
        self.assertFalse(host.started)

    def test_needs_loopback_skips(self):
        case = mini_case()
        case["needs"] = ["ch1", "loopback"]
        r, host = self.runner(FakeScope(self.log), [])
        res = r.run(case)
        self.assertEqual((res["status"], res["reason"]), ("skip", "needs --loopback (ES-8 out 2 patched into ES-8 in 1)"))
        self.assertFalse(host.started)

    def test_skip_during_acquisition_after_read_mark_invalidates(self):
        # A 200 ms/div capture spans 2.4 s; its read mark comes 10 ns after the arm here, and the acquisition ends at
        # 30 ns (now_ns after wait_stop). A skip at 25 ns, after the read mark but before the acquisition ended, is
        # inside the capture; one at 35 ns is outside.
        cap = hil_cases.capture("cap", "a", "b", 0.2, ("CHAN1", "POS", 2.5), 1.0, -2.5, [{"pulse_width": 0.1, "tol": "host"}],
                                position=hil_cases.pos_at_div(0.2, 1))
        case = mini_case(extra_checks=[cap])
        for skip_t, invalid in ((25, True), (35, False)):
            self.log.clear()
            script = [{"ev": "hello", "t_ns": 0}, READY, {"ev": "go", "t_ns": 2},
                      {"ev": "mark", "t_ns": 10, "label": "a", "wait": True},
                      {"ev": "mark", "t_ns": 20, "label": "b", "wait": True},
                      {"ev": "skip", "t_ns": skip_t, "frames": 512},
                      {"ev": "mark", "t_ns": 40, "label": "c", "wait": True},
                      {"ev": "done", "t_ns": 50, "skips": 1, "delta": DELTA0, "final": {}}]
            r, _ = self.runner(FakeScope(self.log, {"a": 1.0, "c": 2.0}), script)
            r.now_ns = lambda: 30
            res = self.seeded(lambda: r.run(case))
            by = {c["id"]: c for c in res["checks"]}
            if invalid:
                self.assertIsNone(by["cap"]["pass"], by["cap"])
                self.assertIn("skip", by["cap"]["note"])
            else:
                self.assertIs(by["cap"]["pass"], True, by["cap"])
                self.assertIn("1 skip(s) outside", by["summary"]["note"])

    def test_timeout_counts_readings(self):
        cases = {c["name"]: c for c in hil_cases.all_cases(False, OWNER_LIKE)}
        pl = cases["pitch-linear"]
        waits = sum(1 for e in pl["timeline"] if e.get("wait"))
        self.assertGreaterEqual(run.case_timeout_s(pl), pl["duration_ms"] / 1000.0 + 60 + 30 * waits + 15 * 33 - 1)
        self.assertEqual(run.case_timeout_s(pl, 2) - run.case_timeout_s(pl), 30)

    def test_case_notes_reach_both_reports(self):
        case = mini_case()
        case["notes"] = "table x unusable (missing): the synthetic 1.35 V/oct table instead"
        r, _ = self.runner(FakeScope(self.log, {"a": 1.0, "c": 2.0}), script_for(case))
        res = self.seeded(lambda: r.run(case))
        self.assertEqual(res["notes"], case["notes"])
        report = {"cases": [res], "limitations": []}
        jpath, mpath = hil_report.write(self.out, report)
        with open(mpath) as f:
            self.assertIn(case["notes"], f.read())
        with open(jpath) as f:
            self.assertEqual(json.load(f)["cases"][0]["notes"], case["notes"])

    def run_real(self, scope):
        orig = run.preflight
        run.preflight = lambda a: None
        try:
            code = run.real_run(args(), [mini_case()], self.out, scope=scope,
                                host_factory=lambda: FakeHost(self.log, script_for(mini_case()), scope))
        finally:
            run.preflight = orig
        with open(os.path.join(self.out, "hil-report.md")) as f:
            md = f.read()
        with open(os.path.join(self.out, "hil-report.json")) as f:
            js = json.load(f)
        return code, md, js

    def test_aborted_run_is_not_pass(self):
        # The probe-setting preflight stops the run before any case: the verdict is ABORTED, exit 4.
        code, md, js = self.run_real(FakeScope(self.log, probe_x=10.0))
        self.assertEqual(code, run.EXIT_FATAL)
        self.assertEqual(js["cases"], [])
        self.assertEqual(js["verdict"], "ABORTED")
        self.assertNotIn("\nPASS", md)
        self.assertIn("\nABORTED", md)
        # An orchestrator fault before the first case is an aborted run too, not a traceback with a PASS report.
        code, md, js = self.run_real(FakeScope(self.log, probe_x=RuntimeError("scope went away")))
        self.assertEqual(code, run.EXIT_FATAL)
        self.assertEqual(js["verdict"], "ABORTED")
        self.assertIn("scope went away", js["abort"])
        # A clean run says PASS.
        self.log.clear()
        code, md, js = self.run_real(FakeScope(self.log, {"a": 1.0, "c": 2.0}))
        self.assertEqual((code, js["verdict"]), (run.EXIT_OK, "PASS"), md)
        self.assertIn(("baseline", (1,)), self.log)

    def test_transfer_case_and_abort(self):
        case = hil_cases.transfer_case(True)
        self.assertTrue(case["fatal"])
        # The transfer must bypass owner trim, so its reference levels are known.
        cfg = hil_host.effective_config(dict(OWNER_LIKE, es8OutScale=[1.1] * 8, es8OutOffset=[0.02] * 8), case["config"])
        # M7 Task 22: by port name.
        self.assertEqual([cfg["outputTrims"]["es8.out%d" % n] for n in (1, 2, 3)],
                         [{"scale": 1.0, "offset": 0.0}] * 2 + [{"scale": 1.1, "offset": 0.02}])
        for g, b, want in ((0.953, -0.031, run.EXIT_OK), (0.90, 0, run.EXIT_FATAL), (1, 0.15, run.EXIT_FATAL)):
            scope = FakeScope(self.log, {"minus5": -5 * g + b, "plus5": 5 * g + b, "zero": b,
                                         "check1500": 1.5 * g + b, "checkplus500": 0.5 * g + b, "checkminus500": -0.5 * g + b})
            scope.levels.update({k["at"]: g * k["expect"] + b for k in case["checks"] if k["kind"] == "dc"})
            with patch.object(run, "preflight"), patch.object(hil_host, "read_owner_config", return_value=OWNER_LIKE):
                code = run.real_run(args(ch2=True), [case], self.out, scope=scope,
                                    host_factory=lambda: FakeHost(self.log, script_for(case), scope))
            self.assertEqual(code, want)
            with open(os.path.join(self.out, "hil-report.json")) as f:
                rep = json.load(f)
            if want == run.EXIT_OK:
                for ch in ("1", "2"):
                    self.assertAlmostEqual(rep["transfers"][ch]["g"], g)
                    self.assertAlmostEqual(rep["transfers"][ch]["b"], b)
                    for side in ("minus", "plus"):
                        self.assertAlmostEqual(rep["transfers"][ch]["u_" + side], 0.022)
                        self.assertEqual(rep["transfers"][ch]["spread_" + side], 0)
                with open(os.path.join(self.out, "hil-report.md")) as f:
                    md = f.read()
                    self.assertIn("CH2", md)
                    self.assertIn("u_minus 0.022 V", md)
                    self.assertIn("u_plus 0.022 V", md)
                    self.assertIn("spread_minus 0 V", md)
                    self.assertIn("spread_plus 0 V", md)
            else:
                self.assertEqual(rep["verdict"], "ABORTED")
                self.assertIn("transfer", rep["abort"])
                self.assertIn("CH1", rep["abort"])

    def test_transfer_applies_to_later_case_and_ch2_abort(self):
        transfer = hil_cases.transfer_case(True)
        later = mini_case()
        scope = FakeScope(self.log, {"minus5": -4.796, "plus5": 4.734, "zero": -0.031,
                                     "a": 0.922, "c": 1.875,
                                     "check1500": 1.3985, "checkplus500": 0.4455, "checkminus500": -0.5075})
        scope.levels.update({k["at"]: 0.953 * k["expect"] - 0.031 for k in transfer["checks"] if k["kind"] == "dc"})
        scripts = iter([transfer, later])
        with patch.object(run, "preflight"), patch.object(hil_host, "read_owner_config", return_value=OWNER_LIKE):
            code = run.real_run(args(ch2=True), [transfer, later], self.out, scope=scope,
                                host_factory=lambda: FakeHost(self.log, script_for(next(scripts)), scope))
        self.assertEqual(code, run.EXIT_OK)
        with open(os.path.join(self.out, "hil-report.json")) as f:
            rep = json.load(f)
        checks = {c["id"]: c for c in rep["cases"][1]["checks"]}
        self.assertAlmostEqual(checks["da"]["expected"], 0.922)
        self.assertAlmostEqual(checks["rel"]["expected"], 0.953)

        # CH1 can pass while CH2 fails; the fatal report must identify CH2.
        original = scope.dc
        def bad_ch2(ch, settle=0):
            r = original(ch, settle)
            if ch == 2:
                r["invalid"] = "clipped high"
            return r
        scope.dc = bad_ch2
        with patch.object(run, "preflight"), patch.object(hil_host, "read_owner_config", return_value=OWNER_LIKE):
            code = run.real_run(args(ch2=True), [transfer, later], self.out, scope=scope,
                                host_factory=lambda: FakeHost(self.log, script_for(transfer), scope))
        self.assertEqual(code, run.EXIT_FATAL)
        with open(os.path.join(self.out, "hil-report.json")) as f:
            rep = json.load(f)
        self.assertIn("CH2", rep["abort"])
        self.assertEqual(len(rep["cases"]), 1)

    def test_dry_run_identity_and_prerequisites(self):
        with patch.object(hil_host, "read_owner_config", return_value=OWNER_LIKE), contextlib.redirect_stdout(io.StringIO()) as out:
            code = run.main(["--dry-run", "--ch2", "--case", "pitch-step", "--rb-hil", "/nonexistent", "--out", self.out])
        self.assertEqual(code, run.EXIT_OK)
        self.assertIn("identity", out.getvalue())
        with open(os.path.join(self.out, "hil-report.json")) as f:
            rep = json.load(f)
        self.assertEqual([c["name"] for c in rep["cases"]], ["probe", "transfer", "swing", "pitch-step"])
        for ch in ("1", "2"):
            self.assertEqual(rep["transfers"][ch]["g"], 1)
            self.assertEqual(rep["transfers"][ch]["b"], 0)
            self.assertEqual(rep["transfers"][ch]["u_minus"], 0)
            self.assertEqual(rep["transfers"][ch]["u_plus"], 0)

    def test_bundle_mtime_uses_binary(self):
        binary = os.path.join(self.out, "RackBridge.vst3", "Contents", "MacOS", "RackBridge")
        os.makedirs(os.path.dirname(binary))
        with open(binary, "w") as f:
            f.write("fake binary")
        bundle = os.path.join(self.out, "RackBridge.vst3")
        os.utime(binary, (1700000000, 1700000000))
        os.utime(bundle, (1600000000, 1600000000))
        want = run.datetime.datetime.fromtimestamp(1700000000).astimezone().isoformat(timespec="seconds")
        self.assertEqual(run.bundle_info(bundle)["mtime"], want)

    def test_documented_invocation(self):
        # python3 -m unittest <file> from the repo root, without PYTHONPATH (here on the small measure suite).
        env = {k: v for k, v in os.environ.items() if k != "PYTHONPATH"}
        r = subprocess.run([sys.executable, "-m", "unittest", "scripts/hil/test_hil_measure.py"], cwd=hil_cases.REPO,
                           capture_output=True, text=True, env=env)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])


class FakeDev:
    def __init__(self, statuses, offs=None):
        self.statuses = list(statuses)
        self.writes = []
        self.offs = offs

    def write(self, s):
        self.writes.append(s)

    def query(self, q):
        if q == ":TRIG:STAT?":
            return self.statuses.pop(0) if len(self.statuses) > 1 else self.statuses[0]
        if q == ":TIM:OFFS?":
            return str(self.offs if self.offs is not None else self._offs)
        if q == ":TIM:SCAL?":
            return str(self._scal)
        raise AssertionError(q)


def fake_sc(dev):
    def set_timebase(d, scale, offset):
        d._scal, d._offs = scale, offset
    return types.SimpleNamespace(get_scope=lambda: dev, invalidate_scope=lambda: None, set_timebase=set_timebase,
                                 set_trigger=lambda d, **kw: None, check_scpi_error=lambda d: None)


class Clock:
    def __init__(self):
        self.t = 1000.0

    def __call__(self):
        return self.t

    def sleep(self, s):
        self.t += s


class Arm(unittest.TestCase):
    def scope(self, dev):
        c = Clock()
        s = hil_scope.Scope(sc=fake_sc(dev), sleep=c.sleep, clock=c)
        s.dev = dev
        return s

    def test_stop_at_arm_time(self):
        # A running clock triggers at once: STOP is the capture when free running.
        dev = FakeDev(["STOP"])
        self.assertEqual(self.scope(dev).arm(0.05, 0.0, "CHAN1", "POS", 2.5, free_running=True)["state"], "captured")
        # Otherwise it is a trigger before the stimulus: re-armed once, then invalid.
        dev = FakeDev(["STOP"])
        r = self.scope(dev).arm(0.05, 0.0, "CHAN1", "POS", 2.5)
        self.assertEqual(r["state"], "invalid")
        self.assertEqual(dev.writes.count(":SING"), 2)
        dev = FakeDev(["STOP"] * 8 + ["WAIT"])
        r = self.scope(dev).arm(0.05, 0.0, "CHAN1", "POS", 2.5)
        self.assertEqual(r["state"], "armed")
        self.assertEqual(dev.writes.count(":SING"), 2)

    def test_stale_stop_is_not_a_capture(self):
        # One STOP right after :SING is the previous acquisition's status: the scope then waits.
        dev = FakeDev(["STOP", "RUN", "WAIT"])
        r = self.scope(dev).arm(0.05, 0.0, "CHAN1", "POS", 2.5, free_running=True)
        self.assertEqual(r["state"], "armed")
        self.assertEqual(dev.writes.count(":SING"), 1)

    def test_run_counts_as_armed_after_pretrigger(self):
        dev = FakeDev(["RUN"])
        self.assertEqual(self.scope(dev).arm(0.02, 0.1, "CHAN1", "POS", 2.5)["state"], "armed")

    def test_triggered_before_stimulus_rearms(self):
        # TD at arm time, before the stimulus is released: a premature trigger, re-armed once, then invalid.
        dev = FakeDev(["TD"])
        r = self.scope(dev).arm(0.2, 0.0, "CHAN1", "POS", 2.5)
        self.assertEqual(r["state"], "invalid", r)
        self.assertEqual(dev.writes.count(":SING"), 2)
        # A single TD (the previous run's status) followed by WAIT is armed.
        dev = FakeDev(["TD", "WAIT"])
        self.assertEqual(self.scope(dev).arm(0.2, 0.0, "CHAN1", "POS", 2.5)["state"], "armed")
        self.assertEqual(dev.writes.count(":SING"), 1)
        # A premature TD, then a clean re-arm.
        dev = FakeDev(["TD", "TD", "WAIT"])
        self.assertEqual(self.scope(dev).arm(0.2, 0.0, "CHAN1", "POS", 2.5)["state"], "armed")
        self.assertEqual(dev.writes.count(":SING"), 2)
        # Free running, TD is the capture in progress.
        dev = FakeDev(["TD"])
        self.assertEqual(self.scope(dev).arm(0.2, 0.0, "CHAN1", "POS", 2.5, free_running=True)["state"], "armed")
        self.assertEqual(dev.writes.count(":SING"), 1)

    def test_clamped_position(self):
        dev = FakeDev(["WAIT"], offs=0.5)
        r = self.scope(dev).arm(0.02, 0.1, "CHAN1", "POS", 2.5)
        self.assertEqual(r["state"], "invalid")
        self.assertIn("clamped", r["why"])


class MeasureDev:
    """Answers :MEAS:ITEM? queries (VAVG from `vavg` in turn, the last one repeated); records every write."""

    def __init__(self, value="1.25", vavg=None):
        self.writes = []
        self.value = value
        self.vavg = list(vavg or [value])

    def write(self, s):
        self.writes.append(s)

    def query(self, q):
        if q.startswith(":MEAS:ITEM? VAVG"):
            return self.vavg.pop(0) if len(self.vavg) > 1 else self.vavg[0]
        if q.startswith(":MEAS:ITEM?"):
            return self.value
        raise AssertionError(q)


class Measure(unittest.TestCase):
    def scope(self, dev):
        c = Clock()
        s = hil_scope.Scope(sc=fake_sc(dev), sleep=c.sleep, clock=c)
        s.dev = dev
        s._chan[1] = s._asked[1] = (1.0, -1.25)
        return s, c

    def test_measure_does_not_register_the_item(self):
        # ":MEAS:ITEM <item>,<ch>" makes every later :SYST:ERR? on the DS1202Z-E hang until a reconnect.
        dev = MeasureDev()
        s, _ = self.scope(dev)
        self.assertEqual(s.measure(1, "VAVG"), 1.25)
        self.assertEqual([w for w in dev.writes if w.startswith(":MEAS")], [])
        self.assertIsNone(self.scope(MeasureDev("9.9E37"))[0].measure(1, "VMAX"))

    def test_dc_restarts_the_average_then_waits(self):
        dev = MeasureDev()
        s, c = self.scope(dev)
        t0 = c.t
        r = s.dc(1)
        self.assertEqual(dev.writes[:2], [":ACQ:TYPE NORM", ":ACQ:TYPE AVER"])
        self.assertIsNone(r["invalid"], r)
        self.assertEqual(r["value"], 1.25)
        # The whole fresh-average wait comes after the restart.
        self.assertGreaterEqual(c.t - t0, s.settle_time())

    def test_dc_waits_for_the_first_valid_average(self):
        # Leading invalid VAVGs while the restarted average fills are not a clip.
        r = self.scope(MeasureDev(vavg=["9.9E37", "9.9E37", "1.25"]))[0].dc(1)
        self.assertIsNone(r["invalid"], r)
        self.assertEqual(r["readings"], [1.25] * 5)
        # A lone dropout later in the sequence is re-queried.
        r = self.scope(MeasureDev(vavg=["1.25", "1.25", "9.9E37", "1.25"]))[0].dc(1)
        self.assertIsNone(r["invalid"], r)
        self.assertEqual(r["readings"], [1.25] * 5)
        # Invalid through the retries: some VAVG invalid.
        r = self.scope(MeasureDev(vavg=["1.25", "9.9E37", "9.9E37", "9.9E37", "1.25"]))[0].dc(1)
        self.assertEqual(r["invalid"], "clipped (some VAVG invalid)")
        # A VAVG that stays invalid is still a clip.
        r = self.scope(MeasureDev(vavg=["9.9E37"]))[0].dc(1)
        self.assertEqual(r["invalid"], "clipped (no VAVG)")


class SettingsDev:
    """A scope that keeps what it is told (except `stuck` keys) and answers queries from it."""

    def __init__(self, state, stuck=None):
        self.state = dict(state)
        self.stuck = stuck or {}
        self.writes = []

    def write(self, s):
        self.writes.append(s)
        k, _, v = s.partition(" ")
        if k not in self.stuck:
            self.state[k] = v

    def query(self, q):
        k = q[:-1]
        return self.stuck.get(k, self.state.get(k, "1" if k.endswith(":PROB") else "?"))


INHERITED = {":CHAN1:INV": "1", ":CHAN1:BWL": "OFF", ":CHAN1:COUP": "AC", ":CHAN1:VERN": "1", ":CHAN1:UNIT": "AMP",
             ":TRIG:MODE": "PULS", ":TRIG:SWE": "SING", ":TRIG:COUP": "LFR", ":TRIG:HOLD": "5.000000e-01", ":TRIG:NREJ": "1"}


class Baseline(unittest.TestCase):
    def scope(self, dev):
        c = Clock()
        s = hil_scope.Scope(sc=fake_sc(dev), sleep=c.sleep, clock=c)
        s.dev = dev
        return s

    def test_resets_inherited_settings(self):
        dev = SettingsDev(INHERITED)
        got = self.scope(dev).baseline([1])
        self.assertEqual(got, {"CH1": {"invert": "0", "bwlimit": "20M", "coupling": "DC", "vernier": "0", "units": "VOLT"},
                               "trigger": {"mode": "EDGE", "sweep": "AUTO", "coupling": "DC", "holdoff": "1.6e-08",
                                           "noiseReject": "0"}})

    def test_preflight_reads_back_and_stops_on_a_stuck_setting(self):
        report = {"scope": {"probe": {}}}
        run.scope_preflight(self.scope(SettingsDev(INHERITED)), args(), report)
        self.assertEqual(report["scope"]["settings"]["CH1"]["invert"], "0")
        for key, word in ((":CHAN1:INV", "invert"), (":TRIG:COUP", "coupling"), (":TRIG:HOLD", "holdoff"),
                          (":CHAN1:BWL", "bwlimit")):
            dev = SettingsDev(INHERITED, stuck={key: INHERITED[key]})
            with self.assertRaises(run.Fatal) as cm:
                run.scope_preflight(self.scope(dev), args(), {"scope": {"probe": {}}})
            self.assertIn(word, str(cm.exception))
        # With --ch2 both channels are set and read back.
        dev = SettingsDev(dict(INHERITED, **{":CHAN2:INV": "1"}))
        report = {"scope": {"probe": {}}}
        run.scope_preflight(self.scope(dev), args(ch2=True), report)
        self.assertEqual(report["scope"]["settings"]["CH2"]["invert"], "0")


if __name__ == "__main__":
    unittest.main()
