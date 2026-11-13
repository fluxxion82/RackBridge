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
              seed=1, footer=True, drop_rows=(), dropped=0):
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
    for key, v in (("ticks_per_second", "%.17g" % TPS), ("t0_host", t0), ("period_ticks", period), ("period_ms", period_ms),
                   ("pulse_frames", pulse), ("rate", RATE), ("seconds", seconds)):
        lines.append("# run,%s,%s" % (key, v))
    lines.append("device,cycle,valid,sample_time,host_time,rate_scalar,scalar_valid,frames,started_k,started_frame,active_k,written,late")
    summary = []
    for dev, buf in (("A", buf_a), ("B", buf_b)):
        next_k, active = 0, None
        started_total = rows_total = 0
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
            started_total += started_k >= 0
            rows_total += 1
            if (dev, i) in drop_rows:
                continue
            lines.append("%s,%d,1,%.17g,%d,%.17g,1,%d,%d,%d,%d,%d,%d" % (dev, i, s, host, scalar, buf, started_k, started_frame,
                                                                          active_k, written, late))
        summary += ["# summary,%s,%s,%d" % (dev, k, v) for k, v in (
            ("cycles", rows_total), ("rows", rows_total - sum(1 for d_, _ in drop_rows if d_ == dev)), ("dropped", dropped),
            ("invalid_cycles", 0), ("pulses_started", started_total), ("pulses_late", 0), ("pulses_straddled", 0))]
    if footer:
        lines += summary + ["# summary,complete,1"]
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
        decision, diag, verdict = an.decide([s])
        keep = verdict == "KEEP"
        self.assertTrue(keep)
        self.assertTrue(decision.startswith("DECISION: KEEP"), decision)
        self.assertTrue(diag.startswith("DIAGNOSTIC: met"), diag)

    def test_wander_in_one_run_falls_back(self):
        d = [1.20 * MS - 0.35 * MS + 0.7 * MS * k / 199.0 for k in range(200)]      # a 0.7 ms ramp
        s = stats_for(d)
        self.assertAlmostEqual(s["p2p"], 0.7 * MS, delta=20 * US)     # the first second (4 pulses) is left out
        good = stats_for(noisy(1.20 * MS))
        decision, _, verdict = an.decide([good, s, good])
        keep = verdict == "KEEP"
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
        decision, _, verdict = an.decide(runs)
        keep = verdict == "KEEP"
        self.assertFalse(keep)
        self.assertTrue(decision.startswith("DECISION: FALL BACK"), decision)
        self.assertIn("spread", decision)
        self.assertIn("0.600", decision)

    def test_spread_within_half_a_millisecond_keeps(self):
        runs = [stats_for(noisy(m * MS, seed=i)) for i, m in enumerate((1.0, 1.2, 1.4, 1.45))]
        self.assertEqual(an.decide(runs)[2], "KEEP")

    def test_30us_rms_keeps_but_diagnostic_missed(self):
        d = [1.20 * MS + (30 * US if k % 2 else -30 * US) for k in range(200)]
        s = stats_for(d)
        self.assertAlmostEqual(s["rms"], 30 * US, delta=0.1 * US)
        decision, diag, verdict = an.decide([s])
        keep = verdict == "KEEP"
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


class LogAudit(unittest.TestCase):
    def problems(self, text):
        return an.audit_log(an.parse_log(text))

    def test_a_clean_log_has_no_problems(self):
        self.assertEqual(self.problems(synth_log()), [])
        self.assertEqual(self.problems(synth_log(scalar=1.0001)), [])

    def test_a_corrupted_pulse_frame_makes_the_run_inconclusive(self):
        out, done = [], False
        for line in synth_log().splitlines():
            cells = line.split(",")
            if not done and cells[0] == "B" and len(cells) > 8 and cells[8] == "3":
                cells[9] = str(int(cells[9]) + 1)
                done = True
            out.append(",".join(cells))
        text = "\n".join(out) + "\n"
        self.assertTrue(any("disagree with frame_at_host" in p for p in self.problems(text)))
        s = an.run_stats(an.parse_log(text), edges_for(noisy(1.2 * MS)))
        self.assertEqual(an.decide([s])[2], "INCONCLUSIVE")

    def test_a_log_with_no_cycle_rows_is_inconclusive(self):
        text = "\n".join(l for l in synth_log().splitlines() if l.startswith("#") or l.startswith("device,")) + "\n"
        p = self.problems(text)
        self.assertIn("no cycle rows for device A", p)
        self.assertIn("no cycle rows for device B", p)
        s = an.run_stats(an.parse_log(text), edges_for(noisy(1.2 * MS)))
        self.assertEqual(an.decide([s])[2], "INCONCLUSIVE")

    def test_one_device_without_rows_is_inconclusive(self):
        text = "\n".join(l for l in synth_log().splitlines() if not l.startswith("B,")) + "\n"
        self.assertIn("no cycle rows for device B", self.problems(text))

    def test_missing_cycle_rows_are_found(self):
        p = self.problems(synth_log(drop_rows=(("B", 100),)))
        self.assertTrue(any("missing or out of order" in x for x in p), p)
        self.assertTrue(any("the tool wrote" in x or "were logged" in x for x in p) or any("out of order" in x for x in p))

    def test_ring_drops_are_a_problem(self):
        self.assertTrue(any("ring records dropped" in x for x in self.problems(synth_log(dropped=3))))

    def test_a_log_without_the_footer_is_a_problem(self):
        p = self.problems(synth_log(footer=False))
        self.assertTrue(any("completion summary" in x for x in p), p)

    def test_invalid_and_late_are_problems(self):
        text = synth_log().replace("# summary,A,invalid_cycles,0", "# summary,A,invalid_cycles,2").replace("# summary,B,pulses_late,0", "# summary,B,pulses_late,1")
        p = self.problems(text)
        self.assertIn("A: invalid cycles", p)
        self.assertIn("B: late pulses", p)

    def test_a_late_row_is_a_problem(self):
        out, done = [], False
        for line in synth_log().splitlines():
            cells = line.split(",")
            if not done and cells[0] == "A" and len(cells) > 12 and cells[0] == "A" and cells[1] == "40":
                cells[12] = "1"
                done = True
            out.append(",".join(cells))
        self.assertIn("A: late pulses", self.problems("\n".join(out) + "\n"))

    def test_report_prints_inconclusive_and_exits_3(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, "run.log")
            with open(p, "w") as f:
                f.write(synth_log(dropped=1))
            with open(an.edges_path(p), "w") as f:
                f.write(edges_text_for(noisy(1.2 * MS)))
            out = io.StringIO()
            self.assertEqual(an.report([p], out), "INCONCLUSIVE")
            self.assertIn("DECISION: INCONCLUSIVE", out.getvalue())
            self.assertIn("PROBLEM", out.getvalue())
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(an.main(["report", p]), 3)


