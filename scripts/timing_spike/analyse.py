#!/usr/bin/env python3
"""Analysis of the M7 timing spike (docs/plans/2026-11-06-m7-module-chains.md, Task 9b; design section 13).

Two modes, both pure Python 3.9 (no device; `capture` needs the scope and imports it only when it runs):

  analyse.py capture --pulses 200 --out RUN.edges.csv
      Drives the scope (scripts/hil/hil_scope.py): the HIL baseline, then single-shot on CH1 rising, reads CH1 (device A's jack) and CH2
      (device B's), takes each channel's first rising edge at half its swing (scripts/hil/hil_measure.py's `edges`) and
      appends `edge_a_s,edge_b_s` per pulse. Run it with the rigol-mcp virtualenv's python (README.md).

  analyse.py report RUN1.log RUN2.log ...
      For each log (timing_spike's CSV) reads RUN.edges.csv beside it (or a hand-made CSV of the same shape, for replay),
      prints the per-run statistics, the decision line and the diagnostic line. Exit 0 KEEP, 1 FALL BACK, 2 bad input.

The decision rule (design section 13: "if the disagreement is not constant to about 0.5 ms"): keep Tasks 10-13 when, in
every run, the peak-to-peak of d = edge_B - edge_A is at most 0.5 ms and, over the runs, the spread of mean(d) - L is at
most 0.5 ms, L being the reported jack-latency difference. The diagnostic line (RMS <= 25 us and peak-to-peak <= 50 us in
every run) decides nothing in M7.

A run is INCONCLUSIVE (exit 3), never KEEP or FALL BACK, when its data is not clean. The principle: any capture that was
armed and did not yield a checked edge pair counts against the run (a failed arm, a trigger that did not come within the
pulse period, a scope error, a missing edge, an unreadable or clipped waveform); the edges file written by `capture` ends
with a `# status,complete,...` line, and a file without it (an interrupted or failed capture) is inconclusive; a hand-made
CSV for replay needs `report --replay`. A log whose audit fails (a pulse frame that disagrees with the twin, a short or late pulse, an invalid
cycle, dropped ring records, missing cycle rows for either device, no completion summary).
"""

import argparse
import math
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
HIL = os.path.join(os.path.dirname(HERE), "hil")
if HIL not in sys.path:
    sys.path.insert(0, HIL)

import hil_measure as hm  # noqa: E402
import hil_scope  # noqa: E402 (imports rigol_mcp only inside Scope.open)

P2P_LIMIT_S = 0.5e-3        # per run: d's peak-to-peak (after the first second)
SPREAD_LIMIT_S = 0.5e-3     # across runs: spread of mean(d) - L
DIAG_RMS_S = 25e-6          # the +-1-sample figures
DIAG_P2P_S = 50e-6
SETTLE_S = 1.0              # peak-to-peak ignores the first second
MIN_PULSES = 20             # fewer than this is not a run
EXPECTED_PULSES = 200
MAX_BAD_CAPTURES = 10       # capture gives up after this many unreadable captures (the run is inconclusive anyway)


class AnalyseError(Exception):
    pass


# ---- the twins of spike_math.h ----

def effective_scalar(scalar_valid, scalar):
    """mRateScalar when its valid flag is set and the value is finite and positive, else 1 (spike_math.h)."""
    if scalar_valid and isinstance(scalar, (int, float)) and math.isfinite(scalar) and scalar > 0.0:
        return float(scalar)
    return 1.0


def frame_at_host(sample_time, host_time, scalar, rate, ticks_per_second, t):
    """frameAtHost's twin: sampleTime + (T - hostTime) * rate / (ticksPerSecond * scalar), the convention of
    bridge/src/timing.cpp (the scalar is actual host ticks per frame over nominal)."""
    return sample_time + (t - host_time) * rate / (ticks_per_second * scalar)


def round_half_away(x):
    """llround's rounding."""
    return int(math.floor(x + 0.5)) if x >= 0 else -int(math.floor(-x + 0.5))


# ---- the log ----


# ---- the log ----

class Log:
    def __init__(self):
        self.facts = {"A": {}, "B": {}}
        self.run = {}
        self.summary = {"A": {}, "B": {}}
        self.complete = False
        self.rows = {"A": [], "B": []}


