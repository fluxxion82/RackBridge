"""hil-report.json and hil-report.md (docs/plans/2026-10-28-hil-rig.md, Task 5 Step 8). Python 3.9, stdlib only."""

import json
import os

import hil_measure as hm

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
    options = report.get("options") or {}
    jack = options.get("es5Map") or options.get("es5Gates")
    if jack:
        jack2 = options.get("ch2Es5")
        lines += ["CH1 on ES-5 gate jack %d%s. ES-8 probe and transfer omitted." % (
                      jack, ", CH2 on ES-5 gate jack %d (shared acquisitions)" % jack2 if jack2 else ""),
                  "ES-5 widths, dips, intervals and jitter are capture-relative. Mark-relative decoder latency is informational only; no latency verdict.", ""]
        lines += ["ES-5 timing levels: %s. Minimum measured high %g V. RAW waveform points %d; clock-rate uses 1200-point NORM." % (
            _fmt((report.get("es5") or {}).get("levels") or "derived after sanity; not measured"), hm.ES5_MIN_HIGH_V, hm.ES5_POINTS), ""]
        if jack2:
            lines += ["CH2 timing levels: %s. Two-channel captures use %d RAW points per channel." % (
                _fmt((report.get("es5") or {}).get("levelsCh2") or "derived after sanity; not measured"), hm.ES5_POINTS_DUAL), ""]
    for ch, tr in sorted((report.get("transfers") or {}).items()):
        lines += ["Transfer CH%s: g %.6g, b %+.6g V, u_minus %.6g V, u_plus %.6g V, "
                  "spread_minus %.6g V, spread_plus %.6g V, u_b %.6g V, u_g %.6g, verified %s, clips %s%s" % (
                      ch, tr["g"], tr["b"], tr["u_minus"], tr["u_plus"], tr["spread_minus"], tr["spread_plus"],
                      tr["u_b"], tr["u_g"], tr.get("verified", False), _fmt(tr.get("clip_levels", {})),
                      " (identity, no scope)" if (report.get("options") or {}).get("dryRun") else ""), ""]
    plan = report.get("referencePlan")
    if plan:
        lines += ["Transfer consistency references: %s; %d readings, about %g s." % (
            _fmt(plan["scales"]), plan["consistencyReadings"], plan["estimatedConsistencySeconds"]), ""]
    for ch, tr in sorted((report.get("transfers") or {}).items()):
        for c in tr.get("consistency", []):
            lines += ["CH%s %g V/div, offset %g V: %s; residual %+.6g V, repeatability budget %.6g V, datasheet tolerance %.6g V, abort budget %.6g V." % (
                ch, c["scale"], c["offset"], c["mode"], c["residual"], c["tol"], c["datasheetTol"], c["abortTol"]), ""]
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
    limitations = [
        "Only the two probed physical ES-5 jacks are observed in this run." if options.get("ch2Es5") else
        "Only the selected physical ES-5 jack is observed in this run.",
        "ES-5 gate versus ES-8 pitch timing needs a second probe. Mark-relative decoder latency has no verdict.",
        "Host-placed edges use one-buffer timing when the render order is not after-host.",
    ] if jack else LIMITATIONS
    lines += ["## Known limitations", ""] + ["- " + l for l in limitations + report.get("limitations", [])] + [""]
    mpath = os.path.join(out_dir, "hil-report.md")
    with open(mpath, "w") as f:
        f.write("\n".join(lines))
    return jpath, mpath


def suggest_trim(tr):
    """Values typed on Calibrate, and the displays from Fit using those values."""
    # Predict Fit from the exact three-decimal inputs printed for the owner, including their rounding.
    vp, vm = round(5 * tr["g"] + tr["b"], 3), round(-5 * tr["g"] + tr["b"], 3)
    scale = 10.0 / (vp - vm)
    offset = -(vp + vm) / 2 * scale / 10
    return {"vPlus": vp, "vMinus": vm, "scale": scale, "offset": offset, "offsetMv": offset * 10000,
            "withinBounds": 0.9 <= scale <= 1.1 and abs(offset) <= 0.05}


