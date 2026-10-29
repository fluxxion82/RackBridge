#!/usr/bin/env python3
"""RackBridge hardware test rig orchestrator (docs/plans/2026-10-28-hil-rig.md, Phase B/C).

Real runs (Live closed, only the scope patched): ~/Development/tools/rigol-mcp/.venv/bin/python
scripts/hil/run.py --out <scratch dir>. --list, --dry-run and the unit tests need no scope, no rb_hil hardware run
and no rigol_mcp import, and run on Python 3.9.
"""

import argparse
import datetime
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import hil_cases  # noqa: E402
import hil_host  # noqa: E402
import hil_measure as hm  # noqa: E402
import hil_report  # noqa: E402

REPO = hil_cases.REPO
EXIT_OK, EXIT_FAIL, EXIT_USAGE, EXIT_REFUSED, EXIT_FATAL = 0, 1, 2, 3, 4


class Refused(Exception):
    """Preflight refused the run (exit 3)."""


class Fatal(Exception):
    """A fatal case failed: setup or the probe (exit 4)."""


def now_iso():
    return datetime.datetime.now().astimezone().isoformat(timespec="seconds")


def parse_args(argv):
    p = argparse.ArgumentParser(description="RackBridge hardware test rig")
    p.add_argument("--out", help="report directory (outside the repo); default $TMPDIR/rackbridge-hil-<time>")
    p.add_argument("--case", help="one case name or a group name")
    p.add_argument("--list", action="store_true")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--ch2", action="store_true", help="CH2 is patched to ES-8 out 2")
    p.add_argument("--tol-scale", type=float, default=1.0)
    p.add_argument("--bundle", default=os.path.expanduser("~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3"))
    p.add_argument("--rb-hil", default=os.path.join(REPO, "RackBridge/tests/build/rb_hil"))
    p.add_argument("--rate", type=float, default=44100.0, help="dry run only")
    p.add_argument("--block", type=int, default=512, help="dry run only")
    p.add_argument("--no-build", action="store_true")
    p.add_argument("--stop-on-fail", action="store_true")
    return p.parse_args(argv)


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
    try:
        mt = datetime.datetime.fromtimestamp(os.path.getmtime(path)).astimezone().isoformat(timespec="seconds")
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
        extra = " (probe guard)" if check.get("probe_guard") else ""
        return ["%s at %s: %s, %s: expect %.4f V +- %.4f%s" % (check["id"], check["at"], _chan(check["ch"], s, o), DC_MODE,
                                                              check["expect"], hm.tol_dc_abs(s, o, tk), extra)]
    if k == "dc_rel":
        s, o = check["scale"], check["offset"]
        return ["%s %s -> %s: %s, %s: expect delta %.4f V +- %.4f%s" % (
            check["id"], check["a"], check["b"], _chan(check["ch"], s, o), DC_MODE, check["expect_delta"],
            hm.tol_dc_rel(check["expect_delta"], s, tk), " (clip: invalid)" if check.get("clip") else "")]
    if k == "fit":
        return ["%s: fit over %d points at %s, slope %.3f +- %.0f %%, residual <= %.4f V" % (
            check["id"], len(check["points"]), _chan(check["ch"], check["scale"], check["offset"]), check["slope"],
            hm.TOL_LIN_SLOPE * 100 * tk, hm.tol_lin_residual(check["scale"], tk))]
    if k == "capture":
        t = check["trigger"]
        out = ["%s arm %s read %s: capture %s position %g s, trigger %s %s %.3g V%s, %s" % (
            check["id"], check["arm"], check["read"], _tb(check["timebase"]), check["position"], t["source"], t["slope"],
            t["level"], ", free running" if check["free_running"] else "", _chan(check["ch"], check["scale"], check["offset"]))]
        for ev in check["eval"]:
            out.append("    %s" % json.dumps(ev))
        return out
    if k == "summary":
        return ["summary: rb_hil exit 0, delta dropped/overflow/pushFailures 0, late/lateAnchors 0 after-host, skips"]
    if k == "diff":
        return ["%s: %s minus %s, reported only" % (check["id"], check["a_check"], check["b_check"])]
    return [json.dumps(check)]


def config_diff(owner, cfg):
    out = []
    for key in sorted(set(owner) | set(cfg)):
        if owner.get(key) != cfg.get(key):
            out.append("%s: %s -> %s" % (key, json.dumps(owner.get(key)), json.dumps(cfg.get(key))))
    return out


def base_report(args, out):
    return {"schema": 1, "started": now_iso(), "finished": None, "git": git_head(), "bundle": bundle_info(args.bundle),
            "host": {"rate": None, "block": None, "bufferFrames": None, "renderOrder": None},
            "scope": {"idn": None, "probe": {"1": None, "2": None}},
            "options": {"ch2": args.ch2, "case": args.case, "tolScale": args.tol_scale, "dryRun": bool(args.dry_run)},
            "summary": {}, "cases": [], "limitations": []}


def dry_run(args, cases, out):
    owner = hil_host.read_owner_config()
    report = base_report(args, out)
    report["host"].update({"rate": args.rate, "block": args.block, "bufferFrames": args.block})
    ctx = {"tol_scale": args.tol_scale, "rate": args.rate, "buffer": args.block}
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
        report["cases"].append({"name": case["name"], "group": case["group"], "status": status, "reason": reason,
                                "durationS": 0.0, "rbHil": {}, "checks": []})
    report["finished"] = now_iso()
    jpath, mpath = hil_report.write(out, report)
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


def real_run(args, cases, out):
    import hil_scope
    preflight(args)
    hil_scope.Scope().open()
    return EXIT_REFUSED


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    owner = hil_host.read_owner_config()
    cases = hil_cases.all_cases(args.ch2, owner)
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