def parse_log(text):
    log = Log()
    header = None
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        if line.startswith("#"):
            parts = line[1:].strip().split(",", 3)
            kind = parts[0].strip()
            if kind == "fact" and len(parts) == 4 and parts[1] in log.facts:
                log.facts[parts[1]][parts[2]] = parts[3]
            elif kind == "run" and len(parts) >= 3:
                log.run[parts[1]] = parts[2]
            elif kind == "summary" and len(parts) >= 3:
                if parts[1] in log.summary:
                    log.summary[parts[1]][parts[2]] = parts[3] if len(parts) == 4 else ""
                elif parts[1] == "complete":
                    log.complete = parts[2].strip() == "1"
            continue
        cells = line.split(",")
        if header is None:
            header = cells
            if header[:2] != ["device", "cycle"]:
                raise AnalyseError("line %d: not a timing_spike log header" % n)
            continue
        if len(cells) != len(header) or cells[0] not in log.rows:
            raise AnalyseError("line %d: malformed row" % n)
        try:
            d = dict(zip(header, cells))
            log.rows[cells[0]].append({
                "cycle": int(d["cycle"]), "valid": int(d["valid"]) != 0, "sample_time": float(d["sample_time"]),
                "host_time": int(d["host_time"]), "scalar": float(d["rate_scalar"]), "scalar_valid": int(d["scalar_valid"]) != 0,
                "frames": int(d["frames"]), "started_k": int(d["started_k"]), "started_frame": int(d["started_frame"]),
                "active_k": int(d["active_k"]), "written": int(d["written"]), "late": int(d["late"])})
        except (KeyError, ValueError):
            raise AnalyseError("line %d: malformed row" % n)
    if header is None:
        raise AnalyseError("no cycle rows in the log")
    return log


def fact(log, dev, key):
    try:
        return float(log.facts[dev][key])
    except (KeyError, ValueError):
        raise AnalyseError("the log has no numeric fact %s for device %s" % (key, dev))


def run_value(log, key):
    try:
        return float(log.run[key])
    except (KeyError, ValueError):
        raise AnalyseError("the log has no numeric run entry %s" % key)


def run_int(log, key):
    """An integral run entry (host ticks), parsed as an integer, never through float."""
    try:
        return int(log.run[key].strip())
    except (KeyError, ValueError):
        raise AnalyseError("the log has no integer run entry %s" % key)


def jack_latency_diff(log):
    """L = (latency + stream latency)_B / rate - (latency + stream latency)_A / rate, seconds."""
    def jack(dev):
        return (fact(log, dev, "latency") + fact(log, dev, "stream_latency")) / fact(log, dev, "rate")
    return jack("B") - jack("A")


def timestamp_jitter(rows, ticks_per_second):
    """Residual of host time (seconds) against a straight-line fit of host time on sample time, over the valid cycles:
    {"n", "rms", "p2p"} in seconds, or None with fewer than three valid cycles."""
    pts = [(r["sample_time"], r["host_time"] / ticks_per_second) for r in rows if r["valid"]]
    if len(pts) < 3:
        return None
    mx = sum(x for x, _ in pts) / len(pts)
    my = sum(y for _, y in pts) / len(pts)
    sxx = sum((x - mx) ** 2 for x, _ in pts)
    if sxx == 0.0:
        return None
    slope = sum((x - mx) * (y - my) for x, y in pts) / sxx
    res = [(y - my) - slope * (x - mx) for x, y in pts]
    return {"n": len(res), "rms": math.sqrt(sum(r * r for r in res) / len(res)), "p2p": max(res) - min(res)}


