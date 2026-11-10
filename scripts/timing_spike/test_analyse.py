"""Tests for analyse.py (cd scripts/timing_spike && python3 -m pytest -q, or python3 -m unittest). No device, no scope."""

import contextlib
import io
import math
import os
import random
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # run as a file too

import analyse as an

TPS = 24e6
RATE = 48000.0
MS = 1e-3
US = 1e-6


def synth_log(buf_a=256, buf_b=64, jack_a=(48, 48), jack_b=(96, 48), seconds=3.0, period_ms=250.0, jitter_us=0.0, scalar=1.0,
              seed=1):
    """A timing_spike log made the way the IOProc makes it (spike_math.h's convention): per device, cycles of `buf` frames
    on a host clock of 24 MHz; a pulse of 48 frames at every T_k = T0 + k*period, started in the buffer that holds its
    frame, written across the next one when it straddles."""
    rnd = random.Random(seed)
    h0 = 1_000_000_000
    t0 = h0 + int(TPS)
    period = int(round(period_ms * MS * TPS))
    pulse = 48
    lines = ["# fact,A,name,Device A", "# fact,B,name,Device B"]
    for dev, buf, (lat, slat) in (("A", buf_a, jack_a), ("B", buf_b, jack_b)):
        for key, v in (("rate", RATE), ("buffer", buf), ("safety_offset", 32), ("latency", lat), ("stream_latency", slat)):
            lines.append("# fact,%s,%s,%s" % (dev, key, v))
    for key, v in (("ticks_per_second", TPS), ("t0_host", t0), ("period_ticks", period), ("period_ms", period_ms),
                   ("pulse_frames", pulse), ("rate", RATE), ("seconds", seconds)):
        lines.append("# run,%s,%s" % (key, v))
    lines.append("device,cycle,valid,sample_time,host_time,rate_scalar,scalar_valid,frames,started_k,started_frame,active_k,written,late")
    for dev, buf in (("A", buf_a), ("B", buf_b)):
        next_k, active = 0, None
        ncycles = int((seconds + 2.0) * RATE / buf)
        for i in range(ncycles):
            s = i * buf
            noise = int(round(rnd.uniform(-jitter_us, jitter_us) * US * TPS))
            host = h0 + int(round(s / RATE * TPS * scalar)) + noise
            started_k, started_frame, late = -1, 0, 0
            while True:
                tk = t0 + next_k * period
                f = an.round_half_away(an.frame_at_host(s, host, scalar, RATE, TPS, tk))
                if f >= s + buf or next_k > seconds * 1000.0 / period_ms + 2:
                    break
                if f < s:
                    late += 1
                    next_k += 1
                    continue
                active = [next_k, f, f + pulse]
                started_k, started_frame = next_k, f
                next_k += 1
            written, active_k = 0, -1
            if active:
                lo, hi = max(s, active[1]), min(s + buf, active[2])
                if hi > lo:
                    written, active_k = hi - lo, active[0]
                if active[2] <= s + buf:
                    active = None
            lines.append("%s,%d,1,%.6f,%d,%.9f,1,%d,%d,%d,%d,%d,%d" % (dev, i, s, host, scalar, buf, started_k, started_frame,
                                                                       active_k, written, late))
    return "\n".join(lines) + "\n"


def edges_for(d_values, spacing=0.25):
    """Pairs (edge_a, edge_b) for one pulse per spacing seconds, d = b - a."""
    return [(1.0 + k * spacing, 1.0 + k * spacing + d) for k, d in enumerate(d_values)]


def stats_for(d_values, log_text=None, **log_kw):
    log = an.parse_log(log_text or synth_log(**log_kw))
    return an.run_stats(log, edges_for(d_values))


def noisy(mean, n=200, amp=10 * US, seed=2):
    rnd = random.Random(seed)
    return [mean + rnd.uniform(-amp, amp) for _ in range(n)]