def survey_table_paths(path):
    stem, ext = os.path.splitext(os.path.abspath(os.path.expanduser(path)))
    if ext.lower() not in (".md", ".json"):
        stem = os.path.abspath(os.path.expanduser(path))
    return stem + ".md", stem + ".json"


def write_survey(out_dir, report, table=None):
    """Survey and trim-check results share artifacts but have independent cumulative rows."""
    options = report.get("options") or {}
    dry = options.get("dryRun", False)
    mode = "check-trim" if options.get("checkTrim") else "survey"
    tr = (report.get("transfers") or {}).get("1") or {}
    row = dict(tr, output=options["survey"], mode=mode, started=report.get("started"), dryRun=dry,
               verdict=report.get("verdict"), abort=report.get("abort"))
    passed = row["verdict"] == "PASS" and not dry
    row["suggestedTrim"] = suggest_trim(tr) if mode == "survey" and passed and "g" in tr else None
    checked = next((c for c in report.get("cases", []) if c["name"] == "check-trim"), {})
    if mode == "check-trim":
        row["outputTrim"] = checked.get("outputTrim")
        row["trimChecks"] = [{"nominal": c["expected"], "measured": c["measured"],
                              "error": c["measured"] - c["expected"] if c.get("measured") is not None else None,
                              "tolerance": c["tol"], "pass": c["pass"], "scope": c.get("scope"), "note": c.get("note", "")}
                             for c in checked.get("checks", []) if c["kind"] == "dc"]
    with open(os.path.join(out_dir, "survey.json"), "w") as f:
        json.dump(row, f, indent=1)
    lines = ["# ES-8 output %s %s" % (row["output"], mode), "", "Verdict: %s%s" % (
        row["verdict"], "; dry run, identity transfer, no measurements" if dry else ""), ""]
    if row.get("abort"):
        lines += ["Aborted: " + row["abort"], ""]
    for key in ("g", "b", "u_b", "u_g", "u_minus", "u_plus", "spread_zero", "spread_minus", "spread_plus", "clip_levels", "linearity"):
        lines.append("- %s: %s" % (key, _fmt(row.get(key))))
    lines += ["", "## Cross-setting consistency", "", "| level V | V/div | offset V | residual V | budget V | datasheet V | abort V | mode |",
              "|---|---|---|---|---|---|---|---|"]
    for c in row.get("consistency", []):
        lines.append("| %g | %g | %g | %.6g | %.6g | %.6g | %.6g | %s |" % (
            c["level"], c["scale"], c["offset"], c["residual"], c["tol"], c["datasheetTol"], c["abortTol"], c["mode"]))
    if mode == "check-trim":
        lines += ["", "## Absolute trim check", "", "Owner trim used: %s" % _fmt(row.get("outputTrim")), "",
                  "Each error is measured voltage minus nominal. No transfer gain or offset is removed.", "",
                  "| nominal V | measured V | error V | tolerance V | pass |", "|---|---|---|---|---|"]
        for c in row.get("trimChecks", []):
            lines.append("| %s | %s | %s | %s | %s |" % tuple(_fmt(c[k]) for k in ("nominal", "measured", "error", "tolerance", "pass")))
    else:
        lines += ["", "## Values to enter on Calibrate", "",
                  "V+ = 5g + b; V- = -5g + b.", "",
                  "Fit uses scale = 10 / (V+ - V-) and offset fraction = -(V+ + V-)/2 * scale / 10.",
                  "Displayed Fit predictions use the printed V+ and V- rounded to three decimals.",
                  "Equivalently, scale = 1 / g; offset fraction = -b / (10 * g); offset mV = -1000 * b / g.", "",
                  "b comes from the 0 V reference, so typing these computed values centres the trim at 0 V.", ""]
        trim = row["suggestedTrim"]
        if trim:
            lines += ["ES-8 out %d: type V+ %.3f V and V- %.3f V." % (row["output"], trim["vPlus"], trim["vMinus"]), "",
                      "Choose Test +5 V / -5 V on the Calibrate row, enter V+ and V-, then press Fit and Apply.",
                      "Fit will display Scale %.7f and Offset %+.3f mV. These are displays, not editable fields." % (
                          trim["scale"], trim["offsetMv"]), ""]
            if not trim["withinBounds"]:
                lines += ["These values are outside the Calibrate page's 0.9-1.1 / +/-500 mV bounds. Check the setup.", ""]
        else:
            lines += ["No measured Calibrate suggestion is available.", ""]
    lines += ["This measures the common plug-in, ES-8, cable and scope gain and offset together.",
              "A shared software scaling error cannot be distinguished here. Saturation is not corrected by trim.", ""]
    with open(os.path.join(out_dir, "survey.md"), "w") as f:
        f.write("\n".join(lines))
    # Preserve survey rows on failed setup or dry runs. A completed trim check records PASS or FAIL separately.
    complete_check = mode == "check-trim" and bool(row.get("trimChecks")) and row["verdict"] in ("PASS", "FAIL") and not dry
    if table and (row["suggestedTrim"] or complete_check):
        merge_survey_table(table, row)
    return row


