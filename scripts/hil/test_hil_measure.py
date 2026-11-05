import math
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # run as a file too

import hil_measure as hm

RATE = 44100.0


def resample(fn, tb, t0=None):
    """A 44.1 kHz sample-and-hold signal fn(sample) seen on 1200 screen points at timebase tb, screen starting at t0."""
    if t0 is None:
        t0 = -6 * tb
    dt = hm.dt_of(tb)
    times = [t0 + i * dt for i in range(hm.POINTS)]
    volts = [fn(int(math.floor(t * RATE))) for t in times]
    return times, volts


class Tolerances(unittest.TestCase):
    def test_table_values(self):
        self.assertAlmostEqual(hm.tol_dc_abs(1.0, -5.0), 0.432, places=6)
        self.assertAlmostEqual(hm.tol_dc_abs(0.05, 0.0), 0.021, places=6)
        self.assertAlmostEqual(hm.tol_dc_abs(0.05, -1.0), 0.031, places=6)
        self.assertAlmostEqual(hm.tol_dc_rel(1 / 12.0, 0.05), 0.0025 + 0.0075, places=6)
        self.assertAlmostEqual(hm.tol_dc_rel(0.04167, 0.02), 0.00125 + 0.003, places=4)
        self.assertAlmostEqual(hm.tol_t_sample(RATE, 200e-6), 1 / RATE + 4e-6 + 10e-6, places=9)
        self.assertAlmostEqual(hm.tol_t_host(RATE, 512, 0.02), 512 / RATE + 0.0004, places=9)
        self.assertAlmostEqual(hm.tol_jitter(RATE, 0.2), 2 / RATE + 0.008, places=9)
        self.assertAlmostEqual(hm.tol_dc_abs_level(-5.0, 1.0, -5.0), 0.432, places=6)
        self.assertAlmostEqual(hm.tol_dc_abs(1.0, 0.0, k=2.0), 2 * hm.tol_dc_abs(1.0, 0.0))

    def test_margin_rule(self):
        # 20 mV/div offset 0: the window is +-76 mV; -83.3 mV does not fit.
        self.assertLess(hm.window_margin(-0.0833, 0.02, 0.0), 0)
        self.assertGreaterEqual(hm.window_margin(0.0, 1.0, 0.0), 0)
        self.assertTrue(hm.offset_in_range(0.2, -1.9))
        self.assertFalse(hm.offset_in_range(0.2, -2.0))
        self.assertTrue(hm.offset_in_range(0.5, -9.0))

    def test_clipped(self):
        self.assertTrue(hm.clipped(3.9, 0.0, 1.0, 0.0))
        self.assertTrue(hm.clipped(9.9e37, 0.0, 1.0, 0.0))
        self.assertFalse(hm.clipped(0.05, 0.04, 0.05, 0.0))
        self.assertTrue(hm.clipped(5.0, 4.9, 1.0, -1.0))
        self.assertFalse(hm.clipped(5.0, 4.9, 1.0, -5.0))


class Levels(unittest.TestCase):
    def test_levels(self):
        self.assertAlmostEqual(hm.out_volts(hm.linear_pitch(0)), -5.0, places=5)
        self.assertAlmostEqual(hm.out_volts(hm.linear_pitch(120)), 5.0, places=5)
        self.assertAlmostEqual(hm.out_volts(hm.linear_pitch(60, octave=2)), 2.0, places=5)
        self.assertAlmostEqual(hm.out_volts(hm.linear_pitch(60, fine=50)), 0.5 / 12, places=5)
        self.assertAlmostEqual(hm.out_volts(hm.cv_fraction(0.25, "pm10"), 1.05, -0.01), -5.35, places=5)
        self.assertAlmostEqual(hm.out_volts(2.0), 10.0)
        self.assertAlmostEqual(hm.raw_volts(-1.2), -10.0)
        self.assertAlmostEqual(hm.bend_st(16383, 2), 8191 / 8192 * 2)
        self.assertEqual(hm.bend_st(8192, 12), 0.0)
        self.assertAlmostEqual(hm.bend_st(0, 2), -2.0)
        self.assertAlmostEqual(hm.out_volts(hm.velocity_cv(64, "8v")), 64 / 127 * 8, places=5)
        self.assertAlmostEqual(hm.out_volts(hm.mod_cv(64)), 2.5197, places=4)
        self.assertEqual([hm.out_volts(hm.cv_fraction(v, "0to5")) for v in (0, 0.5, 1)], [0.0, 2.5, 5.0])


