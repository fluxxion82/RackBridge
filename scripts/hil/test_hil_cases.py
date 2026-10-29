import json
import os
import tempfile
import unittest

import hil_cases
import hil_host

OWNER_LIKE = {"deviceName": "Clarett 8Pre", "es5Enabled": True, "es8OutDeviceChannels": list(range(11, 19)),
              "trimMs": 0.0, "version": 1}


class Registry(unittest.TestCase):
    def each(self):
        for ch2 in (False, True):
            yield ch2, hil_cases.all_cases(ch2, OWNER_LIKE)

    def test_serialisable_unique_valid(self):
        for ch2, cases in self.each():
            self.assertTrue(cases)
            json.dumps(cases)
            problems, exempt = hil_cases.validate(cases, ch2)
            self.assertEqual(problems, [], "ch2=%s" % ch2)
            # The only clip exemptions the plan allows.
            for e in exempt:
                self.assertIn(e, ("fine/fm100",), "unexpected clip exemption %s" % e)
            if any(c["name"] == "fine" for c in cases):
                print("clip-exempt checks: %s" % ", ".join(exempt))

    def test_probe_first_and_fatal(self):
        for ch2, cases in self.each():
            self.assertEqual(cases[0]["name"], "probe")
            self.assertTrue(cases[0]["fatal"])
            self.assertEqual(sum(1 for c in cases if c["fatal"]), 1)

    def test_every_case_has_a_summary(self):
        for _, cases in self.each():
            for c in cases:
                self.assertEqual([k["id"] for k in c["checks"] if k["kind"] == "summary"], ["summary"], c["name"])

    def test_validate_catches_problems(self):
        cases = hil_cases.all_cases(False, OWNER_LIKE)
        bad = json.loads(json.dumps(cases[0]))
        bad["timeline"].append({"t_ms": bad["duration_ms"], "mark": "unused", "wait": True})
        bad["envelope"]["cv"]["slots"][0]["port"] = "es8.out7"
        bad["checks"].append({"kind": "dc", "id": "clip", "ch": 1, "at": "zero", "expect": -0.0833, "mode": "fixed",
                              "scale": 0.02, "offset": 0.0})
        bad["checks"].append({"kind": "dc", "id": "off", "ch": 1, "at": "zero", "expect": 0.0, "mode": "fixed",
                              "scale": 0.2, "offset": 2.5})
        problems, _ = hil_cases.validate([bad], False)
        text = "\n".join(problems)
        self.assertIn("wait mark unused used by no check", text)
        self.assertIn("es8.out7 not allowed", text)
        self.assertIn("lacks the window margin", text)
        self.assertIn("offset 2.5 out of range", text)

    def test_select(self):
        cases = hil_cases.all_cases(False, OWNER_LIKE)
        self.assertEqual([c["name"] for c in hil_cases.select(cases, "sanity")], ["probe"])
        self.assertEqual(hil_cases.select(cases, "nothing"), [])


class SeedConfig(unittest.TestCase):
    def test_seed(self):
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "t.txt")
            with open(src, "w") as f:
                f.write("Silent Way Calibration Data\nversion: 1\n1 0.1\n")
            case = {"config": {"es8OutScale": {"0": 1.05}, "es8OutOffset": {"0": -0.01}}, "tables": {"HIL-x": src}}
            cfg = hil_host.seed_config(case, os.path.join(d, "case"), owner=dict(OWNER_LIKE, trimMs=-3.0))
            self.assertEqual(cfg["version"], 2)
            self.assertEqual(cfg["trimMs"], 0.0)
            self.assertEqual(cfg["es8OutScale"], [1.05] + [1.0] * 7)
            self.assertEqual(cfg["es8OutOffset"], [-0.01] + [0.0] * 7)
            with open(os.path.join(d, "case", "config", "config.json")) as f:
                self.assertEqual(json.load(f), cfg)
            self.assertTrue(os.path.exists(os.path.join(d, "case", "config", "calibrations", "hil-x.txt")))

    def test_identity_untouched(self):
        cfg = hil_host.effective_config(OWNER_LIKE, {})
        self.assertNotIn("es8OutScale", cfg)
        self.assertEqual(cfg["version"], 1)

    def test_refuses_owner_dir(self):
        with self.assertRaises(RuntimeError):
            hil_host.seed_config({}, os.path.join(hil_host.OWNER_DIR, "x"), owner={})


if __name__ == "__main__":
    unittest.main()
