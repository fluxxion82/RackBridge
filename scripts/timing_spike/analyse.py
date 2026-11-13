#!/usr/bin/env python3
"""Analysis of the M7 timing spike (docs/plans/2026-11-06-m7-module-chains.md, Task 9b; design section 13).

Two modes, both pure Python 3.9 (no device; `capture` needs the scope and imports it only when it runs):

  analyse.py capture --pulses 200 --out RUN.edges.csv
      Drives the scope (scripts/hil/hil_scope.py): the HIL baseline, then single-shot on CH1 rising, reads CH1 (device A's jack) and CH2
      (device B's), takes each channel's first rising edge at half its swing (scripts/hil/hil_measure.py's `edges`) and
      appends `edge_a_s,edge_b_s` per pulse. Run it with the rigol-mcp virtualenv's python (README.md).

  analyse.py timeline LOG1.log LOG2.log ...
      Task 9d: from `timing_spike --no-pulses` logs (inNow and the IOProc's entry time per cycle; no edges, no scope) prints
      the evidence statistics and `INNOW OUTCOME: 1 (no shift) | 2 (now and entry together) | 3 (now without entry)` or
      `NO EVIDENCE (...)`. Exit 0 outcomes 1 and 2, 1 outcome 3 (a plan revision), 3 NO EVIDENCE, 2 bad input.

  analyse.py overrun LOG.log
      From a `timing_spike --no-pulses --overrun-pct P` log: is inNow the scheduled start of a cycle or the IOProc's actual
      wake? Classifies the cycle after each deliberate overrun of device A and prints `INNOW IS: SCHEDULED | ACTUAL |
      SKIPS CYCLES (...) | MIXED/UNCLEAR (...)`. Exit 0 for the first three, 3 MIXED/UNCLEAR or no evidence, 2 bad input.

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
        self.end = {"A": {}, "B": {}}    # Task 9d footer: `# end,A,records,N,dropped,M`
        self.end_complete = None         # `# end,complete,1|0`; None without a footer
        self.rows = {"A": [], "B": []}
        self.has_now = False             # the header has Task 9d's now_valid, now_host_time, entry_host_time columns
        self.has_overrun = False         # the header has the overrun experiment's last column, `overrun`


def parse_log(text):
    log = Log()
    header = None
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        if line.startswith("#"):
            full = [x.strip() for x in line[1:].split(",")]
            if full[0] == "end":
                if len(full) >= 2 and full[1] in log.end and len(full) >= 6 and full[2] == "records" and full[4] == "dropped":
                    try:
                        log.end[full[1]] = {"records": int(full[3]), "dropped": int(full[5])}
                    except ValueError:
                        raise AnalyseError("line %d: malformed # end line" % n)
                elif len(full) >= 3 and full[1] == "complete":
                    log.end_complete = full[2] == "1"
                continue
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
            log.has_now = all(k in header for k in ("now_valid", "now_host_time", "entry_host_time"))
            log.has_overrun = log.has_now and "overrun" in header
            continue
        if len(cells) != len(header) or cells[0] not in log.rows:
            raise AnalyseError("line %d: malformed row" % n)
        try:
            d = dict(zip(header, cells))
            log.rows[cells[0]].append({
                "cycle": int(d["cycle"]), "valid": int(d["valid"]) != 0, "sample_time": float(d["sample_time"]),
                "host_time": int(d["host_time"]), "scalar": float(d["rate_scalar"]), "scalar_valid": int(d["scalar_valid"]) != 0,
                "frames": int(d["frames"]), "started_k": int(d["started_k"]), "started_frame": int(d["started_frame"]),
                "active_k": int(d["active_k"]), "written": int(d["written"]), "late": int(d["late"]),
                "now_valid": int(d["now_valid"]) != 0 if log.has_now else None,
                "now_host_time": int(d["now_host_time"]) if log.has_now else None,
                "entry_host_time": int(d["entry_host_time"]) if log.has_now else None,
                "overrun": int(d["overrun"]) if log.has_overrun else None})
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


# ---- Task 9d: inNow and the IOProc's own entry (the `timeline` subcommand) ----
#
# From a `timing_spike --no-pulses` log (no edges, no scope): is `inNow` shifted with the output stamps' late anchors, and does
# the IOProc's own wake follow it? Evidence, never a safety verdict (docs/plans/2026-11-06-m7-module-chains.md, Task 9d).

EXCURSION_US = 25.0          # an output residual beyond this is an outlier (the evidence document's section 1)
EPISODE_PEAK_US = 50.0       # an excursion with a peak beyond this is a late period (an episode)
OUTSIDE_GUARD = 8            # cycles around an excursion that are not "outside"
EPISODE_COVERAGE = 0.8       # share of an episode's cycles with a valid inNow, and ...
EPISODE_MIN_VALID = 8        # ... at least this many
MIN_OUTSIDE = 1000
NOW_FLOOR_US = 2.0           # T_now = max(2 us, 6 s)
Q_FLOOR_US = 10.0            # T_q = max(10 us, 6 s_q)
MAD_SCALE = 1.4826
BASELINE_BLOCK_S = 0.25
LOCAL_WINDOW_S = 1.0
MIN_CYCLE_SHARE = 0.95
MIN_NOW_VALID_SHARE = 0.99
MIN_SEGMENT_CYCLES = 16
OUTCOMES = {1: "no shift", 2: "now and entry together", 3: "now without entry"}
# inNow and the IOProc's entry shift late one cycle AFTER the output stamp and step back one cycle after it (the Clarett logs
# of 2026-11-10: lag +1). A step of now or entry is looked for at lags -1..+2 cycles from the output stamp's own step.
STEP_LAGS = (-1, 0, 1, 2)
LIVE_BUFFERS = (32, 64, 128, 256, 512)   # Live buffer sizes an end step is held against (FrameLock risk lines)


def median(v):
    s = sorted(v)
    n = len(s)
    if n == 0:
        raise ValueError("median of nothing")
    return s[n // 2] if n % 2 else 0.5 * (s[n // 2 - 1] + s[n // 2])


def percentile(v, q):
    """Linear-interpolated percentile (q in 0..100) of a list."""
    s = sorted(v)
    if not s:
        return float("nan")
    pos = (len(s) - 1) * q / 100.0
    lo = int(math.floor(pos))
    hi = min(lo + 1, len(s) - 1)
    return s[lo] + (s[hi] - s[lo]) * (pos - lo)


def scaled_mad(v, m):
    return MAD_SCALE * median([abs(x - m) for x in v])


def _line(xs, ys):
    """Least-squares (slope, intercept) of ys on xs, centred."""
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    slope = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx if sxx > 0 else 0.0
    return slope, my - slope * mx


def _baseline(x, y):
    """Medians of y in 0.25 s blocks, linearly interpolated at x."""
    blocks = {}
    for xv, yv in zip(x, y):
        blocks.setdefault(int(xv / BASELINE_BLOCK_S), []).append(yv)
    keys = sorted(blocks)
    cx = [(k + 0.5) * BASELINE_BLOCK_S for k in keys]
    cy = [median(blocks[k]) for k in keys]
    out, j = [], 0
    for xv in x:
        while j + 1 < len(cx) and cx[j + 1] <= xv:
            j += 1
        if xv <= cx[0] or len(cx) == 1:
            out.append(cy[0])
        elif xv >= cx[-1]:
            out.append(cy[-1])
        else:
            t = (xv - cx[j]) / (cx[j + 1] - cx[j])
            out.append(cy[j] + t * (cy[j + 1] - cy[j]))
    return out


def _local_fit(x, y, inlier, window):
    """For every point the least-squares line over the inlier points within +-window of x, evaluated at x (prefix sums:
    O(n)). A point whose window holds fewer than three inliers gets the mean of the inliers there (or 0)."""
    n = len(x)
    c0 = x[n // 2]
    pc, psx, psy, psxx, psxy = [0] * (n + 1), [0.0] * (n + 1), [0.0] * (n + 1), [0.0] * (n + 1), [0.0] * (n + 1)
    for i in range(n):
        w = 1 if inlier[i] else 0
        xc = x[i] - c0
        pc[i + 1] = pc[i] + w
        psx[i + 1] = psx[i] + w * xc
        psy[i + 1] = psy[i] + w * y[i]
        psxx[i + 1] = psxx[i] + w * xc * xc
        psxy[i + 1] = psxy[i] + w * xc * y[i]
    out = []
    lo = hi = 0
    for i in range(n):
        while x[lo] < x[i] - window:
            lo += 1
        while hi < n and x[hi] <= x[i] + window:
            hi += 1
        c = pc[hi] - pc[lo]
        sx, sy = psx[hi] - psx[lo], psy[hi] - psy[lo]
        sxx, sxy = psxx[hi] - psxx[lo], psxy[hi] - psxy[lo]
        den = c * sxx - sx * sx
        xi = x[i] - c0
        if c >= 3 and den > 1e-9 * max(1.0, c * sxx):
            slope = (c * sxy - sx * sy) / den
            out.append((sy - slope * sx) / c + slope * xi)
        else:
            out.append(sy / c if c else 0.0)
    return out


def timeline_reference(rows, tps):
    """The smooth output line of one device (the evidence document's section 1): per segment (split where the sample time
    breaks), host time against a global line on sample time, a baseline of 0.25 s medians, outliers at 25 us, then a local
    line over the inliers within +-1 s, outliers marked again against it and refitted twice.
    Returns (ref_us, out_res_us, h0, breaks): per row the reference host time and the output stamp's residual in microseconds
    from h0 (None for an invalid cycle or a segment under 16 cycles), and the breaks [(cycle, frames)] between consecutive
    cycles whose sample time does not continue."""
    n = len(rows)
    ref, res = [None] * n, [None] * n
    valid = [i for i, r in enumerate(rows) if r["valid"]]
    if not valid:
        return ref, res, 0, []
    h0 = rows[valid[0]]["host_time"]
    segs, cur, breaks = [], [], []
    for i in valid:
        if cur:
            p = rows[cur[-1]]
            gap = rows[i]["sample_time"] - (p["sample_time"] + p["frames"])
            if i != cur[-1] + 1 or abs(gap) > 0.5:
                if i == cur[-1] + 1:
                    breaks.append((rows[i]["cycle"], int(round(gap))))
                segs.append(cur)
                cur = []
        cur.append(i)
    segs.append(cur)
    for seg in segs:
        if len(seg) < MIN_SEGMENT_CYCLES:
            continue
        x = [(rows[i]["host_time"] - h0) / tps for i in seg]
        h = [(rows[i]["host_time"] - h0) * 1e6 / tps for i in seg]
        sm = [rows[i]["sample_time"] for i in seg]
        slope, icpt = _line(sm, h)
        glob = [icpt + slope * v for v in sm]
        y = [a - b for a, b in zip(h, glob)]
        base = _baseline(x, y)
        inl = [abs(a - b) <= EXCURSION_US for a, b in zip(y, base)]
        pred = _local_fit(x, y, inl, LOCAL_WINDOW_S)
        for _ in range(2):
            inl = [abs(a - b) <= EXCURSION_US for a, b in zip(y, pred)]
            pred = _local_fit(x, y, inl, LOCAL_WINDOW_S)
        for k, i in enumerate(seg):
            ref[i] = glob[k] + pred[k]
            res[i] = y[k] - pred[k]
    return ref, res, h0, breaks


def _step(res, k0, back):
    """The largest one-cycle step of a residual series near cycle k0, the output stamp's own step (its first cycle back from
    a late period, or its first late cycle): over the lags l in STEP_LAGS, res[k-1] - res[k] (back) or res[k] - res[k-1]
    (onset) with k = k0 + l. Returns (step, lag), or (None, None) when a cycle of the window is out of range or has no value
    (the step could sit exactly there)."""
    lo, hi = k0 + min(STEP_LAGS) - 1, k0 + max(STEP_LAGS)
    if lo < 0 or hi >= len(res) or any(res[k] is None for k in range(lo, hi + 1)):
        return None, None
    best = None
    for l in STEP_LAGS:
        k = k0 + l
        v = res[k - 1] - res[k] if back else res[k] - res[k - 1]
        if best is None or v > best[0]:
            best = (v, l)
    return best


def timeline_device(rows, rate, buffer_frames, tps):
    """The Task 9d statistics of one device, or an {"error": reason} when the run cannot support them."""
    n = len(rows)
    ref, ores, h0, breaks = timeline_reference(rows, tps)
    ana = [i for i in range(n) if ref[i] is not None]
    # Excursions (maximal runs of consecutive analysable cycles beyond 25 us), episodes (peak beyond 50 us), and the cycles
    # that are not outside: excursions and the 8 cycles around them.
    excursions, run = [], []
    for i in ana:
        if abs(ores[i]) > EXCURSION_US:
            if run and i != run[-1] + 1:
                excursions.append(run)
                run = []
            run.append(i)
        elif run:
            excursions.append(run)
            run = []
    if run:
        excursions.append(run)
    excluded = [False] * n
    for e in excursions:
        for i in range(max(0, e[0] - OUTSIDE_GUARD), min(n, e[-1] + OUTSIDE_GUARD + 1)):
            excluded[i] = True
    r_now, r_entry, q = [None] * n, [None] * n, [None] * n
    for i in ana:
        r = rows[i]
        r_entry[i] = (r["entry_host_time"] - h0) * 1e6 / tps - ref[i]
        if r["now_valid"]:
            r_now[i] = (r["now_host_time"] - h0) * 1e6 / tps - ref[i]
            q[i] = (r["entry_host_time"] - r["now_host_time"]) * 1e6 / tps
    # entry - now of EVERY cycle with a valid inNow, with or without a smooth reference (a short segment, an invalid output
    # stamp): the outcome-3 override and the printed range use all of them.
    q_every = [(r["entry_host_time"] - r["now_host_time"]) * 1e6 / tps for r in rows if r["now_valid"]]
    outside = [i for i in ana if not excluded[i]]
    outside_valid = [i for i in outside if r_now[i] is not None]
    episodes = [{"rows": e, "peak": max(abs(ores[i]) for i in e), "cycle": rows[e[0]]["cycle"]} for e in excursions]
    episodes = [ep for ep in episodes if ep["peak"] > EPISODE_PEAK_US]
    # Steps of now and entry at each late period's onset and end, wherever they sit within STEP_LAGS of the output stamp's.
    for ep in episodes:
        s, b = ep["rows"][0], ep["rows"][-1] + 1
        ep["end_now"], ep["end_lag"] = _step(r_now, b, True)
        ep["end_entry"], _ = _step(r_entry, b, True)
        ep["onset_now"], ep["onset_lag"] = _step(r_now, s, False)
        ep["onset_entry"], _ = _step(r_entry, s, False)
    # The device's lag: the commonest lag of the now steps that stand out (beyond 50 us); 0 when none does. The episode's own
    # now and entry cycles are its output cycles moved by it (inNow's late cycles, not the output stamp's).
    lags = [ep[k + "_lag"] for ep in episodes for k in ("end", "onset")
            if ep[k + "_now"] is not None and ep[k + "_now"] > EPISODE_PEAK_US]
    lag = max(sorted(set(lags)), key=lags.count) if lags else 0
    for ep in episodes:
        ep["now_rows"] = [i + lag for i in ep["rows"] if 0 <= i + lag < n]
        ep["valid"] = [i for i in ep["now_rows"] if r_now[i] is not None]
        ep["qualified"] = len(ep["valid"]) >= EPISODE_MIN_VALID and len(ep["valid"]) >= EPISODE_COVERAGE * len(ep["rows"])
    out = {"cycles": n, "analysable": len(ana), "breaks": breaks, "episodes": episodes, "outside": len(outside),
           "outside_valid": len(outside_valid), "buffer_us": buffer_frames / rate * 1e6, "lag": lag, "step_lags": lags}
    # The largest one-cycle step back anywhere in the run (between consecutive cycles with values), e.g. between two stacked
    # late periods inside one episode, or a single late inNow outside any: (step, cycle after it) or None.
    for key, res in (("back_now", r_now), ("back_entry", r_entry)):
        out[key] = max(((res[k - 1] - res[k], rows[k]["cycle"]) for k in range(1, n)
                        if res[k] is not None and res[k - 1] is not None), default=None)
    out["steps"] = [ep["end_now"] for ep in episodes]
    out["entry_steps"] = [ep["end_entry"] for ep in episodes]
    out["onset_steps"] = [ep["onset_now"] for ep in episodes]
    out["entry_onset_steps"] = [ep["onset_entry"] for ep in episodes]
    if len(outside_valid) < MIN_OUTSIDE:
        out["error"] = "outside: fewer than %d valid cycles (%d)" % (MIN_OUTSIDE, len(outside_valid))
        return out
    rn = [r_now[i] for i in outside_valid]
    m = median(rn)
    t_now = max(NOW_FLOOR_US, 6.0 * scaled_mad(rn, m))
    qs = [q[i] for i in outside_valid]
    mq = median(qs)
    t_q = max(Q_FLOOR_US, 6.0 * scaled_mad(qs, mq))
    out.update(m=m, T_now=t_now, m_q=mq, T_q=t_q)
    for ep in episodes:
        if ep["qualified"]:
            ep["shift"] = median([r_now[i] for i in ep["valid"]]) - m
            ep["dq"] = median([q[i] for i in ep["valid"]]) - mq
            ep["shifted"] = abs(ep["shift"]) > t_now
            ep["followed"] = abs(ep["dq"]) <= t_q
        else:
            ep["shift"] = ep["dq"] = None
            ep["shifted"] = ep["followed"] = False
    # Entry's residual (minus its median over the outside cycles) and now's, outside and inside the episodes (inside: each
    # episode's now cycles, its output cycles moved by the lag).
    me = median([r_entry[i] for i in outside])
    inside = [i for ep in episodes for i in ep["now_rows"]]
    out["entry_all"] = [r_entry[i] - me for i in ana]            # the headline: every eligible cycle, guards included
    out["entry_outside"] = [r_entry[i] - me for i in outside]
    out["entry_inside"] = [r_entry[i] - me for i in inside if r_entry[i] is not None]
    out["now_outside"] = [r_now[i] - m for i in outside_valid]
    out["now_inside"] = [r_now[i] - m for i in inside if r_now[i] is not None]
    out["q"] = q_every
    out["q_negative"] = sum(1 for v in q_every if v < 0)
    return out


def timeline_validity(log):
    """Reasons the log cannot be evidence ([] when it can), the first being the first failed check."""
    if not log.has_now:
        return ["inNow not logged"]
    why = []
    if log.end_complete is None:
        why.append("no footer: the log is cut short or from an older tool")
    elif not log.end_complete:
        why.append("the footer does not say complete (the run stopped early: Ctrl-C or an error)")
    try:
        rate = run_value(log, "rate")
        seconds = run_value(log, "seconds")
        buffers = {d: fact(log, d, "buffer") for d in ("A", "B")}
    except AnalyseError as e:
        return why + [str(e)]
    for dev in ("A", "B"):
        rows = log.rows[dev]
        expect = rate / buffers[dev] * seconds
        if len(rows) < MIN_CYCLE_SHARE * expect:
            why.append("%s: %d cycles, fewer than 95 %% of the %.0f that %g s implies" % (dev, len(rows), expect, seconds))
        end = log.end.get(dev) or {}
        if "records" not in end or "dropped" not in end:
            why.append("%s: no well-formed # end footer (records and dropped)" % dev)
        else:
            if end["dropped"] != 0:
                why.append("%s: %d records dropped" % (dev, end["dropped"]))
            if end["records"] != len(rows):
                why.append("%s: the footer says %s records, the log has %d" % (dev, end["records"], len(rows)))
        gaps = [r["cycle"] for i, r in enumerate(rows) if r["cycle"] != i]
        if gaps:
            why.append("%s: cycle numbers are not consecutive (first gap at row %d)" % (dev, gaps[0]))
    for dev in ("A", "B"):
        rows = log.rows[dev]
        share = 100.0 * sum(1 for r in rows if r["now_valid"]) / len(rows) if rows else 0.0
        if rows and share < 100.0 * MIN_NOW_VALID_SHARE:
            why.append("%s: inNow valid in %.0f %% of cycles" % (dev, share))
        if not rows:
            why.append("%s: no cycle rows" % dev)
    return why


def timeline_log(log):
    """Evaluates one log. {"reasons": [...]} when it is not evidence; otherwise {"outcome": 1|2|3, "devices": {...}, "lines": [...]}."""
    why = timeline_validity(log)
    if why:
        return {"reasons": why}
    tps = run_value(log, "ticks_per_second")
    rate = run_value(log, "rate")
    seconds = run_value(log, "seconds")
    devs, lines, notes = {}, [], []
    for dev in ("A", "B"):
        d = timeline_device(log.rows[dev], rate, fact(log, dev, "buffer"), tps)
        devs[dev] = d
        for cycle, frames in d["breaks"]:
            notes.append("sample-time break on %s at cycle %d (%+d frames)" % (dev, cycle, frames))
    if not any(ep["qualified"] for d in devs.values() for ep in d["episodes"]):
        n_eps = sum(len(d["episodes"]) for d in devs.values())
        r = "no late period with valid inNow"
        if n_eps == 0:
            r += ": none in %g s; run 900 s, or repeat; Task 9b saw one every 33 s on average" % seconds
        return {"reasons": [r], "notes": notes}
    for dev in ("A", "B"):
        if "error" in devs[dev]:
            return {"reasons": ["%s: %s" % (dev, devs[dev]["error"])], "notes": notes}
    shifted = [ep for d in devs.values() for ep in d["episodes"] if ep["qualified"] and ep["shifted"]]
    negative = sum(d["q_negative"] for d in devs.values())
    if negative or any(not ep["followed"] for ep in shifted):
        outcome = 3
    elif shifted:
        outcome = 2
    else:
        outcome = 1
    for dev in ("A", "B"):
        d = devs[dev]
        eo, ei = d["entry_outside"], d["entry_inside"]
        allv = d["entry_all"]

        def rms(v):
            return math.sqrt(sum(x * x for x in v) / len(v)) if v else float("nan")

        def pp(v):
            return max(v) - min(v) if v else float("nan")

        def pct(v):
            return "p0.1 %.1f p1 %.1f p50 %.1f p99 %.1f p99.9 %.1f max %.1f" % tuple(
                [percentile(v, x) for x in (0.1, 1, 50, 99, 99.9)] + [max(v) if v else float("nan")])
        qs = d["q"]
        steps = d["steps"]
        measured = [x for x in steps if x is not None]
        above = sum(1 for x in measured if x > d["buffer_us"])
        qual = [ep for ep in d["episodes"] if ep["qualified"]]
        sh = [ep for ep in qual if ep["shifted"]]
        fo = [ep for ep in sh if ep["followed"]]
        def dist(v):
            m = [x for x in v if x is not None]
            if not m:
                return "none measured"
            return "max %.1f p90 %.1f median %.1f min %.1f us (%d measured, %d not)" % (
                max(m), percentile(m, 90), median(m), min(m), len(m), len(v) - len(m))
        lines.append(
            "INNOW %s: entry jitter rms %.1f us, p-p %.1f us (standalone proxy); now residual rms %.1f us; T_now %.1f us, T_q %.1f us; "
            "episodes %d (%d qualified, %d shifted, %d of them followed); entry - now min %.1f us, negative in %d cycles; "
            "end steps of inNow: max %.1f us, median %.1f us against buffer %.1f us (%d above, %d not measured)" % (
                dev, rms(allv), pp(allv), rms(d["now_outside"] + d["now_inside"]), d["T_now"], d["T_q"], len(d["episodes"]),
                len(qual), len(sh), len(fo), min(qs), d["q_negative"], max(measured) if measured else float("nan"),
                median(measured) if measured else float("nan"), d["buffer_us"], above, len(steps) - len(measured)))
        lines.append("  %s the entry jitter is a standalone proxy: this tool's IOProc with Live closed. It does not measure Live's scheduling, "
                     "the graph work before ProcessBlock or block splitting, so it is a standalone proxy, neither an upper nor a lower bound on Live's ProcessBlock jitter; the real "
                     "number needs a measurement inside Live." % dev)
        lines.append("  %s entry residual outside episodes (%d cycles): rms %.1f us, p-p %.1f us; %s" % (
            dev, len(eo), rms(eo), pp(eo), pct(eo)))
        lines.append("  %s entry residual inside episodes (%d cycles): rms %.1f us, p-p %.1f us; %s" % (
            dev, len(ei), rms(ei), pp(ei), pct(ei) if ei else "none"))
        no, ni = d["now_outside"], d["now_inside"]
        lines.append("  %s now residual outside episodes: rms %.1f us, p-p %.1f us; %s" % (dev, rms(no), pp(no), pct(no)))
        lines.append("  %s now residual inside episodes: rms %.1f us, p-p %.1f us; %s" % (dev, rms(ni), pp(ni), pct(ni) if ni else "none"))
        lines.append("  %s entry - now: min %.1f p0.1 %.1f median %.1f p99.9 %.1f max %.1f us, %d negative" % (
            dev, min(qs), percentile(qs, 0.1), percentile(qs, 50), percentile(qs, 99.9), max(qs), d["q_negative"]))
        if d["episodes"]:
            lc = d["step_lags"]
            lines.append("  %s steps at a late period's end (back) and onset, each the largest one-cycle step within %+d..%+d cycles "
                         "of the output stamp's; lag of the now steps beyond %.0f us: %s; now and entry cycles of an episode taken "
                         "at lag %+d" % (dev, min(STEP_LAGS), max(STEP_LAGS), EPISODE_PEAK_US,
                                         ", ".join("%+d in %d" % (l, lc.count(l)) for l in sorted(set(lc))) or "none", d["lag"]))
            lines.append("  %s end step of inNow: %s" % (dev, dist(steps)))
            lines.append("  %s end step of entry: %s" % (dev, dist(d["entry_steps"])))
            lines.append("  %s onset step of inNow: %s" % (dev, dist(d["onset_steps"])))
            lines.append("  %s onset step of entry: %s" % (dev, dist(d["entry_onset_steps"])))

        for key, what in (("back_now", "inNow"), ("back_entry", "entry")):
            if d[key] is not None:
                lines.append("  %s largest one-cycle step back of %s anywhere in the run: %.1f us, into cycle %d" % (
                    dev, what, d[key][0], d[key][1]))

        def fmt(x):
            return "n/m" if x is None else "%.0f" % x
        for ep in d["episodes"]:
            st = "end step now %s entry %s us" % (fmt(ep["end_now"]), fmt(ep["end_entry"]))
            if ep["qualified"]:
                lines.append("  %s episode at cycle %d (%d cycles): output peak D %.0f us, shift %+.1f us, dq %+.1f us, %s: %s, %s" % (
                    dev, ep["cycle"], len(ep["rows"]), ep["peak"], ep["shift"], ep["dq"], st,
                    "shifted" if ep["shifted"] else "not shifted", "followed" if ep["followed"] else "not followed"))
            else:
                lines.append("  %s episode at cycle %d (%d cycles): output peak D %.0f us, %s, not qualified (%d valid inNow cycles)" % (
                    dev, ep["cycle"], len(ep["rows"]), ep["peak"], st, len(ep["valid"])))
        # FrameLock risk: raw inNow (or the wake) stepping back by more than one buffer period at a late period's end.
        worst = max([x for x in steps + d["entry_steps"] if x is not None], default=None)
        if worst is not None:
            if worst > d["buffer_us"]:
                lines.append("  %s FrameLock risk at this run's own buffer (%.0f us): inNow or the entry steps back up to %.0f us at a "
                             "late period's end (%d of %d inNow end steps above): Gate D at this buffer size" % (
                                 dev, d["buffer_us"], worst, above, len(measured)))
            for frames in LIVE_BUFFERS:
                period = frames / rate * 1e6
                if worst > period:
                    lines.append("  %s FrameLock risk at Live buffer %d frames (%.0f us at %g Hz): inNow or the entry steps back up to "
                                 "%.0f us at a late period's end, more than one buffer (%d of %d inNow end steps above): Gate D at "
                                 "this buffer size" % (dev, frames, period, rate, worst, sum(1 for x in measured if x > period),
                                                       len(measured)))
    return {"outcome": outcome, "devices": devs, "lines": lines, "notes": notes}


def timeline_report(paths, out=None):
    """Prints each log's evidence and the outcome line; returns the outcome (1, 2, 3) or None for NO EVIDENCE."""
    out = out or sys.stdout
    outcomes, first_reason, lacking = [], None, 0
    for p in paths:
        try:
            with open(p) as f:
                log = parse_log(f.read())
        except (OSError, AnalyseError) as e:
            raise AnalyseError("%s: %s" % (p, e))
        res = timeline_log(log)
        name = os.path.basename(p)
        for note in res.get("notes", []):
            print("%s: %s" % (name, note), file=out)
        if "reasons" in res:
            lacking += 1
            first_reason = first_reason or res["reasons"][0]
            print("%s: INNOW: NO EVIDENCE (%s)" % (name, res["reasons"][0]), file=out)
            for r in res["reasons"][1:]:
                print("  also: %s" % r, file=out)
            continue
        outcomes.append(res["outcome"])
        print("%s:" % name, file=out)
        for line in res["lines"]:
            print(line, file=out)
        print("%s: INNOW OUTCOME: %d (%s)" % (name, res["outcome"], OUTCOMES[res["outcome"]]), file=out)
    if not outcomes:
        print("INNOW OUTCOME: NO EVIDENCE (%s)" % first_reason, file=out)
        return None
    if lacking:
        print("note: %d of %d logs gave no evidence and contribute nothing; repeat them" % (lacking, len(paths)), file=out)
    top = max(outcomes)
    print("INNOW OUTCOME: %d (%s)" % (top, OUTCOMES[top]), file=out)
    return top