class Tables(unittest.TestCase):
    def test_filled_gaps_and_ends(self):
        t = hm.filled({2: 0.0, 4: 0.2, 7: 0.5})
        for n, want in ((0, -0.2), (1, -0.1), (2, 0.0), (3, 0.1), (4, 0.2), (5, 0.3), (6, 0.4), (7, 0.5), (8, 0.6), (9, 0.7)):
            self.assertAlmostEqual(t[n], want, places=6, msg="note %d" % n)
        self.assertAlmostEqual(t[127], 0.5 + 0.1 * 120, places=4)

    def test_filled_special(self):
        self.assertEqual(hm.filled({5: 0.25}), [0.25] * 128)
        lin = hm.filled({})
        self.assertAlmostEqual(lin[72], 0.1, places=6)

    def test_parse(self):
        t = hm.parse_silentway("Silent Way Calibration Data\r\nversion: 1\r\n1 -0.5\n\n2\t0.25\n")
        self.assertEqual(t, {1: -0.5, 2: 0.25})
        for bad in ("Silent Way Data\nversion: 1\n", "Silent Way Calibration Data\nversion: 2\n",
                    "Silent Way Calibration Data\nversion: 1\n128 0.1\n", "Silent Way Calibration Data\nversion: 1\n1 2.0\n",
                    "Silent Way Calibration Data\nversion: 1\nx 0.1\n"):
            with self.assertRaises(ValueError):
                hm.parse_silentway(bad)


