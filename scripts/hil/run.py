#!/usr/bin/env python3
"""RackBridge hardware test rig orchestrator (docs/plans/2026-10-28-hil-rig.md, Phase B/C).

Real runs (Live closed, only the scope patched): ~/Development/tools/rigol-mcp/.venv/bin/python
scripts/hil/run.py --out <scratch dir>. --list, --dry-run and the unit tests need no scope, no rb_hil hardware run
and no rigol_mcp import, and run on Python 3.9.

M7 Task 15a, Gate D (docs/testing/m7-live-checklist.md section T), CH1 on Clarett out 1 (the click), CH2 on ES-8 out 1
(RackBridge's clock):
  run.py --timing-live [--buffers 64,256] [--rates 44100,48000] [--device-trim-ms T] [--measure-trim] [--edges 200]
      Part 1, Live closed: rb_hil as Live on topology A (fixtures/config-topology-a.json), one run per ES-8 buffer and
      rate, the host's buffer 256; the counters from the snapshots. --measure-trim: one run (ES-8 256 at 48 kHz) that
      prints the deviceTrimMs to set.
  run.py --timing-scope --label LABEL [--snapshots-log FILE] [--live-buffer N] [--common-delay-ms X] [--edges 200]
      Part 2, real Live playing its click: no host; instance LABEL's snapshots from the plug-in's snapshots log (logging
      on before the instance loads) over the capture, judged by the same rules as one steady run. --edges-from FILE
      re-evaluates the edges a scope run saved (no scope).
  run.py --restart-check --label LABEL --at YYYY-MM-DDTHH:MM:SS[.f] [--for 60]
      Checklist T7: a deliberate restart (a buffer or latency change, Restart audio) at --at, from the snapshots log:
      exactly one engine restart, locked again within 6 s (hil_measure.RELOCK_MAX_S), then an ordinary steady run (hil_measure.evaluate_restart).
  Fail-closed: hil_measure.validate_timing builds the only record a pass can come from; evidence that is missing,
  non-finite, short or inconsistent is "incomplete", rb_hil's faults and missing or duplicated clock edges "fail".
"""

import argparse
import datetime
import gzip
import json
import math
import os
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import hil_cases  # noqa: E402
import hil_host  # noqa: E402
import hil_measure as hm  # noqa: E402
import hil_report  # noqa: E402
import hil_scope  # noqa: E402

REPO = hil_cases.REPO
EXIT_OK, EXIT_FAIL, EXIT_USAGE, EXIT_REFUSED, EXIT_FATAL = 0, 1, 2, 3, 4


class RunnerTerminated(BaseException):
    """SIGTERM or SIGHUP reached the runner (Task 15a fixes 8): raised in the main thread so every finally runs (rb_hil
    told to stop, its stdin closed, waited for, the report written). A BaseException: no `except Exception` swallows it."""


def install_termination_handlers():
    """SIGTERM and SIGHUP raise RunnerTerminated (SIGINT already raises KeyboardInterrupt)."""
    def handler(signum, frame):
        raise RunnerTerminated("signal %d" % signum)
    for sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, handler)


class Refused(Exception):
    """Preflight refused the run (exit 3)."""


class Fatal(Exception):
    """A fatal case failed: setup, probe or transfer (exit 4)."""


def now_iso():
    return datetime.datetime.now().astimezone().isoformat(timespec="seconds")


def parse_args(argv):
    p = argparse.ArgumentParser(description="RackBridge hardware test rig")
    p.add_argument("--out", help="report directory (outside the repo); default $TMPDIR/rackbridge-hil-<time>")
    p.add_argument("--case", help="one case name or a group name")
    p.add_argument("--list", action="store_true")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--survey", type=int, choices=range(1, 9), metavar="OUT", help="survey ES-8 output 1-8 with CH1")
    p.add_argument("--es5-map", type=int, choices=range(1, 9), metavar="N", help="map ES-5 gate jack N with CH1")
    p.add_argument("--es5-gates", type=int, choices=range(1, 9), metavar="N", help="run gate and clock checks on ES-5 gate N")
    p.add_argument("--check-trim", action="store_true", help="with --survey, check the owner trim against nominal -5/0/+5 V")
    p.add_argument("--survey-table", help="merge survey, trim-check or ES-5 rows into PATH.md and PATH.json outside the repo")
    p.add_argument("--ch2", action="store_true", help="CH2 is patched to ES-8 out 2")
    p.add_argument("--ch2-es5", type=int, choices=range(1, 9), metavar="M",
                   help="with --es5-map or --es5-gates, CH2 is on ES-5 gate jack M (--es5-gates: M = N+1)")
    p.add_argument("--loopback", action="store_true",
                   help="ES-8 out 2 is patched into ES-8 in 1 (M4: the loopback group; the inputs need the microphone "
                        "permission of the terminal that runs rb_hil)")
    p.add_argument("--tol-scale", type=float, default=1.0)
    p.add_argument("--bundle", default=os.path.expanduser("~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3"))
    p.add_argument("--rb-hil", default=os.path.join(REPO, "RackBridge/tests/build/rb_hil"))
    p.add_argument("--rate", type=float, default=44100.0, help="dry run only")
    p.add_argument("--block", type=int, default=512, help="dry run only")
    p.add_argument("--no-build", action="store_true")
    p.add_argument("--stop-on-fail", action="store_true")
    # M7 Task 15a: the phase-D timing case (Gate D).
    t = p.add_argument_group("timing (M7 Gate D)")
    t.add_argument("--timing-live", action="store_true", help="Part 1: rb_hil as Live with its click, topology A")
    t.add_argument("--timing-scope", action="store_true", help="Part 2: real Live's click, scope only, no host")
    t.add_argument("--buffers", type=_int_list, default=[64, 256], help="--timing-live: the ES-8's buffers (64,256)")
    t.add_argument("--rates", type=_float_list, default=[44100.0, 48000.0], help="--timing-live: the rates (44100,48000)")
    t.add_argument("--measure-trim", action="store_true", help="--timing-live: one run (ES-8 256 at 48 kHz), the trim to set")
    t.add_argument("--device-trim-ms", type=_trim_ms, default=None,
                   help="deviceTrimMs.dev1 in force (--timing-live writes it; --timing-scope checks it against --config-file)")
    t.add_argument("--trim-ms", type=_trim_ms, default=None, help="--timing-scope: trimMs in force (checked like the above)")
    t.add_argument("--config-file", default=hil_host.OWNER_CONFIG,
                   help="--timing-scope: the configuration Live's plug-in runs with (read only): the trims in force")
    t.add_argument("--live-buffer", type=_positive_int, default=None, help="Live's (the host's) buffer (--timing-live: 256)")
    t.add_argument("--engine-buffer", type=_positive_int, default=None, help="--timing-scope: the ES-8's buffer (margin note)")
    t.add_argument("--engine-rate", type=_finite_float, default=None, help="--timing-scope: the rate (margin note)")
    t.add_argument("--click-out", type=_positive_int, default=1,
                   help="--timing-live: the click's channel on Live's device, also its reference channel (1)")
    t.add_argument("--click-level", type=_finite_float, default=hm.CLICK_LEVEL, help="CH1's threshold for the click (V)")
    t.add_argument("--edges", type=_positive_int, default=200, help="edges per run (200)")
    t.add_argument("--common-delay-ms", type=_finite_float, default=None,
                   help="--timing-scope: commonDelay for the capture's timebase (the evaluation reads the snapshots)")
    t.add_argument("--snapshots-log", default=os.path.expanduser("~/Library/Logs/RackBridge/snapshots.log"),
                   help="--timing-scope: the plug-in's snapshots log (log-snapshots on)")
    t.add_argument("--label", help="--timing-scope: the instance whose snapshots are read (its label)")
    t.add_argument("--restart-check", action="store_true", help="checklist T7: a deliberate restart, from the log")
    t.add_argument("--at", type=_local_time, default=None, help="--restart-check: the operation's local time")
    t.add_argument("--for", dest="for_s", type=_finite_float, default=60.0, help="--restart-check: seconds after it (60)")
    t.add_argument("--tempo", type=_positive_float, default=120.0,
                   help="--timing-scope: Live's tempo (one click per beat; the shortest credible capture spacing)")
    t.add_argument("--edges-from", help="--timing-scope: evaluate the edges a scope run saved (edges.json), no scope")
    args = p.parse_args(argv)
    _check_timing_args(p, args, argv)
    if args.es5_map is not None or args.es5_gates is not None:
        if (args.es5_map is not None and args.es5_gates is not None) or args.ch2 or args.case is not None or args.survey is not None:
            p.error("--es5-map and --es5-gates cannot be combined with each other, --ch2, --case or --survey")
        if args.ch2_es5 is not None:
            why = hil_cases.es5_ch2_jack_ok("map" if args.es5_map else "gates", es5_jack(args), args.ch2_es5)
            if why:
                p.error("--ch2-es5: " + why)
    elif args.ch2_es5 is not None:
        p.error("--ch2-es5 requires --es5-map or --es5-gates")
    if args.survey is not None and (args.ch2 or args.case is not None):
        p.error("--survey cannot be combined with --ch2 or --case")
    if args.check_trim and args.survey is None:
        p.error("--check-trim requires --survey")
    if args.survey_table and args.survey is None and args.es5_map is None and args.es5_gates is None:
        p.error("--survey-table requires --survey, --es5-map or --es5-gates")
    return args


def _ints(text, n=None):
    try:
        v = [int(x) for x in text.split(",")]
    except ValueError:
        raise argparse.ArgumentTypeError("%r: comma-separated integers" % text)
    if n is not None and len(v) != n:
        raise argparse.ArgumentTypeError("%r: %d integers" % (text, n))
    return v


def _int_list(text):
    v = _ints(text)
    if any(x <= 0 for x in v):
        raise argparse.ArgumentTypeError("%r: positive integers" % text)
    return v


def _finite_float(text):
    try:
        v = float(text)
    except ValueError:
        raise argparse.ArgumentTypeError("%r: a number" % text)
    if not math.isfinite(v):
        raise argparse.ArgumentTypeError("%r: a finite number" % text)
    return v


def _trim_ms(text):
    """A trim in ms within the engine's admitted range (StudioConfig::kMaxTrimMs, hm.MAX_TRIM_MS)."""
    v = _finite_float(text)
    if abs(v) > hm.MAX_TRIM_MS:
        raise argparse.ArgumentTypeError("%r: a trim within +-%g ms (the engine's range)" % (text, hm.MAX_TRIM_MS))
    return v


def _positive_float(text):
    v = _finite_float(text)
    if v <= 0:
        raise argparse.ArgumentTypeError("%r: a positive number" % text)
    return v


def _positive_int(text):
    try:
        v = int(text)
    except ValueError:
        raise argparse.ArgumentTypeError("%r: an integer" % text)
    if v <= 0:
        raise argparse.ArgumentTypeError("%r: a positive integer" % text)
    return v


def _float_list(text):
    v = [_finite_float(x) for x in text.split(",")]
    if any(x <= 0 for x in v):
        raise argparse.ArgumentTypeError("%r: positive numbers" % text)
    return v


def _local_time(text):
    """YYYY-MM-DDTHH:MM:SS[.ffffff] local time as epoch nanoseconds."""
    for fmt in ("%Y-%m-%dT%H:%M:%S.%f", "%Y-%m-%dT%H:%M:%S"):
        try:
            return int(round(datetime.datetime.strptime(text, fmt).timestamp() * 1e9))
        except ValueError:
            pass
    raise argparse.ArgumentTypeError("%r: YYYY-MM-DDTHH:MM:SS[.f] local time" % text)


TIMING_LIVE_ONLY = ("--measure-trim", "--buffers", "--rates", "--click-out")
TIMING_SCOPE_ONLY = ("--trim-ms", "--engine-buffer", "--engine-rate", "--common-delay-ms", "--edges-from", "--tempo",
                     "--config-file")
LOG_READERS = ("--snapshots-log", "--label")   # --timing-scope and --restart-check
RESTART_ONLY = ("--at", "--for")
TIMING_EITHER = ("--edges", "--live-buffer", "--device-trim-ms", "--click-level")