class Precision(unittest.TestCase):
    def test_scalar_round_trips_through_the_log(self):
        # 48 kHz, 24 MHz ticks, a 24,250-tick displacement: scalar 1.0000000001 gives frame 48, the scalar rounded to nine
        # decimals (1.0) gives 49 (Codex review item 6): the log keeps 17 significant digits.
        scalar = 1.0000000001
        self.assertEqual(an.round_half_away(an.frame_at_host(0.0, 0, scalar, 48000.0, 24e6, 24250)), 48)
        self.assertEqual(an.round_half_away(an.frame_at_host(0.0, 0, float("%.9f" % scalar), 48000.0, 24e6, 24250)), 49)
        text = synth_log()
        row = [l for l in text.splitlines() if l.startswith("A,10,")][0]
        text = text.replace(row, row.split(",")[0] + ",10,1," + row.split(",")[3] + "," + row.split(",")[4] + ",%.17g," % scalar + ",".join(row.split(",")[6:]))
        parsed = an.parse_log(text)
        self.assertEqual(parsed.rows["A"][10]["scalar"], scalar)
        self.assertEqual(float("%.17g" % 4611686018427387.25), 4611686018427387.25)

    def test_host_times_are_integers(self):
        text = synth_log().replace("# run,t0_host,1024000000", "# run,t0_host,9007199254740993")
        log = an.parse_log(text)
        self.assertEqual(an.run_int(log, "t0_host"), 9007199254740993)     # 2**53 + 1: lost through a float
        text = synth_log()
        row = [l for l in text.splitlines() if l.startswith("B,5,")][0]
        big = row.split(",")
        big[4] = "9007199254740993"
        log = an.parse_log(text.replace(row, ",".join(big)))
        self.assertEqual(log.rows["B"][5]["host_time"], 9007199254740993)
        with self.assertRaises(an.AnalyseError):
            an.run_int(an.parse_log(text.replace("# run,t0_host,1024000000", "# run,t0_host,1.024e9")), "t0_host")


class ShortPulses(unittest.TestCase):
    def shorten(self, text, dev, k):
        out, done = [], False
        for line in text.splitlines():
            c = line.split(",")
            if not done and c[0] == dev and len(c) > 11 and c[10] == str(k) and int(c[11]) > 0:
                c[11] = str(int(c[11]) - 1)
                done = True
            out.append(",".join(c))
        self.assertTrue(done)
        return "\n".join(out) + "\n"

    def test_the_last_pulse_is_checked_when_its_end_is_inside_the_log(self):
        text = synth_log()
        log = an.parse_log(text)
        last_k = max(r["started_k"] for r in log.rows["B"])
        end = log.rows["B"][-1]["sample_time"] + log.rows["B"][-1]["frames"]
        start = [r["started_frame"] for r in log.rows["B"] if r["started_k"] == last_k][0]
        self.assertLess(start + 48, end)                      # finished, many cycles before the end of the log
        self.assertEqual(an.check_log(an.parse_log(self.shorten(text, "B", last_k)))["B"]["short"], 1)

    def test_a_pulse_cut_by_the_end_of_the_log_is_exempt(self):
        text = synth_log()
        lines = text.splitlines()
        # Cut B's rows just after its last pulse started, mid-pulse: the pulse is genuinely unfinished.
        straddling = [i for i, l in enumerate(lines) if l.startswith("B,") and l.split(",")[8] != "-1" and int(l.split(",")[11]) < 48]
        self.assertTrue(straddling)      # 64-frame buffers: some pulses straddle two cycles
        cut = straddling[-1]
        kept = [l for i, l in enumerate(lines) if not (l.startswith("B,") and i > cut)]
        log = an.parse_log("\n".join(kept) + "\n")
        self.assertLess(log.rows["B"][-1]["written"], 48)
        self.assertEqual(an.check_log(log)["B"]["short"], 0)

    def test_a_pulse_with_frames_but_no_start_is_a_problem(self):
        text = synth_log()
        out, done = [], False
        for line in text.splitlines():
            c = line.split(",")
            if not done and c[0] == "A" and len(c) > 9 and c[8] == "2":
                c[8] = "-1"
                done = True
            out.append(",".join(c))
        log = an.parse_log("\n".join(out) + "\n")
        self.assertTrue(any("pulse starts logged" in x for x in an.audit_log(log)))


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
    """Just enough of hil_scope.Scope. Each arm() takes the next entry of `plan`: a float is B's delay after A's rising edge
    (A's edge is at 0), None a capture without B's edge, "nopulse" an armed capture whose trigger never comes (wait_stop is
    False), "error" a waveform read that raises, "captured" an acquisition that triggered while arming (its delay is the
    next entry's). Once the plan is empty every arm sees no pulse (a device that stopped)."""

    def __init__(self, plan, arm_fail_first=False, baseline_patch=None, amp_b=2.0, readback=None):
        self.plan = list(plan)
        self.cur = None
        self.armed = 0
        self.arm_fail_first = arm_fail_first
        self.channels = []
        self.baselined = []
        self.baseline_patch = baseline_patch or {}
        self.amp_b = amp_b
        self.readback = readback or {}
        self.free_running = []
        self.wait_timeouts = []
        self.wait_calls = 0

    def baseline(self, channels):
        self.baselined.append(list(channels))
        got = an.hil_scope.expected_baseline(channels)
        for group, patch in self.baseline_patch.items():
            got[group].update(patch)
        return got

    def channel(self, ch, scale, offset):
        self.channels.append((ch, scale, offset))
        return self.readback.get(ch, (scale, offset))

    def arm(self, timebase, position, source, slope, level, free_running=False, **_):
        assert (source, slope) == ("CHAN1", "POS")
        self.free_running.append(free_running)
        self.armed += 1
        self.state = "armed"
        if self.arm_fail_first and self.armed == 1:
            return {"state": "invalid", "why": "did not arm"}
        entry = self.plan.pop(0) if self.plan else "nopulse"
        if entry == "captured":
            entry = self.plan.pop(0)
            self.state = "captured"
        self.cur = entry
        return {"state": self.state, "why": None}

    def wait_stop(self, timeout):
        self.wait_calls += 1
        self.wait_timeouts.append(timeout)
        return self.cur != "nopulse"

    def waveform(self, ch, timebase=None, **_):
        if self.cur == "error":
            raise RuntimeError("malformed reply twice")
        n = 1200
        dt = 12 * timebase / n
        times = [-6e-3 + i * dt for i in range(n)]
        if ch == 1:
            volts = [4.0 if t >= 0.0 else 0.0 for t in times]
        elif self.cur is None:
            volts = [0.0] * n
        else:
            volts = [self.amp_b if t >= self.cur else 0.0 for t in times]
        return {"times_s": times, "voltages_v": volts, "invalid": None}


def run_capture(scope, pulses, **kw):
    out = io.StringIO()
    clock = iter(x * 0.25 for x in range(100000))
    kw.setdefault("log", lambda m: None)
    counts = an.capture(scope, pulses, out, clock=lambda: next(clock), **kw)
    return counts, out.getvalue()


def edges_text_for(d_values, status="complete", extra=""):
    return ("edge_a_s,edge_b_s\n" + "".join("%.9f,%.9f\n" % ab for ab in edges_for(d_values)) + extra +
            ("# status,%s,kept=%d,bad=0,requested=%d\n" % (status, len(d_values), len(d_values)) if status else ""))


def verdict_for(edges_text, replay=False, **log_kw):
    pairs, info = an.parse_edges(edges_text)
    return an.decide([an.run_stats(an.parse_log(synth_log(**log_kw)), pairs, info, replay)])


