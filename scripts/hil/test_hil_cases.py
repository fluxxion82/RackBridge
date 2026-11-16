import copy
import json
import os
import tempfile
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # run as a file too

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
            self.assertEqual(sum(1 for c in cases if c["fatal"]), 2)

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
        self.assertEqual([c["name"] for c in hil_cases.select(cases, "sanity")], ["probe", "transfer", "swing"])
        self.assertEqual(hil_cases.select(cases, "nothing"), [])


V2_DEVICE_KEYS = ("deviceName", "es8OutDeviceChannels", "es8InDeviceChannels", "es5Enabled", "es8OutScale", "es8OutOffset")
STUDIO_KEYS = ("devices", "nextDeviceId", "liveDevice", "modules")


def topology_a():
    with open(os.path.join(hil_cases.REPO, hil_cases.TOPOLOGY_A)) as f:
        return json.load(f)


class SeedConfig(unittest.TestCase):
    """M7 Task 22: the effective config is v3: the case's studio (default: the rig's migrated studio), output trims by
    name, module-aware overrides."""

    def test_seed(self):
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "t.txt")
            with open(src, "w") as f:
                f.write("Silent Way Calibration Data\nversion: 1\n1 0.1\n")
            case = {"config": hil_host.output_trim({}, "es8.out1", 1.05, -0.01), "tables": {"HIL-x": src}}
            self.assertEqual(case["config"], {"outputTrims": {"es8.out1": {"scale": 1.05, "offset": -0.01}}})
            cfg = hil_host.seed_config(case, os.path.join(d, "case"), owner=dict(OWNER_LIKE, trimMs=-3.0))
            self.assertEqual(cfg["version"], 4)   # phase H: the engine's version
            self.assertEqual(cfg["trimMs"], 0.0)
            self.assertEqual(cfg["outputTrims"], {"es8.out1": {"scale": 1.05, "offset": -0.01}})
            for key in V2_DEVICE_KEYS:
                self.assertNotIn(key, cfg)
            with open(os.path.join(d, "case", "config", "config.json")) as f:
                self.assertEqual(json.load(f), cfg)
            self.assertTrue(os.path.exists(os.path.join(d, "case", "config", "calibrations", "hil-x.txt")))

    def test_no_overrides_give_the_rigs_migrated_studio(self):
        cfg = hil_host.effective_config(OWNER_LIKE, {})
        self.assertEqual(cfg["version"], 4)
        self.assertEqual(cfg["devices"], [{"id": "dev1", "uid": "", "name": "Clarett 8Pre"}])
        self.assertEqual(cfg["liveDevice"], {"uid": "", "name": "Clarett 8Pre", "channel": 1})
        self.assertEqual(cfg["modules"], [
            {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "adat",
             "outs": list(range(11, 19)), "ins": [13, 14, 15, 16]},
            {"id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4}])
        self.assertEqual(cfg["outputTrims"], {})
        self.assertNotIn("es8OutScale", cfg)
        # The owner's v2 trims by name.
        trimmed = hil_host.effective_config(dict(OWNER_LIKE, es8OutScale=[1.02] + [1] * 7, es8OutOffset=[0] * 7 + [0.01]), {})
        self.assertEqual(trimmed["outputTrims"], {"es8.out1": {"scale": 1.02, "offset": 0.0},
                                                  "es8.out8": {"scale": 1.0, "offset": 0.01}})

    def test_an_explicit_owner_studio_is_kept(self):
        owner = dict(topology_a(), trimMs=1.5, outputTrims={"es3.out2": {"scale": 0.99, "offset": 0.0}},
                     deviceBufferFrames={"dev1": 128})
        cfg = hil_host.effective_config(owner, {})
        self.assertEqual(cfg, dict(owner, trimMs=0.0))
        # A case override by name lands beside the owner's trims.
        cfg = hil_host.effective_config(owner, hil_host.output_trim({}, "es8.out1", 1.0, 0.0))
        self.assertEqual(cfg["outputTrims"], {"es3.out2": {"scale": 0.99, "offset": 0.0},
                                              "es8.out1": {"scale": 1.0, "offset": 0.0}})

    def test_remove_module_in_place_of_es5_enabled(self):
        case_config = hil_host.remove_module({}, "es5")
        self.assertEqual(case_config, {"removeModules": ["es5"]})
        cfg = hil_host.effective_config(OWNER_LIKE, case_config)
        self.assertEqual([m["id"] for m in cfg["modules"]], ["es8"])
        self.assertNotIn("removeModules", cfg)
        # A module's hosted modules go with it, and so do its output trims.
        cfg = hil_host.effective_config(dict(topology_a(), outputTrims={"es3.out1": {"scale": 1.01, "offset": 0.0},
                                                                         "es8.out1": {"scale": 1.02, "offset": 0.0}}),
                                        hil_host.remove_module({}, "es8"))
        self.assertEqual([m["id"] for m in cfg["modules"]], ["es3"])
        self.assertEqual(cfg["outputTrims"], {"es3.out1": {"scale": 1.01, "offset": 0.0}})

    def test_remove_module_follows_adat_ports_in_a_v4_topology_a(self):
        # Phase H: in a version 4 topology A the ES-3 names the ES-8's ADAT port: removing the ES-8 removes it, the ES-5
        # on the ES-8 and the ESX on the ES-5, and every removed module's output trims; another device's module stays.
        topo = dict(topology_a(), version=4,
                    outputTrims={"es8.out1": {"scale": 1.02, "offset": 0.0}, "es3.out2": {"scale": 0.99, "offset": 0.0},
                                 "esx8gt.gate1": {"scale": 1.0, "offset": 0.01},
                                 "generic.out1": {"scale": 1.01, "offset": 0.0}})
        topo["modules"][1]["adatPort"] = "es8"
        topo["modules"].append({"id": "esx8gt", "type": "esx8gt", "label": "ESX-8GT", "host": "es5", "header": 2})
        topo["devices"].append({"id": "dev2", "uid": "", "name": "UltraLite-mk5"})
        topo["modules"].append({"id": "generic", "type": "generic", "label": "Interface", "device": "dev2",
                                "outs": [1, 2], "ins": [], "outVolts": 10.0, "inVolts": None, "inDc": False})
        cfg = hil_host.effective_config(topo, hil_host.remove_module({}, "es8"))
        self.assertEqual([m["id"] for m in cfg["modules"]], ["generic"])
        self.assertEqual(cfg["outputTrims"], {"generic.out1": {"scale": 1.01, "offset": 0.0}})
        # Removing only the ES-3 leaves the ES-8 and its ES-5 chain.
        cfg = hil_host.effective_config(topo, hil_host.remove_module({}, "es3"))
        self.assertEqual([m["id"] for m in cfg["modules"]], ["es8", "es5", "esx8gt", "generic"])

    def test_per_index_v2_keys_are_refused_in_a_case(self):
        for key, val in (("es5Enabled", False), ("es8OutScale", {"0": 1.0}), ("es8OutOffset", {"0": 0.0})):
            with self.assertRaises(ValueError):
                hil_host.effective_config(OWNER_LIKE, {key: val})

    def test_a_case_studio_replaces_the_rigs(self):
        topo = topology_a()
        owner = dict(OWNER_LIKE, es8OutScale=[1.02] + [1] * 7, deviceTrimMs={"dev1": 0.3, "dev7": 1.0},
                     deviceBufferFrames={"dev7": 64})
        cfg = hil_host.effective_config(owner, {"studio": {k: topo[k] for k in ("devices", "liveDevice", "modules")}})
        for key in ("devices", "liveDevice", "modules"):
            self.assertEqual(cfg[key], topo[key])
        self.assertNotIn("nextDeviceId", cfg)
        self.assertEqual(cfg["deviceTrimMs"], {"dev1": 0.3})   # the case studio's devices only
        self.assertEqual(cfg["deviceBufferFrames"], {})
        self.assertEqual(cfg["outputTrims"], {"es8.out1": {"scale": 1.02, "offset": 0.0}})
        self.assertNotIn("studio", cfg)

    def test_a_case_studio_with_a_generic_module(self):
        topo = topology_a()
        case_config = {"studio": {k: copy.deepcopy(topo[k]) for k in ("devices", "liveDevice", "modules")}}
        with self.assertRaises(ValueError):
            hil_host.add_generic(case_config, "dev2", outs=[3, 4], volts=8.5)   # no dev2 and no name for it
        hil_host.add_generic(case_config, "dev2", outs=[3, 4], volts=8.5, device_name="UltraLite-mk5")
        cfg = hil_host.effective_config(OWNER_LIKE, case_config)
        self.assertEqual(cfg["devices"][-1], {"id": "dev2", "uid": "", "name": "UltraLite-mk5"})
        self.assertEqual(cfg["modules"][-1], {"id": "generic", "type": "generic", "label": "Interface", "device": "dev2",
                                              "outs": [3, 4], "ins": [], "outVolts": 8.5, "inVolts": None, "inDc": False})
        hil_host.add_generic(case_config, "dev2", outs=[5], volts=5, ins=[1], in_volts=10, in_dc=True)
        g2 = hil_host.effective_config(OWNER_LIKE, case_config)["modules"][-1]
        self.assertEqual((g2["id"], g2["label"], g2["ins"], g2["inVolts"], g2["inDc"]), ("generic-2", "Interface 2", [1], 10, True))
        with self.assertRaises(ValueError):
            hil_host.add_generic({}, "dev1", outs=[1], volts=10)   # no studio to add it to

    def test_refuses_owner_dir(self):
        with self.assertRaises(RuntimeError):
            hil_host.seed_config({}, os.path.join(hil_host.OWNER_DIR, "x"), owner={})


class Probe(unittest.TestCase):
    """Task 7: the probe setting and the probe switch stop the run."""

    def setUp(self):
        import test_hil_run as thr
        self.thr = thr
        self.tmp = tempfile.TemporaryDirectory()
        self.log = []
        self.orig = hil_host.read_owner_config
        hil_host.read_owner_config = lambda path=None: dict(OWNER_LIKE)

    def tearDown(self):
        hil_host.read_owner_config = self.orig
        self.tmp.cleanup()

    def run_probe(self, levels, ch2=False):
        import run
        case = hil_cases.all_cases(ch2, OWNER_LIKE)[0]
        scope = self.thr.FakeScope(self.log, levels)
        host = self.thr.FakeHost(self.log, self.thr.script_for(case), scope)
        r = run.CaseRunner(scope, lambda: host, self.thr.args(ch2=ch2), self.tmp.name)
        return r.run(case)

    def test_probe_case_passes_at_1x(self):
        res = self.run_probe({"zero": 0.0, "plus5": 5.02, "minus5": -4.98})
        self.assertEqual(res["status"], "pass", res)

    def test_switch_at_10x_stops(self):
        res = self.run_probe({"zero": 0.0, "plus5": 0.502, "minus5": -0.498})
        self.assertEqual(res["status"], "error")
        self.assertIn("probe factor mismatch", res["reason"])
        self.assertIn("at 10x", res["reason"])
        # The run stops at the wide reading: plus5 is never resumed.
        self.assertNotIn(("resume", "plus5"), self.log)

    def test_ch2_case_reads_both(self):
        case = hil_cases.all_cases(True, OWNER_LIKE)[0]
        self.assertEqual(sorted({k["ch"] for k in case["checks"]}), [1, 2])
        self.assertIn("6", case["params"])
        self.assertEqual(case["envelope"]["cv"]["slots"][1]["port"], "es8.out2")

    def test_probe_setting_must_be_1x(self):
        import run
        rep = {"scope": {"probe": {"1": None, "2": None}}}

        class S:
            def probe(self, ch):
                return 10.0
        with self.assertRaises(run.Fatal) as cm:
            run.scope_preflight(S(), self.thr.args(), rep)
        self.assertIn("CH1 probe is set to 10x", str(cm.exception))
        self.assertEqual(rep["scope"]["probe"]["1"], 10.0)

    def test_real_run_stops_with_exit_4(self):
        import run
        case = hil_cases.all_cases(False, OWNER_LIKE)[0]
        scope = self.thr.FakeScope(self.log, {"zero": 0.0, "plus5": 0.5})
        orig = run.preflight
        run.preflight = lambda a: None
        try:
            code = run.real_run(self.thr.args(), [case], self.tmp.name, scope=scope,
                                host_factory=lambda: self.thr.FakeHost(self.log, self.thr.script_for(case), scope))
        finally:
            run.preflight = orig
        self.assertEqual(code, run.EXIT_FATAL)
        with open(os.path.join(self.tmp.name, "hil-report.json")) as f:
            rep = json.load(f)
        self.assertIn("probe factor mismatch", rep["abort"])


class PitchCases(unittest.TestCase):
    def case(self, name):
        return {c["name"]: c for c in hil_cases.all_cases(False, OWNER_LIKE)}[name]

    def test_pitch_linear_settings(self):
        c = self.case("pitch-linear")
        rel = {k["id"]: k for k in c["checks"] if k["kind"] == "dc_rel"}
        inner = ["oct-%d-%d" % (a, a + 12) for a in (36, 48, 60, 72)]
        self.assertEqual(sorted(k for k, v in rel.items() if v["scale"] == 0.2), sorted(inner))
        self.assertEqual(len([v for v in rel.values() if v["scale"] == 0.5]), 6)
        for v in rel.values():
            self.assertAlmostEqual(v["expect_delta"], 1.0, places=5)
        by = {k["id"]: k for k in c["checks"]}
        self.assertEqual((by["anchor-n60"]["scale"], by["anchor-n60"]["offset"], by["anchor-n60"]["expect"]), (0.05, 0.0, 0.0))
        self.assertEqual((by["anchor-n72"]["offset"], by["anchor-n72"]["expect"]), (-1.0, 1.0))
        self.assertEqual(len(by["fit"]["points"]), 11)

    def test_step_fine_bend(self):
        st = {k["id"]: k for k in self.case("pitch-step")["checks"]}
        self.assertEqual(st["step-60-61"]["scale"], 0.05)
        self.assertAlmostEqual(st["step-71-72"]["offset"], -0.958333, places=5)
        fi = {k["id"]: k for k in self.case("fine")["checks"]}
        self.assertAlmostEqual(fi["f50"]["offset"], -0.020833, places=5)
        self.assertAlmostEqual(fi["fm100"]["offset"], 0.041667, places=5)
        be = {k["id"]: k for k in self.case("bend")["checks"]}
        self.assertAlmostEqual(be["bend-up"]["expect_delta"], 8191 / 8192 * 2 / 12, places=5)
        self.assertAlmostEqual(be["bend-r12"]["offset"], -0.5, places=3)


class TableCases(unittest.TestCase):
    def path(self, name):
        return os.path.join(hil_cases.REPO, "SilentWay_calibration", name)

    @unittest.skipUnless(os.path.exists(os.path.join(hil_cases.REPO, hil_cases.TABLE_FILE)), "no calibration files")
    def test_pick_vco2rm(self):
        p = hil_cases.table_pick(self.path("cwjeman_VCO2RM.txt"))
        self.assertEqual((p["a"], p["b"], p["scale"]), (56, 67, 0.2))
        self.assertAlmostEqual(p["offset"], 1.840, places=3)
        self.assertGreaterEqual(hil_cases.hm.window_margin(p["va"], p["scale"], p["offset"]), 0)
        self.assertGreaterEqual(hil_cases.hm.window_margin(p["vb"], p["scale"], p["offset"]), 0)
        with open(self.path("cwjeman_VCO2RM.txt")) as f:
            volts = hil_cases.table_volts(hil_cases.hm.parse_silentway(f.read()))
        for n, want in ((1, -8.689), (40, -4.274), (78, 0.025), (100, 2.498), (127, 5.686), (0, -8.802)):
            self.assertAlmostEqual(volts[n], want, places=2, msg="note %d" % n)

    @unittest.skipUnless(os.path.exists(os.path.join(hil_cases.REPO, "SilentWay_calibration/cwejman_VCO6_green.txt")),
                         "no calibration files")
    def test_green_too_close(self):
        with self.assertRaises(ValueError) as cm:
            hil_cases.table_pick(self.path("cwejman_VCO6_green.txt"))
        self.assertIn("table too close to linear", str(cm.exception))

    def test_tie_takes_the_lower_note(self):
        volts = hil_cases.table_volts(hil_cases.hm.parse_silentway(hil_cases.synthetic_table()))
        p = hil_cases.table_pick(volts)
        scores = {(a, b, s): sc for sc, a, b, s in hil_cases.table_pairs(volts)}
        best = scores[(p["a"], p["b"], p["scale"])]
        ties = sorted(a for (a, b, s), sc in scores.items() if abs(sc - best) <= hil_cases.TIE_V)
        self.assertGreater(len(ties), 1)
        self.assertEqual(p["a"], ties[0])

    def test_table_case_uses_trim_ref(self):
        cases = {c["name"]: c for c in hil_cases.all_cases(False, OWNER_LIKE)}
        names = list(cases)
        self.assertLess(names.index("trim-ref"), names.index("trim"))
        self.assertLess(names.index("trim-ref"), names.index("table"))
        raw = {k["id"]: k for k in cases["table"]["checks"]}["raw-trim"]
        self.assertEqual(raw["a"], "trim-ref:p50")
        trim = {k["id"]: k for k in cases["trim"]["checks"]}
        for v, want in ((25, -5.35), (50, -0.10), (75, 5.15)):
            self.assertAlmostEqual(trim["p%d" % v]["expect"], want, places=4)
        self.assertAlmostEqual(trim["rel-p25"]["expect_delta"], -0.35, places=4)


class ClockAndPoly(unittest.TestCase):
    def test_period_captures_hold_12_periods(self):
        c = {x["name"]: x for x in hil_cases.all_cases(False, OWNER_LIKE)}["clock-rate"]
        for k in c["checks"]:
            for ev in k.get("eval", []):
                if "period" in ev:
                    self.assertGreaterEqual(12 * k["timebase"] / ev["period"], 12, k["id"])
                    self.assertTrue(k["free_running"])

    def test_unison_second_pitch(self):
        for ch2, port in ((False, "es8.out3"), (True, "es8.out2")):
            c = {x["name"]: x for x in hil_cases.all_cases(ch2, OWNER_LIKE)}["mono-unison"]
            self.assertEqual(c["envelope"]["voice"]["slots"][1]["pitchPort"], port)
            self.assertEqual(any(k["ch"] == 2 for k in c["checks"]), ch2)

    def test_ch2_order_needs_ch2(self):
        c = {x["name"]: x for x in hil_cases.all_cases(False, OWNER_LIKE)}["ch2-order"]
        self.assertEqual(c["needs"], ["ch1", "ch2"])



TRIMMED = dict(OWNER_LIKE, es8OutScale=[1.02, 0.98, 1, 1, 1, 1, 1, 1], es8OutOffset=[-0.001, 0.002, 0, 0, 0, 0, 0, 0],
               inputTrims=[{"deviceUid": "Clarett:uid", "input": 1, "gain": 10.42, "offset": -0.012,
                            "reference": "es8.out2", "date": "2026-10-30T09:05:00"}])


class Loopback(unittest.TestCase):
    """M4: ES-8 out 2 patched into ES-8 in 1 (run.py --loopback)."""

    def cases(self, cfg, ch2=False):
        return {c["name"]: c for c in hil_cases.all_cases(ch2, cfg) if c["group"] == "loopback"}

    def test_the_cases_force_the_inputs_switch_on(self):
        for c in self.cases(dict(TRIMMED, inputsAllowed=False), ch2=True).values():
            self.assertEqual(c["config"], {"inputsAllowed": True}, c["name"])

    def test_the_level_cases_need_a_trim_of_in1(self):
        self.assertEqual(sorted(self.cases(OWNER_LIKE)), ["loop-delay"])
        self.assertEqual(sorted(self.cases(TRIMMED)), ["loop-delay", "loop-pitch", "loop-trim-check"])
        self.assertFalse(hil_cases.has_input_trim(dict(OWNER_LIKE, inputTrims=[{"input": 2}])))
        # M7 Task 22: a v3 owner's trim by port name.
        self.assertTrue(hil_cases.has_input_trim({"version": 3, "inputTrims": [{"inputPort": "es8.in1", "deviceUid": "u", "gain": 10.0, "offset": 0.0}]}))
        self.assertFalse(hil_cases.has_input_trim({"version": 3, "inputTrims": [{"inputPort": "es9.in1", "deviceUid": "u", "gain": 10.0, "offset": 0.0}]}))

    def test_out_trim_expectations_use_the_values_the_engine_reads(self):
        # engine/src/config.cpp readOutputTrims: a finite number is clamped (scale 0.9..1.1, offset +-0.05); anything
        # else leaves the identity; a trim that is not an object is skipped.
        v3 = lambda t: {"version": 3, "modules": [], "outputTrims": {"es8.out1": t}}
        for t, want in (({"scale": 1.2, "offset": 0.1}, (1.1, 0.05)),
                        ({"scale": 0.5, "offset": -0.3}, (0.9, -0.05)),
                        ({"scale": "1.05", "offset": True}, (1.0, 0.0)),
                        ({"scale": float("nan"), "offset": float("inf")}, (1.0, 0.0)),
                        ({"scale": 1.05}, (1.05, 0.0)),
                        (5, (1.0, 0.0)), ([1.05], (1.0, 0.0))):
            with self.subTest(t):
                self.assertEqual(hil_cases.out1_trim(v3(t)), want)
                self.assertEqual(hil_cases.out_trim_n(v3(t), 1), want)
        # A case's own trim (output_trim) is read the same way.
        self.assertEqual(hil_cases.out1_trim(TRIMMED, hil_host.output_trim({}, "es8.out1", 1.2, 0.1)), (1.1, 0.05))

    def test_a_v3_owner_gives_the_same_cases_as_its_v2(self):
        v3 = hil_host.v3_config(TRIMMED)
        self.assertEqual(v3["outputTrims"]["es8.out2"], {"scale": 0.98, "offset": 0.002})
        for ch2 in (False, True):
            self.assertEqual(hil_cases.all_cases(ch2, v3), hil_cases.all_cases(ch2, TRIMMED))

    def test_valid_and_out2_allowed_only_with_the_loopback_need(self):
        for ch2 in (False, True):
            cases = hil_cases.all_cases(ch2, TRIMMED)
            self.assertEqual(hil_cases.validate(cases, ch2)[0], [], "ch2=%s" % ch2)
        c = self.cases(TRIMMED)["loop-trim-check"]
        self.assertEqual(c["needs"], ["ch1", "loopback"])
        self.assertEqual(hil_cases.payload_ports(c["envelope"]), ["es8.out1", "es8.out2"])
        bad = dict(c, needs=["ch1"])
        problems, _ = hil_cases.validate([bad], False)
        self.assertIn("loop-trim-check: port es8.out2 not allowed", problems)
        self.assertEqual(self.cases(TRIMMED)["loop-delay"]["needs"], ["ch1", "loopback", "ch2"])

    def test_trim_check_expectations_go_through_both_output_trims(self):
        c = self.cases(TRIMMED)["loop-trim-check"]
        exp = {k["id"]: k["expect"] for k in c["checks"] if k["kind"] == "dc"}
        # Out 2's trim compensates its DAC: its jack reads +3 V and 0 V, which the trimmed in 1 hands to out 1's trim.
        self.assertAlmostEqual(hil_cases.out_jack_volts(0.3, 0.98, 0.002), 3.0, places=9)
        self.assertAlmostEqual(exp["check-vp3"], hil_cases.hm.out_volts(0.3, 1.02, -0.001), places=5)
        self.assertAlmostEqual(exp["check-v0"], hil_cases.hm.out_volts(0.0, 1.02, -0.001), places=5)
        states = [e["state"] for e in c["timeline"] if "state" in e]
        self.assertEqual([s["mixer"]["routes"][1]["offset"] for s in states], [-3.0, 0.0, 3.0])
        self.assertEqual(states[0]["mixer"]["routes"][1]["amount"], 0.0)
        self.assertEqual(states[0]["mixer"]["routes"][0], hil_cases.route_json(1, "mixer", 1))

    def test_pitch_adds_the_input_raw(self):
        c = self.cases(TRIMMED)["loop-pitch"]
        self.assertEqual(c["envelope"]["voice"]["routes"],
                         [{"id": 1, "source": "es8.in1", "dest": "pitch", "index": 1, "mode": "raw", "quantize": False,
                           "on": True, "amount": 1.0, "offset": 0.0, "slewMs": 0.0}])
        self.assertEqual(c["envelope"]["voice"]["modPort"], "es8.out2")
        exp = {k["id"]: k["expect"] for k in c["checks"] if k["kind"] == "dc"}
        v_in = hil_cases.out_jack_volts(hil_cases.hm.mod_cv(127), 0.98, 0.002)   # 5 V at out 2's jack
        self.assertAlmostEqual(v_in, 5.0, places=6)
        self.assertAlmostEqual(exp["m127"], hil_cases.hm.out_volts(hil_cases.hm.linear_pitch(60) + v_in / 10.0, 1.02, -0.001),
                               places=5)

    def test_level_cases_pass_a_correct_rig_with_non_identity_dac_gain(self):
        """Both outputs' DACs read 0.955 of their level, compensated by trims of 1 / 0.955 (Codex fixH finding 1)."""
        g = 0.955
        cfg = dict(TRIMMED, es8OutScale=[1 / g, 1 / g, 1, 1, 1, 1, 1, 1], es8OutOffset=[0.0] * 8)
        hm = hil_cases.hm
        # CH1's transfer, measured with identity trims: out 1's DAC (the scope taken as exact).
        tr = {"g": g, "b": 0.0, "u_b": 0.0, "u_g": 0.0, "verified_scales": [0.02, 0.05, 0.2, 0.5, 1.0, 2.0, 5.0],
              "verified": True}   # verified: the tight budget a correct rig reaches
        ctx = {"tol_scale": 1.0, "transfers": {"1": tr}}

        def ch1_reads(fraction):   # out 1 at its jack: its DAC applied to the trimmed level
            return g * hm.out_volts(fraction, 1 / g, 0.0)

        cases = self.cases(cfg)
        checks = {k["id"]: k for k in cases["loop-trim-check"]["checks"]}
        for label, volts in (("check-vm3", -3.0), ("check-v0", 0.0), ("check-vp3", 3.0)):
            jack2 = g * hm.out_volts(volts / 10.0, 1 / g, 0.0)   # out 2's jack; a correct in 1 reads it exactly
            self.assertAlmostEqual(jack2, volts, places=9)
            r = hm.evaluate(checks[label], {"value": ch1_reads(jack2 / 10.0)}, ctx)
            self.assertTrue(r["pass"], (label, r))
        checks = {k["id"]: k for k in cases["loop-pitch"]["checks"]}
        for v, volts in ((0, 0.0), (64, None), (127, 5.0)):
            jack2 = g * hm.out_volts(hm.mod_cv(v), 1 / g, 0.0)
            if volts is not None:
                self.assertAlmostEqual(jack2, volts, places=6)
            r = hm.evaluate(checks["m%d" % v], {"value": ch1_reads(hm.linear_pitch(60) + jack2 / 10.0)}, ctx)
            self.assertTrue(r["pass"], (v, r))

    def test_delay_is_an_upper_bound_on_ch1_after_ch2(self):
        c = self.cases(OWNER_LIKE, ch2=True)["loop-delay"]
        k = [k for k in c["checks"] if k["kind"] == "capture"][0]
        order = k["eval"][0]["order"]
        self.assertEqual((order["first"], order["then"], order["max_lag_s"]), ("CHAN1", "CHAN2", 0.030))
        self.assertEqual(order["min_lag_s"], 0.0)   # out 1 follows its input: it cannot cross before out 2
        self.assertEqual(k["trigger"]["source"], "CHAN2")
        self.assertEqual(k["channels"], [1, 2])


if __name__ == "__main__":
    unittest.main()


class Modulators(unittest.TestCase):
    """M5: the LFO, envelope and Aux cases (design §10)."""

    def cases(self, cfg=OWNER_LIKE, ch2=False):
        return {c["name"]: c for c in hil_cases.all_cases(ch2, cfg) if c["group"] == "mod"}

    def test_the_four_cases_are_valid_on_out_1(self):
        cases = self.cases()
        self.assertEqual(sorted(cases), ["aux-level", "env-gate", "lfo-free", "lfo-sync"])
        self.assertEqual(hil_cases.validate(list(cases.values()), False)[0], [])
        for c in cases.values():
            self.assertEqual(c["needs"], ["ch1"], c["name"])
            self.assertEqual(hil_cases.payload_ports(c["envelope"]), ["es8.out1"] if c["envelope"]["role"] == "mixer"
                             else ["es5.gate1", "es8.out1"], c["name"])
        bad = dict(cases["env-gate"], envelope=hil_cases.aux_env([]))
        bad["envelope"]["voice"]["slots"][0]["auxPort"] = "es8.out5"
        self.assertIn("env-gate: port es8.out5 not allowed", hil_cases.validate([bad], False)[0])

    def test_lfo_period_and_amplitude_through_the_trim(self):
        cfg = dict(OWNER_LIKE, es8OutScale=[1.02, 1, 1, 1, 1, 1, 1, 1], es8OutOffset=[-0.001, 0, 0, 0, 0, 0, 0, 0])
        cases = self.cases(cfg)
        free, sync = cases["lfo-free"], cases["lfo-sync"]
        evs = {name: c["checks"][0]["eval"] for name, c in (("free", free), ("sync", sync))}
        self.assertEqual(evs["free"][0], {"period": 0.5})
        self.assertEqual(evs["sync"][0], {"period": 0.6}, "1/4 at 100 BPM")
        self.assertAlmostEqual(evs["free"][1]["extremes"]["max"], hil_cases.hm.out_volts(0.25, 1.02, -0.001), places=5)
        self.assertAlmostEqual(evs["free"][1]["extremes"]["min"], hil_cases.hm.out_volts(-0.25, 1.02, -0.001), places=5)
        self.assertEqual(free["envelope"]["mixer"]["routes"][0]["source"], "lfo1")
        self.assertEqual(free["envelope"]["mixer"]["mod"]["lfo"][0]["rateHz"], 2.0)
        self.assertEqual(sync["envelope"]["mixer"]["mod"]["lfo"][0]["division"], "1/4")
        self.assertEqual([e["transport"] for e in sync["timeline"] if "transport" in e],
                         [{"playing": True, "tempo": 100, "ppq": 0}])
        self.assertFalse(any("transport" in e for e in free["timeline"]), "a free LFO needs no transport")
        for c in (free, sync):
            k = c["checks"][0]
            self.assertTrue(k["free_running"])
            self.assertGreaterEqual(hil_measure_divs() * k["timebase"] / k["eval"][0]["period"], 4, c["name"])

    def test_envelope_times_and_the_aux_levels(self):
        cases = self.cases()
        k = cases["env-gate"]["checks"][0]
        self.assertEqual([ev["interval"]["expect"] for ev in k["eval"]], [0.08, 0.16])
        env = cases["env-gate"]["envelope"]
        self.assertEqual(env["voice"]["mod"]["env"][0]["trigger"], "gate")
        self.assertEqual(env["voice"]["routes"][0]["dest"], "aux")
        notes = [e["midi"][0] for e in cases["env-gate"]["timeline"] if "midi" in e]
        self.assertEqual(notes, [0x90, 0x80])
        exp = {k["id"]: k["expect"] for k in cases["aux-level"]["checks"] if k["kind"] == "dc"}
        self.assertEqual(exp, {"none": 0.0, "p25": 2.5, "m25": -2.5})
        states = [e["state"] for e in cases["aux-level"]["timeline"] if "state" in e]
        self.assertEqual([s["voice"]["routes"][0]["offset"] for s in states], [2.5, -2.5])
        self.assertEqual(cases["aux-level"]["envelope"]["voice"]["routes"], [])


def hil_measure_divs():
    return hil_cases.hm.DIVS_H