def _check_timing_args(p, args, argv):
    """M7 Task 15a: the timing modes exclude each other and the suites; their options need their mode."""
    given = set(a.split("=")[0] for a in argv if a.startswith("--"))
    modes = [m for m, on in (("--timing-live", args.timing_live), ("--timing-scope", args.timing_scope),
                             ("--restart-check", args.restart_check)) if on]
    if len(modes) > 1:
        p.error("%s exclude each other" % " and ".join(modes))
    if args.restart_check:
        clash = [o for o in given if o.startswith("--") and o not in LOG_READERS + RESTART_ONLY + ("--restart-check", "--out")]
        if clash:
            p.error("--restart-check cannot be combined with %s" % ", ".join(sorted(clash)))
        if not args.label or args.at is None:
            p.error("--restart-check needs --label and --at")
        return
    if any(o in given for o in RESTART_ONLY):
        p.error("--at and --for need --restart-check")
    if not args.timing_scope and any(o in given for o in LOG_READERS):
        p.error("--snapshots-log and --label need --timing-scope or --restart-check")
    if args.timing_live or args.timing_scope:
        clash = [o for o in ("--case", "--survey", "--es5-map", "--es5-gates", "--ch2", "--ch2-es5", "--loopback",
                             "--dry-run", "--list", "--check-trim", "--survey-table") if o in given]
        if clash:
            p.error("%s cannot be combined with %s" % ("--timing-live" if args.timing_live else "--timing-scope",
                                                       ", ".join(clash)))
        args.ch2 = True   # both modes read CH1 (the click) and CH2 (the clock edge)
    if not args.timing_live and any(o in given for o in TIMING_LIVE_ONLY):
        p.error("%s need --timing-live" % ", ".join(TIMING_LIVE_ONLY))
    if not args.timing_scope and any(o in given for o in TIMING_SCOPE_ONLY):
        p.error("%s need --timing-scope" % ", ".join(TIMING_SCOPE_ONLY))
    if not (args.timing_live or args.timing_scope) and any(o in given for o in TIMING_EITHER):
        p.error("%s need --timing-live or --timing-scope" % ", ".join(TIMING_EITHER))
    if args.timing_scope and not args.label:
        p.error("--timing-scope needs --label (the instance whose snapshots the plug-in logs)")
    if args.timing_live and not args.measure_trim and args.device_trim_ms is None:
        p.error("a timing run needs --device-trim-ms, the trim it writes (calibrate first: --timing-live --measure-trim)")


def es5_jack(args):
    return getattr(args, "es5_map", None) or getattr(args, "es5_gates", None)


def es5_jack2(args):
    """CH2's ES-5 gate jack (second probe), or None."""
    return getattr(args, "ch2_es5", None) if es5_jack(args) else None


def scope_channels(args):
    """The channels with a probe: CH2 for ES-8 out 2 (--ch2) or for a second ES-5 jack (--ch2-es5)."""
    return [1, 2] if args.ch2 or es5_jack2(args) else [1]