def _es5_jack_verdict(report, ch):
    """A second probe's jack has its own verdict: case errors in the cases it shares, and its own checks."""
    if report.get("verdict") == "ABORTED":
        return "ABORTED"
    for case in report.get("cases", []):
        if ch == 2 and not case.get("es5Jack2"):
            continue
        if case.get("status") == "error":
            return "FAIL"
        for c in case.get("checks", []):
            mine = c.get("kind") == "summary" or (c.get("ch") or 1) == ch
            if mine and c.get("pass") is not True:
                return "FAIL"
    return "PASS"


def _es5_row(report, mode, jack, ch, dual):
    options = report.get("options") or {}
    row = {"jack": jack, "mode": mode,
           "started": report.get("started"), "dryRun": options.get("dryRun", False),
           "verdict": _es5_jack_verdict(report, ch) if dual else report.get("verdict"), "abort": report.get("abort"),
           "mapped": None, "slotCounts": [None] * 8 if mode == "es5-map" else [], "highV": None, "lowV": None,
           "widthError": None, "widths": [], "widthTolerance": None,
           "timingPolicy": "capture-relative; mark-relative latency informational", "checks": report.get("cases", [])}
    if dual:
        row.update(channel=ch, pairedJack=options.get("es5Map") or options.get("es5Gates") if ch == 2 else options.get("ch2Es5"))
    sanity = next((c for c in report.get("cases", []) if c["name"] == "es5-sanity"), {})
    if ch == 1:
        row["levels"] = (report.get("es5") or {}).get("levels") or sanity.get("es5Levels")
    else:
        row["levels"] = (report.get("es5") or {}).get("levelsCh2") or sanity.get("es5LevelsCh2")
    for c in sanity.get("checks", []):
        base = c["id"][:-4] if c["id"].endswith("-ch2") else c["id"]
        if base in ("high", "low") and (c.get("ch") or 1) == ch:
            row[base + "V"] = c["measured"]
            if base == "low":
                row["lowTolerance"] = c.get("tol")
    for case in report.get("cases", []):
        for c in case.get("checks", []):
            if c.get("kind") != "capture" or (c.get("ch") or 1) != ch:
                continue
            for part in c.get("parts", []):
                m = part.get("measured")
                if case["name"] == "es5-map" and isinstance(m, dict):
                    row["slotCounts"][m["slot"] - 1] = m["count"]
                    row["widths"].extend(m["widths"])
                    row["widthTolerance"] = part["tol"]
                elif case["name"] in ("gate-width", "retrigger", "clock-rate", "clock-reset") and isinstance(m, (int, float)):
                    if isinstance(part.get("expected"), (int, float)) and c["id"] != "reset-once":
                        row["widths"].append({"case": case["name"], "check": c["id"], "width": m,
                                              "requested": part["expected"], "error": m - part["expected"], "tol": part["tol"]})
    row["widthError"] = max((w["error"] for w in row["widths"]), key=abs, default=None)
    observed = [i for i, count in enumerate(row["slotCounts"], 1) if count]
    row["mapped"] = observed[0] if len(observed) == 1 else None
    return row