def check_log(log):
    """The log's pulse frames against frame_at_host, and each pulse's frames written across the cycles it straddles.
    {"A": {"pulses", "mismatches", "short", "late"}, ...}. Only a pulse whose expected end lies beyond the recorded
    timeline (the end of the last cycle) is exempt from the short-pulse check; a pulse that wrote frames without a start
    row counts as short."""
    t0 = run_int(log, "t0_host")
    period = run_int(log, "period_ticks")
    tps = run_value(log, "ticks_per_second")
    rate = run_value(log, "rate")
    pulse_frames = int(run_value(log, "pulse_frames"))
    out = {}
    for dev, rows in log.rows.items():
        mism = pulses = late = 0
        written = {}
        starts = {}
        end = None
        for r in rows:
            late += r["late"]
            if r["valid"]:
                e = r["sample_time"] + r["frames"]
                end = e if end is None else max(end, e)
            if r["started_k"] >= 0:
                pulses += 1
                starts[r["started_k"]] = r["started_frame"]
                want = round_half_away(frame_at_host(r["sample_time"], r["host_time"], r["scalar"], rate, tps,
                                                     t0 + r["started_k"] * period))
                if want != r["started_frame"]:
                    mism += 1
            if r["active_k"] >= 0:
                written[r["active_k"]] = written.get(r["active_k"], 0) + r["written"]
        short = 0
        for k, w in written.items():
            if w == pulse_frames:
                continue
            unfinished = k in starts and end is not None and starts[k] + pulse_frames > end
            if not unfinished:
                short += 1
        out[dev] = {"pulses": pulses, "mismatches": mism, "short": short, "late": late}
    return out


def audit_log(log, chk=None):
    """Reasons the log cannot support a decision ([] when it can): a missing completion summary, missing or non-contiguous
    cycle rows for either device, rows that disagree with the tool's own counters, dropped ring records, invalid cycles,
    late pulses, pulse frames that disagree with the twin, short pulses."""
    problems = []
    if not log.complete:
        problems.append("the log has no completion summary (the tool did not finish cleanly)")
    chk = chk or check_log(log)
    for dev in ("A", "B"):
        rows = log.rows[dev]
        s = log.summary[dev]
        if not rows:
            problems.append("no cycle rows for device %s" % dev)
            continue
        def count(key):
            try:
                return int(s[key])
            except (KeyError, ValueError):
                problems.append("%s: no summary counter %s" % (dev, key))
                return None
        n_rows, n_cycles, dropped = count("rows"), count("cycles"), count("dropped")
        invalid, pulses, late = count("invalid_cycles"), count("pulses_started"), count("pulses_late")
        if [r["cycle"] for r in rows] != list(range(len(rows))):
            problems.append("%s: cycle rows are missing or out of order" % dev)
        if n_rows is not None and n_rows != len(rows):
            problems.append("%s: %d cycle rows, the tool wrote %d" % (dev, len(rows), n_rows))
        if n_cycles is not None and n_rows is not None and n_cycles != n_rows:
            problems.append("%s: the IOProc ran %d cycles, %d were logged" % (dev, n_cycles, n_rows))
        if dropped:
            problems.append("%s: %s ring records dropped" % (dev, dropped))
        if invalid or any(not r["valid"] for r in rows):
            problems.append("%s: invalid cycles" % dev)
        if late or chk[dev]["late"]:
            problems.append("%s: late pulses" % dev)
        if pulses is not None and pulses != chk[dev]["pulses"]:
            problems.append("%s: %d pulse starts logged, the tool counted %d" % (dev, chk[dev]["pulses"], pulses))
        if chk[dev]["pulses"] == 0:
            problems.append("%s: no pulse was started" % dev)
        if chk[dev]["mismatches"]:
            problems.append("%s: %d pulse frames disagree with frame_at_host" % (dev, chk[dev]["mismatches"]))
        if chk[dev]["short"]:
            problems.append("%s: %d pulses were not written in full" % (dev, chk[dev]["short"]))
    return problems


# ---- the scope's edges ----

def parse_edges(text):
    """([(edge_a, edge_b)], info) from CSV lines `edge_a_s,edge_b_s` (a header ignored). `# bad,<reason>,..` lines are
    armed captures that gave no checked pair (a failed arm, no trigger in time, a scope error, a missing edge, an unreadable
    or clipped waveform). The last `# status,<state>,k=v,..` line is what `capture` finished with (complete, incomplete,
    failed, interrupted). info = {"bad": n, "status": state or None, "kept": n or None, "requested": n or None}."""
    pairs = []
    info = {"bad": 0, "status": None, "kept": None, "requested": None}
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.lower().startswith("edge_a"):
            continue
        if line.startswith("#"):
            parts = [x.strip() for x in line[1:].split(",")]
            if parts[0] == "bad":
                info["bad"] += 1
            elif parts[0] == "status" and len(parts) >= 2:
                info["status"] = parts[1]
                for kv in parts[2:]:
                    if "=" in kv:
                        k, v = kv.split("=", 1)
                        if k in ("kept", "requested"):
                            try:
                                info[k] = int(v)
                            except ValueError:
                                pass
            continue
        cells = line.split(",")
        try:
            if len(cells) != 2:
                raise ValueError
            a, b = float(cells[0]), float(cells[1])
            if not (math.isfinite(a) and math.isfinite(b)):
                raise ValueError
        except ValueError:
            raise AnalyseError("edges line %d: want 'edge_a_s,edge_b_s'" % n)
        pairs.append((a, b))
    return sorted(pairs), info