def default_out():
    return os.path.join(tempfile.gettempdir(), "rackbridge-hil-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))


def inside_repo(path):
    real, repo = os.path.realpath(path), os.path.realpath(REPO)
    return real == repo or real.startswith(repo + os.sep)


def git_head():
    try:
        return subprocess.run(["git", "-C", REPO, "rev-parse", "--short", "HEAD"], capture_output=True, text=True,
                              check=True).stdout.strip()
    except Exception:
        return "unknown"


def bundle_info(path):
    binary = os.path.join(path, "Contents", "MacOS", "RackBridge")
    try:
        mt = datetime.datetime.fromtimestamp(os.path.getmtime(binary)).astimezone().isoformat(timespec="seconds")
    except OSError:
        mt = None
    return {"path": path, "mtime": mt}


def write_case_file(case, case_dir):
    """<case_dir>/case.json: the whole case (rb_hil ignores the orchestrator's keys)."""
    os.makedirs(case_dir, exist_ok=True)
    path = os.path.join(case_dir, "case.json")
    with open(path, "w") as f:
        json.dump(case, f, indent=1)
    return path


def check_case(binary, path):
    """rb_hil --check-case: (exit code, output); None when the binary is missing."""
    if not os.path.exists(binary):
        return None
    r = subprocess.run([binary, "--check-case", path], capture_output=True, text=True)
    return r.returncode, (r.stdout + r.stderr).strip()


# ---- Describing what a check does (dry run) ----

def _tb(tb):
    if tb >= 1:
        return "%g s/div" % tb
    if tb >= 1e-3:
        return "%g ms/div" % (tb * 1e3)
    return "%g us/div" % (tb * 1e6)


def _chan(ch, s, o):
    return "CH%d %.3f V/div offset %.3f V" % (ch, s, o)


DC_MODE = "10 ms/div, AVER 8, AUTO"


def describe(check, ctx):
    k = check["kind"]
    tk = ctx.get("tol_scale", 1.0)
    if k == "dc":
        s, o = check["scale"], check["offset"]
        if check.get("es5_high"):
            return ["%s at %s: %s, %s: record high, require >= %.3g V timing minimum%s" % (
                check["id"], check["at"], _chan(check["ch"], s, o), DC_MODE, hm.ES5_MIN_HIGH_V,
                " (ES-5 gate jack %d)" % check["es5_sanity"] if check.get("es5_sanity") else "")]
        extra = " (probe guard)" if check.get("probe_guard") else ""
        expected = hm.evaluate(check, None, ctx)
        return ["%s at %s: %s, %s: expect %.4f V +- %.4f%s" % (check["id"], check["at"], _chan(check["ch"], s, o), DC_MODE,
                                                              expected["expected"], expected["tol"], extra)]
    if k == "dc_rel":
        s, o = check["scale"], check["offset"]
        return ["%s %s -> %s: %s, %s: expect delta %.4f V +- %.4f%s" % (
            check["id"], check["a"], check["b"], _chan(check["ch"], s, o), DC_MODE, check["expect_delta"],
            hm.tol_dc_rel(check["expect_delta"], s, tk), " (clip: invalid)" if check.get("clip") else "")]
    if k == "fit":
        return ["%s: fit over %d points at %s, slope %.3f +- %.0f %%, residual <= %.4f V" % (
            check["id"], len(check["points"]), _chan(check["ch"], check["scale"], check["offset"]), check["slope"],
            hm.TOL_LIN_SLOPE * 100 * tk, hm.tol_lin_residual(check["scale"], tk))]
    if k == "capture" and check.get("capture_of"):
        out = ["%s: CH%d on ES-5 gate jack %d from %s's acquisition (not armed separately)" % (
            check["id"], check["ch"], check["probe_jack"], check["capture_of"])]
        out += ["    %s" % json.dumps(ev) for ev in check["eval"]]
        return out
    if k == "capture":
        t = check["trigger"]
        out = ["%s arm %s read %s: capture %s position %g s, trigger %s %s %.3g V%s, %s" % (
            check["id"], check["arm"], check["read"], _tb(check["timebase"]), check["position"], t["source"], t["slope"],
            t["level"], ", free running" if check["free_running"] else "", _chan(check["ch"], check["scale"], check["offset"]))]
        if check.get("force_trigger"):
            out.append("    force trigger while gates are low; count the whole slot, including silence")
        if check.get("probe_jack"):
            out.append("    CH%d on ES-5 gate jack %d" % (check["ch"], check["probe_jack"]))
        if "points" in check:
            out.append("    %d-point %s capture%s; midpoint threshold, 10 %% swing hysteresis and vertical window derived after sanity" % (
                check["points"], "NORM" if check["points"] == hm.POINTS else "RAW",
                " per channel, CH1 and CH2 in one acquisition" if len(check["channels"]) > 1 else ""))
        for ev in check["eval"]:
            out.append("    %s" % json.dumps(ev))
        return out
    if k == "summary":
        return ["summary: rb_hil exit 0, delta dropped/overflow/pushFailures 0, late/lateAnchors 0 after-host, skips"]
    if k == "diff":
        return ["%s: %s minus %s, reported only" % (check["id"], check["a_check"], check["b_check"])]
    return [json.dumps(check)]


def config_diff(owner, cfg):
    """What the case changes in the owner's config, both as v3 (M7 Task 22: a v2 owner as the engine migrates it)."""
    owner = hil_host.v3_config(owner)
    out = []
    for key in sorted(set(owner) | set(cfg)):
        if owner.get(key) != cfg.get(key):
            out.append("%s: %s -> %s" % (key, json.dumps(owner.get(key)), json.dumps(cfg.get(key))))
    return out


def base_report(args, out):
    report = {"schema": 1, "started": now_iso(), "finished": None, "git": git_head(), "bundle": bundle_info(args.bundle),
            "host": {"rate": None, "block": None, "bufferFrames": None, "renderOrder": None},
            "scope": {"idn": None, "probe": {"1": None, "2": None}},
            "options": {"ch2": args.ch2, "case": args.case, "tolScale": args.tol_scale, "dryRun": bool(args.dry_run),
                        "survey": getattr(args, "survey", None), "checkTrim": getattr(args, "check_trim", False),
                        "es5Map": getattr(args, "es5_map", None), "es5Gates": getattr(args, "es5_gates", None),
                        "ch2Es5": es5_jack2(args)},
            "transfers": {}, "summary": {}, "cases": [], "limitations": []}
    if es5_jack(args):
        report["es5"] = {"jack": es5_jack(args), "channel": 1, "es8Probe": "omitted", "es8Transfer": "omitted",
                         "timingPolicy": hil_cases.ES5_TIMING_POLICY, "markRelativeLatencyVerdict": False,
                         "minimumHighV": hm.ES5_MIN_HIGH_V, "waveformPoints": hm.ES5_POINTS, "levels": None}
        if es5_jack2(args):
            report["es5"].update(jack2=es5_jack2(args), channel2=2, levelsCh2=None,
                                 waveformPointsDual=hm.ES5_POINTS_DUAL)
    return report


def reference_plan(report, cases):
    plan = next((c["reference_plan"] for c in cases if "reference_plan" in c), None)
    if plan:
        report["referencePlan"] = plan
        print("transfer consistency: %s; %d readings, about %g s" % (
            "; ".join("CH%s %s V/div" % (ch, scales) for ch, scales in sorted(plan["scales"].items())),
            plan["consistencyReadings"], plan["estimatedConsistencySeconds"]))


def output_trim(case, cfg):
    scale, offset = hil_cases.out_trim_n(cfg, case["survey_output"])
    return {"scale": scale, "offset": offset, "offsetMv": 10000 * offset}


def dry_run(args, cases, out):
    owner = hil_host.read_owner_config()
    report = base_report(args, out)
    reference_plan(report, cases)
    report["host"].update({"rate": args.rate, "block": args.block, "bufferFrames": args.block})
    report["transfers"] = {str(ch): {"g": 1.0, "b": 0.0, "u_minus": 0.0, "u_plus": 0.0,
                                  "spread_minus": 0.0, "spread_plus": 0.0, "spread_zero": 0.0,
                                  "u_b": 0.0, "u_g": 0.0, "verified": False, "verified_scales": []}
                           for ch in ([1, 2] if args.ch2 else [1])}
    if es5_jack(args):
        report["transfers"] = {}
        print("dry-run: no scope; CH1 on ES-5 gate jack %d%s. ES-8 probe and transfer omitted." % (
            es5_jack(args), ", CH2 on ES-5 gate jack %d" % es5_jack2(args) if es5_jack2(args) else ""))
    else:
        print("dry-run: no scope; using identity transfer g = 1, b = 0 V on each used channel")
    ctx = {"tol_scale": args.tol_scale, "rate": args.rate, "buffer": args.block, "transfers": report["transfers"]}
    failed = False
    for case in cases:
        cdir = os.path.join(out, case["name"])
        print("== %s (group %s, needs %s%s)" % (case["name"], case["group"], ",".join(case["needs"]),
                                                ", fatal" if case["fatal"] else ""))
        path = write_case_file(case, cdir)
        cfg = hil_host.seed_config(case, cdir, owner=owner, repo=REPO, synthetic=case.get("synthetic_tables"))
        for line in config_diff(owner, cfg):
            print("  config %s" % line)
        for sc_ch, st in sorted(case["scope"].items()):
            print("  initial %s" % _chan(int(sc_ch[2:]), st["scale"], st["offset"]))
        for check in case["checks"]:
            for line in describe(check, ctx):
                print("  " + line)
        cc = check_case(args.rb_hil, path)
        status, reason = "skip", "dry run"
        if cc is None:
            print("  rb_hil --check-case: skipped (no %s)" % args.rb_hil)
        elif cc[0] == 0:
            print("  rb_hil --check-case: ok")
        elif cc[0] != 0:
            print("  rb_hil --check-case: exit %d: %s" % cc)
            failed = True
            status, reason = "error", "rb_hil --check-case exit %d: %s" % cc
        if "ch2" in case["needs"] and not args.ch2:
            reason = "dry run; needs --ch2"
        if "loopback" in case["needs"] and not getattr(args, "loopback", False):
            reason = "dry run; needs --loopback"
        report["cases"].append({"name": case["name"], "group": case["group"], "status": status, "reason": reason,
                                "durationS": 0.0, "rbHil": {}, "checks": []})
        if case["name"] == "check-trim":
            report["cases"][-1]["outputTrim"] = output_trim(case, cfg)
        if case.get("notes"):
            report["cases"][-1]["notes"] = case["notes"]
        if case.get("es5_jack2"):
            report["cases"][-1]["es5Jack2"] = case["es5_jack2"]
    report["finished"] = now_iso()
    jpath, mpath = hil_report.write(out, report)
    if getattr(args, "survey", None):
        hil_report.write_survey(out, report, getattr(args, "survey_table", None))
    if es5_jack(args):
        hil_report.write_es5(out, report, getattr(args, "survey_table", None))
    print("report: %s" % mpath)
    print("report: %s" % jpath)
    return EXIT_FAIL if failed else EXIT_OK


# ---- Preflight (real runs) ----

def live_running():
    for cmd in (["pgrep", "-x", "Live"], ["pgrep", "-f", "Contents/MacOS/Live$"]):
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode == 0 and r.stdout.strip():
            return r.stdout.split()[0]
    return None


def needs_build(binary):
    if not os.path.exists(binary):
        return True
    mt = os.path.getmtime(binary)
    src = os.path.join(REPO, "RackBridge/tests/hil")
    return any(os.path.getmtime(os.path.join(src, f)) > mt for f in os.listdir(src))


def preflight(args):
    pid = live_running()
    if pid:
        raise Refused("Ableton Live is running (pid %s); close it" % pid)
    if not args.no_build and needs_build(args.rb_hil):
        print("building rb_hil ...")
        r = subprocess.run([os.path.join(REPO, "RackBridge/tests/hil/run_rb_hil.sh"), "build"], capture_output=True,
                           text=True)
        if r.returncode != 0:
            raise Refused("rb_hil build failed:\n" + (r.stdout + r.stderr)[-2000:])
    if not os.path.exists(args.rb_hil):
        raise Refused("no rb_hil at %s" % args.rb_hil)
    if not os.path.isdir(args.bundle):
        raise Refused("no bundle at %s" % args.bundle)


class AbortRun(Exception):
    """rb_hil refused the hardware (exit 3): the whole run stops."""


def reading_key(case_name, label, ch, scale, offset):
    if ":" in label:
        case_name, label = label.split(":", 1)
    return (case_name, label, int(ch), round(float(scale), 6), round(float(offset), 6))


def reading_points(check):
    """(label, ch, scale, offset, settle) for every reading a check needs (dc and dc_rel; fit uses the dc ones)."""
    k = check["kind"]
    if k == "dc":
        return [(check["at"], check["ch"], check["scale"], check["offset"])]
    if k == "dc_rel":
        return [(check["a"], check["ch"], check["scale"], check["offset"]),
                (check["b"], check["ch"], check["scale"], check["offset"])]
    return []


def foreign_readings(cases):
    """{case name: [(label, ch, scale, offset)]} that later cases read from an earlier case's marks ("case:label")."""
    out = {}
    for c in cases:
        for k in c["checks"]:
            for label, ch, s, o in reading_points(k):
                if ":" in label:
                    other, l = label.split(":", 1)
                    out.setdefault(other, []).append((l, ch, s, o))
    return out


READING_S = 15   # the allowance for one DC reading (a channel change, the fresh-average wait, seven queries)


def case_timeout_s(case, extra_readings=0):
    """rb_hil's --timeout-s: the case, 60 s, 30 s per wait mark and 15 s per DC reading the case asks for (pitch-linear
    reads 33 times at 11 marks, more than 30 s per mark allows)."""
    waits = sum(1 for e in case["timeline"] if e.get("wait"))
    keys = set()
    for k in case["checks"]:
        for label, ch, s, o in reading_points(k):
            keys.add(reading_key(case["name"], label, ch, s, o))
    return int(case["duration_ms"] / 1000.0 + 60 + 30 * waits + READING_S * (len(keys) + extra_readings))


READY_WAIT_S = 20.0        # rb_hil's `ready` wait, not counting time with the microphone prompt up
READY_WAIT_MAX_S = 600.0   # absolute bound on that wait, prompt or not


def wait_ready(host, clock=time.monotonic):
    """Wait for rb_hil's `ready` (or an error/done event). The microphone prompt (snapshot inputs.asking, which
    rb_hil also excludes from its own timeouts) pauses the READY_WAIT_S budget; READY_WAIT_MAX_S bounds the whole wait.
    Returns the event, or None on timeout."""
    start = last = clock()
    paused = 0.0
    asking = False
    while True:
        now = clock()
        if asking:
            paused += now - last
        last = now
        left = min(READY_WAIT_S - (now - start - paused), READY_WAIT_MAX_S - (now - start))
        if left <= 0:
            return None
        ev = host.next_event(timeout=min(left, 0.5))
        if ev is None:
            continue
        kind = ev["ev"]
        if kind == "snapshot":
            inputs = ev.get("inputs")
            asking = bool(isinstance(inputs, dict) and inputs.get("asking") is True)
        elif kind in ("ready", "error", "done"):
            return ev


class CaseRunner:
    """Runs one case: scope settings, rb_hil, the readings at each wait mark, the evaluation."""

    def __init__(self, scope, host_factory, args, out, readings=None, foreign=None, log=print, now_ns=None):
        self.scope = scope
        # rb_hil stamps events with clock_gettime_nsec_np(CLOCK_MONOTONIC): the same clock, so a time taken here
        # compares with event t_ns.
        self.now_ns = now_ns or (lambda: time.clock_gettime_ns(time.CLOCK_MONOTONIC))
        self.host_factory = host_factory
        self.args = args
        self.out = out
        self.readings = readings if readings is not None else {}
        self.foreign = foreign or {}
        self.log = log
        self.first_ready = None
        self.transfers = {}
        self.es5_levels = None
        self.es5_levels_ch2 = None

    def _timeout_s(self, case):
        return case_timeout_s(case, len(self.foreign.get(case["name"], [])))

    def _read(self, case, label, ch, s, o, settle=0.0, centred_expect=None):
        key = reading_key(case["name"], label, ch, s, o)
        if key in self.readings:
            return self.readings[key]
        self.scope.channel(ch, s, o)
        self.scope.dc_mode()
        r = self.scope.dc(ch, settle)
        if centred_expect is not None and r.get("invalid", "") and r["invalid"].startswith("clipped"):
            self.scope.channel(ch, 5.0, 0.0)
            r["fallback"] = self.scope.dc(ch, settle)
        r["label"] = label
        self.readings[key] = r
        return r

    def _capture(self, k, mark_ev, st):
        arm = st["arms"].get(k["id"])
        data = {"invalid": None, "waveforms": {}, "read_ns": mark_ev.get("t_ns"), "arm_ns": arm.get("t_ns") if arm else None}
        if arm and "force_start_ns" in arm:
            data.update({k: arm[k] for k in ("force_start_ns", "force_end_ns")})
        st["captures"][k["id"]] = data
        try:
            self._read_capture(k, data, arm, mark_ev)
        except Exception as e:
            data["invalid"] = "%s: %s" % (type(e).__name__, e)
            raise

    def _read_capture(self, k, data, arm, mark_ev):
        if arm is None:
            data["invalid"] = "not armed"
        elif arm["state"] == "invalid":
            data["invalid"] = arm["why"]
        else:
            # An early STOP in a running-clock arm is not proof that RAW memory is ready at read time.
            verify_stop = arm["state"] != "captured" or k.get("points", hm.POINTS) != hm.POINTS
            if verify_stop and not self.scope.wait_stop(hm.DIVS_H * k["timebase"] + 3.0):
                data["invalid"] = "no trigger before the read mark"
            else:
                data["stopVerifiedAtRead"] = verify_stop
                # The acquisition can outlast the read mark (the host holds there, the IO cycle runs on): the
                # skip window ends when the scope stopped, not at the mark.
                data["end_ns"] = max(data["read_ns"] or 0, self.now_ns())
                for ch in k["channels"]:
                    opts = {"points": k["points"]} if k.get("points") else {}
                    wf = self.scope.waveform(ch, k["timebase"], **opts)
                    if wf.get("invalid") and not data["invalid"]:
                        data["invalid"] = wf["invalid"]
                    data["waveforms"]["CHAN%d" % ch] = wf

    def _on_label(self, case, label, mark_ev, st):
        """Every check that reads at `label`: capture reads, then DC readings, then capture arms."""
        settle = case.get("settle_s", 0.0)
        for k in case["checks"]:
            if k["kind"] == "capture" and k["read"] == label and not k.get("capture_of"):
                self._capture(k, mark_ev, st)
        for k in case["checks"]:
            for l, ch, s, o in reading_points(k):
                if l == label:
                    r = self._read(case, l, ch, s, o, settle, k["expect"] if k["kind"] == "dc" and k["mode"] == "centred" else None)
                    if k.get("probe_guard"):
                        self.probe_guard(k, r)
                    if k.get("es5_sanity"):
                        try:
                            v = hm.reference_value(r, "high")
                        except ValueError as e:
                            raise Fatal("ES-5 gate jack %d sanity: %s" % (k["es5_sanity"], e))
                        if v < hm.ES5_MIN_HIGH_V:
                            raise Fatal("ES-5 gate jack %d sanity: high reads %.4g V, timing requires at least %.3g V; "
                                        "probe is not on this jack or the ES-5 is not running" % (
                                            k["es5_sanity"], v, hm.ES5_MIN_HIGH_V))
        for l, ch, s, o in self.foreign.get(case["name"], []):
            if l == label:
                self._read(case, l, ch, s, o, settle)
        for k in case["checks"]:
            if k["kind"] == "capture" and k["arm"] == label and not k.get("capture_of"):
                if es5_jack2(self.args) and 2 not in k["channels"]:
                    self.scope.hide(2)  # Full RAW depth (12000 points) needs CH2 off.
                for ch in k["channels"]:
                    s, o = (k.get("ch_settings") or {}).get(str(ch), (k["scale"], k["offset"]))
                    self.scope.channel(ch, s, o)
                t = k["trigger"]
                opts = {"points": k["points"]} if k.get("points") else {}
                arm = self.scope.arm(k["timebase"], k["position"], t["source"], t["slope"], t["level"], k["free_running"], **opts)
                if k.get("force_trigger") and arm["state"] == "armed":
                    arm["force_start_ns"] = self.now_ns()
                    self.scope.force_trigger()
                    arm["force_end_ns"] = self.now_ns()
                arm["t_ns"] = mark_ev.get("t_ns")
                st["arms"][k["id"]] = arm

    def probe_guard(self, check, r):
        """The wide +5 V reading at 5 V/div (the channel is 1x by now): a reading 10x off means the probe switch."""
        v = r.get("value")
        e = check["expect"]
        hi = r.get("invalid") and "high" in r["invalid"]
        if v is None and not hi:
            raise Fatal("probe check on CH%d: the wide +%.1f V reading is invalid (%s)" % (check["ch"], e, r.get("invalid")))
        if hi or v > 15.0 or v < 1.5:
            m = ("%.2g" % (e / v)) if v else "<= %.2g" % (e / 19.0)
            raise Fatal("probe factor mismatch on CH%d: the channel says 1x, the reading says the probe switch is at "
                        "%sx (+%.1f V reads %s V); set the probe switch to 1x"
                        % (check["ch"], m, e, "%.3f" % v if v is not None else r.get("invalid")))

    def run(self, case):
        if case.get("es5_jack") and case["name"] != "es5-sanity":
            if self.es5_levels is None:
                raise Fatal("ES-5 gate jack %d: measured sanity levels required before timing" % case["es5_jack"])
            if case.get("es5_jack2") and self.es5_levels_ch2 is None:
                raise Fatal("ES-5 gate jack %d (CH2): measured sanity levels required before timing" % case["es5_jack2"])
            case = hil_cases.es5_with_levels(case, self.es5_levels, self.es5_levels_ch2)
        t_start = time.monotonic()
        res = {"name": case["name"], "group": case["group"], "status": "error", "reason": "", "durationS": 0.0,
               "rbHil": {}, "checks": []}
        if case.get("notes"):
            res["notes"] = case["notes"]
        if case.get("es5_jack2"):
            res["es5Jack2"] = case["es5_jack2"]
        if "ch2" in case["needs"] and not self.args.ch2:
            res.update(status="skip", reason="needs --ch2")
            return res
        if "loopback" in case["needs"] and not getattr(self.args, "loopback", False):
            res.update(status="skip", reason="needs --loopback (ES-8 out 2 patched into ES-8 in 1)")
            return res
        cdir = os.path.join(self.out, case["name"])
        os.makedirs(cdir, exist_ok=True)
        cfg = hil_host.seed_config(case, cdir, repo=REPO, synthetic=case.get("synthetic_tables"))
        path = write_case_file(case, cdir)
        for name, stt in sorted(case["scope"].items()):
            self.scope.channel(int(name[2:]), stt["scale"], stt["offset"])
        if 2 not in scope_channels(self.args):
            self.scope.hide(2)
        host = self.host_factory()
        # M7 Task 15a: rb_hil --hardware clicks on Live's device by default (the timing case's reference); the suites
        # keep v0.1's silent host.
        host.start(path, hil_host.host_env(cdir),
                   ["--ready-timeout-s", "15", "--timeout-s", str(self._timeout_s(case)), "--click-out", "0"], case_dir=cdir)
        st = {"arms": {}, "captures": {}, "skips": [], "marks": {}, "midi": [], "ready": None, "done": None, "error": None}
        fatal = crash = None
        try:
            self._drive(case, host, st)
        except Fatal as e:
            fatal = str(e)
        except AbortRun:
            self.save_data(case, st, cdir)
            raise
        except Exception as e:   # a scope or runner fault: this case is an error, the run goes on
            crash = "%s: %s" % (type(e).__name__, e)
        finally:
            if st["done"] is None:
                host.stop()
            code = host.finish(30.0)
        if fatal or crash:
            self.save_data(case, st, cdir)
            res.update(status="error", reason=fatal or "orchestrator: " + crash, durationS=round(time.monotonic() - t_start, 1))
            return res
        res["durationS"] = round(time.monotonic() - t_start, 1)
        done = st["done"] or {}
        res["rbHil"] = {"exit": code, "overruns": done.get("overruns"), "skips": done.get("skips"),
                        "delta": done.get("delta"), "final": done.get("final")}
        if st["ready"] is None:
            msg = (st["error"] or {}).get("message") or "not ready within 20 s"
            if code == 3:
                raise AbortRun("rb_hil refused the hardware: %s" % msg)
            res["reason"] = "rb_hil exit %s: %s" % (code, msg)
            return res
        ctx = {"tol_scale": self.args.tol_scale, "rate": st["ready"].get("sampleRate"),
               "buffer": st["ready"].get("bufferFrames"), "render_order": st["ready"].get("renderOrder"), "cfg": cfg,
               "transfers": {} if case["name"] in ("probe", "transfer") else self.transfers}
        res["ready"] = {k: st["ready"].get(k) for k in ("generation", "sampleRate", "bufferFrames", "renderOrder")}
        res["checks"] = self.evaluate(case, st, code, ctx)
        self.save_data(case, st, cdir)
        if case["name"] == "es5-sanity" and case_status(res["checks"]) == "pass":
            vals = {c["id"]: c["measured"] for c in res["checks"]}
            try:
                self.es5_levels = hm.es5_levels(vals["high"], vals["low"])
                res["es5Levels"] = dict(self.es5_levels)
            except ValueError as e:
                res.update(status="error", reason="ES-5 gate jack %d sanity: %s" % (case["es5_jack"], e))
                return res
            if case.get("es5_jack2"):
                try:
                    self.es5_levels_ch2 = hm.es5_levels(vals["high-ch2"], vals["low-ch2"])
                    res["es5LevelsCh2"] = dict(self.es5_levels_ch2)
                except ValueError as e:
                    res.update(status="error", reason="ES-5 gate jack %d (CH2) sanity: %s" % (case["es5_jack2"], e))
                    return res
        if case["name"] == "check-trim":
            res["outputTrim"] = output_trim(case, cfg)
            for c in res["checks"]:
                if c["kind"] == "dc":
                    self.log("trim %+.3f V: %s" % (c["expected"], c["note"]))
        if case["name"] == "transfer":
            for ch in ([1, 2] if self.args.ch2 else [1]):
                refs, consistency = {}, []
                try:
                    for check in case["checks"]:
                        if check.get("ch") != ch or check["kind"] != "dc":
                            continue
                        r = self.readings.get(reading_key(case["name"], check["at"], ch, check["scale"], check["offset"]))
                        if check.get("transfer_reference"):
                            refs[check["at"]] = r
                        if check.get("consistency_reference"):
                            if r is None:
                                raise ValueError("consistency %g V/div offset %g V: no reading" % (check["scale"], check["offset"]))
                            consistency.append((check["expect"], r))
                    tr = hm.transfer(refs.get("minus5"), refs.get("plus5"), zero=refs.get("zero"))
                    self.transfers[str(ch)] = tr
                    self.transfers[str(ch)] = hm.verify_transfer(tr, consistency)
                except ValueError as e:
                    res.update(status="error", reason="transfer on CH%d: %s" % (ch, e))
                    return res
        if case["name"] == "swing":
            for check in case["checks"]:
                if check["kind"] != "dc":
                    continue
                ch = check["ch"]
                r = self.readings.get(reading_key(case["name"], check["at"], ch, check["scale"], check["offset"]))
                if r and not r.get("invalid"):
                    self.transfers.setdefault(str(ch), {}).setdefault("clip_levels", {})[check["at"]] = r["value"]
        res["status"] = case_status(res["checks"])
        if st["error"] and res["status"] == "pass":
            res["status"] = "error"
        if st["error"]:
            res["reason"] = "rb_hil: %s" % st["error"].get("message")
        elif code != 0:
            res["reason"] = "rb_hil exit %s%s" % (code, ": " + st["fault"] if st.get("fault") else "")
        return res

    def save_data(self, case, st, cdir):
        """<case_dir>/readings.json (every DC reading taken at this case's marks) and captures.json (each capture with
        its waveforms), the evidence behind the checks."""
        rd = [dict(r, key=list(k)) for k, r in self.readings.items() if k[0] == case["name"]]
        for name, data in (("readings.json", rd), ("captures.json", st["captures"])):
            try:
                with open(os.path.join(cdir, name), "w") as f:
                    json.dump(data, f)
            except (OSError, TypeError, ValueError) as e:
                self.log("   could not write %s: %s" % (name, e))

    def _drive(self, case, host, st):
        try:
            ev = wait_ready(host)
            if ev is None or ev["ev"] != "ready":
                st["error"] = ev if ev is not None and ev["ev"] == "error" else None
                return
            deadline = time.monotonic() + self._timeout_s(case) + 30   # the case clock starts at readiness
            st["ready"] = ev
            if self.first_ready is None:
                self.first_ready = ev
            host.go()
            while time.monotonic() < deadline:
                ev = host.next_event(timeout=max(0.1, deadline - time.monotonic()))
                if ev is None:
                    continue
                kind = ev["ev"]
                if kind == "mark":
                    st["marks"][ev["label"]] = ev
                    if ev.get("wait"):
                        self._on_label(case, ev["label"], ev, st)
                        host.resume(ev["label"])
                elif kind == "skip":
                    st["skips"].append(ev)
                elif kind == "midi" and case.get("es5_jack"):
                    st["midi"].append(ev)
                elif kind == "fault":
                    st["fault"] = ev.get("what")
                elif kind == "error":
                    st["error"] = ev
                elif kind == "done":
                    st["done"] = ev
                    return
        except hil_host.HostExited:
            return

    def evaluate(self, case, st, code, ctx):
        out = []
        name = case["name"]
        windows = []
        for k in case["checks"]:
            if k["kind"] == "capture" and not k.get("capture_of"):
                cap = st["captures"].get(k["id"])
                if cap and cap.get("arm_ns") is not None and cap.get("read_ns") is not None:
                    windows.append((k["id"], cap["arm_ns"], max(cap["read_ns"], cap.get("end_ns") or 0)))
        inside = set()
        outside = 0
        for sk in st["skips"]:
            hit = [cid for cid, a, b in windows if a <= sk.get("t_ns", 0) <= b]
            inside.update(hit)
            outside += 0 if hit else 1
        by_id = {k["id"]: k for k in case["checks"]}
        for k in case["checks"]:
            kind = k["kind"]
            if kind == "dc":
                data = self.readings.get(reading_key(name, k["at"], k["ch"], k["scale"], k["offset"]))
            elif kind == "dc_rel":
                data = {"a": self.readings.get(reading_key(name, k["a"], k["ch"], k["scale"], k["offset"])),
                        "b": self.readings.get(reading_key(name, k["b"], k["ch"], k["scale"], k["offset"]))}
            elif kind == "fit":
                data = {p[0]: self.readings.get(reading_key(name, p[0], k["ch"], k["scale"], k["offset"])) for p in k["points"]}
            elif kind == "capture":
                cid = k.get("capture_of", k["id"])   # A CH2 sibling reads its parent's acquisition.
                data = st["captures"].get(cid)
                if k.get("force_trigger") and data and not data.get("invalid"):
                    spec = k.get("stimulus") or k["eval"][0]["es5_map"]
                    events = [e for e in st["midi"] if spec["first_ms"] <= e["t_ms"] <= spec["last_ms"]]
                    if (not events or events[0]["t_ms"] != spec["first_ms"] or events[-1]["t_ms"] != spec["last_ms"]
                            or "force_start_ns" not in data):
                        data["invalid"] = "ES-5 stimulus timing or force trigger missing"
                    else:
                        data["stimulusWindow"] = [events[0]["t_ns"], events[-1]["t_ns"]]
                if cid in inside:
                    data = dict(data or {}, invalid="a skip (IO cycle gap) inside the capture window")
            elif kind == "summary":
                data = {"exit": code, "done": st["done"], "skips_outside": outside}
            elif kind == "diff":
                a, b = by_id[k["a_check"]], by_id[k["b_check"]]
                data = {"a": self.readings.get(reading_key(name, a["at"], a["ch"], a["scale"], a["offset"])),
                        "b": self.readings.get(reading_key(name, b["at"], b["ch"], b["scale"], b["offset"]))}
            else:
                data = None
            r = hm.evaluate(k, data, ctx)
            entry = {"id": k["id"], "kind": kind, "ch": k.get("ch"), "expected": r["expected"], "measured": r["measured"],
                     "tol": r["tol"], "pass": r["pass"], "note": r["note"]}
            if "scale" in k:
                entry["scope"] = {"scale": k["scale"], "offset": k["offset"]}
                if case.get("es5_jack") and k["kind"] == "capture":
                    entry["scope"].update(points=k["points"], edgeLevel=k["edge_level"], hysteresis=k["hysteresis"],
                                          triggerLevel=k["trigger"]["level"])
                    if k.get("probe_jack"):
                        entry["jack"] = k["probe_jack"]
            if "bounds" in r:
                entry["bounds"] = r["bounds"]
            if "parts" in r:
                entry["parts"] = r["parts"]
            out.append(entry)
        return out


def case_status(checks):
    if any(c["pass"] is False for c in checks):
        return "fail"
    if any(c["pass"] is None for c in checks):
        return "invalid"
    return "pass"


def real_run(args, cases, out, scope=None, host_factory=None):
    import hil_scope
    preflight(args)
    report = base_report(args, out)
    reference_plan(report, cases)
    if scope is None:
        scope = hil_scope.Scope()
        try:
            scope.open()
        except hil_scope.ScopeBusy as e:
            raise Refused("scope busy: %s" % e)
        except hil_scope.ScopeMissing as e:
            raise Refused("no scope: %s" % e)
    report["scope"]["idn"] = scope.idn()
    report["limitations"] += getattr(scope, "warnings", [])
    host_factory = host_factory or (lambda: hil_host.RbHil(args.rb_hil, args.bundle))
    runner = make_runner(scope, host_factory, args, out, foreign_readings(cases))
    code = EXIT_OK
    try:
        scope_preflight(scope, args, report)
        for case in cases:
            print("== %s" % case["name"], flush=True)
            res = runner.run(case)
            report["cases"].append(res)
            report["transfers"] = dict(runner.transfers)
            if es5_jack(args):
                report["es5"]["levels"] = runner.es5_levels
                if es5_jack2(args):
                    report["es5"]["levelsCh2"] = runner.es5_levels_ch2
            print("   %s%s" % (res["status"], (": " + res["reason"]) if res.get("reason") else ""), flush=True)
            if runner.first_ready and report["host"]["rate"] is None:
                fr = runner.first_ready
                report["host"].update({"rate": fr.get("sampleRate"), "block": fr.get("bufferFrames"),
                                       "bufferFrames": fr.get("bufferFrames"), "renderOrder": fr.get("renderOrder")})
            if case["fatal"] and res["status"] != "pass":
                raise Fatal(res["reason"] if res["status"] == "error" and res["reason"] else
                            "fatal case %s%s: %s" % (case["name"],
                                " on ES-5 gate jack %d" % case["es5_jack"] if case.get("es5_jack") else "",
                                res["status"] + (" (%s)" % res["reason"] if res["reason"] else "")))
            if args.stop_on_fail and res["status"] in ("fail", "error"):
                report["abort"] = "--stop-on-fail after %s" % case["name"]
                break
    except AbortRun as e:
        report["abort"] = str(e)
        code = EXIT_REFUSED
    except Fatal as e:
        report["abort"] = str(e)
        code = EXIT_FATAL
    except Exception as e:   # a scope or orchestrator fault outside a case (the preflight): the run stops
        report["abort"] = "orchestrator: %s: %s" % (type(e).__name__, e)
        code = EXIT_FATAL
    except KeyboardInterrupt:
        report["abort"] = "interrupted"
        raise
    finally:
        try:
            scope.close()
        except Exception:
            pass
        report["finished"] = now_iso()
        jpath, mpath = hil_report.write(out, report)
        if getattr(args, "survey", None):
            hil_report.write_survey(out, report, getattr(args, "survey_table", None))
        if es5_jack(args):
            hil_report.write_es5(out, report, getattr(args, "survey_table", None))
        print("report: %s\nreport: %s" % (mpath, jpath))
    if code != EXIT_OK:
        print("run.py: stopped: %s" % report["abort"], file=sys.stderr)
        return code
    s = report["summary"]
    return EXIT_OK if s["fail"] + s["invalid"] + s["error"] == 0 else EXIT_FAIL


def make_runner(scope, host_factory, args, out, foreign):
    return CaseRunner(scope, host_factory, args, out, foreign=foreign)


def scope_preflight(scope, args, report):
    """Every used channel's probe setting must be 1x (the tolerances assume it); the probe case checks the switch.
    Then the channel and trigger settings no case sets (inversion, bandwidth limit, trigger coupling, holdoff, ...)
    are set and read back, so nothing left from earlier use of the scope carries over."""
    import hil_scope
    channels = scope_channels(args)
    for ch in channels:
        p = scope.probe(ch)
        report["scope"]["probe"][str(ch)] = p
        if abs(p - 1.0) > 1e-9:
            raise Fatal("CH%d probe is set to %gx: set the probe switch and the channel's probe setting to 1x (the "
                        "tolerances assume 1x, docs/testing/hil-rig.md)" % (ch, p))
    got = scope.baseline(channels)
    report["scope"]["settings"] = got
    bad = hil_scope.baseline_mismatches(got, channels)
    if bad:
        raise Fatal("the scope did not take its baseline settings: %s" % "; ".join(bad))


# ---- M7 Task 15a: the phase-D timing case (Gate D) ----
#
# Both runners gather a raw evidence record (hil_measure.validate_timing's input) and nothing else decides a verdict:
# hil_measure.evaluate_timing validates it and only a complete record can pass.

TIMING_HOST_BUFFER = 256     # Gate D: the host's (Live's) buffer in Part 1
TIMING_TRIM_CONFIG = (256, 48000.0)   # --measure-trim: ES-8 256 frames at 48 kHz


def timing_configurations(args):
    """(ES-8 buffer, rate) per --timing-live run, buffers outer; --measure-trim: the one trim run."""
    if args.measure_trim:
        return [TIMING_TRIM_CONFIG]
    return [(b, float(r)) for b in args.buffers for r in args.rates]


def _mono_ns():
    return time.clock_gettime_ns(time.CLOCK_MONOTONIC)   # rb_hil's event clock


# GD-1 (Gate D T1 run 1): a click CH1 never sees (the Clarett's monitor knob turned down) once cost the whole rb_hil
# timeout. The capture now stops when CH1 has not triggered for NO_TRIGGER_BEATS beats plus NO_TRIGGER_MARGIN_S (one arm,
# its wait and the transfers): 6.5 s at 120 BPM, checked after every arm that did not trigger (so it stops at most one
# capture wait, DIVS_H x timebase + 3 s, later). GD-2: the pre-flight capture before the long run waits that long once.
NO_TRIGGER_BEATS = 3
NO_TRIGGER_MARGIN_S = 5.0


def no_trigger_bound_s(beat):
    return NO_TRIGGER_BEATS * beat + NO_TRIGGER_MARGIN_S


def no_trigger_text(bound_s, click_level):
    return ("no trigger on CH1 within %.1f s (%d beats + %g s): check the click's level (--click-level %g V), the "
            "Clarett's monitor knob (outs 1-2 sit behind it: knob up, speakers off at the speakers) and that the CH1 probe "
            "is on the click's output" % (bound_s, NO_TRIGGER_BEATS, NO_TRIGGER_MARGIN_S, click_level))


class NoTrigger(Fatal):
    """GD-1: CH1 saw no click within the bound (exit 4)."""


class HostStopped(Exception):
    """GD-1: rb_hil ended (an error, its own timeout, an exit) while the scope was capturing."""


class TriggerWatch(object):
    """The time since CH1 last triggered (or since the watch began), by `clock` (monotonic seconds); `missed` raises
    NoTrigger once it passes the bound, `seen` restarts it. `stop` (optional): a callable giving why rb_hil ended, or
    None; `check` raises HostStopped then."""

    def __init__(self, beat, click_level, clock=time.monotonic, stop=None):
        self.bound, self.click_level, self.clock, self.stop = no_trigger_bound_s(beat), click_level, clock, stop
        self.last = clock()

    def seen(self):
        self.last = self.clock()

    def missed(self):
        if self.clock() - self.last >= self.bound:
            raise NoTrigger(no_trigger_text(self.bound, self.click_level))

    def check(self):
        why = self.stop() if self.stop else None
        if why:
            raise HostStopped(why)


def click_preflight(scope, window_ms, watch):
    """GD-2: before the long run, one capture triggered on CH1's click (the timing timebase), waited for up to the
    watch's bound: NoTrigger when CH1 sees none (the run would otherwise spend its whole attempt budget waiting)."""
    tb, pos = hm.timing_timebase(*window_ms)
    scope.channel(1, hm.CLICK_SCOPE[0], hm.CLICK_SCOPE[1])
    while True:
        watch.check()
        arm = scope.arm(tb, pos, "CHAN1", "POS", watch.click_level, free_running=True, points=hm.ES5_POINTS_DUAL)
        if arm["state"] != "invalid" and scope.wait_stop(watch.bound):
            watch.seen()
            return
        watch.missed()


def empty_record_text(e):
    """Why an acquisition attempt failed when the scope's reply to a waveform read was empty or malformed (a capture it
    reported stopped but holds no record of; Gate D T2). Only that read: a scope that is gone raises something else."""
    return "scope record unreadable: %s" % e


def capture_edges(scope, n, window_ms, click_level=hm.CLICK_LEVEL, sleep=time.sleep, log=None,
                  now_ns=_mono_ns, budget=None, watch=None):
    """n clicks observed with their clock edges: one single-shot capture per click, triggered on CH1's rising click,
    free running (the click never stops), both channels' RAW records (6000 points each). A capture whose click has no
    clock edge on screen is a missing pulse, one with more than one edge a duplicate (both counted, and both count
    towards n: a clock that skips pulses is measured, never retried away); a capture without exactly one click, or the
    scope's own failure, is an acquisition failure (retried, at most 2n + 20 captures in all). Returns {offsetsMs,
    offsetTimesNs (now_ns when each acquisition completed: a beat or more apart for distinct clicks), missing, duplicate,
    acquisitionFailures, requested, attempts}. GD-1: with a `watch` (TriggerWatch), stops with NoTrigger when CH1 has not
    triggered within its bound, and with HostStopped as soon as rb_hil has ended."""
    tb, pos = hm.timing_timebase(*window_ms)   # hm.capture_window_ms: the offsets this run can meet
    scope.channel(1, hm.CLICK_SCOPE[0], hm.CLICK_SCOPE[1])
    scope.channel(2, hm.EDGE_SCOPE[0], hm.EDGE_SCOPE[1])
    cap = {"offsetsMs": [], "offsetTimesNs": [], "missing": 0, "duplicate": 0, "acquisitionFailures": [], "requested": n,
           "attempts": 0, "failedCaptures": []}
    budget = budget if budget is not None else [2 * n + 20]   # remaining attempts, shared by the caller's chunks
    while budget[0] > 0 and len(cap["offsetsMs"]) + cap["missing"] + cap["duplicate"] < n:
        if watch:
            watch.check()
        budget[0] -= 1
        cap["attempts"] += 1
        arm = scope.arm(tb, pos, "CHAN1", "POS", click_level, free_running=True, points=hm.ES5_POINTS_DUAL)
        if arm["state"] == "invalid":
            cap["acquisitionFailures"].append(arm["why"])
            sleep(0.2)
            continue
        if not scope.wait_stop(hm.DIVS_H * tb + 3.0):
            cap["acquisitionFailures"].append("no trigger on the click")
            if watch:
                watch.missed()
            continue
        if watch:
            watch.seen()
        t = now_ns()   # the acquisition's time (Task 15a fixes 4): it completed, one click after the previous one
        try:
            w1 = scope.waveform(1, tb, points=hm.ES5_POINTS_DUAL)
            w2 = scope.waveform(2, tb, points=hm.ES5_POINTS_DUAL)
        except hil_scope.ScopeReplyError as e:   # the scope held no readable record: this attempt failed
            cap["acquisitionFailures"].append(empty_record_text(e))
            sleep(0.2)
            continue
        if w1.get("invalid") or w2.get("invalid"):
            cap["acquisitionFailures"].append(w1.get("invalid") or w2.get("invalid"))
            continue
        c = hm.classify_capture(w1, w2, click_level=click_level)
        if c["kind"] == "acquisition":
            cap["acquisitionFailures"].append(c["why"])
        elif c["kind"] in ("missing", "duplicate"):
            cap[c["kind"]] += 1
            # evidence only (no verdict rule reads it): what the capture saw, and both raw channels
            cap["failedCaptures"].append({
                "timeNs": t, "kind": c["kind"], "why": c["why"], "clicksS": c.get("clicksS"), "risesS": c.get("risesS"),
                "clickWidthS": c.get("clickWidthS"),
                "raw": {"ch1": {"times_s": w1["times_s"], "voltages_v": w1["voltages_v"]},
                        "ch2": {"times_s": w2["times_s"], "voltages_v": w2["voltages_v"]}}})
        else:
            cap["offsetsMs"].append(1000.0 * c["offset_s"])
            cap["offsetTimesNs"].append(t)
            if log and len(cap["offsetsMs"]) % 50 == 0:
                log("   %d edges" % len(cap["offsetsMs"]))
    return cap


def capture_pulse_sweep(scope, beat, click_level=hm.CLICK_LEVEL, now_ns=_mono_ns, watch=None, raw_out=None):
    """One pulse-count sweep (Task 15a fixes 5): a single acquisition of at least hm.PULSE_SWEEP_BEATS beats, triggered on a
    click; its clicks and clock edges (hm.sweep_record). GD-3 rerun: a plain (normal) RAW record of hm.PULSE_SWEEP_POINTS
    points per channel, not peak detect (whose min/max pairs read a rise twice, and whose smoothing hid a doubled gate).
    (record, None) or (None, why). raw_out, a list:
    the record's raw CH1 and CH2 samples are appended (GD-3 rerun: a failed sweep could not be analysed from its edges;
    they are saved beside the evidence by save_sweep_raw, never inside it)."""
    tb, pos = hm.pulse_sweep_timebase(beat)
    why = hm.sweep_dt_problem(beat)
    if why:
        return None, "pulse-count sweep: %s" % why
    scope.channel(1, hm.CLICK_SCOPE[0], hm.CLICK_SCOPE[1])
    scope.channel(2, hm.EDGE_SCOPE[0], hm.EDGE_SCOPE[1])
    arm = scope.arm(tb, pos, "CHAN1", "POS", click_level, free_running=True, points=hm.PULSE_SWEEP_POINTS, acq_type="NORM")
    if arm["state"] == "invalid":
        return None, "pulse-count sweep: %s" % arm["why"]
    if not scope.wait_stop(hm.DIVS_H * tb + 3.0):
        if watch:
            watch.missed()
        return None, "pulse-count sweep: no trigger on the click"
    if watch:
        watch.seen()
    t = now_ns()
    try:
        w1, w2 = scope.waveform(1, tb, points=hm.PULSE_SWEEP_POINTS), scope.waveform(2, tb, points=hm.PULSE_SWEEP_POINTS)
    except hil_scope.ScopeReplyError as e:   # as capture_edges: a failed attempt, retried by the caller
        return None, "pulse-count sweep: %s" % empty_record_text(e)
    if w1.get("invalid") or w2.get("invalid"):
        return None, "pulse-count sweep: %s" % (w1.get("invalid") or w2.get("invalid"))
    rec = hm.sweep_record(w1, w2, t, click_level, acq_type="NORM")
    if raw_out is not None:
        raw_out.append({"timeNs": t, "timebaseS": tb, "startS": w1["times_s"][0], "dtS": rec["dtS"],
                        "clickLevel": click_level, "points": len(w1["voltages_v"]),
                        "ch1V": [round(v, 4) for v in w1["voltages_v"]], "ch2V": [round(v, 4) for v in w2["voltages_v"]]})
    return rec, None


def save_sweep_raw(directory, cap, log=print):
    """Each pulse-count sweep's raw CH1 and CH2 samples as sweep-NN.json.gz in `directory` (NN the index in the
    evidence's pulseSweeps). Not evidence: never read back by the evaluator; a failure to write is logged only."""
    for k, raw in enumerate(cap.get("sweepRaw") or []):
        try:
            with gzip.open(os.path.join(directory, "sweep-%02d.json.gz" % k), "wt") as f:
                json.dump(raw, f, separators=(",", ":"))
        except (OSError, TypeError, ValueError) as e:
            log("   could not write the raw samples of sweep %d: %s" % (k, e))


def save_failed_captures(directory, cap, log=print):
    """Each missing or duplicate capture's raw CH1 and CH2 samples as failed-capture-NN.json.gz in `directory`; returns
    the records without the raw samples and with their file name (None when it could not be written). Evidence only."""
    out = []
    for k, rec in enumerate(cap.get("failedCaptures") or []):
        name = "failed-capture-%02d.json.gz" % k
        slim = {key: v for key, v in rec.items() if key != "raw"}
        try:
            with gzip.open(os.path.join(directory, name), "wt") as f:
                json.dump(dict(slim, **(rec.get("raw") or {})), f, separators=(",", ":"))
            slim["file"] = name
        except (OSError, TypeError, ValueError) as e:
            slim["file"] = None
            log("   could not write the raw samples of failed capture %d: %s" % (k, e))
        out.append(slim)
    return out


def failed_capture_line(fc):
    """One report line for a saved failed capture."""
    t = fc.get("timeNs")
    when = "?"
    if isinstance(t, (int, float)) and not isinstance(t, bool):
        try:
            when = datetime.datetime.fromtimestamp(t / 1e9).strftime("%H:%M:%S.%f")[:-3]
        except (OverflowError, OSError, ValueError):
            pass
    w = fc.get("clickWidthS")
    return "- failed capture %s at %s: %d click(s), %d clock rise(s), click width %s; %s" % (
        fc.get("kind"), when, len(fc.get("clicksS") or []), len(fc.get("risesS") or []),
        "%.3f ms" % (1000 * w) if isinstance(w, (int, float)) and not isinstance(w, bool) else "unknown", fc.get("file"))


SWEEP_CHUNK = 10                              # jitter captures between two checks of the sweep coverage
SWEEP_TARGET = hm.PULSE_COVERAGE + 0.05       # the coverage the collector keeps (the evaluator needs PULSE_COVERAGE)
SWEEP_MARGIN_S = hm.MAX_GAP_S + 1.0           # the judged span runs past the capture to the closing snapshot


def collect_timing(scope, n, window_ms, beat, click_level=hm.CLICK_LEVEL, sleep=time.sleep, log=None,
                   now_ns=_mono_ns, run_start_ns=None, clock=time.monotonic, host_stopped=None):
    """The jitter captures and the pulse-count sweeps, scheduled by elapsed time (Task 15a fixes 6): before every
    SWEEP_CHUNK captures and after the last, sweeps are added while the sweeps' covered time is below SWEEP_TARGET of
    the time since run_start_ns plus SWEEP_MARGIN_S; a final sweep follows the last capture in any case. Every scheduled
    sweep is retried until it is acquired; one attempt budget (2n + 20 arms) serves captures and sweeps alike. A sweep
    still not acquired when the budget runs out is recorded in pulseSweepFailures (the evidence is then incomplete).
    GD-1, GD-2: first a pre-flight capture (click_preflight); then CH1 without a trigger for 3 beats + 5 s stops the run
    (NoTrigger, a Fatal), and `host_stopped` (a callable giving why rb_hil ended, or None) stops it at once (HostStopped)."""
    watch = TriggerWatch(beat, click_level, clock=clock, stop=host_stopped)
    click_preflight(scope, window_ms, watch)
    run_start = run_start_ns if run_start_ns is not None else now_ns()
    budget = [2 * n + 20]
    cap = {"offsetsMs": [], "offsetTimesNs": [], "missing": 0, "duplicate": 0, "acquisitionFailures": [], "requested": n,
           "attempts": 0, "pulseSweeps": [], "pulseSweepFailures": [], "sweepRaw": [], "failedCaptures": []}

    def sweep():   # one scheduled sweep, retried from the shared budget; False once it could not be had
        while budget[0] > 0:
            watch.check()
            budget[0] -= 1
            cap["attempts"] += 1
            rec, why = capture_pulse_sweep(scope, beat, click_level, now_ns, watch=watch, raw_out=cap["sweepRaw"])
            if rec:
                cap["pulseSweeps"].append(rec)
                return True
            cap["acquisitionFailures"].append(why)
        cap["pulseSweepFailures"].append("no attempt left for a scheduled sweep")
        return False

    def keep_coverage():
        while sum(sw["spanS"] for sw in cap["pulseSweeps"]) < SWEEP_TARGET * ((now_ns() - run_start) / 1e9 + SWEEP_MARGIN_S):
            if not sweep():
                return False
        return True

    ok = keep_coverage()
    while ok and len(cap["offsetsMs"]) + cap["missing"] + cap["duplicate"] < n and budget[0] > 0:
        left = n - len(cap["offsetsMs"]) - cap["missing"] - cap["duplicate"]
        part = capture_edges(scope, min(SWEEP_CHUNK, left), window_ms, click_level, sleep=sleep, log=log,
                             now_ns=now_ns, budget=budget, watch=watch)
        for key in ("offsetsMs", "offsetTimesNs", "acquisitionFailures", "failedCaptures"):
            cap[key] += part[key]
        for key in ("missing", "duplicate", "attempts"):
            cap[key] += part[key]
        ok = keep_coverage()
    if ok:
        ok = sweep() and keep_coverage()   # the final sweep, then the coverage up to the closing snapshot
    return cap


def _evidence(cap, path, start_ns, end_ns, snapshots, config, mode, host=None):
    return {"path": path, "mode": mode, "startNs": start_ns, "endNs": end_ns, "edgesRequested": cap["requested"],
            "pulseSweeps": cap.get("pulseSweeps"), "pulseSweepFailures": cap.get("pulseSweepFailures"),
            "offsetsMs": cap["offsetsMs"], "offsetTimesNs": cap["offsetTimesNs"],
            "pulses": {"missing": cap["missing"], "duplicate": cap["duplicate"]},
            "acquisitionFailures": cap["acquisitionFailures"], "snapshots": snapshots, "config": config, "host": host}


def scope_failures(scope):
    """The exceptions that mean the scope itself failed during a capture (gone after _op's retries, or a reply it could
    not make sense of outside a waveform read), as opposed to one unreadable record (hil_scope.ScopeReplyError from a
    waveform read, which capture_edges and capture_pulse_sweep absorb as a failed attempt)."""
    comm = getattr(scope, "comm_faults", lambda: ())()
    return (hil_scope.ScopeMissing, hil_scope.ScopeReplyError, OSError) + tuple(comm)


class ScopeLost(Fatal):
    """The scope failed in the middle of a timing capture (exit 4); the report says so."""


def _invalid_result(name, config, reasons):
    tier = {"verdict": "invalid", "reasons": reasons}
    return {"name": name, "config": config, "evidence": "invalid", "stats": hm.timing_stats([]), "residualMs": None,
            "residuals": [], "counters": {}, "genuineBreaks": 0, "durationS": None, "clarettRatePerMin": None,
            "ship": tier, "diagnostic": dict(tier), "notes": []}


class _HostLog(object):
    """Every event rb_hil sends that the evidence needs: snapshots, go, faults, errors, done."""

    def __init__(self):
        self.snapshots, self.go, self.faults, self.errors, self.done = [], None, [], [], False

    def take(self, ev):
        kind = ev.get("ev")
        if kind == "snapshot":
            self.snapshots.append(ev)
        elif kind == "go":
            self.go = ev.get("t_ns")
        elif kind == "fault":
            self.faults.append(ev.get("what") or json.dumps(ev))
        elif kind == "error":
            self.errors.append(ev.get("message") or json.dumps(ev))
        elif kind == "done":
            self.done = True
        return kind

    def wait(self, host, until, deadline_s, clock=time.monotonic, poll_s=0.5):
        """Polls until an event of a kind in `until` arrives or deadline_s (by `clock`) passes, keeping every event."""
        end = clock() + deadline_s
        while clock() < end:
            ev = self.drain(host, timeout=poll_s, until=until, limit=1)
            if ev is not None and ev.get("ev") in until:
                return ev
        return None

    def drain(self, host, timeout=0.0, until=None, limit=None):
        """Events queued so far (or until one of `until` arrives); never drops a fault or an error."""
        n = 0
        while limit is None or n < limit:
            ev = host.next_event(timeout=timeout)
            if ev is None:
                return None
            n += 1
            if self.take(ev) in (until or ()):
                return ev
        return None


TIMING_READY_S = 40.0   # rb_hil's own readiness timeout (30 s) and margin
TIMING_TAIL_S = 6.0     # after the capture: the closing snapshot and the one after it (one a second)


def timing_live_one(args, scope, host_factory, out, engine_buffer, rate, device_trim_ms, sleep=time.sleep, log=print,
                    now_ns=_mono_ns, clock=time.monotonic):
    """One --timing-live run: topology A with deviceTrimMs.dev1 and Live's reference channel = the click's, rb_hil as Live
    clicking on that channel, the ES-8 at `engine_buffer`, both devices at `rate`, the host at the host buffer;
    `args.edges` clicks after the warm-up, every snapshot, rb_hil's faults, errors, done and exit status; evaluated."""
    live_buffer = args.live_buffer or TIMING_HOST_BUFFER
    # --measure-trim calibrates (the converter latency unknown: the coarse window); otherwise the trim is set and given.
    mode = "calibration" if args.measure_trim else "timing"
    name = "timing-live-%d-%d" % (engine_buffer, int(rate))
    config = {"engineBuffer": engine_buffer, "rate": rate, "liveBuffer": live_buffer, "deviceTrimMs": device_trim_ms,
              "trimMs": 0.0, "tempo": hil_cases.TIMING_TEMPO}
    case = hil_cases.timing_live_case(device_trim_ms, click_out=args.click_out)
    cdir = os.path.join(out, name)
    os.makedirs(cdir, exist_ok=True)
    written = hil_host.seed_config(case, cdir, repo=REPO)
    # Task 15a fixes 9: the trims in force are those of the configuration the plug-in loads, read back from the file.
    with open(os.path.join(cdir, "config", "config.json")) as f:
        on_disk = json.load(f)
    device_trim_ms, global_trim_ms = trim_in_force(on_disk, device_trim_ms, 0.0)
    config.update(deviceTrimMs=device_trim_ms, trimMs=global_trim_ms)
    assert on_disk == written
    path = write_case_file(case, cdir)
    host = host_factory()
    rate_arg = "%d" % rate if float(rate).is_integer() else "%g" % rate
    host.start(path, hil_host.host_env(cdir),
               ["--click-out", str(args.click_out), "--engine-buffer", str(engine_buffer), "--live-buffer", str(live_buffer),
                "--device-rate", rate_arg, "--ready-timeout-s", "30", "--timeout-s", str(int(60 + 10 * args.edges))],
               case_dir=cdir)
    hl = _HostLog()
    cap = {"offsetsMs": [], "offsetTimesNs": [], "missing": 0, "duplicate": 0, "acquisitionFailures": [],
           "requested": args.edges, "attempts": 0}
    ready, stopped, invalid, code, end = None, False, None, None, None
    scope_lost = False
    try:
        ready = hl.wait(host, ("ready", "error", "done"), TIMING_READY_S, clock=clock)
        if ready is None or ready["ev"] != "ready":
            msg = (ready or {}).get("message") or "not ready"
            if ready is not None and ready["ev"] == "error" and ready.get("code") == 3:
                raise AbortRun("rb_hil refused the hardware: %s" % msg)
            invalid = ["rb_hil: %s" % msg]
        else:
            wrong = []
            if ready.get("bufferFrames") != engine_buffer:
                wrong.append("bridge.bufferFrames %s, not %d" % (ready.get("bufferFrames"), engine_buffer))
            if ready.get("sampleRate") != rate:
                wrong.append("bridge.sampleRate %s, not %g" % (ready.get("sampleRate"), rate))
            if ready.get("foreign") is not True:
                wrong.append("the engine is not foreign (Live and the engine on one device?)")
            if ready.get("hostBlock") != live_buffer:
                wrong.append("the host's buffer %s, not %d" % (ready.get("hostBlock"), live_buffer))
            if wrong:
                invalid = ["configuration not applied: " + w for w in wrong]
        if invalid is None:
            host.go()
            go_ns = now_ns()
            sleep(hm.TIMING_WARMUP_S + 0.5)   # the warm-up: its last snapshot is the baseline
            hl.drain(host)
            cd = ready.get("commonDelayMs")
            log("   %s: commonDelay %s ms, %s Live blocks held" % (name, cd, ready.get("liveBlocksHeld")))
            window = hm.capture_window_ms(mode, cd if hm._finite(cd) else 0.0, device_trim_ms, 0.0)
            exited = []

            def host_stopped():   # GD-1: rb_hil's events read between captures; why it ended, or None
                try:
                    hl.drain(host)
                except hil_host.HostExited:
                    exited.append(True)
                if hl.errors:
                    return "rb_hil error: %s" % hl.errors[-1]
                if exited or hl.done:
                    return "rb_hil exited during the capture (its --timeout-s %d s, or a crash)" % int(60 + 10 * args.edges)
                return None

            try:
                cap = collect_timing(scope, args.edges, window, 60.0 / hil_cases.TIMING_TEMPO,
                                     args.click_level, sleep=sleep, log=log, now_ns=now_ns, run_start_ns=go_ns,
                                     clock=clock, host_stopped=host_stopped)
            except HostStopped as e:
                invalid = ["rb_hil stopped while the scope captured: %s" % e]
                log("   stopped: %s" % e)
            except scope_failures(scope) as e:   # the scope itself failed (gone, or its replies unusable): no evidence
                invalid = ["scope failed while it captured: %s: %s" % (type(e).__name__, e)]
                scope_lost = True
                log("   stopped: %s" % invalid[0])
        if invalid is None:
            end = now_ns()   # the capture's end bounds the evaluated window
            log("   %d edges, %d missing, %d duplicate, %d acquisition failures" % (
                len(cap["offsetsMs"]), cap["missing"], cap["duplicate"], len(cap["acquisitionFailures"])))
            tail_end = clock() + TIMING_TAIL_S   # the closing snapshot and the one after it (it lends breaks only)
            while clock() < tail_end and sum(1 for e in hl.snapshots if e.get("t_ns", 0) >= end) < 2:
                hl.drain(host, timeout=0.5, until=("snapshot",), limit=1)
        host.stop()
        stopped = True
        for _ in range(60):
            if hl.drain(host, timeout=1.0, until=("done",)) is not None:
                break
    except hil_host.HostExited:
        pass
    finally:
        if not stopped:
            host.stop()
        code = host.finish(30.0)
    if invalid is not None:
        res = _invalid_result(name, config, invalid)
        res.update(rbHilExit=code, scopeLost=scope_lost)
        return res
    start = hl.go if hl.go is not None else None
    raw = _evidence(cap, "live", start, end, hl.snapshots, config, mode,
                    host={"exit": code, "completed": hl.done, "faults": hl.faults, "errors": hl.errors})
    res = hm.evaluate_timing(raw)
    res.update(name=name, config=config, rbHilExit=code, acquisitionFailures=cap["acquisitionFailures"],
               ready={k: ready.get(k) for k in ("generation", "sampleRate", "bufferFrames", "renderOrder", "foreign",
                                                "commonDelayMs", "liveBlocksHeld", "hostRate", "hostBlock")})
    try:
        with open(os.path.join(cdir, "timing.json"), "w") as f:
            json.dump(raw, f)
    except (OSError, TypeError, ValueError) as e:
        log("   could not write timing.json: %s" % e)
    save_sweep_raw(cdir, cap, log)
    return res


def _fmt(x, f="%.3f"):
    return "-" if x is None else f % x


def _tier_lines(label, tier):
    return ["**%s: %s**" % (label, tier["verdict"])] + ["- " + x for x in tier["reasons"]]


def write_timing_report(out, report):
    """<out>/timing-report.json and timing-report.md: per run its configuration, evidence, figures, counters, losses,
    verdicts and notes, then the set's verdicts (or --measure-trim's trim)."""
    jpath, mpath = os.path.join(out, "timing-report.json"), os.path.join(out, "timing-report.md")
    with open(jpath, "w") as f:
        json.dump(report, f, indent=1, sort_keys=True)
    lines = ["# RackBridge %s (%s)" % (report["mode"], report["started"]), "",
             "git %s; bundle %s" % (report.get("git"), (report.get("bundle") or {}).get("path")), ""]
    for r in report["runs"]:
        st, c = r["stats"], r.get("counters") or {}
        lines += ["## %s" % r.get("name", report["mode"]), "",
                  "config: %s; evidence %s" % (json.dumps(r.get("config")), r.get("evidence")), "",
                  "edges %s of %s requested; mean %s ms; jitter %s us RMS, %s us peak-to-peak; residual %s ms" % (
                      st["n"], r.get("edgesRequested"), _fmt(st["meanMs"]),
                      _fmt(None if st["rmsMs"] is None else 1000 * st["rmsMs"], "%.1f"),
                      _fmt(None if st["p2pMs"] is None else 1000 * st["p2pMs"], "%.1f"), _fmt(r.get("residualMs"), "%+.3f")),
                  "", "segments: %s" % json.dumps(r.get("segments")), "",
                  "counters: %s" % json.dumps(c, sort_keys=True), "",
                  # Task 15c (GD-3): every observed engine generation change with the attempt that explains it
                  "restarts: %s" % ("; ".join(c.get("restarts") or []) or "none"), "",
                  "filter: %s" % json.dumps(r.get("filter")), "",
                  # Gate D rerun: the tap filter's period (ppm from nominal) and the rule of its newest line
                  "filter period: %s" % json.dumps(r.get("filterPeriod")), "",
                  "genuine breaks %s (%s per minute; the Clarett's %s per minute; review threshold %s%s)" % (
                      r.get("genuineBreaks"), _fmt(r.get("breakRatePerMin")), r.get("clarettRatePerMin"),
                      r.get("reviewThreshold"), ", FLAGGED for review" if r.get("reviewFlag") else ""), "",
                  # Task 15c: breaks of the destination device that cut instances (eligible events), recorded as a rate
                  "destination breaks %s (%s per minute; the reference %s per minute, owner to confirm; review threshold %s%s)" % (
                      r.get("destinationBreaks"), _fmt(r.get("destinationRatePerMin")),
                      _fmt(r.get("destinationReferencePerMin")), r.get("destinationReviewThreshold"),
                      ", FLAGGED for review" if r.get("destinationReviewFlag") else ""), ""]
        lines += _tier_lines("ship", r["ship"]) + [""] + _tier_lines("diagnostic", r["diagnostic"]) + [""]
        lines += ["- note: " + n for n in r.get("notes") or []]
        lines.append("")
        fcs = r.get("failedCaptures") or []
        if fcs:
            lines += ["failed captures (evidence only, not a verdict input): %d" % len(fcs), ""]
            lines += [failed_capture_line(x) for x in fcs] + [""]
    s = report.get("set")
    if s:
        lines += ["## All runs", "", "residuals spread %s ms; genuine breaks %d in %.1f min (review threshold %s%s)" % (
            _fmt(s["residualSpreadMs"]), s["genuineBreaks"], s["minutes"], s["reviewThreshold"],
            ", FLAGGED for review" if s["reviewFlag"] else ""),
                  "destination breaks %s (review threshold %s%s)" % (
                      s.get("destinationBreaks"), s.get("destinationReviewThreshold"),
                      ", FLAGGED for review" if s.get("destinationReviewFlag") else ""), ""]
        lines += _tier_lines("ship", s["ship"]) + [""] + _tier_lines("diagnostic", s["diagnostic"])
    if report.get("trim"):
        lines += ["", "**trim:** %s" % report["trim"]["text"]]
    if report.get("abort"):   # GD-1: why the run stopped early
        lines += ["", "**stopped:** %s" % report["abort"]]
    with open(mpath, "w") as f:
        f.write("\n".join(lines) + "\n")
    return jpath, mpath


def _timing_report(args, mode):
    return {"mode": mode, "started": now_iso(), "finished": None, "git": git_head(), "bundle": bundle_info(args.bundle),
            "runs": [], "set": None}


def _open_scope(args, report):
    import hil_scope
    scope = hil_scope.Scope()
    try:
        scope.open()
    except hil_scope.ScopeBusy as e:
        raise Refused("scope busy: %s" % e)
    except hil_scope.ScopeMissing as e:
        raise Refused("no scope: %s" % e)
    report["scope"] = {"idn": scope.idn(), "probe": {}}
    scope_preflight(scope, args, report)
    return scope


def timing_live_run(args, out, scope=None, host_factory=None, preflight_fn=None, now_ns=_mono_ns, sleep=time.sleep):
    """Gate D's Part 1 (Live closed): one run per configuration, or --measure-trim's one run and the trim to set (only
    after a clean run whose only ship failure is the residual the trim corrects: hil_measure.trim_recommendation)."""
    (preflight_fn or preflight)(args)
    report = _timing_report(args, "timing-live")
    scope = scope or _open_scope(args, report)
    host_factory = host_factory or (lambda: hil_host.RbHil(args.rb_hil, args.bundle))
    trim = args.device_trim_ms or 0.0
    try:
        for buf, rate in timing_configurations(args):
            print("== timing-live: ES-8 %d frames at %g Hz, deviceTrimMs %+.2f" % (buf, rate, trim), flush=True)
            res = timing_live_one(args, scope, host_factory, out, buf, rate, trim, sleep=sleep, now_ns=now_ns)
            report["runs"].append(res)
            print("   ship %s, diagnostic %s%s" % (res["ship"]["verdict"], res["diagnostic"]["verdict"],
                  "".join("\n   - " + x for x in res["ship"]["reasons"])), flush=True)
            if res.get("scopeLost"):   # rb_hil is stopped, the run is in the report; every further configuration would
                report["abort"] = res["ship"]["reasons"][0] + " (the remaining configurations were not run)"   # need the scope
                print("   " + report["abort"], flush=True)
                break
        if args.measure_trim:
            r = report["runs"][0]
            t, why = hm.trim_recommendation(r, trim)
            if t is not None:
                report["trim"] = {"measuredMs": r["stats"]["meanMs"], "commonDelayMs": r["commonDelayMs"], "trimMs": t,
                                  "text": "measured %.3f ms against commonDelay %.3f ms: set deviceTrimMs.dev1 = %.2f ms"
                                          % (r["stats"]["meanMs"], r["commonDelayMs"], t)}
                print(report["trim"]["text"])
            else:
                report["noTrim"] = why
                print("no trim: %s" % why)
        else:
            report["set"] = hm.evaluate_timing_runs(report["runs"])
    except AbortRun as e:
        report["abort"] = str(e)
        raise Refused(str(e))
    except Fatal as e:   # GD-1: no trigger on CH1; the report says why the run stopped
        report["abort"] = str(e)
        raise
    finally:
        try:
            scope.close()
        except Exception:
            pass
        report["finished"] = now_iso()
        jpath, mpath = write_timing_report(out, report)
        print("report: %s\nreport: %s" % (mpath, jpath))
    if args.measure_trim:
        return EXIT_OK if report.get("trim") else EXIT_FAIL
    return EXIT_OK if report["set"]["ship"]["verdict"] == "pass" else EXIT_FAIL


def trim_in_force(cfg, cli_device, cli_trim):
    """(deviceTrimMs of the engine's device, trimMs) as the configuration Live's plug-in reads holds them (Task 15a
    fixes 9): the engine's device is module es8's (else the first studio device); a device with no deviceTrimMs entry
    runs at the engine's 0, and a file without trimMs likewise. Each must be a number within the engine's range; a CLI
    value, when given, must agree. Refused otherwise (nothing opened yet)."""
    if not isinstance(cfg, dict) or not cfg:
        raise Refused("no configuration to read the trims in force from (--config-file)")
    dev = next((m.get("device") for m in cfg.get("modules") or [] if isinstance(m, dict) and m.get("id") == "es8"), None)
    if dev is None and cfg.get("devices"):
        dev = (cfg["devices"][0] or {}).get("id")
    if dev is None:
        raise Refused("config: no studio device for the engine (module es8's, or the first)")
    trims = cfg.get("deviceTrimMs", {})
    if not isinstance(trims, dict):
        raise Refused("config: deviceTrimMs is not an object")
    found = {"deviceTrimMs": trims.get(dev, 0.0), "trimMs": cfg.get("trimMs", 0.0)}
    for key, cli in (("deviceTrimMs", cli_device), ("trimMs", cli_trim)):
        v = found[key]
        if not hm._finite(v) or abs(v) > hm.MAX_TRIM_MS:
            raise Refused("config: %s %r is not a number within +-%g ms" % (key, v, hm.MAX_TRIM_MS))
        if cli is not None and abs(cli - v) > 1e-9:
            raise Refused("--%s %g differs from the configuration's %s %g" % (
                "device-trim-ms" if key == "deviceTrimMs" else "trim-ms", cli, key, v))
    return float(found["deviceTrimMs"]), float(found["trimMs"])


SNAPSHOT_MARGIN_NS = 5 * 1_000_000_000   # snapshots read from the log this far around the capture


def timing_scope_run(args, out, scope=None, clock=time.monotonic):
    """Gate D's Part 2 (real Live playing its click; no host): the edges from the scope (saved in edges.json, or read
    back with --edges-from), the snapshots of instance --label from the plug-in's snapshots log around the capture, the
    the same evidence and the same rules as --timing-live."""
    report = _timing_report(args, "timing-scope")
    device_trim, global_trim = trim_in_force(hil_host.read_owner_config(args.config_file), args.device_trim_ms, args.trim_ms)
    if args.edges_from:
        with open(args.edges_from) as f:
            saved = json.load(f)
        report["edgesFrom"] = args.edges_from
    else:
        scope = scope or _open_scope(args, report)
        start = time.time_ns()
        time.sleep(hm.TIMING_WARMUP_S + 0.5)   # the warm-up: the evaluated edges come after it
        try:
            window = hm.capture_window_ms("timing", args.common_delay_ms if args.common_delay_ms is not None else 25.0,
                                          device_trim, global_trim)
            if args.common_delay_ms is None:   # commonDelay not given: the window spans every admitted commonDelay
                window = (0.0 - hm.RESIDUAL_WINDOW_MS, 60.0)
            cap = collect_timing(scope, args.edges, window, 60.0 / args.tempo, args.click_level, log=print,
                                 now_ns=time.time_ns, run_start_ns=start, clock=clock)
        except Fatal as e:   # GD-1: no trigger on CH1: the report says so, no edges.json
            report["abort"] = str(e)
            report["finished"] = now_iso()
            write_timing_report(out, report)
            raise
        except scope_failures(scope) as e:   # the scope failed mid-capture: the report says so, no edges.json
            report["abort"] = "scope failed while it captured: %s: %s" % (type(e).__name__, e)
            report["finished"] = now_iso()
            write_timing_report(out, report)
            raise ScopeLost(report["abort"]) from e
        finally:
            try:
                scope.close()
            except Exception:
                pass
        saved = {"offsetsMs": cap["offsetsMs"], "offsetTimesNs": cap["offsetTimesNs"], "edgesRequested": cap["requested"],
                 "pulseSweeps": cap["pulseSweeps"], "pulseSweepFailures": cap["pulseSweepFailures"],
                 "pulses": {"missing": cap["missing"], "duplicate": cap["duplicate"]},
                 "acquisitionFailures": cap["acquisitionFailures"], "startNs": start, "endNs": time.time_ns()}
        with open(os.path.join(out, "edges.json"), "w") as f:
            json.dump(saved, f)
        save_sweep_raw(out, cap)
        saved["failedCaptures"] = save_failed_captures(out, cap)
        with open(os.path.join(out, "edges.json"), "w") as f:
            json.dump(saved, f)
        time.sleep(2.5)   # the plug-in logs a snapshot a second: one after the last edge
    start, end = saved.get("startNs"), saved.get("endNs")
    snapshots = []
    if hm._finite(start) and hm._finite(end):
        try:
            with open(args.snapshots_log) as f:
                snapshots = hm.snapshots_from_log(f, args.label, start - SNAPSHOT_MARGIN_NS, end + SNAPSHOT_MARGIN_NS)
        except OSError as e:
            print("run.py: cannot read %s: %s" % (args.snapshots_log, e), file=sys.stderr)
    config = {"liveBuffer": args.live_buffer, "engineBuffer": args.engine_buffer, "rate": args.engine_rate,
              "deviceTrimMs": device_trim, "trimMs": global_trim, "tempo": args.tempo}
    raw = {"path": "scope", "mode": "timing", "startNs": start, "endNs": end, "edgesRequested": saved.get("edgesRequested"),
           "pulseSweeps": saved.get("pulseSweeps"), "pulseSweepFailures": saved.get("pulseSweepFailures"),
           "offsetsMs": saved.get("offsetsMs"), "offsetTimesNs": saved.get("offsetTimesNs"), "pulses": saved.get("pulses"),
           "acquisitionFailures": saved.get("acquisitionFailures"), "snapshots": snapshots, "config": config,
           "host": None}
    res = hm.evaluate_timing(raw)
    res.update(name="timing-scope", config=config, label=args.label, snapshotsLog=args.snapshots_log,
               snapshotsRead=len(snapshots))
    fcs = saved.get("failedCaptures")   # evidence only; an older edges.json has none
    res["failedCaptures"] = [x for x in fcs if isinstance(x, dict)] if isinstance(fcs, list) else []
    report["runs"].append(res)
    report["finished"] = now_iso()
    jpath, mpath = write_timing_report(out, report)
    print("ship %s, diagnostic %s%s" % (res["ship"]["verdict"], res["diagnostic"]["verdict"],
                                        "".join("\n- " + x for x in res["ship"]["reasons"])))
    print("report: %s\nreport: %s" % (mpath, jpath))
    return EXIT_OK if res["ship"]["verdict"] == "pass" else EXIT_FAIL


RESTART_BEFORE_NS = 10 * 1_000_000_000   # --restart-check: snapshots read from this long before the operation


def restart_check_run(args, out):
    """Checklist T7: a deliberate restart at --at, judged from instance --label's snapshots (hil_measure.evaluate_restart);
    no timing verdict."""
    try:
        with open(args.snapshots_log) as f:
            # The closing snapshot and one following support interval past the requested end (hil_measure._window
            # decides which of them count); everything later is not read.
            snaps = hm.snapshots_from_log(f, args.label, args.at - RESTART_BEFORE_NS,
                                          args.at + int((args.for_s + 2 * hm.MAX_GAP_S + 1.0) * 1e9))
    except OSError as e:
        print("run.py: cannot read %s: %s" % (args.snapshots_log, e), file=sys.stderr)
        snaps = []
    res = hm.evaluate_restart(snaps, args.at, args.at + int(args.for_s * 1e9))
    report = {"mode": "restart-check", "started": now_iso(), "label": args.label, "atNs": args.at, "forS": args.for_s,
              "snapshotsRead": len(snaps), "result": res}
    with open(os.path.join(out, "restart-report.json"), "w") as f:
        json.dump(report, f, indent=1, sort_keys=True)
    with open(os.path.join(out, "restart-report.md"), "w") as f:
        f.write("# RackBridge restart check (%s)\n\n**%s**\n%s\nrestart at %s s, locked again %s s after it\n"
                "cause: %s\n" % (
            report["started"], res["verdict"], "".join("- %s\n" % x for x in res["reasons"]), res["restartS"],
            res["relockS"], res.get("attempt")))   # Task 15c (GD-3): the restart attempt it judged
    print("restart check: %s%s%s" % (res["verdict"], "".join("\n- " + x for x in res["reasons"]),
                                     "\ncause: %s" % res["attempt"] if res.get("attempt") else ""))
    return EXIT_OK if res["verdict"] == "pass" else EXIT_FAIL


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    if args.restart_check:
        out = args.out or default_out()
        if inside_repo(out):
            print("run.py: --out %s is inside the repo; use a scratch directory" % out, file=sys.stderr)
            return EXIT_USAGE
        os.makedirs(out, exist_ok=True)
        return restart_check_run(args, out)
    if args.timing_live or args.timing_scope:
        install_termination_handlers()   # a terminated runner still stops rb_hil through its teardown (the restore)
        out = args.out or default_out()
        if inside_repo(out):
            print("run.py: --out %s is inside the repo; use a scratch directory" % out, file=sys.stderr)
            return EXIT_USAGE
        os.makedirs(out, exist_ok=True)
        try:
            return timing_live_run(args, out) if args.timing_live else timing_scope_run(args, out)
        except Refused as e:
            print("run.py: refused: %s" % e, file=sys.stderr)
            return EXIT_REFUSED
        except Fatal as e:
            print("run.py: stopped: %s" % e, file=sys.stderr)
            return EXIT_FATAL
        except RunnerTerminated as e:
            print("run.py: terminated (%s): rb_hil was stopped through its teardown" % e, file=sys.stderr)
            return 128 + signal.SIGTERM
    if args.survey_table and any(inside_repo(p) for p in hil_report.survey_table_paths(args.survey_table)):
        print("run.py: --survey-table must be outside the repo", file=sys.stderr)
        return EXIT_USAGE
    owner = hil_host.read_owner_config()
    # M7 Task 22: the ES-5 modes drive es5.gate<n>: the owner's studio (a v2 file as migrated) needs the es5 module.
    if es5_jack(args) and not any(m.get("id") == "es5" for m in hil_host.v3_config(owner).get("modules") or []):
        print("run.py: ES-5 modes need the ES-5 in the owner's studio; it has no es5 module (v2: es5Enabled false). "
              "Add the ES-5 on the Hardware page before running.", file=sys.stderr)
        return EXIT_USAGE
    if args.es5_map:
        cases = hil_cases.es5_map_cases(args.es5_map, es5_jack2(args))
    elif args.es5_gates:
        cases = hil_cases.es5_gate_cases(args.es5_gates, es5_jack2(args))
    else:
        cases = hil_cases.survey_cases(args.survey, check_trim=args.check_trim) if args.survey else hil_cases.all_cases(args.ch2, owner)
    if args.loopback and not args.survey and not es5_jack(args) and owner.get("inputsAllowed") is False:
        print("run.py: the inputs are switched off in config.json: the loopback cases force them on")
    if args.loopback and not args.survey and not es5_jack(args) and not hil_cases.has_input_trim(owner):
        print("run.py: loop-trim-check and loop-pitch omitted: config.json holds no trim of ES-8 in 1 "
              "(Calibrate page, Trim inputs, ES-8 out 2 as the reference)")
    sel = hil_cases.select(cases, args.case)
    if args.case and not sel:
        print("run.py: no case or group %r (have: %s)" % (args.case, ", ".join(c["name"] for c in cases)), file=sys.stderr)
        return EXIT_USAGE
    if args.list:
        for c in sel:
            print("%-16s %-8s %-8s %-5s %d" % (c["name"], c["group"], ",".join(c["needs"]), "fatal" if c["fatal"] else "-",
                                               len(c["checks"])))
        return EXIT_OK
    out = args.out or default_out()
    if inside_repo(out):
        print("run.py: --out %s is inside the repo; use a scratch directory" % out, file=sys.stderr)
        return EXIT_USAGE
    os.makedirs(out, exist_ok=True)
    if not es5_jack(args):
        # ES-8 suites start with probe, transfer and swing. ES-5 has its own gate sanity instead.
        prerequisites = [c for c in cases if c["name"] in ("probe", "transfer", "swing")]
        sel = prerequisites + [c for c in sel if c["name"] not in ("probe", "transfer", "swing")]
        sel = hil_cases.prepare_transfers(sel, args.ch2)
    if args.dry_run:
        return dry_run(args, sel, out)
    try:
        return real_run(args, sel, out)
    except Refused as e:
        print("run.py: refused: %s" % e, file=sys.stderr)
        return EXIT_REFUSED
    except Fatal as e:
        print("run.py: stopped: %s" % e, file=sys.stderr)
        return EXIT_FATAL


if __name__ == "__main__":
    sys.exit(main())