class SharedVector(unittest.TestCase):
    """The same vector as test_spike_math.cpp: 1000 + 12000 frames, then 0.01 % fewer ahead."""

    HOST = 1000000005
    T = HOST + 250000000

    def test_shared_vector(self):
        self.assertAlmostEqual(an.frame_at_host(1000.0, self.HOST, 1.0, 48000.0, 1e9, self.T), 13000.0, places=9)
        self.assertAlmostEqual(an.frame_at_host(1000.0, self.T, 1.0, 48000.0, 1e9, self.HOST), -11000.0, places=9)
        ahead1 = an.frame_at_host(1000.0, self.HOST, 1.0, 48000.0, 1e9, self.T) - 1000.0
        ahead2 = an.frame_at_host(1000.0, self.HOST, 1.0001, 48000.0, 1e9, self.T) - 1000.0
        self.assertAlmostEqual(ahead2, ahead1 / 1.0001, places=9)
        self.assertAlmostEqual(ahead2, 11998.80011998800, places=6)
        self.assertAlmostEqual(an.frame_at_host(1000.0, self.HOST, 1.0001, 48000.0, 1e9, self.T), 12998.80011998800, places=6)
        self.assertAlmostEqual(an.frame_at_host(0.0, 7, 1.0, 44100.0, 24e6, 7 + 24000000), 44100.0, places=9)

    def test_effective_scalar(self):
        self.assertEqual(an.effective_scalar(True, 0.0), 1.0)
        self.assertEqual(an.effective_scalar(True, float("nan")), 1.0)
        self.assertEqual(an.effective_scalar(True, float("inf")), 1.0)
        self.assertEqual(an.effective_scalar(True, -1.0), 1.0)
        self.assertEqual(an.effective_scalar(False, 1.0001), 1.0)
        self.assertEqual(an.effective_scalar(True, 1.0001), 1.0001)

    def test_rounding_is_llround(self):
        self.assertEqual(an.round_half_away(2.5), 3)
        self.assertEqual(an.round_half_away(-2.5), -3)
        self.assertEqual(an.round_half_away(2.4999), 2)


class Decision(unittest.TestCase):
    def test_constant_offset_keeps_and_diagnostic_met(self):
        s = stats_for(noisy(1.20 * MS))      # L is 1.0 ms: mean(d) - L = 0.2 ms
        self.assertAlmostEqual(s["L"], 1.0 * MS, places=9)
        self.assertAlmostEqual(s["mean"], 1.20 * MS, delta=2 * US)
        decision, diag, keep = an.decide([s])
        self.assertTrue(keep)
        self.assertTrue(decision.startswith("DECISION: KEEP"), decision)
        self.assertTrue(diag.startswith("DIAGNOSTIC: met"), diag)

    def test_wander_in_one_run_falls_back(self):
        d = [1.20 * MS - 0.35 * MS + 0.7 * MS * k / 199.0 for k in range(200)]      # a 0.7 ms ramp
        s = stats_for(d)
        self.assertAlmostEqual(s["p2p"], 0.7 * MS, delta=20 * US)     # the first second (4 pulses) is left out
        good = stats_for(noisy(1.20 * MS))
        decision, _, keep = an.decide([good, s, good])
        self.assertFalse(keep)
        self.assertTrue(decision.startswith("DECISION: FALL BACK"), decision)
        self.assertIn("peak-to-peak", decision)

    def test_wander_only_in_the_first_second_is_ignored(self):
        d = noisy(1.20 * MS)
        d[0] += 0.9 * MS            # pulse 0 is at 1.0 s: inside the first second of the edges
        d[1] -= 0.9 * MS
        s = stats_for(d)
        self.assertLess(s["p2p"], 30 * US)

    def test_spread_across_runs_falls_back(self):
        runs = [stats_for(noisy(m * MS, seed=i)) for i, m in enumerate((1.0, 1.2, 1.4, 1.6))]   # mean(d) - L: 0, .2, .4, .6 ms
        for s in runs:
            self.assertLess(s["p2p"], 30 * US)
        decision, _, keep = an.decide(runs)
        self.assertFalse(keep)
        self.assertTrue(decision.startswith("DECISION: FALL BACK"), decision)
        self.assertIn("spread", decision)
        self.assertIn("0.600", decision)

    def test_spread_within_half_a_millisecond_keeps(self):
        runs = [stats_for(noisy(m * MS, seed=i)) for i, m in enumerate((1.0, 1.2, 1.4, 1.45))]
        self.assertTrue(an.decide(runs)[2])

    def test_30us_rms_keeps_but_diagnostic_missed(self):
        d = [1.20 * MS + (30 * US if k % 2 else -30 * US) for k in range(200)]
        s = stats_for(d)
        self.assertAlmostEqual(s["rms"], 30 * US, delta=0.1 * US)
        decision, diag, keep = an.decide([s])
        self.assertTrue(keep)
        self.assertTrue(decision.startswith("DECISION: KEEP"), decision)
        self.assertTrue(diag.startswith("DIAGNOSTIC: missed"), diag)

    def test_diagnostic_needs_both_rms_and_p2p(self):
        d = noisy(1.2 * MS, amp=40 * US)                      # RMS about 23 us, p2p about 80 us
        s = stats_for(d)
        self.assertLessEqual(s["rms"], 25 * US)
        self.assertGreater(s["p2p"], 50 * US)
        self.assertTrue(an.decide([s])[1].startswith("DIAGNOSTIC: missed"))

    def test_too_few_pulses_is_an_error(self):
        with self.assertRaises(an.AnalyseError):
            stats_for(noisy(1.2 * MS, n=5))