# ---- the overrun experiment (the `overrun` subcommand) ----
#
# `timing_spike --no-pulses --overrun-pct p` makes device A's IOProc spin, on every n-th cycle K after a warm-up, until host time
# now_K + (1 + p) P (P = buffer / rate). inNow and the IOProc's wake coincide unless a cycle overruns; the cycle after K tells
# which of the two inNow is: SCHEDULED (now_{K+1} - now_K = P, the wake p P after it), ACTUAL (now_{K+1} is the late wake
# itself), or the HAL skips cycles (the sample time jumps).

OVERRUN_TOL_US = 100.0       # classification tolerance
OVERRUN_MIN_CLASSIFIED = 10  # fewer classified overrun cycles than this is UNCLEAR
OVERRUN_DOMINANT = 0.9       # a verdict needs this share of the classified cycles in one class
OVERRUN_EPISODE_GUARD = 2    # cycles around a late anchor episode whose overruns are excluded
OVERRUN_CLASSES = ("SCHEDULED", "ACTUAL", "SKIPPED", "OTHER")


def overrun_log(log):
    """Evaluates one overrun log: {"reasons": [...]} when it cannot, otherwise the per-cycle measurements, the counts per class,
    the exclusions and the verdict line."""
    if not log.has_now:
        return {"reasons": ["inNow not logged (a Task 9b log)"]}
    if not log.has_overrun:
        return {"reasons": ["overrun not logged (a log without the overrun column)"]}
    try:
        tps = run_value(log, "ticks_per_second")
        rate = fact(log, "A", "rate")
        buf = fact(log, "A", "buffer")
        pct = fact(log, "A", "overrun_pct")
    except AnalyseError as e:
        return {"reasons": [str(e)]}
    rows = log.rows["A"]
    if not rows:
        return {"reasons": ["A: no cycle rows"]}
    P = buf / rate * 1e6
    p = pct / 100.0
    target = (1.0 + p) * P

    def us(a, b):
        return (a - b) * 1e6 / tps
    # Late anchor episodes of the output stamp (the timeline's detection); each blocks its cycles, the lag-shifted now cycles,
    # and 2 cycles either side.
    dev = timeline_device(rows, rate, buf, tps)
    lag = dev["lag"]
    blocked = set()
    for ep in dev["episodes"]:
        lo = ep["rows"][0] + min(0, lag) - OVERRUN_EPISODE_GUARD
        hi = ep["rows"][-1] + max(0, lag) + OVERRUN_EPISODE_GUARD
        blocked.update(range(lo, hi + 1))
    ks = [i for i, r in enumerate(rows) if r["overrun"]]
    cycles, excl_ep, excl_inv, self_caused = [], 0, 0, 0
    episode_starts = [ep["rows"][0] for ep in dev["episodes"]]
    for k in ks:
        if k + 2 >= len(rows) or any(rows[k + j]["cycle"] != rows[k]["cycle"] + j for j in (1, 2)) or not all(
                rows[k + j]["valid"] and rows[k + j]["now_valid"] and not rows[k + j]["overrun"] for j in (1, 2)) or not (
                rows[k]["valid"] and rows[k]["now_valid"]):
            excl_inv += 1
            continue
        if any(k + j in blocked for j in (0, 1, 2)):
            excl_ep += 1
            if any(k <= s <= k + 2 for s in episode_starts):
                self_caused += 1
            continue
        a, b, c = rows[k], rows[k + 1], rows[k + 2]
        m = {"cycle": a["cycle"], "spin_end": target,
             "entry_next_vs_now_k": us(b["entry_host_time"], a["now_host_time"]),
             "d_now": us(b["now_host_time"], a["now_host_time"]),
             "entry_next_vs_now": us(b["entry_host_time"], b["now_host_time"]),
             "st1": int(round(b["sample_time"] - a["sample_time"])), "st2": int(round(c["sample_time"] - b["sample_time"])),
             "d_now2": us(c["now_host_time"], b["now_host_time"]), "frames": a["frames"]}
        if m["st1"] != a["frames"]:
            m["cls"] = "SKIPPED"
            m["skipped_frames"] = m["st1"] - a["frames"]
            m["grid_offset"] = m["d_now"] - round(m["d_now"] / P) * P
        elif abs(m["d_now"] - P) <= OVERRUN_TOL_US:
            m["cls"] = "SCHEDULED"
        elif abs(m["entry_next_vs_now"]) <= OVERRUN_TOL_US and m["d_now"] >= target - OVERRUN_TOL_US:
            m["cls"] = "ACTUAL"
        else:
            m["cls"] = "OTHER"
        cycles.append(m)
    counts = {k: sum(1 for m in cycles if m["cls"] == k) for k in OVERRUN_CLASSES}
    total = len(cycles)
    top = max(OVERRUN_CLASSES, key=lambda k: counts[k])
    summary = ", ".join("%s %d" % (k, counts[k]) for k in OVERRUN_CLASSES)
    if total < OVERRUN_MIN_CLASSIFIED:
        verdict, line = None, "INNOW IS: MIXED/UNCLEAR (only %d classified overrun cycles, need %d)" % (total, OVERRUN_MIN_CLASSIFIED)
    elif counts[top] < OVERRUN_DOMINANT * total or top == "OTHER":
        verdict, line = None, "INNOW IS: MIXED/UNCLEAR (%s of %d)" % (summary, total)
    elif top == "SKIPPED":
        sk = [m for m in cycles if m["cls"] == "SKIPPED"]
        verdict = "SKIPPED"
        line = "INNOW IS: SKIPS CYCLES (%d of %d; skipped frames median %d; now_{K+1} - now_K median %.1f us = %.2f P, %.1f us off the P grid)" % (
            len(sk), total, int(median([m["skipped_frames"] for m in sk])), median([m["d_now"] for m in sk]),
            median([m["d_now"] for m in sk]) / P, median([m["grid_offset"] for m in sk]))
    else:
        verdict, line = top, "INNOW IS: %s (%d of %d)" % (top, counts[top], total)
    return {"cycles": cycles, "counts": counts, "verdict": verdict, "line": line, "P": P, "pct": pct, "target": target,
            "overruns": len(ks), "excluded_episode": excl_ep, "excluded_invalid": excl_inv, "self_caused": self_caused,
            "episodes": len(dev["episodes"]), "lag": lag}


