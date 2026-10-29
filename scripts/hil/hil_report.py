"""hil-report.json and hil-report.md (docs/plans/2026-10-28-hil-rig.md, Task 5 Step 8). Python 3.9, stdlib only."""

import json
import os

LIMITATIONS = [
    "CC, aftertouch and pitch bend reach the VST3 as one parameter value per block (iPlug2): steps are block-stepped.",
    "The Calibrate page's test level, setOutputTrim, setTable and importCalibration are not reachable from a host: not covered.",
    "Host-placed edges are timed to one buffer (TOL_T_HOST) in any case whose `ready` reported a render order other than after-host.",
    "Velocity and mod checks catch gross faults; a one-step velocity or CC error (39 mV) is not always seen.",
    "The transfer removes common gain and offset of the whole chain: a software error shared by every output path cannot be distinguished from ES-8 or scope error here.",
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
                  "spread_minus %.6g V, spread_plus %.6g V, u_b %.6g V, u_g %.6g, verified %s, clips %s%s" % (
                      ch, tr["g"], tr["b"], tr["u_minus"], tr["u_plus"], tr["spread_minus"], tr["spread_plus"],
                      tr["u_b"], tr["u_g"], tr.get("verified", False), _fmt(tr.get("clip_levels", {})),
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


def suggest_trim(tr):
    """Renderer applies fraction * scale + offset before clamping; offsetMv is the Calibrate page's units."""
    scale = 1.0 / tr["g"]
    offset = -tr["b"] / (10.0 * tr["g"])
    return {"scale": scale, "offset": offset, "offsetMv": offset * 10000,
            "withinBounds": 0.9 <= scale <= 1.1 and abs(offset) <= 0.05}


def survey_table_paths(path):
    stem, ext = os.path.splitext(os.path.abspath(os.path.expanduser(path)))
    if ext.lower() not in (".md", ".json"):
        stem = os.path.abspath(os.path.expanduser(path))
    return stem + ".md", stem + ".json"


def write_survey(out_dir, report, table=None):
    """Write survey artifacts, and merge only a successful measured row into the cumulative table."""
    options = report.get("options") or {}
    dry = options.get("dryRun", False)
    tr = (report.get("transfers") or {}).get("1") or {}
    row = dict(tr, output=options["survey"], started=report.get("started"), dryRun=dry,
               verdict=report.get("verdict"), abort=report.get("abort"))
    row["suggestedTrim"] = suggest_trim(tr) if tr.get("verified") and report.get("verdict") == "PASS" and not dry else None
    with open(os.path.join(out_dir, "survey.json"), "w") as f:
        json.dump(row, f, indent=1)
    lines = ["# ES-8 output %s survey" % row["output"], "", "Verdict: %s%s" % (
        row["verdict"], "; dry run, identity transfer, no measurements" if dry else ""), ""]
    if row.get("abort"):
        lines += ["Aborted: " + row["abort"], ""]
    for key in ("g", "b", "u_b", "u_g", "u_minus", "u_plus", "spread_zero", "spread_minus", "spread_plus", "clip_levels", "linearity"):
        lines.append("- %s: %s" % (key, _fmt(row.get(key))))
    lines += ["", "## Cross-setting consistency", "", "| level V | V/div | offset V | residual V | budget V |",
              "|---|---|---|---|---|"]
    for c in row.get("consistency", []):
        lines.append("| %g | %g | %g | %.6g | %.6g |" % (c["level"], c["scale"], c["offset"], c["residual"], c["tol"]))
    lines += ["", "## Suggested Calibrate values", "",
              "scale = 1 / g; offset fraction = -b / (10 * g); offset mV = -1000 * b / g.", "",
              "The renderer sends fraction * scale + offset. The measured voltage is g * [10 * fraction] + b.", ""]
    trim = row["suggestedTrim"]
    if trim:
        lines += ["ES-8 out %d: Scale %.7f, Offset %+.3f mV." % (row["output"], trim["scale"], trim["offsetMv"]), "",
                  "Enter these in the Calibrate page's output row. No trim is applied by this survey.", ""]
        if not trim["withinBounds"]:
            lines += ["These values are outside the Calibrate page's allowed range. Check the setup.", ""]
    else:
        lines += ["No measured trim suggestion is available.", ""]
    lines += ["This calibrates the common plug-in, ES-8, cable and scope gain and offset together.",
              "A shared software scaling error cannot be distinguished here. Saturation is not corrected by trim.", ""]
    with open(os.path.join(out_dir, "survey.md"), "w") as f:
        f.write("\n".join(lines))
    if table and trim:
        mdpath, jpath = survey_table_paths(table)
        try:
            with open(jpath) as f:
                rows = json.load(f)["outputs"]
        except FileNotFoundError:
            rows = []
        merged = {int(r["output"]): r for r in rows}
        merged[row["output"]] = row
        rows = [merged[n] for n in sorted(merged)]
        os.makedirs(os.path.dirname(jpath), exist_ok=True)
        # JSON is the source of truth. Re-render the Markdown after replacing this output's row.
        with open(jpath, "w") as f:
            json.dump({"schema": 1, "outputs": rows}, f, indent=1)
        lines = ["# ES-8 output survey table", "", "One latest passing measurement per output. No trim has been applied.", "",
                 "| output | g | b V | u_b V | u_g | clip + V | clip - V | scale | offset mV | measured |",
                 "|---|---|---|---|---|---|---|---|---|---|"]
        for r in rows:
            clips, t = r.get("clip_levels", {}), r["suggestedTrim"]
            lines.append("| %d | %.7g | %.6g | %.6g | %.6g | %s | %s | %.7f | %+.3f | %s |" % (
                r["output"], r["g"], r["b"], r["u_b"], r["u_g"], clips.get("positive"), clips.get("negative"),
                t["scale"], t["offsetMv"], r.get("started")))
        with open(mdpath, "w") as f:
            f.write("\n".join(lines) + "\n")
    return row