class LogChecks(unittest.TestCase):
    def test_pulse_frames_match_the_twin_and_straddle_correctly(self):
        for scalar in (1.0, 1.0001):
            log = an.parse_log(synth_log(buf_a=256, buf_b=64, scalar=scalar))
            chk = an.check_log(log)
            for dev in ("A", "B"):
                self.assertEqual(chk[dev]["mismatches"], 0, (dev, scalar))
                self.assertEqual(chk[dev]["short"], 0, (dev, scalar))
                self.assertEqual(chk[dev]["late"], 0)
                self.assertGreaterEqual(chk[dev]["pulses"], 12)
        rows = log.rows["B"]      # 64-frame buffers, 48-frame pulses: some pulses must straddle two cycles
        straddled = [r for r in rows if r["started_k"] >= 0 and r["written"] < 48]
        self.assertTrue(straddled)
        for r in straddled:
            nxt = rows[r["cycle"] + 1]
            self.assertEqual(nxt["active_k"], r["started_k"])
            self.assertEqual(r["written"] + nxt["written"], 48)

    def test_a_wrong_pulse_frame_is_reported(self):
        text = synth_log()
        out, done = [], False
        for line in text.splitlines():
            cells = line.split(",")
            if not done and cells[0] == "B" and len(cells) > 8 and cells[8] == "3":
                cells[9] = str(int(cells[9]) + 1)
                done = True
            out.append(",".join(cells))
        chk = an.check_log(an.parse_log("\n".join(out) + "\n"))
        self.assertEqual(chk["B"]["mismatches"], 1)
        self.assertEqual(chk["A"]["mismatches"], 0)

    def test_a_pulse_cut_short_is_reported(self):
        text = synth_log(buf_b=64)
        out, done = [], False
        for line in text.splitlines():
            cells = line.split(",")
            if not done and cells[0] == "B" and len(cells) > 11 and cells[8] == "2":
                cells[11] = str(int(cells[11]) - 1)
                done = True
            out.append(",".join(cells))
        chk = an.check_log(an.parse_log("\n".join(out) + "\n"))
        self.assertEqual(chk["B"]["short"], 1)

    def test_timestamp_jitter(self):
        quiet = an.run_stats(an.parse_log(synth_log(jitter_us=0.0)), edges_for(noisy(1.2 * MS)))
        for dev in ("A", "B"):
            self.assertLess(quiet["jitter"][dev]["rms"], 0.05 * US)       # a 24 MHz tick is 0.042 us
        loud = an.run_stats(an.parse_log(synth_log(jitter_us=3.0, seed=7)), edges_for(noisy(1.2 * MS)))
        for dev in ("A", "B"):
            j = loud["jitter"][dev]
            self.assertAlmostEqual(j["rms"], 3.0 * US / math.sqrt(3), delta=0.4 * US)      # uniform +-3 us
            self.assertLess(j["p2p"], 6.2 * US)
            self.assertGreater(j["p2p"], 5.0 * US)

    def test_jack_latency_difference(self):
        log = an.parse_log(synth_log(jack_a=(48, 48), jack_b=(96, 48)))
        self.assertAlmostEqual(an.jack_latency_diff(log), (144 - 96) / RATE, places=12)