class Capture(unittest.TestCase):
    def test_capture_writes_edge_pairs_and_a_complete_status(self):
        ds = [1.2 * MS + 0.01 * MS * k for k in range(5)]
        scope = FakeScope(ds)
        counts, text = run_capture(scope, 5)
        self.assertEqual(counts, {"kept": 5, "bad": 0})
        self.assertEqual(scope.channels, [(1, 2.0, 0.0), (2, 5.0, 0.0)])
        self.assertEqual(scope.baselined, [[1, 2]])
        self.assertEqual(set(scope.free_running), {True})
        pairs, info = an.parse_edges(text)
        self.assertEqual(info, {"bad": 0, "status": "complete", "kept": 5, "requested": 5})
        dt = 12 * 2e-3 / 1200
        for (a, b), d in zip(pairs, ds):
            self.assertAlmostEqual(b - a, d, delta=dt)      # the edge is found to within a point
        self.assertGreater(pairs[-1][0] - pairs[0][0], 1.0)

    def test_a_failed_arm_is_an_unusable_capture(self):
        counts, text = run_capture(FakeScope([1.2 * MS] * 30, arm_fail_first=True), 25)
        self.assertEqual(counts, {"kept": 25, "bad": 1})
        self.assertIn("# bad,arm_failed,did not arm", text)
        pairs, info = an.parse_edges(text)
        self.assertEqual(an.decide([an.run_stats(an.parse_log(synth_log()), pairs, info)])[2], "INCONCLUSIVE")

    def test_a_capture_without_an_edge_is_recorded_and_makes_the_run_inconclusive(self):
        plan = [1.2 * MS if k % 2 == 0 else None for k in range(60)]      # B's edge missing on every second capture
        counts, text = run_capture(FakeScope(plan), 25, max_bad=40)
        self.assertEqual(counts, {"kept": 25, "bad": 24})
        self.assertIn("# bad,missing_b,", text)
        decision, diag, verdict = verdict_for(text)
        self.assertEqual(verdict, "INCONCLUSIVE")
        self.assertIn("no checked edge pair", decision)

    def test_a_device_that_stops_pulsing_is_inconclusive(self):
        # Codex round 2, item 1: 25 good pairs, then no trigger (CH1 stopped): used to end KEEP.
        scope = FakeScope([1.2 * MS] * 25)
        counts, text = run_capture(scope, 200, period_ms=1000.0, max_bad=5)
        self.assertEqual(counts, {"kept": 25, "bad": 5})
        self.assertEqual(text.count("# bad,no_trigger,"), 5)
        self.assertIn("# status,incomplete,too_many_unusable_captures,kept=25,bad=5,requested=200", text)
        self.assertGreaterEqual(min(scope.wait_timeouts), 1.5)     # from the pulse period, not a fixed 5 s
        self.assertEqual(verdict_for(text)[2], "INCONCLUSIVE")

    def test_the_trigger_wait_follows_the_pulse_period(self):
        scope = FakeScope([1.2 * MS] * 3)
        run_capture(scope, 3, period_ms=250.0)
        self.assertAlmostEqual(scope.wait_timeouts[0], 1.5 * 0.25 + 12 * 2e-3 + 1.0)
        scope = FakeScope([1.2 * MS] * 3)
        run_capture(scope, 3, period_ms=4000.0)
        self.assertAlmostEqual(scope.wait_timeouts[0], 6.0 + 12 * 2e-3 + 1.0)

    def test_no_early_success_above_the_minimum(self):
        counts, text = run_capture(FakeScope([1.2 * MS] * 40), 100, max_bad=3)
        self.assertEqual(counts["kept"], 40)
        self.assertNotIn("# status,complete", text)

    def test_the_timeout_ends_the_capture_incomplete(self):
        counts, text = run_capture(FakeScope([1.2 * MS] * 500), 300, timeout_s=20.0)      # the fake clock moves 0.25 s per call
        self.assertLess(counts["kept"], 300)
        self.assertIn("# status,incomplete,timeout,", text)
        self.assertEqual(verdict_for(text)[2], "INCONCLUSIVE")

    def test_an_acquisition_that_triggered_while_arming_is_inspected(self):
        scope = FakeScope(["captured", 1.2 * MS, "captured", 1.25 * MS, 1.3 * MS])
        counts, text = run_capture(scope, 3)
        self.assertEqual(counts, {"kept": 3, "bad": 0})
        self.assertEqual(scope.wait_calls, 1)                  # only the plainly armed capture waited
        pairs, _ = an.parse_edges(text)
        self.assertAlmostEqual(pairs[1][1] - pairs[1][0], 1.25 * MS, delta=12 * 2e-3 / 1200)

    def test_a_scope_exception_is_recorded_and_the_run_is_inconclusive(self):
        # Codex round 2, item 3: 25 good pairs followed by a waveform exception: used to end KEEP.
        plan = [1.2 * MS] * 25 + ["error"] + [1.2 * MS] * 5
        counts, text = run_capture(FakeScope(plan), 25 + 5)
        self.assertEqual(counts, {"kept": 30, "bad": 1})
        self.assertIn("# bad,scope_error,RuntimeError: malformed reply twice", text)
        self.assertEqual(verdict_for(text)[2], "INCONCLUSIVE")

    def test_an_interrupted_capture_leaves_an_interrupted_status(self):
        class Interrupted(FakeScope):
            def wait_stop(self, timeout):
                raise KeyboardInterrupt
        out = io.StringIO()
        with self.assertRaises(KeyboardInterrupt):
            an.capture(Interrupted([1.2 * MS] * 5), 5, out, log=lambda m: None)
        self.assertIn("# status,interrupted,kept=0,bad=0,requested=5", out.getvalue())
        self.assertEqual(an.parse_edges(out.getvalue())[1]["status"], "interrupted")

    def test_an_edges_file_without_the_status_footer_is_inconclusive_unless_replayed(self):
        text = edges_text_for(noisy(1.2 * MS), status=None)
        decision, _, verdict = verdict_for(text)
        self.assertEqual(verdict, "INCONCLUSIVE")
        self.assertIn("no 'complete' status", decision)
        self.assertEqual(verdict_for(text, replay=True)[2], "KEEP")
        self.assertEqual(verdict_for(edges_text_for(noisy(1.2 * MS)))[2], "KEEP")
        self.assertEqual(verdict_for(edges_text_for(noisy(1.2 * MS), status="failed"))[2], "INCONCLUSIVE")
        self.assertEqual(verdict_for(edges_text_for(noisy(1.2 * MS), status="interrupted"))[2], "INCONCLUSIVE")

    def test_a_status_that_disagrees_with_the_pairs_is_inconclusive(self):
        text = edges_text_for(noisy(1.2 * MS)).replace("kept=200", "kept=250")
        self.assertEqual(verdict_for(text)[2], "INCONCLUSIVE")

    def test_the_baseline_is_applied_and_checked_before_any_capture(self):
        scope = FakeScope([1.2 * MS] * 5, baseline_patch={"CH2": {"invert": "1"}})
        out = io.StringIO()
        with self.assertRaises(an.AnalyseError) as cm:
            an.capture(scope, 5, out, log=lambda m: None)
        self.assertIn("CH2 invert 1 (want 0)", str(cm.exception))
        self.assertEqual((scope.armed, scope.channels, scope.baselined), (0, [], [[1, 2]]))
        self.assertIn("# status,failed,", out.getvalue())
        self.assertEqual(an.parse_edges(out.getvalue())[1]["status"], "failed")

    def test_scale_read_backs_are_verified_before_arming(self):
        for rb in ({2: (1.0, 0.0)}, {1: (2.0, 0.5)}, {2: (float("nan"), 0.0)}):
            scope = FakeScope([1.2 * MS] * 5, readback=rb)
            out = io.StringIO()
            with self.assertRaises(an.AnalyseError) as cm:
                an.capture(scope, 5, out, log=lambda m: None)
            self.assertIn("did not take", str(cm.exception))
            self.assertEqual(scope.armed, 0)
            self.assertIn("# status,failed,", out.getvalue())

    def test_clipping_uses_the_verified_scale(self):
        scope = FakeScope([1.2 * MS] * 5, amp_b=19.5, readback={2: (5.001, 0.0)})        # within tolerance: limit 19.0 V
        counts, text = run_capture(scope, 3, max_bad=2)
        self.assertEqual((counts["kept"], counts["bad"]), (0, 2))
        self.assertIn("# bad,clipped,", text)

    def test_default_scales_leave_headroom_for_the_es8(self):
        for amp in (8.4, 8.36):
            counts, _ = run_capture(FakeScope([1.2 * MS] * 3, amp_b=amp), 3)
            self.assertEqual(counts["kept"], 3)

    def test_first_rising_needs_a_swing(self):
        wf = {"times_s": [i * 1e-5 for i in range(100)], "voltages_v": [0.01 * (i % 2) for i in range(100)]}
        self.assertIsNone(an.first_rising(wf))

    def test_main_capture_returns_nonzero_unless_every_pulse_was_kept(self):
        class Factory:
            def __init__(self, plan):
                self.plan = plan

            def open(self):
                scope = FakeScope(self.plan)
                scope.close = lambda: None
                return scope

        real = an.hil_scope.Scope
        try:
            with tempfile.TemporaryDirectory() as tmp:
                for plan, want in (([1.2 * MS] * 20, 0), ([1.2 * MS] * 19, 1)):
                    an.hil_scope.Scope = lambda plan=plan: Factory(plan)
                    out = os.path.join(tmp, "e%d.csv" % want)
                    with contextlib.redirect_stdout(io.StringIO()):
                        self.assertEqual(an.main(["capture", "--pulses", "20", "--out", out, "--timeout", "200"]), want)
                    self.assertTrue(os.path.exists(out))
        finally:
            an.hil_scope.Scope = real


