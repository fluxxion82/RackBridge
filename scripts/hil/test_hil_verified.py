"""Transfer guards and fault sensitivity, with no scope or host."""
import os
import sys
import unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hil_cases as hc
import hil_measure as hm


def reading(v, s=0.5, o=0, spread=0.001):
    return {"value": v, "scale": s, "offset": o, "spread": spread, "invalid": None}


def calibrated():
    tr = hm.transfer(reading(-4.803, o=5), reading(4.747, o=-5), reading(-0.028, 0.05))
    refs = [(hc.consistency_level(s), reading(0.955 * hc.consistency_level(s) - 0.028, s, -hc.consistency_level(s)))
            for s in (0.02, 0.05, 0.2, 0.5, 1.0, 2.0)]
    return hm.verify_transfer(tr, refs)


class Verified(unittest.TestCase):
    def test_zero_offset_and_uncertainty(self):
        tr = hm.transfer(reading(-4.803, o=5), reading(4.747, o=-5), reading(-0.012, 0.05))
        self.assertAlmostEqual(tr["b"], -0.012)
        self.assertAlmostEqual(tr["u_b"], 0.0045)
        self.assertAlmostEqual(tr["u_g"], 0.0045)
        self.assertAlmostEqual(tr["linearity"]["residual"], -0.016)
        for e in (0, 1, -1, 10, -10):
            self.assertAlmostEqual(hm.transfer_uncertainty(e, tr), 0.0045 + abs(e) * 0.0045)

    def test_fixed_guards_do_not_scale(self):
        for k in (1, 10):
            with self.assertRaisesRegex(ValueError, "linearity"):
                hm.transfer(reading(-5), reading(5), reading(0.04, 0.05), k=k)
            with self.assertRaisesRegex(ValueError, "offset"):
                hm.transfer(reading(-4.85), reading(5.15), reading(0.15, 0.05), k=k)
            with self.assertRaisesRegex(ValueError, "gain"):
                hm.transfer(reading(-4.5), reading(4.5), reading(0, 0.05), k=k)
        tr = calibrated()
        with self.assertRaisesRegex(ValueError, "0.05 V/div.*offset -0.5"):
            hm.verify_transfer(tr, [(0.5, reading(0.955 * 0.5 - 0.028 + 0.06, 0.05, -0.5))])

    def test_verified_faults_fail(self):
        tr = calibrated()
        self.assertTrue(tr["verified"])
        self.assertEqual(len(tr["consistency"]), 6)
        ctx = {"transfers": {"1": tr}}
        c = {"kind": "fit", "ch": 1, "points": [[str(x), x, x] for x in range(-5, 6)],
             "slope": 1, "scale": 2, "offset": 0}
        for err, passes in ((1, True), (1.03, False)):
            data = {str(x): reading(0.955 * err * x - 0.028) for x in range(-5, 6)}
            self.assertEqual(hm.evaluate(c, data, ctx)["pass"], passes)
        for nominal, s, o, measured in ((0, 0.05, 0, -0.008),
                                        (1 / 3, 0.2, -0.2, 0.955 * (1 / 3 + 1 / 12) - 0.028),
                                        (5, 0.5, -5, 0.955 * 5 * 0.95 - 0.028),
                                        (10, 1.0, -8.5, 7.0)):
            c = hc.dc("fault", "at", nominal, mode="fixed", scale=s, offset=o)
            self.assertFalse(hm.evaluate(c, reading(measured, s, o), ctx)["pass"], c)
        cv5 = [c for case in hc.cv_cases({}) if case["name"] == "cv-ranges" for c in case["checks"]
               if c.get("expect") == 5]
        self.assertTrue(cv5)
        self.assertTrue(all(c["scale"] == 0.5 for c in cv5))
        c = hc.dc("swing", "at", 10)
        self.assertEqual((c["scale"], c["offset"]), (1.0, -8.5))
        self.assertTrue(hm.evaluate(c, reading(8.33, 1.0, -8.5), ctx)["pass"])
        self.assertGreater(hm.evaluate(c, reading(8.33), ctx)["bounds"]["lower"], 7.19)

    def test_unverified_keeps_datasheet_formulas(self):
        tr = calibrated()
        tr["verified_scales"] = []
        tr["verified"] = False
        tol = hm.tol_dc_abs_level(1, 0.05, -1, tr=tr)
        self.assertAlmostEqual(tol, hm.tol_dc_abs(0.05, -1) + 0.009)


if __name__ == "__main__":
    unittest.main()
