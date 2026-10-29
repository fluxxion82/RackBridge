import os
import tempfile
import types
import unittest

import hil_cases
import hil_host
import hil_scope
import run

OWNER_LIKE = {"deviceName": "Clarett 8Pre", "es5Enabled": True, "es8OutDeviceChannels": list(range(11, 19)),
              "trimMs": 0.0, "version": 1}
DELTA0 = {"late": 0, "lateAnchors": 0, "dropped": 0, "pushFailures": 0, "overflow": 0, "overloads": 0}
READY = {"ev": "ready", "t_ns": 1, "generation": 2, "sampleRate": 44100.0, "bufferFrames": 512, "renderOrder": "after-host",
         "rateMismatch": False}


class FakeScope:
    """Records every call in a shared log; DC readings return the level the fake host set at the current mark."""

    def __init__(self, log, levels=None, arm_state="armed"):
        self.log = log
        self.levels = levels or {}
        self.level = 0.0
        self.chan = {}
        self.arm_state = arm_state
        self.warnings = []

    def idn(self):
        return "RIGOL TECHNOLOGIES,DS1202Z-E,FAKE,00.06"

    def probe(self, ch):
        return 1.0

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

    def arm(self, tb, pos, src, slope, level, free_running=False):
        self.log.append(("arm", tb))
        return {"state": "captured" if free_running else self.arm_state, "why": None}

    def wait_stop(self, timeout):
        self.log.append(("wait_stop",))
        return True

    def waveform(self, ch, tb=None):
        self.log.append(("waveform", ch))
        n = 1200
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

    def test_clamped_position(self):
        dev = FakeDev(["WAIT"], offs=0.5)
        r = self.scope(dev).arm(0.02, 0.1, "CHAN1", "POS", 2.5)
        self.assertEqual(r["state"], "invalid")
        self.assertIn("clamped", r["why"])


if __name__ == "__main__":
    unittest.main()