def load_edges(text):
    """[(edge_a, edge_b)] seconds, sorted."""
    return parse_edges(text)[0]


def run_stats(log, pairs, info=None, replay=False):
    """Per-run statistics. d_k = edge_B - edge_A; mean and RMS (about the mean) over every pulse, peak-to-peak over those
    after the first second; L; mean(d) - L; each device's timestamp jitter; "problems" (see audit_log and the capture's
    unreadable captures, an edges file that `capture` did not finish), which make the run inconclusive. info is parse_edges's
    second value; without it (a direct call) the capture's own bookkeeping is not checked; `replay` waives only the status line."""
    counts = info or {"bad": 0, "status": None, "kept": None, "requested": None}
    if len(pairs) < MIN_PULSES:
        raise AnalyseError("only %d pulses with both edges; need at least %d" % (len(pairs), MIN_PULSES))
    d = [b - a for a, b in pairs]
    mean = sum(d) / len(d)
    rms = math.sqrt(sum((x - mean) ** 2 for x in d) / len(d))
    first = pairs[0][0]
    late = [x for (a, _), x in zip(pairs, d) if a - first >= SETTLE_S]
    if len(late) < 2:
        late = d
    p2p = max(late) - min(late)
    lat = jack_latency_diff(log)
    tps = run_value(log, "ticks_per_second")
    chk = check_log(log)
    problems = audit_log(log, chk)
    if counts["bad"]:
        problems.append("%d armed captures gave no checked edge pair (failed arm, no trigger in time, scope error, missing edge, unreadable or clipped waveform)" % counts["bad"])
    if info is not None and not replay:
        if counts["status"] != "complete":
            problems.append("the edges file has no 'complete' status (%s): the capture was interrupted or failed; a hand-made CSV needs --replay" %
                            (counts["status"] or "no status line"))
        elif counts["kept"] != len(pairs) or (counts["requested"] is not None and counts["kept"] != counts["requested"]):
            problems.append("the edges file's status says %s kept of %s requested, it holds %d pairs" % (counts["kept"], counts["requested"], len(pairs)))
    return {"n": len(d), "mean": mean, "rms": rms, "p2p": p2p, "L": lat, "offset": mean - lat,
            "jitter": {dev: timestamp_jitter(log.rows[dev], tps) for dev in ("A", "B")}, "check": chk,
            "problems": problems, "bad": counts["bad"], "status": counts["status"]}


def decide(stats):
    """(decision line, diagnostic line, verdict) over the runs' statistics; verdict is "KEEP", "FALL BACK" or
    "INCONCLUSIVE" (any run with problems: nothing is decided from compromised data)."""
    bad = [(s.get("name", "run %d" % (i + 1)), s["problems"]) for i, s in enumerate(stats) if s.get("problems")]
    if bad:
        why = "; ".join("%s: %s" % (n, " / ".join(p)) for n, p in bad)
        return ("DECISION: INCONCLUSIVE, repeat the affected runs (%s)" % why,
                "DIAGNOSTIC: not evaluated (inconclusive)", "INCONCLUSIVE")
    worst = max(s["p2p"] for s in stats)
    offs = [s["offset"] for s in stats]
    spread = max(offs) - min(offs)
    why = []
    if worst > P2P_LIMIT_S:
        why.append("a run's peak-to-peak %.3f ms > %.2f ms" % (worst * 1e3, P2P_LIMIT_S * 1e3))
    if spread > SPREAD_LIMIT_S:
        why.append("spread of mean(d) - L %.3f ms > %.2f ms" % (spread * 1e3, SPREAD_LIMIT_S * 1e3))
    keep = not why
    figures = "largest peak-to-peak %.3f ms <= %.2f ms; spread of mean(d) - L %.3f ms <= %.2f ms over %d run%s" % (
        worst * 1e3, P2P_LIMIT_S * 1e3, spread * 1e3, SPREAD_LIMIT_S * 1e3, len(stats), "" if len(stats) == 1 else "s")
    decision = ("DECISION: KEEP Tasks 10-13 as written (%s)" % figures if keep
                else "DECISION: FALL BACK to the fallback design: %s" % "; ".join(why))
    rms = max(s["rms"] for s in stats)
    dp2p = max(s["p2p"] for s in stats)
    met = rms <= DIAG_RMS_S and dp2p <= DIAG_P2P_S
    diag = "DIAGNOSTIC: %s (largest RMS %.1f us %s %.0f us, largest peak-to-peak %.1f us %s %.0f us; decides nothing in M7)" % (
        "met" if met else "missed", rms * 1e6, "<=" if rms <= DIAG_RMS_S else ">", DIAG_RMS_S * 1e6, dp2p * 1e6,
        "<=" if dp2p <= DIAG_P2P_S else ">", DIAG_P2P_S * 1e6)
    return decision, diag, "KEEP" if keep else "FALL BACK"