class Parsing(unittest.TestCase):
    def test_bad_log_is_an_error(self):
        with self.assertRaises(an.AnalyseError):
            an.parse_log("")
        with self.assertRaises(an.AnalyseError):
            an.parse_log("not,a,log\n")
        with self.assertRaises(an.AnalyseError):
            an.parse_log(synth_log().replace("\nA,3,", "\nA,3,x,", 1))

    def test_missing_fact_is_an_error(self):
        text = "\n".join(l for l in synth_log().splitlines() if "stream_latency" not in l) + "\n"
        with self.assertRaises(an.AnalyseError):
            an.jack_latency_diff(an.parse_log(text))

    def test_edges_csv(self):
        pairs = an.load_edges("# note\nedge_a_s,edge_b_s\n2.0,2.001\n1.0,1.0012\n\n")
        self.assertEqual(pairs, [(1.0, 1.0012), (2.0, 2.001)])
        with self.assertRaises(an.AnalyseError):
            an.load_edges("1.0\n")
        with self.assertRaises(an.AnalyseError):
            an.load_edges("1.0,nan\n")


class FakeScope:
    """Just enough of hil_scope.Scope: every capture has A's rising edge at 0 and B's d later."""

    def __init__(self, ds, break_first=False):
        self.ds = list(ds)
        self.cur = None
        self.armed = 0
        self.break_first = break_first
        self.channels = []

    def channel(self, ch, scale, offset):
        self.channels.append((ch, scale, offset))

    def arm(self, timebase, position, source, slope, level, **_):
        assert (source, slope) == ("CHAN1", "POS")
        self.armed += 1
        if self.break_first and self.armed == 1:
            return {"state": "invalid", "why": "did not arm"}
        self.cur = self.ds.pop(0)
        return {"state": "armed", "why": None}

    def wait_stop(self, timeout):
        return True

    def waveform(self, ch, timebase=None, **_):
        n = 1200
        dt = 12 * timebase / n
        times = [-6e-3 + i * dt for i in range(n)]
        edge = 0.0 if ch == 1 else self.cur
        amp = 4.0 if ch == 1 else 2.0
        volts = [amp if t >= edge else 0.0 for t in times]
        return {"times_s": times, "voltages_v": volts, "invalid": None}


class Capture(unittest.TestCase):
    def test_capture_writes_edge_pairs(self):
        ds = [1.2 * MS + 0.01 * MS * k for k in range(5)]
        scope, out, clock = FakeScope(ds), io.StringIO(), iter(x * 0.25 for x in range(1000))
        kept, skipped = an.capture(scope, 5, out, clock=lambda: next(clock), log=lambda m: None)
        self.assertEqual((kept, skipped), (5, 0))
        self.assertEqual(scope.channels, [(1, 2.0, 0.0), (2, 2.0, 0.0)])
        pairs = an.load_edges(out.getvalue())
        self.assertEqual(len(pairs), 5)
        dt = 12 * 2e-3 / 1200
        for (a, b), d in zip(pairs, ds):
            self.assertAlmostEqual(b - a, d, delta=dt)      # the edge is found to within a point
        self.assertGreater(pairs[-1][0] - pairs[0][0], 1.0)

    def test_a_failed_arm_is_skipped(self):
        scope, out, clock = FakeScope([1.2 * MS] * 3, break_first=True), io.StringIO(), iter(x * 0.25 for x in range(1000))
        kept, skipped = an.capture(scope, 3, out, clock=lambda: next(clock), log=lambda m: None)
        self.assertEqual((kept, skipped), (3, 1))

    def test_first_rising_needs_a_swing(self):
        wf = {"times_s": [i * 1e-5 for i in range(100)], "voltages_v": [0.01 * (i % 2) for i in range(100)]}
        self.assertIsNone(an.first_rising(wf))


class Report(unittest.TestCase):
    def test_report_over_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            paths = []
            for i, mean in enumerate((1.2 * MS, 1.25 * MS)):
                p = os.path.join(tmp, "run%d.log" % i)
                with open(p, "w") as f:
                    f.write(synth_log(seed=i))
                with open(an.edges_path(p), "w") as f:
                    f.write("edge_a_s,edge_b_s\n" + "".join("%.9f,%.9f\n" % ab for ab in edges_for(noisy(mean, seed=i))))
                paths.append(p)
            out = io.StringIO()
            self.assertTrue(an.report(paths, out))
            text = out.getvalue()
            self.assertIn("DECISION: KEEP", text)
            self.assertIn("DIAGNOSTIC: met", text)
            self.assertIn("run0.log", text)
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(an.main(["report"] + paths), 0)
            os.remove(an.edges_path(paths[1]))
            with self.assertRaises(an.AnalyseError):
                an.report(paths, io.StringIO())
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(an.main(["report"] + paths), 2)


if __name__ == "__main__":
    unittest.main()
