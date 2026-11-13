"""Single-probe survey cases, reports and cumulative rows."""
import contextlib
import io
import json
import os
import sys
import tempfile
import unittest
from unittest.mock import patch
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hil_cases as hc
import hil_host
import hil_report as hr
import run
from test_hil_verified import calibrated


def read_json(path):
    with open(path) as f:
        return json.load(f)


class Survey(unittest.TestCase):
    def test_all_outputs(self):
        for output in range(1, 9):
            cases = hc.survey_cases(output)
            self.assertEqual([c["name"] for c in cases], ["probe", "transfer", "swing"])
            self.assertEqual(hc.validate(cases, False)[0], [])
            for c in cases:
                self.assertTrue(c["fatal"])
                self.assertEqual(set(hc.payload_ports(c["envelope"])), {"es8.out%d" % output})
                # M7 Task 22: module-aware overrides: the surveyed output's trim by name, the ES-5 module removed
                # for output 7 (its data pair) instead of es5Enabled false.
                want = {"outputTrims": {"es8.out%d" % output: {"scale": 1.0, "offset": 0.0}}}
                if output == 7:
                    want["removeModules"] = ["es5"]
                self.assertEqual(c["config"], want)
                cfg = hil_host.effective_config({"es5Enabled": True, "es8OutScale": [1.05]*8,
                                                  "es8OutOffset": [0.01]*8}, c["config"])
                self.assertEqual(cfg["outputTrims"]["es8.out%d" % output], {"scale": 1.0, "offset": 0.0})
                self.assertEqual(cfg["outputTrims"]["es8.out%d" % (output % 8 + 1)], {"scale": 1.05, "offset": 0.01})
                self.assertEqual([m["id"] for m in cfg["modules"]], ["es8"] if output == 7 else ["es8", "es5"])
                self.assertNotIn("es5Enabled", cfg)
            checks = [c for c in cases[1]["checks"] if c.get("consistency_reference")]
            self.assertEqual([(c["expect"], c["scale"]) for c in checks], [(0.5, 0.05), (2.5, 0.5), (5.0, 1.0), (5.0, 5.0)])
            for c in cases[2]["checks"]:
                if c["kind"] == "dc":
                    self.assertEqual(c["scale"], 1.0)
                    self.assertEqual(abs(c["offset"]), 8.5)

    def test_refusals(self):
        for argv in (("--survey", "0"), ("--survey", "9"), ("--survey", "2", "--ch2"),
                     ("--survey", "2", "--case", "pitch"), ("--survey", "2", "--case", ""), ("--survey-table", "/tmp/table")):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as cm:
                run.parse_args(argv)
            self.assertEqual(cm.exception.code, 2)
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(run.main(["--survey", "2", "--dry-run", "--survey-table", hc.REPO + "/table"]), 2)

    def test_trim_math(self):
        tr = calibrated()
        trim = hr.suggest_trim(tr)
        self.assertAlmostEqual(trim["scale"], 1 / 0.955)
        self.assertAlmostEqual(trim["offset"], 0.028 / (10 * 0.955))
        self.assertAlmostEqual(trim["offsetMv"], 1000 * 0.028 / 0.955)
        for v in (-5, 0, 5):
            self.assertAlmostEqual(tr["g"] * (v * trim["scale"] + 10 * trim["offset"]) + tr["b"], v)

    def test_report_and_merge(self):
        with tempfile.TemporaryDirectory() as tmp:
            table = os.path.join(tmp, "outputs.md")
            for output, gain in ((2, 0.955), (1, 1.01), (2, 0.96)):
                tr = dict(calibrated(), g=gain, clip_levels={"positive": 8.33, "negative": -7.76})
                report = {"transfers": {"1": tr}, "options": {"survey": output, "dryRun": False},
                          "verdict": "PASS", "started": "today"}
                row = hr.write_survey(tmp, report, table)
            rows = read_json(os.path.join(tmp, "outputs.json"))["outputs"]
            self.assertEqual([r["output"] for r in rows], [1, 2])
            self.assertEqual(rows[1]["g"], 0.96)
            self.assertEqual(row["clip_levels"]["negative"], -7.76)
            with open(os.path.join(tmp, "survey.md")) as f:
                text = f.read()
            self.assertIn("scale = 1 / g", text)
            self.assertIn("offset mV = -1000 * b / g", text)
            self.assertIn("consistency", text)
            report["verdict"] = "ABORTED"
            hr.write_survey(tmp, report, table)
            self.assertEqual(read_json(os.path.join(tmp, "outputs.json"))["outputs"], rows)

    def test_survey_pipeline_and_fixed_consistency_abort(self):
        from test_hil_run import FakeScope, FakeHost, script_for, args
        for broken in ("pass", "fallback", "abort"):
            with tempfile.TemporaryDirectory() as tmp:
                cases = hc.survey_cases(2)
                levels = {"plus5": 4.747, "minus5": -4.803, "zero": -0.028,
                          "check1500": 1.4045, "checkplus500": 0.4495,
                          "checkminus500": -0.5055, "positive": 8.33, "negative": -7.76}
                levels.update({k["at"]: 0.955 * k["expect"] - 0.028 for k in cases[1]["checks"] if k["kind"] == "dc"})
                if broken == "fallback":
                    levels["verify-1"] += 0.2
                if broken == "abort":
                    levels["verify-1"] += 0.6
                log = []
                scope = FakeScope(log, levels)
                scripted = iter(cases)
                with patch.object(run, "preflight"), patch.object(hil_host, "read_owner_config", return_value={}):
                    code = run.real_run(args(survey=2, survey_table=os.path.join(tmp, "table"), tol_scale=10),
                                        cases, tmp, scope=scope,
                                        host_factory=lambda: FakeHost(log, script_for(next(scripted)), scope))
                row = read_json(os.path.join(tmp, "survey.json"))
                if broken == "abort":
                    self.assertEqual(code, 4)
                    self.assertIn("CH1", row["abort"])
                    self.assertIn("1 V/div offset -5", row["abort"])
                    self.assertEqual(row["verdict"], "ABORTED")
                    self.assertFalse(os.path.exists(os.path.join(tmp, "table.json")))
                else:
                    self.assertEqual(code, 0)
                    self.assertEqual(row["verified"], broken == "pass")
                    if broken == "fallback":
                        self.assertEqual(row["unverified_scales"], [1.0])
                    self.assertEqual(row["clip_levels"], {"positive": 8.33, "negative": -7.76})
                    self.assertAlmostEqual(row["suggestedTrim"]["scale"], 1 / 0.955)
                    self.assertEqual(len(read_json(os.path.join(tmp, "table.json"))["outputs"]), 1)

    def test_dry_run(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(hil_host, "read_owner_config", return_value={}), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(run.main(["--survey", "2", "--dry-run", "--out", tmp, "--rb-hil", "/missing"]), 0)
            report = read_json(os.path.join(tmp, "survey.json"))
            self.assertTrue(report["dryRun"])
            self.assertEqual(report["output"], 2)
            self.assertEqual(report["g"], 1)
            self.assertIsNone(report["suggestedTrim"])
            full = read_json(os.path.join(tmp, "hil-report.json"))
            self.assertEqual([c["name"] for c in full["cases"]], ["probe", "transfer", "swing"])


if __name__ == "__main__":
    unittest.main()