def describe(name, s):
    lines = ["%s: %d pulses  mean(d) %.4f ms  RMS %.1f us  peak-to-peak %.1f us  L %.4f ms  mean(d) - L %.4f ms" % (
        name, s["n"], s["mean"] * 1e3, s["rms"] * 1e6, s["p2p"] * 1e6, s["L"] * 1e3, s["offset"] * 1e3)]
    for dev in ("A", "B"):
        j = s["jitter"][dev]
        lines.append("  timestamp jitter %s: %s" % (dev, "n/a" if j is None else "RMS %.2f us  peak-to-peak %.1f us  (%d cycles)" % (j["rms"] * 1e6, j["p2p"] * 1e6, j["n"])))
    for dev in ("A", "B"):
        c = s["check"][dev]
        lines.append("  log check %s: %d pulses, %d frame mismatches, %d short pulses, %d late" % (
            dev, c["pulses"], c["mismatches"], c["short"], c["late"]))
    lines.append("  captures: %d usable, %d unusable; capture status %s" % (s["n"], s["bad"], s["status"] or "n/a"))
    for p in s["problems"]:
        lines.append("  PROBLEM: %s" % p)
    if s["n"] < EXPECTED_PULSES:
        lines.append("  note: %d pulses, fewer than the %d the procedure asks for" % (s["n"], EXPECTED_PULSES))
    return lines


def edges_path(log_path):
    base = log_path[:-4] if log_path.endswith(".log") else log_path
    return base + ".edges.csv"


def report(paths, out=None, replay=False):
    """Prints every run, the decision and the diagnostic; returns the verdict."""
    out = out or sys.stdout
    stats = []
    for p in paths:
        try:
            with open(p) as f:
                log = parse_log(f.read())
            with open(edges_path(p)) as f:
                pairs, info = parse_edges(f.read())
            s = run_stats(log, pairs, info, replay)
        except (OSError, AnalyseError) as e:
            raise AnalyseError("%s: %s" % (p, e))
        s["name"] = os.path.basename(p)
        stats.append(s)
        for line in describe(s["name"], s):
            print(line, file=out)
    decision, diag, verdict = decide(stats)
    print(decision, file=out)
    print(diag, file=out)
    return verdict


# ---- the scope ----

def first_rising(wf):
    """Time of a waveform's first rising edge at half its swing, or None (swing under 0.3 V, or no rising edge)."""
    v = wf["voltages_v"]
    lo, hi = min(v), max(v)
    if hi - lo < 0.3:
        return None
    for t, rising in hm.edges(wf["times_s"], v, level=(lo + hi) / 2.0, hysteresis=0.4 * (hi - lo)):
        if rising:
            return t
    return None


def is_clipped(wf, scale):
    """True when a sample reaches the edge of the usable vertical window (offset 0, hm.WINDOW_DIVS divisions each way);
    `scale` is the verified V/div."""
    limit = hm.WINDOW_DIVS * scale
    return max(wf["voltages_v"]) >= limit or min(wf["voltages_v"]) <= -limit