class Report(unittest.TestCase):
    def test_report_over_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            paths = []
            for i, mean in enumerate((1.2 * MS, 1.25 * MS)):
                p = os.path.join(tmp, "run%d.log" % i)
                with open(p, "w") as f:
                    f.write(synth_log(seed=i))
                with open(an.edges_path(p), "w") as f:
                    f.write(edges_text_for(noisy(mean, seed=i)))
                paths.append(p)
            out = io.StringIO()
            self.assertEqual(an.report(paths, out), "KEEP")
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


# ---- Task 9d: the timeline analysis ----

def nopulse_log(rate=48000.0, buf=256, seconds=900.0, n_late=25, late_cycles=32, d_out_us=2000.0, mode="none", d_now_us=80.0,
                q0_us=100.0, entry_jitter_us=0.0, clear_now_in_late=False, clear_now_dev=None, negative_cycle=None,
                clear_after_period=None, complete=True, dropped=0, gap_at=None, seed=5, entry_delay=None, break_at=None, drop_end=(),
                lag=1):
    """A `--no-pulses` log built directly as a Log: both devices at `rate` and `buf` for `seconds`; device A's output stamps
    run 2 ms late (d_out_us) in n_late anchor periods of `late_cycles` cycles; inNow ("now") sits q0_us before the IOProc's
    entry. mode: "none" (now and entry ignore the late periods), "together" (both follow by d_out_us), "now_only" (now alone
    moves, by d_now_us). lag: how many cycles after the output stamp now and entry shift late and step back (the real Clarett
    logs: 1; 0 shifts them in the same cycle as the output stamp)."""
    rnd = random.Random(seed)
    tps = 24e6
    n = int(rate / buf * seconds)
    tick = buf / rate * tps
    h0 = 1_000_000_000_000
    late_periods = [((j + 1) * (n // late_cycles) // (n_late + 1)) for j in range(n_late)]
    late_set = {}
    for p in late_periods:
        for c in range(p * late_cycles, p * late_cycles + late_cycles):
            late_set[c] = True
    log = an.Log()
    log.has_now = True
    for dev in ("A", "B"):
        for key, v in (("rate", rate), ("buffer", buf), ("latency", 21), ("stream_latency", 0)):
            log.facts[dev][key] = str(v)
    for key, v in (("ticks_per_second", tps), ("rate", rate), ("seconds", seconds), ("pulses", 0)):
        log.run[key] = str(v)
    us = tps * 1e-6
    for dev in ("A", "B"):
        rows = []
        for i in range(n):
            late = dev == "A" and i in late_set
            base = h0 + i * tick
            out = base + (d_out_us * us if late else 0.0) + rnd.uniform(-1.0, 1.0) * us
            now = base - 1500.0 * us + rnd.uniform(-1.0, 1.0) * us
            entry = now + q0_us * us + rnd.uniform(-entry_jitter_us, entry_jitter_us) * us
            now_late = dev == "A" and (i - lag) in late_set
            if now_late and mode == "together":
                now += d_out_us * us
                entry += d_out_us * us
            elif now_late and mode == "now_only":
                now += d_now_us * us
            if negative_cycle is not None and dev == "A" and i == negative_cycle:
                entry = now - 10.0 * us
            if entry_delay is not None and dev == "A" and i == entry_delay[0]:
                entry += entry_delay[1] * us
            now_valid = not ((clear_now_in_late and late) or clear_now_dev == dev or (clear_after_period is not None and dev == "A"
                                                                                        and i == clear_after_period))
            rows.append({"cycle": i + (1 if gap_at is not None and dev == "A" and i >= gap_at else 0), "valid": True,
                         "sample_time": float(i * buf + (48 * sum(1 for b in (break_at or ()) if i >= b))), "host_time": int(round(out)), "scalar": 1.0, "scalar_valid": True,
                         "frames": buf, "started_k": -1, "started_frame": 0, "active_k": -1, "written": 0, "late": 0,
                         "now_valid": now_valid, "now_host_time": int(round(now)) if now_valid else 0,
                         "entry_host_time": int(round(entry))})
        log.rows[dev] = rows
        log.end[dev] = {} if dev in drop_end else {"records": n, "dropped": dropped if dev == "A" else 0}
    log.end_complete = complete
    log.late_periods = late_periods
    log.late_cycles = late_cycles
    return log


def render_nopulse(log):
    """The `--no-pulses` log text for a Log (what timing_spike writes)."""
    lines = []
    for dev in ("A", "B"):
        for k, v in log.facts[dev].items():
            lines.append("# fact,%s,%s,%s" % (dev, k, v))
    for k, v in log.run.items():
        lines.append("# run,%s,%s" % (k, v))
    lines.append("device,cycle,valid,sample_time,host_time,rate_scalar,scalar_valid,frames,started_k,started_frame,active_k,written,late,"
                 "now_valid,now_host_time,entry_host_time")
    for dev in ("A", "B"):
        for r in log.rows[dev]:
            lines.append("%s,%d,%d,%.17g,%d,%.17g,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d" % (
                dev, r["cycle"], r["valid"], r["sample_time"], r["host_time"], r["scalar"], r["scalar_valid"], r["frames"],
                r["started_k"], r["started_frame"], r["active_k"], r["written"], r["late"], r["now_valid"], r["now_host_time"],
                r["entry_host_time"]))
    for dev in ("A", "B"):
        lines.append("# end,%s,records,%d,dropped,%d" % (dev, log.end[dev]["records"], log.end[dev]["dropped"]))
    lines.append("# end,complete,%d" % (1 if log.end_complete else 0))
    return "\n".join(lines) + "\n"


class Timeline(unittest.TestCase):
    cache = {}

    @classmethod
    def evaluate(cls, **kw):
        key = tuple(sorted(kw.items()))
        if key not in cls.cache:
            cls.cache[key] = an.timeline_log(nopulse_log(**kw))
        return cls.cache[key]

    def test_unshifted_late_periods_are_outcome_1(self):
        r = self.evaluate()
        self.assertEqual(r["outcome"], 1, r.get("reasons"))
        a = r["devices"]["A"]
        self.assertEqual(len(a["episodes"]), 25)
        self.assertEqual(sum(1 for e in a["episodes"] if e["qualified"]), 25)
        self.assertLess(a["T_now"], 10.0)                     # from outside cycles: near the noise, not absorbing the shift
        self.assertTrue(all(abs(e["shift"]) < 3.0 for e in a["episodes"]))
        self.assertEqual(a["q_negative"], 0)
        self.assertEqual(r["devices"]["B"]["episodes"], [])
        self.assertAlmostEqual(min(e["peak"] for e in a["episodes"]), 2000.0, delta=20.0)

    def test_now_and_entry_both_later_is_outcome_2(self):
        r = self.evaluate(mode="together")
        self.assertEqual(r["outcome"], 2, r.get("reasons"))
        a = r["devices"]["A"]
        self.assertTrue(all(e["shifted"] and e["followed"] for e in a["episodes"]))
        self.assertAlmostEqual(a["episodes"][0]["shift"], 2000.0, delta=10.0)

    def test_now_80us_later_with_entry_unchanged_is_outcome_3(self):
        # Below the clamp and now <= entry throughout (Codex's counterexample): only the followed test sees it.
        r = self.evaluate(mode="now_only")
        self.assertEqual(r["outcome"], 3, r.get("reasons"))
        a = r["devices"]["A"]
        self.assertEqual(a["q_negative"], 0)
        self.assertTrue(all(e["shifted"] and not e["followed"] for e in a["episodes"]))
        self.assertAlmostEqual(a["episodes"][0]["shift"], 80.0, delta=5.0)

    def test_a_negative_entry_minus_now_overrides_no_shift(self):
        r = self.evaluate(seconds=120.0, n_late=3, negative_cycle=3000)
        self.assertEqual(r["outcome"], 3, r.get("reasons"))
        self.assertEqual(r["devices"]["A"]["q_negative"], 1)
        self.assertTrue(all(not e["shifted"] for e in r["devices"]["A"]["episodes"]))

    def test_validity_missing_only_in_the_late_periods_is_no_evidence(self):
        r = self.evaluate(clear_now_in_late=True)
        self.assertEqual(r["reasons"], ["no late period with valid inNow"])        # 800 of 168750 cycles: 99.5 % valid overall

    def test_no_late_period_at_all_is_no_evidence_with_advice(self):
        r = self.evaluate(seconds=120.0, n_late=0)
        self.assertEqual(len(r["reasons"]), 1)
        self.assertIn("no late period with valid inNow", r["reasons"][0])
        self.assertIn("none in 120 s; run 900 s, or repeat", r["reasons"][0])

    def test_an_end_step_without_valid_inNow_is_not_measured(self):
        base = nopulse_log(seconds=120.0, n_late=3, mode="together")
        p = base.late_periods[1]
        last = p * base.late_cycles + base.late_cycles - 1
        r = an.timeline_log(nopulse_log(seconds=120.0, n_late=3, mode="together", clear_after_period=last + 1))
        a = r["devices"]["A"]
        self.assertEqual(r["outcome"], 2, r.get("reasons"))
        self.assertEqual(sum(1 for x in a["steps"] if x is None), 1)
        self.assertEqual(sum(1 for x in a["steps"] if x is not None), 2)
        self.assertTrue(all(e["qualified"] and e["shifted"] and e["followed"] for e in a["episodes"]))
        self.assertIn("1 not measured", " ".join(r["lines"]))
        # inNow steps back one cycle after the output stamp: a gap at last + 2 hides that step, so it is not measured either
        # (not a step of about 0 between last and last + 1, where inNow has not stepped yet).
        r = an.timeline_log(nopulse_log(seconds=120.0, n_late=3, mode="together", clear_after_period=last + 2))
        self.assertEqual(sum(1 for x in r["devices"]["A"]["steps"] if x is None), 1)

    def test_entry_jitter_is_reported(self):
        r = self.evaluate(seconds=120.0, n_late=3, entry_jitter_us=52.0)           # uniform +-52 us: rms 30 us
        self.assertEqual(r["outcome"], 1, r.get("reasons"))
        line = [l for l in r["lines"] if l.startswith("INNOW A:")][0]
        rms = float(line.split("entry jitter rms ")[1].split(" us")[0])
        self.assertAlmostEqual(rms, 30.0, delta=1.5)

    def test_a_now_step_beyond_a_buffer_is_reported(self):
        # 64-frame buffers: one buffer is 1333 us; now drops 1600 us at each late period's end.
        r = an.timeline_log(nopulse_log(rate=48000.0, buf=64, seconds=60.0, n_late=2, late_cycles=128, d_out_us=1600.0, mode="together"))
        self.assertEqual(r["outcome"], 2, r.get("reasons"))
        line = [l for l in r["lines"] if l.startswith("INNOW A:")][0]
        self.assertIn("against buffer 1333.3 us (2 above, 0 not measured)", line)
        self.assertTrue(any("FrameLock risk" in l for l in r["lines"]))

    def test_inNow_missing_on_one_device_is_no_evidence(self):
        r = an.timeline_log(nopulse_log(seconds=60.0, n_late=2, clear_now_dev="B"))
        self.assertEqual(r["reasons"][0], "B: inNow valid in 0 % of cycles")

    def test_an_incomplete_lossy_gapped_log_names_each_failure(self):
        r = an.timeline_log(nopulse_log(seconds=60.0, n_late=2, complete=False, dropped=3, gap_at=1000))
        text = " | ".join(r["reasons"])
        self.assertIn("footer does not say complete", r["reasons"][0])
        self.assertIn("3 records dropped", text)
        self.assertIn("cycle numbers are not consecutive", text)

    def test_too_few_cycles_is_no_evidence(self):
        log = nopulse_log(seconds=60.0, n_late=2)
        log.run["seconds"] = "100.0"
        self.assertIn("fewer than 95 %", " ".join(an.timeline_log(log)["reasons"]))

    def test_the_log_text_round_trips(self):
        log = nopulse_log(seconds=20.0, n_late=2, mode="together")
        parsed = an.parse_log(render_nopulse(log))
        self.assertTrue(parsed.has_now)
        self.assertEqual(parsed.end_complete, True)
        self.assertEqual(parsed.end["A"], {"records": len(log.rows["A"]), "dropped": 0})
        self.assertEqual(parsed.rows["B"][100]["entry_host_time"], log.rows["B"][100]["entry_host_time"])
        self.assertEqual(parsed.rows["A"][5]["now_valid"], True)
        self.assertEqual(an.timeline_log(parsed)["outcome"], an.timeline_log(log)["outcome"])

    def test_report_and_main_over_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            p1, p2, p3 = (os.path.join(tmp, n) for n in ("a.log", "b.log", "c.log"))
            for p, log in ((p1, nopulse_log(seconds=120.0, n_late=3)), (p2, nopulse_log(seconds=120.0, n_late=3, mode="together"))):
                with open(p, "w") as f:
                    f.write(render_nopulse(log))
            with open(p3, "w") as f:
                f.write(render_nopulse(nopulse_log(seconds=60.0, n_late=2, clear_now_dev="B")))
            out = io.StringIO()
            self.assertEqual(an.timeline_report([p1], out), 1)
            self.assertIn("INNOW OUTCOME: 1 (no shift)", out.getvalue())
            out = io.StringIO()
            self.assertEqual(an.timeline_report([p1, p2], out), 2)                # the higher number counts
            self.assertIn("INNOW OUTCOME: 2 (now and entry together)", out.getvalue())
            out = io.StringIO()
            self.assertEqual(an.timeline_report([p3], out), None)
            self.assertIn("INNOW OUTCOME: NO EVIDENCE (B: inNow valid in 0 % of cycles)", out.getvalue())
            out = io.StringIO()
            self.assertEqual(an.timeline_report([p1, p3], out), 1)
            self.assertIn("1 of 2 logs gave no evidence", out.getvalue())
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(an.main(["timeline", p1]), 0)
                self.assertEqual(an.main(["timeline", p3]), 3)
                self.assertEqual(an.main(["timeline", os.path.join(tmp, "missing.log")]), 2)

    def test_a_task_9b_log_still_reports_and_has_no_evidence(self):
        text = synth_log()                                    # the old format: no inNow columns, no # end footer
        log = an.parse_log(text)
        self.assertFalse(log.has_now)
        self.assertIsNone(log.rows["A"][0]["now_host_time"])
        self.assertEqual(an.timeline_log(log)["reasons"], ["inNow not logged"])
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, "old.log")
            with open(p, "w") as f:
                f.write(text)
            with open(an.edges_path(p), "w") as f:
                f.write(edges_text_for(noisy(1.2 * MS)))
            out = io.StringIO()
            self.assertIsNone(an.timeline_report([p], out))
            self.assertIn("INNOW: NO EVIDENCE (inNow not logged)", out.getvalue())
            self.assertIn("INNOW OUTCOME: NO EVIDENCE (inNow not logged)", out.getvalue())
            rep = io.StringIO()
            self.assertEqual(an.report([p], rep), "KEEP")      # the 9b report, unchanged
            self.assertIn("DECISION: KEEP", rep.getvalue())


class TimelineFixes(unittest.TestCase):
    def test_a_negative_in_a_short_segment_still_forces_outcome_3(self):
        # Codex 9d item 1: an 8-cycle segment (two sample-time breaks) has no smooth reference; its cycles still count.
        log = nopulse_log(seconds=120.0, n_late=3, break_at=(5000, 5008))
        log.rows["A"][5003]["entry_host_time"] = log.rows["A"][5003]["now_host_time"] - int(10 * 24)
        r = an.timeline_log(log)
        self.assertEqual(r["outcome"], 3, r.get("reasons"))
        self.assertEqual(r["devices"]["A"]["q_negative"], 1)
        self.assertEqual([b[0] for b in r["devices"]["A"]["breaks"]], [5000, 5008])
        clean = nopulse_log(seconds=120.0, n_late=3, break_at=(5000, 5008))
        self.assertEqual(an.timeline_log(clean)["outcome"], 1)

    def test_the_headline_entry_jitter_covers_the_guard_cycles(self):
        # Codex 9d item 2: a 2 ms entry delay three cycles before an episode sits in the excluded guard.
        base = nopulse_log(seconds=120.0, n_late=3)
        first = base.late_periods[0] * base.late_cycles
        r = an.timeline_log(nopulse_log(seconds=120.0, n_late=3, entry_delay=(first - 3, 2000.0)))
        self.assertEqual(r["outcome"], 1, r.get("reasons"))
        line = [l for l in r["lines"] if l.startswith("INNOW A:")][0]
        pp = float(line.split("p-p ")[1].split(" us")[0])
        self.assertGreater(pp, 1900.0)
        self.assertLess(r["devices"]["A"]["T_now"], 10.0)            # the thresholds still come from outside cycles only
        self.assertLess(max(r["devices"]["A"]["entry_outside"]), 10.0)
        quiet = an.timeline_log(nopulse_log(seconds=120.0, n_late=3))
        self.assertLess(float([l for l in quiet["lines"] if l.startswith("INNOW A:")][0].split("p-p ")[1].split(" us")[0]), 10.0)

    def test_both_device_footers_are_required(self):
        for drop in (("A",), ("B",), ("A", "B")):
            r = an.timeline_log(nopulse_log(seconds=60.0, n_late=2, drop_end=drop))
            text = " | ".join(r["reasons"])
            for d in drop:
                self.assertIn("%s: no well-formed # end footer" % d, text)
        # via the parser: only `# end,complete,1` is left, or a malformed per-device line
        text = render_nopulse(nopulse_log(seconds=20.0, n_late=1))
        stripped = "\n".join(l for l in text.splitlines() if not l.startswith("# end,A") and not l.startswith("# end,B")) + "\n"
        self.assertIn("A: no well-formed # end footer", " ".join(an.timeline_log(an.parse_log(stripped))["reasons"]))
        mangled = text.replace("# end,A,records,", "# end,A,rows,")
        self.assertIn("A: no well-formed # end footer", " ".join(an.timeline_log(an.parse_log(mangled))["reasons"]))
        nonzero = nopulse_log(seconds=60.0, n_late=2, dropped=2)
        self.assertIn("A: 2 records dropped", " ".join(an.timeline_log(nonzero)["reasons"]))

    def test_the_entry_jitter_is_labelled_a_standalone_proxy(self):
        r = an.timeline_log(nopulse_log(seconds=120.0, n_late=3))
        line = [l for l in r["lines"] if l.startswith("INNOW A:")][0]
        self.assertIn("standalone proxy", line)
        self.assertNotIn("fallback estimate", line)
        self.assertTrue(any("neither an upper nor a lower bound" in l and "inside Live" in l for l in r["lines"]))


class TimelineLag(unittest.TestCase):
    """inNow and the IOProc's entry shift late one cycle after the output stamp and step back one cycle after it (the real
    Clarett logs, innow-48k-2 cycles 79103-79136): the end step must be inNow's own step back, not the drop between the
    output stamp's last late cycle and the next."""
    cache = {}

    @classmethod
    def evaluate(cls, **kw):
        key = tuple(sorted(kw.items()))
        if key not in cls.cache:
            cls.cache[key] = an.timeline_log(nopulse_log(**kw))
        return cls.cache[key]

    def test_the_end_step_of_a_2ms_late_period_is_2ms_with_or_without_the_lag(self):
        for lag in (1, 0):
            r = self.evaluate(seconds=120.0, n_late=3, mode="together", lag=lag)
            self.assertEqual(r["outcome"], 2, r.get("reasons"))
            a = r["devices"]["A"]
            self.assertEqual(a["lag"], lag)
            self.assertEqual(len(a["steps"]), 3)
            for key in ("steps", "entry_steps", "onset_steps", "entry_onset_steps"):
                for x in a[key]:
                    self.assertAlmostEqual(x, 2000.0, delta=10.0, msg="%s lag %d" % (key, lag))
            self.assertTrue(all(l == lag for l in a["step_lags"]))
            self.assertAlmostEqual(a["back_now"][0], 2000.0, delta=10.0)
            line = [l for l in r["lines"] if l.startswith("INNOW A:")][0]
            self.assertAlmostEqual(float(line.split("end steps of inNow: max ")[1].split(" us")[0]), 2000.0, delta=10.0)

    def test_the_inside_sets_and_the_shift_follow_the_lag(self):
        r = self.evaluate(seconds=120.0, n_late=3, mode="together")
        a = r["devices"]["A"]
        self.assertGreater(min(a["now_inside"]), 1900.0)          # no unshifted first cycle, no shifted cycle left out
        self.assertGreater(min(a["entry_inside"]), 1900.0)
        self.assertEqual(len(a["now_inside"]), 3 * 32)
        for e in a["episodes"]:
            self.assertAlmostEqual(e["shift"], 2000.0, delta=5.0)
            self.assertAlmostEqual(e["dq"], 0.0, delta=5.0)

    def test_a_late_period_inNow_ignores_has_no_end_step(self):
        r = self.evaluate(seconds=120.0, n_late=3)
        a = r["devices"]["A"]
        self.assertEqual(r["outcome"], 1, r.get("reasons"))
        self.assertTrue(all(abs(x) < 10.0 for x in a["steps"] + a["onset_steps"] + a["entry_steps"]))
        self.assertEqual(a["lag"], 0)                              # no step to place: no lag assumed
        self.assertFalse(any("FrameLock risk" in l for l in r["lines"]))

    def test_now_alone_lagging_is_still_outcome_3(self):
        r = self.evaluate(seconds=120.0, n_late=3, mode="now_only", d_now_us=300.0)
        a = r["devices"]["A"]
        self.assertEqual(r["outcome"], 3, r.get("reasons"))
        self.assertEqual(a["lag"], 1)
        self.assertTrue(all(abs(x - 300.0) < 10.0 for x in a["steps"]))
        self.assertTrue(all(abs(x) < 10.0 for x in a["entry_steps"]))

    def test_a_step_back_between_stacked_late_periods_shows_run_wide(self):
        # Two stacked late periods (2 ms then 100 us): the end step is the last 100 us; the 1.9 ms step back between them
        # shows as the run's largest step back.
        log = nopulse_log(seconds=120.0, n_late=1, mode="together")
        p = log.late_periods[0] * log.late_cycles
        rows = log.rows["A"]
        for i in range(p + 32, p + 64):                       # the output stamp 100 us late for 32 more cycles ...
            rows[i]["host_time"] += 100 * 24
            rows[i + 1]["now_host_time"] += 100 * 24          # ... now and entry one cycle after it
            rows[i + 1]["entry_host_time"] += 100 * 24
        a = an.timeline_log(log)["devices"]["A"]
        self.assertEqual(len(a["episodes"]), 1)
        ep = a["episodes"][0]
        self.assertEqual(len(ep["rows"]), 64)
        self.assertAlmostEqual(ep["end_now"], 100.0, delta=10.0)
        self.assertAlmostEqual(a["back_now"][0], 1900.0, delta=10.0)
        self.assertEqual(a["back_now"][1], p + 33)

    def test_a_2ms_step_is_a_framelock_risk_at_live_buffer_64_but_not_at_256(self):
        r = self.evaluate(seconds=120.0, n_late=3, mode="together")
        line = [l for l in r["lines"] if l.startswith("INNOW A:")][0]
        self.assertIn("against buffer 5333.3 us (0 above, 0 not measured)", line)
        risks = [l for l in r["lines"] if "FrameLock risk" in l]
        self.assertTrue(any("Live buffer 64 frames (1333 us at 48000 Hz)" in l for l in risks), risks)
        self.assertTrue(any("Live buffer 32 frames" in l for l in risks), risks)
        self.assertFalse(any("Live buffer 128 frames" in l for l in risks), risks)
        self.assertFalse(any("own buffer" in l for l in risks), risks)


class ReferenceLine(unittest.TestCase):
    def test_a_late_period_leaves_the_reference_and_shows_as_residual(self):
        log = nopulse_log(seconds=60.0, n_late=2)
        rows = log.rows["A"]
        ref, res, h0, breaks = an.timeline_reference(rows, 24e6)
        self.assertEqual(breaks, [])
        late = log.late_periods[0] * log.late_cycles
        self.assertAlmostEqual(res[late + 5], 2000.0, delta=10.0)
        self.assertLess(abs(res[late - 100]), 5.0)
        self.assertLess(abs(res[late + 200]), 5.0)

    def test_sample_time_breaks_are_listed(self):
        log = nopulse_log(seconds=30.0, n_late=0)
        rows = log.rows["B"]
        for r in rows[2000:]:
            r["sample_time"] += 48.0
        ref, res, h0, breaks = an.timeline_reference(rows, 24e6)
        self.assertEqual(breaks, [(2000, 48)])
        self.assertTrue(all(abs(v) < 5.0 for v in res if v is not None))


# ---- the overrun experiment (`timing_spike --overrun-pct`, `analyse.py overrun`) ----

def overrun_log(mode="scheduled", rate=48000.0, buf=64, seconds=20.0, pct=30.0, every=400, warmup_s=5.0, skip_frames=None,
                late_at=None, late_cycles=32, with_b=False, invalid_next=None, seed=11):
    """An `--overrun-pct` log built as a Log: device A at `rate` and `buf`; inNow on the nominal grid, the IOProc waking q0 =
    30 us after it; every `every`-th cycle after the warm-up is an overrun cycle K whose IOProc spins until now_K + (1 + p) P.
    mode for each K (a callable i -> mode also works): "scheduled" (now_{K+1} stays on the grid; entry_{K+1} lands just after
    the spin), "actual" (now_{K+1} is the late wake itself), "skipped" (the HAL drops skip_frames frames: the sample time jumps
    and now_{K+1} lands on the grid one cycle later), "other" (now_{K+1} halfway). late_at: cycle where a 2 ms late anchor
    period of the output stamp starts (late_cycles long)."""
    rnd = random.Random(seed)
    tps = 24e6
    us = tps * 1e-6
    n = int(rate / buf * seconds)
    P = buf / rate * 1e6
    tick = buf / rate * tps
    h0 = 1_000_000_000_000
    q0 = 30.0
    first = int(warmup_s * rate / buf)
    overruns = set(range(first + every, n - 3, every))
    log = an.Log()
    log.has_now = True
    log.has_overrun = True
    devs = ("A", "B") if with_b else ("A",)
    for dev in devs:
        for key, v in (("rate", rate), ("buffer", buf), ("latency", 21), ("stream_latency", 0)):
            log.facts[dev][key] = str(v)
    for key, v in (("overrun_pct", pct), ("overrun_every", every), ("overrun_warmup_s", warmup_s)):
        log.facts["A"][key] = str(v)
    for key, v in (("ticks_per_second", tps), ("rate", rate), ("seconds", seconds), ("pulses", 0)):
        log.run[key] = str(v)
    skip = buf if skip_frames is None else skip_frames
    for dev in devs:
        rows, extra, grid_shift = [], 0, 0.0
        for i in range(n):
            m = (mode(i) if callable(mode) else mode)
            if dev == "A" and (i - 1) in overruns and m == "skipped":
                extra += skip
                grid_shift += skip / buf * P
            sample = i * buf + extra
            out = h0 + sample / rate * tps + rnd.uniform(-1.0, 1.0) * us
            if dev == "A" and late_at is not None and late_at <= i < late_at + late_cycles:
                out += 2000.0 * us
            now = h0 - 1500.0 * us + i * tick + grid_shift * us + rnd.uniform(-1.0, 1.0) * us
            entry = now + q0 * us + rnd.uniform(-2.0, 2.0) * us
            if dev == "A" and (i - 1) in overruns:
                now_k = rows[i - 1]["now_host_time"]
                spin_end = now_k + (1.0 + pct / 100.0) * P * us
                if m == "scheduled":
                    entry = spin_end + 20.0 * us
                elif m == "actual":
                    entry = spin_end + 20.0 * us
                    now = entry - 5.0 * us
                elif m == "skipped":
                    entry = now + q0 * us
                elif m == "other":
                    now = now_k + (1.0 + 0.5 * pct / 100.0) * P * us
                    entry = spin_end + 20.0 * us
            valid = not (dev == "A" and invalid_next is not None and i == invalid_next)
            rows.append({"cycle": i, "valid": valid, "sample_time": float(sample), "host_time": int(round(out)), "scalar": 1.0,
                         "scalar_valid": True, "frames": buf, "started_k": -1, "started_frame": 0, "active_k": -1, "written": 0,
                         "late": 0, "now_valid": True, "now_host_time": int(round(now)), "entry_host_time": int(round(entry)),
                         "overrun": 1 if dev == "A" and i in overruns else 0})
        log.rows[dev] = rows
        log.end[dev] = {"records": n, "dropped": 0}
    log.end_complete = True
    log.overruns = sorted(overruns)
    return log


def render_overrun(log):
    """The log text timing_spike writes with --overrun-pct (the `overrun` column last; device B optional)."""
    devs = [d for d in ("A", "B") if log.rows[d]]
    lines = []
    for dev in devs:
        for k, v in log.facts[dev].items():
            lines.append("# fact,%s,%s,%s" % (dev, k, v))
    for k, v in log.run.items():
        lines.append("# run,%s,%s" % (k, v))
    lines.append("device,cycle,valid,sample_time,host_time,rate_scalar,scalar_valid,frames,started_k,started_frame,active_k,written,late,"
                 "now_valid,now_host_time,entry_host_time,overrun")
    for dev in devs:
        for r in log.rows[dev]:
            lines.append("%s,%d,%d,%.17g,%d,%.17g,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d" % (
                dev, r["cycle"], r["valid"], r["sample_time"], r["host_time"], r["scalar"], r["scalar_valid"], r["frames"],
                r["started_k"], r["started_frame"], r["active_k"], r["written"], r["late"], r["now_valid"], r["now_host_time"],
                r["entry_host_time"], r["overrun"]))
    for dev in devs:
        lines.append("# end,%s,records,%d,dropped,%d" % (dev, log.end[dev]["records"], log.end[dev]["dropped"]))
    lines.append("# end,complete,%d" % (1 if log.end_complete else 0))
    return "\n".join(lines) + "\n"


class Overrun(unittest.TestCase):
    def test_scheduled(self):
        log = overrun_log("scheduled")
        r = an.overrun_log(log)
        self.assertEqual(r["verdict"], "SCHEDULED", r)
        self.assertEqual(r["counts"]["SCHEDULED"], len(log.overruns))
        c = r["cycles"][0]
        P = 64 / 48000.0 * 1e6
        self.assertAlmostEqual(c["spin_end"], 1.3 * P, delta=0.5)
        self.assertAlmostEqual(c["d_now"], P, delta=5.0)
        self.assertAlmostEqual(c["entry_next_vs_now"], 0.3 * P + 20.0, delta=5.0)
        self.assertAlmostEqual(c["entry_next_vs_now_k"], 1.3 * P + 20.0, delta=5.0)
        self.assertEqual((c["st1"], c["st2"]), (64, 64))

    def test_actual(self):
        r = an.overrun_log(overrun_log("actual"))
        self.assertEqual(r["verdict"], "ACTUAL", r)
        c = r["cycles"][0]
        P = 64 / 48000.0 * 1e6
        self.assertAlmostEqual(c["d_now"], 1.3 * P + 15.0, delta=5.0)
        self.assertAlmostEqual(c["d_now2"], P - 0.3 * P - 15.0, delta=5.0)   # now_{K+2} is back on the grid

    def test_skipped(self):
        r = an.overrun_log(overrun_log("skipped"))
        self.assertEqual(r["verdict"], "SKIPPED", r)
        c = r["cycles"][0]
        self.assertEqual(c["st1"], 128)
        self.assertEqual(c["skipped_frames"], 64)
        self.assertAlmostEqual(c["grid_offset"], 0.0, delta=5.0)
        self.assertIn("SKIPS CYCLES", r["line"])

    def test_other(self):
        r = an.overrun_log(overrun_log("other"))
        self.assertEqual(r["counts"]["OTHER"], len(r["cycles"]))
        self.assertTrue(r["line"].startswith("INNOW IS: MIXED/UNCLEAR"), r["line"])

    def test_mixed(self):
        log = overrun_log(lambda i: "scheduled" if (i // 400) % 2 else "actual")
        r = an.overrun_log(log)
        self.assertGreater(r["counts"]["SCHEDULED"], 0)
        self.assertGreater(r["counts"]["ACTUAL"], 0)
        self.assertTrue(r["line"].startswith("INNOW IS: MIXED/UNCLEAR"), r["line"])

    def test_too_few_is_unclear(self):
        r = an.overrun_log(overrun_log("scheduled", seconds=9.0))
        self.assertLess(sum(r["counts"].values()), 10)
        self.assertTrue(r["line"].startswith("INNOW IS: MIXED/UNCLEAR"), r["line"])

    def test_cycles_near_a_late_period_are_excluded(self):
        base = overrun_log("scheduled")
        k = base.overruns[3]
        log = overrun_log("scheduled", late_at=k + 4)       # the episode starts 2 cycles after K + 2
        r = an.overrun_log(log)
        self.assertEqual(r["excluded_episode"], 1)
        self.assertEqual(sum(r["counts"].values()), len(log.overruns) - 1)
        self.assertEqual(r["verdict"], "SCHEDULED")
        far = an.overrun_log(overrun_log("scheduled", late_at=k + 60))
        self.assertEqual(far["excluded_episode"], 0)

    def test_an_invalid_next_cycle_is_not_classified(self):
        base = overrun_log("scheduled")
        log = overrun_log("scheduled", invalid_next=base.overruns[0] + 1)
        r = an.overrun_log(log)
        self.assertEqual(r["excluded_invalid"], 1)

    def test_report_from_text_a_only_and_exit_codes(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "ov.log")
            with open(p, "w") as f:
                f.write(render_overrun(overrun_log("actual")))
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                code = an.main(["overrun", p])
            self.assertEqual(code, 0, buf.getvalue())
            self.assertIn("INNOW IS: ACTUAL", buf.getvalue())
            q = os.path.join(d, "mixed.log")
            with open(q, "w") as f:
                f.write(render_overrun(overrun_log("other", seconds=12.0)))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(an.main(["overrun", q]), 3)

    def test_with_device_b_the_overrun_column_parses(self):
        log = an.parse_log(render_overrun(overrun_log("scheduled", seconds=12.0, with_b=True)))
        self.assertTrue(log.has_overrun)
        self.assertEqual(sum(r["overrun"] for r in log.rows["B"]), 0)
        self.assertGreater(sum(r["overrun"] for r in log.rows["A"]), 0)

    def test_old_logs_still_parse_and_give_no_overrun_evidence(self):
        old = render_nopulse(nopulse_log(seconds=30.0, n_late=1))
        log = an.parse_log(old)
        self.assertFalse(log.has_overrun)
        self.assertIsNone(log.rows["A"][0]["overrun"])
        r = an.overrun_log(log)
        self.assertIn("reasons", r)
        self.assertIn("overrun not logged", r["reasons"][0])
        # the Task 9b format (no inNow columns) as well
        self.assertIn("reasons", an.overrun_log(an.parse_log(synth_log())))

    def test_timeline_still_reads_a_log_with_the_overrun_column(self):
        log = an.parse_log(render_overrun(overrun_log("scheduled", seconds=12.0, with_b=True)))
        r = an.timeline_log(log)       # evidence or not, it must not raise on the extra column
        self.assertTrue("reasons" in r or "outcome" in r)