class Waveforms(unittest.TestCase):
    def test_dip(self):
        # A 5 V gate with a 1 ms dip starting at sample 0, at 200 us/div centred on it.
        gap = int(round(0.001 * RATE))
        t, v = resample(lambda s: 0.0 if 0 <= s < gap else 5.0, 200e-6)
        es = hm.edges(t, v)
        self.assertEqual([r for _, r in es], [False, True])
        w = hm.widths(es, high=False)[0]
        self.assertAlmostEqual(w, gap / RATE, delta=hm.tol_t_sample(RATE, 200e-6))
        chk = {"kind": "capture", "ch": 1, "timebase": 200e-6, "trigger": {"source": "CHAN1", "level": 2.5},
               "eval": [{"low_width": 0.001, "tol": "sample", "dip_below": 0.5}]}
        r = hm.evaluate(chk, {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}, {"rate": RATE, "render_order": "after-host"})
        self.assertTrue(r["pass"], r)

    def test_pulse_width_host_tolerance(self):
        n = int(0.1 * RATE)
        t, v = resample(lambda s: 5.0 if 0 <= s < n + 512 else 0.0, 0.02, t0=-0.02)
        chk = {"kind": "capture", "ch": 1, "timebase": 0.02, "trigger": {"source": "CHAN1", "level": 2.5},
               "eval": [{"pulse_width": 0.1, "tol": "host"}]}
        data = {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}
        # A block-late edge (512 frames) fails after-host and passes with the one-buffer fallback.
        self.assertFalse(hm.evaluate(chk, data, {"rate": RATE, "render_order": "after-host"})["pass"])
        self.assertTrue(hm.evaluate(chk, data, {"rate": RATE, "buffer": 512, "render_order": "before-host"})["pass"])

    def test_pulse_starting_a_point_before_the_trigger(self):
        # clock-reset at 2 ms/div: the triggering edge interpolates to just over one point before t = 0.
        tb = 0.002
        dt = hm.dt_of(tb)
        t = [-tb + i * dt for i in range(1200)]
        v = [0.0 if x < -1.5 * dt else (2.6 if x < -0.5 * dt else (5.0 if x < 0.005 else 0.0)) for x in t]
        es = hm.edges(t, v)
        self.assertLess(es[0][0], -dt)
        chk = {"kind": "capture", "ch": 1, "timebase": tb, "trigger": {"source": "CHAN1", "level": 2.5},
               "eval": [{"pulse_width": 0.005, "tol": "sample"}]}
        r = hm.evaluate(chk, {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}, {"rate": RATE, "render_order": "after-host"})
        self.assertTrue(r["pass"], r)

    def test_ramp_rise_time(self):
        dur = int(0.125 * RATE)
        t, v = resample(lambda s: 0.0 if s < -dur // 2 else (5.0 if s >= dur // 2 else 5.0 * (s + dur // 2) / dur), 0.02)
        r = hm.rise_time(t, v)
        self.assertAlmostEqual(r, 0.1, delta=hm.tol_slew(0.1, 0.02))

    def test_extremes_and_interval(self):
        # M5: a 2 Hz sine of +-2.5 V seen free running at 0.2 s/div, and a 100 ms attack and 200 ms decay of 0..5 V.
        t, v = resample(lambda s: 2.5 * math.sin(2 * math.pi * 2.0 * s / RATE), 0.2, t0=0.0)
        chk = {"kind": "capture", "ch": 1, "timebase": 0.2, "scale": 1.0, "offset": 0.0,
               "trigger": {"source": "CHAN1", "level": 0.0}, "eval": [{"period": 0.5}, {"extremes": {"max": 2.5, "min": -2.5}}]}
        data = {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}
        self.assertTrue(hm.evaluate(chk, data)["pass"])
        chk["eval"] = [{"extremes": {"max": 3.0, "min": -2.5}}]
        self.assertFalse(hm.evaluate(chk, data)["pass"])
        a, d = int(0.1 * RATE), int(0.2 * RATE)

        def env(s):
            if s < 0:
                return 0.0
            if s < a:
                return 5.0 * s / a
            return max(0.0, 5.0 * (1 - (s - a) / d))
        t, v = resample(env, 0.05, t0=-0.05)
        chk = {"kind": "capture", "ch": 1, "timebase": 0.05, "scale": 1.0, "offset": 0.0,
               "trigger": {"source": "CHAN1", "level": 0.5},
               "eval": [{"interval": {"from": [0.5, 1], "to": [4.5, 1], "expect": 0.08}},
                        {"interval": {"from": [4.5, -1], "to": [0.5, -1], "expect": 0.16}}]}
        data = {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}
        r = hm.evaluate(chk, data)
        self.assertTrue(r["pass"], r)
        chk["eval"] = [{"interval": {"from": [0.5, 1], "to": [4.5, 1], "expect": 0.1}}]
        self.assertFalse(hm.evaluate(chk, data)["pass"], "a 100 ms attack is 80 ms from 10 % to 90 %")
        chk["eval"] = [{"interval": {"from": [5.5, 1], "to": [4.5, 1], "expect": 0.08}}]
        self.assertFalse(hm.evaluate(chk, data)["pass"], "a level the trace never crosses")
        # The same envelope through an ES-8 gain of 0.92 and a 30 mV offset: the nominal levels miss (87 ms for 80), the
        # levels mapped through the channel's transfer find 80 and 160 ms again.
        t, v = resample(lambda s: 0.92 * env(s) + 0.03, 0.05, t0=-0.05)
        data = {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}
        chk["eval"] = [{"interval": {"from": [0.5, 1], "to": [4.5, 1], "expect": 0.08}},
                       {"interval": {"from": [4.5, -1], "to": [0.5, -1], "expect": 0.16}}]
        r = hm.evaluate(chk, data)
        self.assertFalse(r["pass"], r)
        self.assertAlmostEqual(r["parts"][0]["measured"], 0.0870, delta=0.001)
        r = hm.evaluate(chk, data, {"transfers": {"1": {"g": 0.92, "b": 0.03, "u_b": 0.0, "u_g": 0.0}}})
        self.assertTrue(r["pass"], r)

    def test_clock_jitter(self):
        period = int(round(0.125 * RATE))
        width = int(0.005 * RATE)
        jit = [0, 1, -1, 0, 1, 0, -1, 1, 0, 0, -1, 1, 0, 1, -1, 0, 0, 1, -1, 0, 1, 0]
        rises = [k * period + jit[k] for k in range(len(jit))]

        def fn(s):
            return 5.0 if any(r <= s < r + width for r in rises) else 0.0
        t, v = resample(fn, 0.2, t0=-0.001)
        es = hm.edges(t, v)
        ps = hm.periods(es)
        self.assertGreaterEqual(len(ps), 12)
        mean = sum(ps) / len(ps)
        self.assertAlmostEqual(mean, period / RATE, delta=hm.tol_period(0.125, len(ps), 0.2))
        self.assertLessEqual(max(ps) - min(ps), hm.tol_jitter(RATE, 0.2))
        chk = {"kind": "capture", "ch": 1, "timebase": 0.2, "trigger": {"source": "CHAN1", "level": 2.5},
               "eval": [{"period": period / RATE, "jitter": True}]}
        self.assertTrue(hm.evaluate(chk, {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}, {"rate": RATE})["pass"])

    def test_min_after_and_legato_dip(self):
        t, v = resample(lambda s: 5.0 if s >= 0 else 0.0, 0.05, t0=-0.05)
        chk = {"kind": "capture", "ch": 1, "timebase": 0.05, "trigger": {"source": "CHAN1", "level": 2.5},
               "eval": [{"min_after": [0.005, 0.45], "above": 4.5}]}
        data = {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}
        self.assertTrue(hm.evaluate(chk, data)["pass"])
        gap0 = int(0.2 * RATE)
        t, v = resample(lambda s: 0.0 if s < 0 or gap0 <= s < gap0 + 44 else 5.0, 0.05, t0=-0.05)
        self.assertFalse(hm.evaluate(chk, {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}})["pass"])

    def test_rising_edges(self):
        n150, n600 = int(0.15 * RATE), int(0.6 * RATE)
        t, v = resample(lambda s: 5.0 if (0 <= s < n150 or n600 <= s < n600 + n150) else 0.0, 0.2, t0=-0.2)
        chk = {"kind": "capture", "ch": 1, "timebase": 0.2, "trigger": {"source": "CHAN1", "level": 2.5},
               "eval": [{"rising_edges": 2, "interval": 0.6, "tol": "host"}]}
        data = {"waveforms": {"CHAN1": {"times_s": t, "voltages_v": v}}}
        self.assertTrue(hm.evaluate(chk, data, {"rate": RATE, "render_order": "after-host"})["pass"])
        chk["eval"] = [{"rising_edges": 1}]
        self.assertFalse(hm.evaluate(chk, data)["pass"])

    def test_order_lead(self):
        gap = int(round(0.001 * RATE))
        tb = 500e-6
        tp, vp = resample(lambda s: 0.0 if s < -gap else 1.0, tb)
        tg, vg = resample(lambda s: 0.0 if -gap <= s < 0 else 5.0, tb)
        data = {"waveforms": {"CHAN1": {"times_s": tp, "voltages_v": vp}, "CHAN2": {"times_s": tg, "voltages_v": vg}}}
        chk = {"kind": "capture", "ch": 1, "timebase": tb, "trigger": {"source": "CHAN2", "level": 2.5},
               "eval": [{"order": {"first": "CHAN1", "first_level": 0.5, "then": "CHAN2", "then_level": 2.5, "lead_s": 0.001}}]}
        self.assertTrue(hm.evaluate(chk, data, {"rate": RATE})["pass"])
        chk["eval"] = [{"order": {"first": "CHAN1", "first_level": 0.5, "then": "CHAN2", "then_level": 2.5,
                                  "max_lag_s": 1 / RATE}}]
        self.assertTrue(hm.evaluate(chk, data, {"rate": RATE})["pass"])
        # The pitch after the gate fails the order check.
        tp2, vp2 = resample(lambda s: 0.0 if s < gap else 1.0, tb)
        data["waveforms"]["CHAN1"] = {"times_s": tp2, "voltages_v": vp2}
        self.assertFalse(hm.evaluate(chk, data, {"rate": RATE})["pass"])

    def test_order_lag_lower_bound(self):
        # loop-delay: CH1 (out 1) follows CH2 (out 2) through the loopback, so its crossing may not come first.
        gap = int(round(0.010 * RATE))
        tb = 5e-3
        t2, v2 = resample(lambda s: 0.0 if s < 0 else 5.0, tb)
        late, vl = resample(lambda s: 0.0 if s < gap else 5.0, tb)
        early, ve = resample(lambda s: 0.0 if s < -gap else 5.0, tb)
        order = {"first": "CHAN1", "first_level": 2.5, "then": "CHAN2", "then_level": 2.5, "max_lag_s": 0.030}
        chk = {"kind": "capture", "ch": 1, "timebase": tb, "trigger": {"source": "CHAN2", "level": 2.5},
               "eval": [{"order": order}]}
        data = {"waveforms": {"CHAN1": {"times_s": early, "voltages_v": ve}, "CHAN2": {"times_s": t2, "voltages_v": v2}}}
        self.assertTrue(hm.evaluate(chk, data, {"rate": RATE})["pass"])   # without a lower bound a negative lag passes
        order["min_lag_s"] = 0.0
        r = hm.evaluate(chk, data, {"rate": RATE})
        self.assertFalse(r["pass"])
        data["waveforms"]["CHAN1"] = {"times_s": late, "voltages_v": vl}
        self.assertTrue(hm.evaluate(chk, data, {"rate": RATE})["pass"])

    def test_cross_and_fit(self):
        t = [0, 1, 2, 3]
        v = [0, 1, 2, 3]
        self.assertAlmostEqual(hm.cross_time(t, v, 1.5), 1.5)
        self.assertIsNone(hm.cross_time(t, v, 1.5, direction=-1))
        s, i, r = hm.fit([-1, 0, 1], [-1.01, 0.0, 1.01])
        self.assertAlmostEqual(s, 1.01)
        self.assertAlmostEqual(r, 0.0)