def _es5_lines(report, row, mode, ch, dual):
    if dual:
        probe = ("CH%d is on this gate jack; CH%d is on jack %d. %s ES-8 probe and transfer omitted. Owner ES-5 and "
                 "output 7 settings retained." % (ch, 3 - ch, row["pairedJack"],
                     "CH1 and CH2 share each slot's acquisition." if mode == "es5-map" else
                     "Sanity reads each jack; poly-gates reads both from one acquisition; the other cases are CH1 only."))
        points = ("6000-point RAW waveforms per channel: two channels on halve the DS1202Z-E memory. "
                  if mode == "es5-map" else
                  "poly-gates reads both channels with 6000-point RAW per channel at 100 ms/div; every other capture is CH1-only with 12000-point RAW; clock-rate uses 1200-point NORM. ")
        points += "Width budget = 1/rate + 2 x actual point spacing + 10 us; must stay below 0.5 ms."
    else:
        probe = "CH1 is on this gate jack. ES-8 probe and transfer omitted. Owner ES-5 and output 7 settings retained."
        points = ("12000-point RAW waveforms; clock-rate uses 1200-point NORM. Width budget = 1/rate + 2 x actual point "
                  "spacing + 10 us; must stay below 0.5 ms.")
    lines = ["Verdict: %s%s" % (row["verdict"], "; dry run, no measurements" if row["dryRun"] else ""), "", probe, "",
             "High %s V; timing minimum %g V. The ES-5 hardware fixes the high level." % (_fmt(row["highV"]), hm.ES5_MIN_HIGH_V),
             "Low %s V; expected 0 V, tolerance %s V." % (_fmt(row["lowV"]), _fmt(row.get("lowTolerance"))), "",
             "Timing levels: %s. Edge and trigger thresholds use the measured midpoint. Hysteresis is 10 %% of the measured swing." % _fmt(row["levels"]),
             points, "",
             "Widths, dips, intervals and jitter use edges within a capture. Mark-relative decoder latency is informational only; no latency verdict.", ""]
    if row.get("abort"):
        lines += ["Aborted: " + row["abort"], ""]
    if mode == "es5-map":
        lines += ["Each slot has a separate capture forced while gates are low, after routing settles.",
                  "Mapped logical gate: %s. Slot N must contain N pulses; every other slot must be silent." % _fmt(row["mapped"]), "",
                  "| slot | expected pulses | measured pulses |", "|---|---|---|"]
        lines += ["| %d | %d | %s |" % (i, i if i == row["jack"] else 0, _fmt(count)) for i, count in enumerate(row["slotCounts"], 1)]
        lines += ["", "Requested pulse width 50 ms. Width tolerance %s s." % _fmt(row["widthTolerance"]), "",
                  "| slot | width s | error s |", "|---|---|---|"]
        lines += ["| %s | %s | %s |" % tuple(_fmt(w[k]) for k in ("slot", "width", "error")) for w in row["widths"]]
    else:
        cases = [c for c in report.get("cases", []) if ch == 1 or c.get("es5Jack2")]
        lines += ["| case | status |", "|---|---|"]
        lines += ["| %s | %s |" % (c["name"], c["status"]) for c in cases]
        lines += ["", "| case / check | requested s | width s | error s | tolerance s |", "|---|---|---|---|---|"]
        lines += ["| %s / %s | %s | %s | %s | %s |" % (w["case"], w["check"], _fmt(w["requested"]),
                  _fmt(w["width"]), _fmt(w["error"]), _fmt(w["tol"])) for w in row["widths"]]
    return lines


def write_es5(out_dir, report, table=None):
    """Keep the gate jack map and pulse evidence separate from ES-8 transfer surveys. With a second probe
    (--ch2-es5) each jack gets its own row, verdict and section; the JSON file then holds a list of the two rows."""
    options = report.get("options") or {}
    mode = "es5-map" if options.get("es5Map") else "es5-gates"
    jack, jack2 = options.get("es5Map") or options.get("es5Gates"), options.get("ch2Es5")
    probes = [(jack, 1)] + ([(jack2, 2)] if jack2 else [])
    dual = len(probes) > 1
    rows = [_es5_row(report, mode, j, ch, dual) for j, ch in probes]
    with open(os.path.join(out_dir, mode + ".json"), "w") as f:
        json.dump(rows if dual else rows[0], f, indent=1)
    if dual:
        lines = ["# ES-5 gate jacks %d (CH1) and %d (CH2) %s" % (jack, jack2, mode), ""]
        for row, (j, ch) in zip(rows, probes):
            lines += ["## CH%d on gate jack %d" % (ch, j), ""] + _es5_lines(report, row, mode, ch, dual) + [""]
    else:
        lines = ["# ES-5 gate jack %d %s" % (jack, mode), ""] + _es5_lines(report, rows[0], mode, 1, dual)
    with open(os.path.join(out_dir, mode + ".md"), "w") as f:
        f.write("\n".join(lines) + "\n")
    for row in rows:
        if table and not row["dryRun"] and row["verdict"] in ("PASS", "FAIL") and row["highV"] is not None:
            merge_survey_table(table, row)
    return rows if dual else rows[0]