def overrun_report(path, out=None):
    """Prints one overrun log's evaluation; returns the verdict (SCHEDULED, ACTUAL, SKIPPED) or None (unclear, no evidence)."""
    out = out or sys.stdout
    try:
        with open(path) as f:
            log = parse_log(f.read())
    except (OSError, AnalyseError) as e:
        raise AnalyseError("%s: %s" % (path, e))
    name = os.path.basename(path)
    r = overrun_log(log)
    if "reasons" in r:
        print("%s: INNOW IS: MIXED/UNCLEAR (no evidence: %s)" % (name, "; ".join(r["reasons"])), file=out)
        return None
    if log.end_complete is not True:
        print("%s: note: the footer does not say complete (the run stopped early); the cycles logged are still used" % name, file=out)
    print("%s: A buffer period P %.1f us, overrun %g %%: spin until now_K + %.1f us; %d overrun cycles, %d excluded within %d cycles "
          "of a late anchor episode (%d episodes, lag %+d; %d of the excluded start an episode themselves), %d excluded for an "
          "invalid or missing K, K+1 or K+2" % (name, r["P"], r["pct"], r["target"], r["overruns"], r["excluded_episode"],
                                               OVERRUN_EPISODE_GUARD, r["episodes"], r["lag"], r["self_caused"],
                                               r["excluded_invalid"]), file=out)
    keys = (("spin_end", "spin end - now_K"), ("entry_next_vs_now_k", "entry_{K+1} - now_K"), ("d_now", "now_{K+1} - now_K"),
            ("entry_next_vs_now", "entry_{K+1} - now_{K+1}"), ("d_now2", "now_{K+2} - now_{K+1}"))
    for cls in OVERRUN_CLASSES:
        ms = [m for m in r["cycles"] if m["cls"] == cls]
        if not ms:
            print("  %s: 0" % cls, file=out)
            continue
        med = "; ".join("%s %.1f us" % (label, median([m[k] for m in ms])) for k, label in keys)
        st = "sample step K->K+1 median %d, K+1->K+2 median %d frames" % (median([m["st1"] for m in ms]), median([m["st2"] for m in ms]))
        extra = ""
        if cls == "SKIPPED":
            extra = "; skipped frames median %d; now_{K+1} off the P grid from K median %.1f us" % (
                median([m["skipped_frames"] for m in ms]), median([m["grid_offset"] for m in ms]))
        print("  %s: %d; medians: %s; %s%s" % (cls, len(ms), med, st, extra), file=out)
    odd = [m for m in r["cycles"] if m["cls"] in ("SKIPPED", "OTHER")]
    for m in odd[:10]:
        print("  %s at cycle %d: now_{K+1} - now_K %.1f us, entry_{K+1} - now_{K+1} %.1f us, sample steps %d, %d frames" % (
            m["cls"], m["cycle"], m["d_now"], m["entry_next_vs_now"], m["st1"], m["st2"]), file=out)
    if len(odd) > 10:
        print("  ... %d more SKIPPED or OTHER cycles" % (len(odd) - 10), file=out)
    print("%s: %s" % (name, r["line"]), file=out)
    return r["verdict"]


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
    t = sub.add_parser("timeline", help="Task 9d: inNow and the IOProc's entry time against the late anchors, from --no-pulses logs")
    t.add_argument("logs", nargs="+", help="timing_spike --no-pulses logs (no edges, no scope)")
    o = sub.add_parser("overrun", help="is inNow the scheduled start or the actual wake? From a --no-pulses --overrun-pct log")
    o.add_argument("log", help="timing_spike --no-pulses --overrun-pct log")
    args = ap.parse_args(argv)
    if args.cmd == "overrun":
        try:
            verdict = overrun_report(args.log)
        except AnalyseError as e:
            print("analyse: %s" % e, file=sys.stderr)
            return 2
        return 3 if verdict is None else 0
    if args.cmd == "report":
        try:
            return {"KEEP": 0, "FALL BACK": 1, "INCONCLUSIVE": 3}[report(args.logs, replay=args.replay)]
        except AnalyseError as e:
            print("analyse: %s" % e, file=sys.stderr)
            return 2
    if args.cmd == "timeline":
        try:
            outcome = timeline_report(args.logs)
        except AnalyseError as e:
            print("analyse: %s" % e, file=sys.stderr)
            return 2
        return {None: 3, 1: 0, 2: 0, 3: 1}[outcome]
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
