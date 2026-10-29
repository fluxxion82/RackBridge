"""hil-report.json and hil-report.md (docs/plans/2026-10-28-hil-rig.md, Task 5 Step 8). Python 3.9, stdlib only."""

import json
import os

LIMITATIONS = [
    "CC, aftertouch and pitch bend reach the VST3 as one parameter value per block (iPlug2): steps are block-stepped.",
    "The Calibrate page's test level, setOutputTrim, setTable and importCalibration are not reachable from a host: not covered.",
    "Host-placed edges are timed to one buffer (TOL_T_HOST) in any case whose `ready` reported a render order other than after-host.",
    "Velocity and mod are checked only for gross faults at 1 V/div (about +-0.4 V): a one-step velocity or CC error (39 mV) is not seen.",
    "The outer pitch-linear octave pairs read at 500 mV/div: blind to a semitone (a slope error above about 10 % per octave fails).",
    "The fine -100 ct pair at 20 mV/div has no window margin: a gross fault at its clipped end reports invalid, not fail; the +50 ct pair carries the failing check.",
]


def summarise(cases):
    s = {"pass": 0, "fail": 0, "invalid": 0, "skip": 0, "error": 0}
    for c in cases:
        s[c["status"]] = s.get(c["status"], 0) + 1
    return s


def _fmt(x):
    if isinstance(x, float):
        return "%.6g" % x
    if isinstance(x, dict):
        return ", ".join("%s %s" % (k, _fmt(v)) for k, v in x.items())
    if isinstance(x, list):
        return "[" + ", ".join(_fmt(v) for v in x) + "]"
    return str(x)


def verdict(report, s):
    """ABORTED when the run stopped early (whatever the cases that ran say), else PASS or FAIL."""
    if report.get("abort"):
        return "ABORTED"
    return "PASS" if s["fail"] + s["error"] + s["invalid"] == 0 else "FAIL"


def write(out_dir, report):
    report["summary"] = summarise(report["cases"])
    report["verdict"] = verdict(report, report["summary"])
    jpath = os.path.join(out_dir, "hil-report.json")
    with open(jpath, "w") as f:
        json.dump(report, f, indent=1, sort_keys=False, default=str)
    s = report["summary"]
    n = len(report["cases"])
    lines = ["# RackBridge HIL report %s" % report.get("started", ""), "",
             "git %s, bundle mtime %s%s" % (report.get("git"), (report.get("bundle") or {}).get("mtime"),
                                            ", dry run" if (report.get("options") or {}).get("dryRun") else ""), ""]
    host = report.get("host") or {}
    if host:
        lines += ["Host: rate %s, bufferFrames %s, render order %s" % (host.get("rate"), host.get("bufferFrames"),
                                                                     host.get("renderOrder")), ""]
    scope = report.get("scope") or {}
    if scope.get("idn"):
        lines += ["Scope: %s, probe %s" % (scope.get("idn"), scope.get("probe")), ""]
    for ch, tr in sorted((report.get("transfers") or {}).items()):
        lines += ["Transfer CH%s: g %.6g, b %+.6g V, u_minus %.6g V, u_plus %.6g V, "
                  "spread_minus %.6g V, spread_plus %.6g V%s" % (
                      ch, tr["g"], tr["b"], tr["u_minus"], tr["u_plus"], tr["spread_minus"], tr["spread_plus"],
                      " (identity, no scope)" if (report.get("options") or {}).get("dryRun") else ""), ""]
    if report.get("abort"):
        lines += ["**Run stopped:** %s" % report["abort"], ""]
    bad = s["fail"] + s["error"] + s["invalid"]
    head = {"ABORTED": "ABORTED after %d case%s" % (n, "" if n == 1 else "s"), "PASS": "PASS",
            "FAIL": "FAIL %d of %d" % (bad, n)}[report["verdict"]]
    lines += [head + " (pass %d, fail %d, invalid %d, skip %d, error %d)" % (s["pass"], s["fail"], s["invalid"], s["skip"], s["error"]), ""]
    noted = [c for c in report["cases"] if c.get("notes")]
    if noted:
        lines += ["Notes:", ""] + ["- %s: %s" % (c["name"], c["notes"]) for c in noted] + [""]
    lines += ["| case | status | failed checks |", "|---|---|---|"]
    for c in report["cases"]:
        failed = [k["id"] for k in c.get("checks", []) if k.get("pass") is False]
        inval = [k["id"] for k in c.get("checks", []) if k.get("pass") is None]
        cell = ", ".join(failed) + ((" (invalid: %s)" % ", ".join(inval)) if inval else "")
        lines.append("| %s | %s | %s |" % (c["name"], c["status"] + (" (%s)" % c["reason"] if c.get("reason") else ""), cell))
    lines.append("")
    for c in report["cases"]:
        if c["status"] in ("pass", "skip"):
            continue
        lines += ["## %s: %s" % (c["name"], c["status"]), ""]
        if c.get("reason"):
            lines += [c["reason"], ""]
        for k in c.get("checks", []):
            if k.get("pass") is True:
                continue
            lines.append("- `%s` (%s, CH%s, %s): expected %s, measured %s, tol %s%s" % (
                k["id"], k["kind"], k.get("ch"), "fail" if k.get("pass") is False else "invalid",
                _fmt(k.get("expected")), _fmt(k.get("measured")), _fmt(k.get("tol")),
                (": " + k["note"]) if k.get("note") else ""))
        lines.append("")
    lines += ["## Known limitations", ""] + ["- " + l for l in LIMITATIONS + report.get("limitations", [])] + [""]
    mpath = os.path.join(out_dir, "hil-report.md")
    with open(mpath, "w") as f:
        f.write("\n".join(lines))
    return jpath, mpath