class Evaluate(unittest.TestCase):
    def rd(self, v, s, o, invalid=None, **kw):
        r = {"value": v, "vmax": v, "vmin": v, "spread": 0.0, "invalid": invalid, "scale": s, "offset": o}
        r.update(kw)
        return r

    def test_dc(self):
        c = {"kind": "dc", "id": "x", "ch": 1, "at": "a", "expect": 5.0, "mode": "centred", "scale": 1.0, "offset": -5.0}
        self.assertTrue(hm.evaluate(c, self.rd(5.1, 1.0, -5.0))["pass"])
        # Within the scope's 0.432 V tolerance even without a transfer.
        self.assertTrue(hm.evaluate(c, self.rd(4.75, 1.0, -5.0))["pass"])
        self.assertFalse(hm.evaluate(c, self.rd(5.8, 1.0, -5.0))["pass"])
        # A clipped centred reading: the 5 V/div fallback decides between fail and invalid.
        fb_far = self.rd(0.5, 5.0, 0.0)
        self.assertFalse(hm.evaluate(c, self.rd(None, 1.0, -5.0, "clipped", fallback=fb_far))["pass"])
        fb_near = self.rd(5.3, 5.0, 0.0)
        self.assertIsNone(hm.evaluate(c, self.rd(None, 1.0, -5.0, "clipped", fallback=fb_near))["pass"])
        f = {"kind": "dc", "id": "y", "ch": 1, "at": "a", "expect": 0.0, "mode": "fixed", "scale": 0.05, "offset": 0.0}
        self.assertFalse(hm.evaluate(f, self.rd(None, 0.05, 0.0, "clipped high"))["pass"])
        self.assertIsNone(hm.evaluate(f, self.rd(None, 0.05, 0.0, "offset clamped"))["pass"])
        self.assertIsNone(hm.evaluate(f, None)["pass"])

    def test_dc_beyond_swing(self):
        # A level past the ES-8 swing is a bound: past the swing, on the right side, not past the level.
        c = {"kind": "dc", "id": "x", "ch": 1, "at": "a", "expect": -10.0, "mode": "centred", "scale": 1.0,
             "offset": 10.0}
        self.assertTrue(hm.evaluate(c, self.rd(-7.76, 1.0, 10.0))["pass"])
        self.assertTrue(hm.evaluate(c, self.rd(-9.9, 1.0, 10.0))["pass"])
        self.assertFalse(hm.evaluate(c, self.rd(-5.0, 1.0, 10.0))["pass"])   # a pm5 level: a range fault
        self.assertFalse(hm.evaluate(c, self.rd(7.8, 1.0, 10.0))["pass"])    # the sign
        c = dict(c, expect=10.0, offset=-10.0)
        self.assertTrue(hm.evaluate(c, self.rd(8.33, 1.0, -10.0))["pass"])
        self.assertFalse(hm.evaluate(c, self.rd(5.0, 1.0, -10.0))["pass"])
        # At the swing and inside it, an ordinary absolute check.
        c = dict(c, expect=7.0, offset=-7.0)
        self.assertFalse(hm.evaluate(c, self.rd(7.9, 1.0, -7.0))["pass"])

    def test_dc_rel(self):
        c = {"kind": "dc_rel", "id": "r", "ch": 1, "a": "x", "b": "y", "expect_a": 0.0, "expect_delta": 0.0833,
             "scale": 0.05, "offset": -0.04165}
        ok = hm.evaluate(c, {"a": self.rd(0.01, 0.05, -0.04), "b": self.rd(0.094, 0.05, -0.04)})
        self.assertTrue(ok["pass"], ok)
        self.assertFalse(hm.evaluate(c, {"a": self.rd(0.0, 0.05, -0.04), "b": self.rd(0.12, 0.05, -0.04)})["pass"])
        self.assertIsNone(hm.evaluate(c, {"a": None, "b": self.rd(0.1, 0.05, 0)})["pass"])
        self.assertFalse(hm.evaluate(c, {"a": self.rd(0.0, 0.05, 0), "b": self.rd(None, 0.05, 0, "clipped high")})["pass"])
        c2 = dict(c, clip="invalid")
        self.assertIsNone(hm.evaluate(c2, {"a": self.rd(0.0, 0.05, 0), "b": self.rd(None, 0.05, 0, "clipped high")})["pass"])
        c3 = dict(c, a="trim-ref:p50")
        self.assertIn("trim-ref did not run", hm.evaluate(c3, {"a": None, "b": self.rd(0.1, 0.05, 0)})["note"])

    def test_fit(self):
        pts = [["n%d" % n, (n - 60) / 12.0, (n - 60) / 12.0] for n in range(0, 121, 12)]
        c = {"kind": "fit", "id": "f", "ch": 1, "points": pts, "slope": 1.0, "scale": 2.0, "offset": 0.0}
        data = {p[0]: self.rd(p[1] * 1.01 + 0.02, 2.0, 0.0) for p in pts}
        self.assertTrue(hm.evaluate(c, data)["pass"])
        data = {p[0]: self.rd(p[1] * 0.953, 2.0, 0.0) for p in pts}   # gain is no longer allowed without a measured transfer
        self.assertFalse(hm.evaluate(c, data)["pass"])
        data = {p[0]: self.rd(p[1] * 1.1, 2.0, 0.0) for p in pts}
        self.assertFalse(hm.evaluate(c, data)["pass"])
        data["n0"] = None
        self.assertIsNone(hm.evaluate(c, data)["pass"])

    def test_measured_transfer(self):
        refs = [self.rd(-4.796, 0.5, 5, spread=0.006), self.rd(4.734, 0.5, -5, spread=0.006)]
        tr = hm.transfer(*refs, zero=self.rd(-0.031, 0.05, 0))
        self.assertAlmostEqual(tr["g"], 0.953)
        self.assertAlmostEqual(tr["b"], -0.031)
        self.assertAlmostEqual(tr["u_minus"], 0.025)
        self.assertAlmostEqual(tr["u_plus"], 0.025)
        self.assertAlmostEqual(tr["spread_minus"], 0.006)
        self.assertAlmostEqual(tr["spread_plus"], 0.006)
        ctx = {"transfers": {"1": tr}}
        c = {"kind": "dc", "ch": 1, "expect": 1.0, "mode": "fixed", "scale": 0.05, "offset": -1.0}
        r = hm.evaluate(c, self.rd(0.922, 0.05, -1), ctx)
        self.assertTrue(r["pass"], r)
        self.assertAlmostEqual(r["expected"], 0.922)
        self.assertAlmostEqual(r["tol"], hm.tol_dc_abs(0.05, -1) + 0.009)
        for error in (-0.10, 0.10):
            self.assertFalse(hm.evaluate(c, self.rd(0.922 + error, 0.05, -1), ctx)["pass"])
        # The same gain and offset on pitch pass, but an extra 4 % slope error fails.
        c = {"kind": "fit", "ch": 1, "points": [[str(x), x, x] for x in range(-5, 6)],
             "slope": 1.0, "scale": 2.0, "offset": 0.0}
        for error, passes in ((1.0, True), (1.04, False)):
            data = {str(x): self.rd(0.953 * error * x - 0.031, 2, 0) for x in range(-5, 6)}
            r = hm.evaluate(c, data, ctx)
            self.assertEqual(r["pass"], passes, r)
            self.assertAlmostEqual(r["expected"], 0.953)
            self.assertAlmostEqual(r["tol"]["slope"], hm.TOL_LIN_SLOPE * 0.953 + 0.005)
        c = {"kind": "dc_rel", "ch": 1, "a": "a", "b": "b", "expect_a": 0.0,
             "expect_delta": 1 / 12, "scale": 0.05, "offset": 0.0}
        r = hm.evaluate(c, {"a": self.rd(-0.031, 0.05, 0),
                             "b": self.rd(-0.031 + 0.953 / 12, 0.05, 0)}, ctx)
        self.assertTrue(r["pass"], r)
        self.assertAlmostEqual(r["expected"], 0.953 / 12)
        self.assertAlmostEqual(r["tol"], hm.tol_dc_rel(0.953 / 12, 0.05) + 0.005 / 12)

    def test_transfer_rejects_bad_references(self):
        for g, b in ((0.90, 0), (1, 0.15)):
            with self.assertRaises(ValueError):
                hm.transfer(self.rd(-5 * g + b, 0.5, 5), self.rd(5 * g + b, 0.5, -5), zero=self.rd(b, 0.05, 0))
        for g, b in ((0.90, 0), (1, 0.15)):
            with self.assertRaises(ValueError):
                hm.transfer(self.rd(-5 * g + b, 0.5, 5), self.rd(5 * g + b, 0.5, -5), zero=self.rd(b, 0.05, 0), k=10)
        for g, b in ((0.92, 0), (1.08, 0), (1, 0.10), (1, -0.10)):
            self.assertAlmostEqual(hm.transfer(self.rd(-5 * g + b, 0.5, 5),
                                               self.rd(5 * g + b, 0.5, -5), zero=self.rd(b, 0.05, 0))["g"], g)
        for bad in (None, self.rd(None, 0.5, 5, "clipped"), self.rd(float("nan"), 0.5, 5),
                    self.rd(float("inf"), 0.5, 5), self.rd(9.9e37, 0.5, 5)):
            with self.assertRaises(ValueError):
                hm.transfer(bad, self.rd(5, 0.5, -5))
        with self.assertRaisesRegex(ValueError, "zero"):
            hm.transfer(self.rd(-5, 0.5, 5), self.rd(5, 0.5, -5), zero=self.rd(0.06, 0.05, 0))

    def test_each_channel_uses_its_own_transfer(self):
        ctx = {"transfers": {"1": {"g": 0.953, "b": -0.031, "u_b": 0, "u_g": 0},
                             "2": {"g": 1.02, "b": 0.02, "u_b": 0, "u_g": 0}}}
        for ch, expected in ((1, 0.922), (2, 1.04)):
            c = {"kind": "dc", "ch": ch, "expect": 1.0, "mode": "fixed", "scale": 0.05, "offset": -1}
            r = hm.evaluate(c, self.rd(expected, 0.05, -1), ctx)
            self.assertTrue(r["pass"], r)
            self.assertAlmostEqual(r["expected"], expected)
        c = {"kind": "fit", "ch": 1, "points": [["missing", 0, 0]], "slope": 1, "scale": 2, "offset": 0}
        self.assertAlmostEqual(hm.evaluate(c, {}, ctx)["expected"], 0.953)

    def test_transfer_uncertainty_extrapolation_and_scale(self):
        tr = hm.transfer(self.rd(-5, 0.5, 5), self.rd(5, 0.5, -5), zero=self.rd(0, 0.05, 0), k=2)
        for e in (0, -5, 5, -10, 10):
            want = 0.004 + abs(e) * 0.0044
            self.assertAlmostEqual(hm.transfer_uncertainty(e, tr), want)
            self.assertAlmostEqual(hm.transfer_uncertainty(e, tr, k=2), 2 * want)
        self.assertAlmostEqual(hm.tol_dc_abs_level(10, 1, -10, 2, tr), hm.tol_dc_abs(1, -10, 2) + 2 * 0.048)

    def test_asymmetric_reference_uncertainties_and_gain_scaling(self):
        tr = hm.transfer(self.rd(-5, 0.5, 5, spread=0.006), self.rd(5, 0.5, -5, spread=0.010), zero=self.rd(0, 0.05, 0))
        self.assertAlmostEqual(hm.transfer_uncertainty(1, tr), 0.004 + 0.0052)
        ctx = {"transfers": {"1": tr}, "tol_scale": 2}
        c = {"kind": "dc_rel", "ch": 1, "a": "a", "b": "b", "expect_a": 0,
             "expect_delta": -2, "scale": 0.5, "offset": 0}
        r = hm.evaluate(c, {"a": self.rd(0, 0.5, 0), "b": self.rd(-2, 0.5, 0)}, ctx)
        self.assertAlmostEqual(r["tol"], hm.tol_dc_rel(-2, 0.5, 2) + 2 * 0.0052 * 2)
        c = {"kind": "fit", "ch": 1, "points": [[str(x), x, -2 * x] for x in (-1, 0, 1)],
             "slope": -2, "scale": 2, "offset": 0}
        r = hm.evaluate(c, {str(x): self.rd(-2 * x, 2, 0) for x in (-1, 0, 1)}, ctx)
        self.assertAlmostEqual(r["tol"]["slope"], hm.TOL_LIN_SLOPE * 2 * 2 + 2 * 0.0052 * 2)

    def test_zero_residual_uses_repeatability_budget(self):
        minus, plus = self.rd(-5, 0.5, 5, spread=0.006), self.rd(5, 0.5, -5, spread=0.006)
        hm.transfer(minus, plus, zero=self.rd(0.02, 0.05, 0))
        with self.assertRaisesRegex(ValueError, "zero"):
            hm.transfer(minus, plus, zero=self.rd(0.06, 0.05, 0))
        with self.assertRaisesRegex(ValueError, "linearity"):
            hm.transfer(minus, plus, zero=self.rd(0.08, 0.05, 0), k=2)

    def test_swing_uses_transformed_level(self):
        tr = {"g": 0.953, "b": -0.031, "u_b": 0, "u_g": 0}
        c = {"kind": "dc", "ch": 1, "expect": 7.8, "mode": "centred", "scale": 1, "offset": -7.8}
        # 7.8 V maps inside the guaranteed swing. It must still be checked as an absolute level.
        r = hm.evaluate(c, self.rd(7.95, 1, -7.8), {"transfers": {"1": tr}})
        self.assertFalse(r["pass"], r)
        c["expect"] = 10
        r = hm.evaluate(c, self.rd(8.33, 1, -7.8), {"transfers": {"1": tr}})
        self.assertTrue(r["pass"], r)

    def test_window_uses_transformed_level(self):
        tr = {"g": 0.953, "b": -0.031, "u_b": 0.0, "u_g": 0.0}
        c = {"kind": "dc", "ch": 1, "expect": 5.0, "mode": "fixed", "scale": 0.05, "offset": -5.0}
        r = hm.evaluate(c, self.rd(None, 0.05, -5, "clipped high"), {"transfers": {"1": tr}})
        self.assertIsNone(r["pass"], r)  # The predicted 4.734 V is already outside this window.

    def test_summary(self):
        c = {"kind": "summary", "id": "summary", "ch": 1}
        done = {"delta": {"late": 0, "lateAnchors": 0, "dropped": 0, "pushFailures": 0, "overflow": 0, "overloads": 0}, "skips": 0}
        self.assertTrue(hm.evaluate(c, {"exit": 0, "done": done}, {"render_order": "after-host"})["pass"])
        late = {"delta": dict(done["delta"], late=3), "skips": 0}
        self.assertFalse(hm.evaluate(c, {"exit": 0, "done": late}, {"render_order": "after-host"})["pass"])
        self.assertTrue(hm.evaluate(c, {"exit": 0, "done": late}, {"render_order": "before-host"})["pass"])
        self.assertFalse(hm.evaluate(c, {"exit": 1, "done": done}, {"render_order": "after-host"})["pass"])


if __name__ == "__main__":
    unittest.main()