def merge_survey_table(table, row):
    mdpath, jpath = survey_table_paths(table)
    try:
        with open(jpath) as f:
            saved = json.load(f)
    except FileNotFoundError:
        saved = {}
    rows, es5 = saved.get("outputs", []), saved.get("es5", [])
    # Older tables had survey rows only. Retain them and populate the Calibrate inputs from their stored g,b.
    for old in rows:
        old.setdefault("mode", "survey")
        if old["mode"] == "survey":
            old["suggestedTrim"] = suggest_trim(old)
    merged = {(r["output"], r["mode"]): r for r in rows}
    if row["mode"].startswith("es5-"):
        gate_rows = {(r["jack"], r["mode"]): r for r in es5}
        gate_rows[(row["jack"], row["mode"])] = row
        es5 = [gate_rows[k] for k in sorted(gate_rows)]
    else:
        merged[(row["output"], row["mode"])] = row
    rows = [merged[k] for k in sorted(merged)]
    os.makedirs(os.path.dirname(jpath), exist_ok=True)
    with open(jpath, "w") as f:
        json.dump({"schema": 3, "outputs": rows, "es5": es5}, f, indent=1)
    lines = ["# Output survey and gate table", "", "## ES-8 surveys", "",
             "| output | g | b V | u_b V | u_g | clip + V | clip - V | V+ V | V- V | Fit scale | Fit offset mV | measured |",
             "|---|---|---|---|---|---|---|---|---|---|---|---|"]
    for r in rows:
        if r["mode"] != "survey":
            continue
        clips, t = r.get("clip_levels", {}), r["suggestedTrim"]
        lines.append("| %d | %.7g | %.6g | %.6g | %.6g | %s | %s | %.3f | %.3f | %.7f | %+.3f | %s |" % (
            r["output"], r["g"], r["b"], r["u_b"], r["u_g"], clips.get("positive"), clips.get("negative"),
            t["vPlus"], t["vMinus"], t["scale"], t["offsetMv"], r.get("started")))
    lines += ["", "V+ = 5g + b; V- = -5g + b. b is the fine zero reading, so these inputs centre the trim at 0 V.",
              "Enter V+ and V-, then Fit and Apply. Scale and offset are displays.", "", "## Trim checks", "",
              "| output | result | nominal V: error V / tolerance V | owner trim | measured |", "|---|---|---|---|---|"]
    for r in rows:
        if r["mode"] != "check-trim":
            continue
        errors = "; ".join("%+g: %s / %s" % (c["nominal"], _fmt(c["error"]), _fmt(c["tolerance"])) for c in r["trimChecks"])
        lines.append("| %d | %s | %s | %s | %s |" % (
            r["output"], r["verdict"], errors, _fmt(r.get("outputTrim")), r.get("started")))
    if es5:
        lines += ["", "## ES-5 gates", "",
                  "| jack | mode | mapped gate | high V | low V | threshold V | hysteresis V | worst width error s | slot pulse counts | result | measured |",
                  "|---|---|---|---|---|---|---|---|---|---|---|"]
        for r in es5:
            lev = r.get("levels") or {}
            lines.append("| %d | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |" % (
                r["jack"], r["mode"], _fmt(r["mapped"]), _fmt(r["highV"]), _fmt(r["lowV"]),
                _fmt(lev.get("threshold")), _fmt(lev.get("hysteresis")),
                _fmt(r["widthError"]), _fmt(r["slotCounts"]), r["verdict"], r.get("started")))
    with open(mdpath, "w") as f:
        f.write("\n".join(lines) + "\n")