def prepare_scope(scope, scale_a, scale_b):
    """The HIL baseline on CH1 and CH2 (inversion off, DC, 20 MHz limit ...), read back and checked, then each channel's
    scale at offset 0, read back and checked. Returns the verified (scale_a, scale_b). Raises AnalyseError on any mismatch."""
    got = scope.baseline([1, 2])
    bad = hil_scope.baseline_mismatches(got, [1, 2])
    if bad:
        raise AnalyseError("the scope's baseline did not take: " + "; ".join(bad))
    verified = []
    for ch, want in ((1, scale_a), (2, scale_b)):
        try:
            got_scale, got_offset = scope.channel(ch, want, 0.0)
        except (TypeError, ValueError):
            raise AnalyseError("CH%d: the scope did not report its scale and offset" % ch)
        if not (math.isfinite(got_scale) and math.isfinite(got_offset)) or abs(got_scale - want) > 1e-3 * want or abs(got_offset) > 0.01 * want:
            raise AnalyseError("CH%d: the scope did not take %g V/div at offset 0 (it reads %g V/div, offset %g V)" % (ch, want, got_scale, got_offset))
        verified.append(got_scale)
    return verified[0], verified[1]


def capture(scope, pulses, out, timebase=2e-3, position=6e-3, trigger_level=1.0, scale_a=2.0, scale_b=5.0, period_ms=1000.0,
            timeout_s=None, max_bad=MAX_BAD_CAPTURES, clock=time.monotonic, log=print):
    """Single-shot captures until `pulses` pulses have both edges, appending `edge_a_s,edge_b_s` to `out` (a file object).
    Edge times are the capture's wall time since the first capture plus the edge's time in the capture, so differences are
    exact and the order and spacing of pulses are kept (peak-to-peak ignores the first second).

    The principle: every armed capture either yields a checked pair or counts against the run (`# bad,<reason>,..`): a
    failed arm, no trigger within the pulse period (`period_ms`, the same as timing_spike's --period-ms: a device that
    stopped pulsing), a scope error (ReplyError, transport), a missing edge, an unreadable or clipped waveform. The scope
    arms free-running, so an acquisition that triggered while arming (state "captured") is inspected like any other.
    After `max_bad` unusable captures, or `timeout_s` (default from the pulse count and period), the capture stops.
    The file ends with `# status,<complete|incomplete|failed|interrupted>,...`; only `complete` (the requested count kept)
    lets `report` use it. Returns {"kept", "bad"}; a configuration problem raises AnalyseError after the status is written."""
    period_s = period_ms * 1e-3
    if timeout_s is None:
        timeout_s = pulses * (2.0 * period_s + 3.0) + 60.0
    trigger_wait_s = 1.5 * period_s + 12.0 * timebase + 1.0
    counts = {"kept": 0, "bad": 0}
    out.write("# edge_a_s = CH1 (device A) rising edge, edge_b_s = CH2 (device B); timebase %g s/div; period %g ms\nedge_a_s,edge_b_s\n" %
              (timebase, period_ms))
    status = "interrupted"

    def bad(reason, why):
        counts["bad"] += 1
        out.write("# bad,%s,%s\n" % (reason, str(why).replace("\n", " ").replace(",", ";")))
        log("UNUSABLE capture (%s): %s" % (reason, why))

    try:
        scale_a, scale_b = prepare_scope(scope, scale_a, scale_b)
        start = clock()
        status = "incomplete,timeout"
        while counts["kept"] < pulses:
            if counts["bad"] >= max_bad:
                status = "incomplete,too_many_unusable_captures"
                break
            if clock() - start >= timeout_s:
                break
            try:
                arm = scope.arm(timebase, position, "CHAN1", "POS", trigger_level, True)
                if arm["state"] not in ("armed", "captured"):
                    bad("arm_failed", arm.get("why") or arm["state"])
                    continue
                if arm["state"] == "armed" and not scope.wait_stop(trigger_wait_s):
                    bad("no_trigger", "no pulse within %.1f s (the pulse period is %g ms): is timing_spike running, and --period-ms the same?" %
                        (trigger_wait_s, period_ms))
                    continue
                wall = clock() - start
                wa = scope.waveform(1, timebase)
                wb = scope.waveform(2, timebase)
            except (KeyboardInterrupt, SystemExit):
                raise
            except Exception as e:      # ScopeReplyError, transport errors: an armed capture that gave nothing
                bad("scope_error", "%s: %s" % (type(e).__name__, e))
                continue
            if wa.get("invalid") or wb.get("invalid"):
                bad("unreadable", wa.get("invalid") or wb.get("invalid"))
                continue
            if is_clipped(wa, scale_a) or is_clipped(wb, scale_b):
                which = ("1", "a") if is_clipped(wa, scale_a) else ("2", "b")
                bad("clipped", "CH%s reaches the edge of the screen; raise --scale-%s" % which)
                continue
            a, b = first_rising(wa), first_rising(wb)
            if a is None or b is None:
                which = "both" if a is None and b is None else ("a" if a is None else "b")
                bad("missing_" + which, "no rising edge on %s in the window (widen --timebase/--position, or check the patch)" %
                    {"both": "CH1 and CH2", "a": "CH1", "b": "CH2"}[which])
                continue
            out.write("%.9f,%.9f\n" % (wall + a, wall + b))
            out.flush()
            counts["kept"] += 1
            if counts["kept"] % 10 == 0:
                log("%d of %d pulses" % (counts["kept"], pulses))
        else:
            status = "complete"
    except AnalyseError as e:
        status = "failed,%s" % str(e).replace("\n", " ").replace(",", ";")
        raise
    except BaseException:
        status = "interrupted"
        raise
    finally:
        out.write("# status,%s,kept=%d,bad=%d,requested=%d\n" % (status, counts["kept"], counts["bad"], pulses))
        out.flush()
    return counts


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("capture", help="read pulse edges from the scope (CH1 = device A, CH2 = device B)")
    c.add_argument("--pulses", type=int, default=EXPECTED_PULSES)
    c.add_argument("--out", required=True, help="edges CSV to write (RUN.edges.csv beside RUN.log); must not exist")
    c.add_argument("--period-ms", type=float, default=1000.0, help="timing_spike's --period-ms (default 1000): a trigger that does not come within 1.5 periods is an unusable capture")
    c.add_argument("--timebase", type=float, default=2e-3, help="s/div (window 12 divisions; default 2e-3)")
    c.add_argument("--position", type=float, default=6e-3, help="scope :TIM:OFFS, s; the trigger sits 6 * timebase - position after the window's left edge (default 6e-3: 6 ms)")
    c.add_argument("--trigger-level", type=float, default=1.0, help="CH1 trigger level, V (default 1.0)")
    c.add_argument("--scale-a", type=float, default=2.0, help="CH1 V/div, offset 0 (default 2.0: +-7.6 V usable, the Clarett's line out)")
    c.add_argument("--scale-b", type=float, default=5.0, help="CH2 V/div, offset 0 (default 5.0: +-19 V usable; the ES-8 reaches about +8.4 V)")
    c.add_argument("--timeout", type=float, default=None, help="give up after this many seconds (default from --pulses and --period-ms)")
    r = sub.add_parser("report", help="statistics, decision and diagnostic over timing_spike logs")
    r.add_argument("logs", nargs="+", help="RUN.log files; RUN.edges.csv must sit beside each")
    r.add_argument("--replay", action="store_true", help="the edges files are hand-made CSVs without capture's status footer")
    args = ap.parse_args(argv)
    if args.cmd == "report":
        try:
            return {"KEEP": 0, "FALL BACK": 1, "INCONCLUSIVE": 3}[report(args.logs, replay=args.replay)]
        except AnalyseError as e:
            print("analyse: %s" % e, file=sys.stderr)
            return 2
    try:
        scope = hil_scope.Scope().open()
    except Exception as e:      # ScopeBusy, ScopeMissing, anything the connection raises
        print("analyse: scope: %s" % e, file=sys.stderr)
        return 2
    counts = None
    try:
        with open(args.out, "x") as f:
            counts = capture(scope, args.pulses, f, args.timebase, args.position, args.trigger_level, args.scale_a, args.scale_b,
                             args.period_ms, args.timeout)
    except FileExistsError:
        print("analyse: %s exists; refusing to overwrite it" % args.out, file=sys.stderr)
        return 2
    except AnalyseError as e:
        print("analyse: %s" % e, file=sys.stderr)
        return 2
    finally:
        scope.close()
    print("captured %d of %d pulses (%d unusable captures) into %s" % (counts["kept"], args.pulses, counts["bad"], args.out))
    if counts["bad"]:
        print("%d unusable captures: the report will call this run INCONCLUSIVE; fix the cause and repeat the run" % counts["bad"])
    return 0 if counts["kept"] == args.pulses and not counts["bad"] else 1


if __name__ == "__main__":
    sys.exit(main())
