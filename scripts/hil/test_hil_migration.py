"""M7 Task 22 (design §12 HIL, Decision 56): the frozen v2 fixtures and the wider-hardware v3 fixture through
`bridge_cli --print-studio` (RACKBRIDGE_NO_DEVICE=1, a scratch config directory, a scratch $HOME), each against its
`*.v3.expected.json` beside it; the fixture is not rewritten. The expected files were made by --print-studio and are
checked here against the plan's text, and against hil_host's migration (the effective configs' base).

bridge_cli comes from $RB_BRIDGE_CLI or bridge/build/bridge_cli (the bridge's CMake build); the tests that run it are
skipped when it is not built. No device, no Live, no scope."""
import copy
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)  # run as a file too

import hil_host

FIXTURES = os.path.join(HERE, "fixtures")
V2 = ["config-v2-default", "config-v2-es5-off", "config-v2-odd-map", "config-v2-trims", "config-v2-es8",
      "config-v2-m6-es8", "config-v2-aggregate-es8"]
V3 = ["config-v3-generic"]
STUDIO_KEYS = ("devices", "nextDeviceId", "liveDevice", "modules")
V2_DEVICE_KEYS = ("deviceName", "es8OutDeviceChannels", "es8InDeviceChannels", "es5Enabled", "es8OutScale", "es8OutOffset")
OUTS_11_18, INS_13_16 = list(range(11, 19)), [13, 14, 15, 16]


def fixture(name, ext=".json"):
    return os.path.join(FIXTURES, name + ext)


def load(path):
    with open(path) as f:
        return json.load(f)


def expected(name):
    return load(fixture(name, ".v3.expected.json"))


def bridge_cli():
    path = os.environ.get("RB_BRIDGE_CLI") or os.path.join(hil_host.REPO, "bridge", "build", "bridge_cli")
    return path if os.path.isfile(path) and os.access(path, os.X_OK) else None


def print_studio(test, config_path):
    """bridge_cli --print-studio on a copy of config_path in a scratch config directory: its JSON. The copy must be
    byte-identical afterwards and alone in the directory (nothing rewritten, no config.v2.json backup)."""
    cli = bridge_cli()
    if cli is None:
        test.skipTest("bridge_cli not built (cmake --build bridge/build), or $RB_BRIDGE_CLI")
    with tempfile.TemporaryDirectory() as d:
        cdir = os.path.join(d, "config")
        test.assertFalse(hil_host._under(cdir, hil_host.OWNER_DIR))
        for sub in ("config", "lock", "home", "tmp"):
            os.makedirs(os.path.join(d, sub))
        shutil.copyfile(config_path, os.path.join(cdir, "config.json"))
        with open(config_path, "rb") as f:
            before = f.read()
        env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "RACKBRIDGE_NO_DEVICE": "1",
               "RACKBRIDGE_CONFIG_DIR": cdir, "RACKBRIDGE_LOCK_DIR": os.path.join(d, "lock"),
               "HOME": os.path.join(d, "home"), "TMPDIR": os.path.join(d, "tmp")}
        r = subprocess.run([cli, "--print-studio"], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           text=True, timeout=30)
        test.assertEqual(r.returncode, 0, r.stderr)
        with open(os.path.join(cdir, "config.json"), "rb") as f:
            test.assertEqual(f.read(), before, "config.json was rewritten")
        test.assertEqual(os.listdir(cdir), ["config.json"])
        test.assertEqual(os.listdir(os.path.join(d, "home")), [], "bridge_cli wrote under $HOME")
        return json.loads(r.stdout)


def module(studio, mid):
    return next(m for m in studio["modules"] if m["id"] == mid)


class PrintStudio(unittest.TestCase):
    def test_each_fixture_prints_its_expected_v3(self):
        for name in V2 + V3:
            with self.subTest(name):
                self.assertEqual(print_studio(self, fixture(name)), expected(name))

    def test_the_fixtures_are_not_rewritten(self):
        # print_studio checks its copy; the frozen files themselves keep the bytes they were committed with.
        for name in V2:
            with open(fixture(name)) as f:
                text = f.read()
            self.assertTrue(text.endswith("}\n") and text.count("\n") == 1, name)   # v0.1's writer: one line
            self.assertEqual(load(fixture(name))["version"], 2, name)


class Expected(unittest.TestCase):
    """The expected v3 files against the plan's text (Task 22)."""

    def test_every_expected_is_v3_without_v2_device_keys(self):
        for name in V2 + V3:
            e = expected(name)
            self.assertEqual(e["version"], 4, name)   # phase H: the engine writes version 4
            self.assertEqual(e["origin"], "migrated" if name in V2 else "explicit", name)
            self.assertNotIn("refused", e, name)
            for key in V2_DEVICE_KEYS:
                self.assertNotIn(key, e, (name, key))

    def test_the_v2_defaults(self):
        e = expected("config-v2-default")
        self.assertEqual(e["devices"], [{"id": "dev1", "uid": "", "name": "Clarett"}])
        self.assertEqual(e["liveDevice"], {"uid": "", "name": "Clarett", "channel": 1})
        self.assertEqual(e["nextDeviceId"], 2)
        self.assertEqual(e["modules"], [
            {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "adat", "outs": OUTS_11_18, "ins": INS_13_16},
            {"id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4}])
        self.assertEqual(e["outputTrims"], {})
        self.assertEqual(e["inputTrims"], [])

    def test_es5_off_and_the_odd_map(self):
        off = expected("config-v2-es5-off")
        self.assertEqual([m["id"] for m in off["modules"]], ["es8"])
        self.assertEqual(off["modules"][0]["outs"], OUTS_11_18)
        odd = expected("config-v2-odd-map")
        self.assertEqual(module(odd, "es8")["outs"], [3, 4, 5, 6, 7, 8, 9, 10])
        self.assertEqual(module(odd, "es8")["ins"], [0, 13, 0, 16])
        self.assertEqual(module(odd, "es8")["link"], "adat")
        self.assertEqual(module(odd, "es5")["pair"], 4)

    def test_trims_by_port_name(self):
        e = expected("config-v2-trims")
        self.assertEqual(e["outputTrims"], {"es8.out1": {"scale": 1.02, "offset": -0.001},
                                            "es8.out2": {"scale": 0.98, "offset": 0.002},
                                            "es8.out5": {"scale": 1.047, "offset": 0.003}})
        self.assertEqual([(t["inputPort"], t["input"], t["deviceUid"], t["gain"], t["offset"]) for t in e["inputTrims"]],
                         [("es8.in1", 1, "Clarett:uid", 10.42, -0.012), ("es8.in3", 3, "Clarett:uid", 9.87, 0.004)])
        self.assertEqual(e["trimMs"], -1.5)

    def test_an_es8_device_migrates_to_link_usb(self):
        e = expected("config-v2-es8")
        self.assertEqual(e["devices"], [{"id": "dev1", "uid": "", "name": "ES-8"}])
        self.assertEqual(module(e, "es8"), {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb",
                                            "outs": list(range(1, 9)), "ins": [1, 2, 3, 4]})

    def test_the_v2_file_m6s_device_page_left_migrates_as_read(self):
        e = expected("config-v2-m6-es8")
        self.assertEqual(module(e, "es8"), {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb",
                                            "outs": OUTS_11_18, "ins": INS_13_16})
        self.assertEqual(module(e, "es5"), {"id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4})
        self.assertEqual(e["outputTrims"], {"es8.out1": {"scale": 1.02, "offset": 0.0}})
        self.assertEqual(e["liveDevice"], {"uid": "", "name": "ES-8", "channel": 1})
        # Task 18 Step 2b's start refusal on the plain ES-8's facts (test_config_v3.cpp reads this file too).
        with open(fixture("config-v2-m6-es8", ".refusal.txt"), encoding="utf-8") as f:
            text = f.read()
        self.assertTrue(text.endswith("\n") and text.count("\n") == 1)
        self.assertTrue(text.startswith(module(e, "es8")["label"] + " over USB plays on device outputs 1–8 and inputs 1–4"))
        self.assertIn("(outs 11–18, ins 13–16)", text)

    def test_the_repair_drafts_studio(self):
        # The repair (HardwareDraft.applyUsbChannelsRepair, HardwareDraftTests reads this file): exactly outs 1-8 and
        # ins 1-4, the devices, Live's device and the ES-5 as read.
        e = expected("config-v2-m6-es8")
        repaired = load(fixture("config-v2-m6-es8", ".repaired.v3.json"))
        self.assertEqual(sorted(repaired), sorted(STUDIO_KEYS))
        want = {k: copy.deepcopy(e[k]) for k in STUDIO_KEYS}
        module(want, "es8").update(outs=list(range(1, 9)), ins=[1, 2, 3, 4])
        self.assertEqual(repaired, want)

    def test_the_repaired_studio_reads_explicit_and_unrefused(self):
        e = expected("config-v2-m6-es8")
        cfg = dict(load(fixture("config-v2-m6-es8", ".repaired.v3.json")), version=3, outputTrims=e["outputTrims"])
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "repaired.json")
            with open(path, "w") as f:
                json.dump(cfg, f)
            out = print_studio(self, path)
        self.assertEqual(out["origin"], "explicit")
        self.assertNotIn("refused", out)
        self.assertEqual(module(out, "es8")["outs"], list(range(1, 9)))
        self.assertEqual(out["outputTrims"], e["outputTrims"])

    def test_the_aggregate_named_like_an_es8_migrates_as_read(self):
        e = expected("config-v2-aggregate-es8")
        self.assertEqual(e["devices"], [{"id": "dev1", "uid": "", "name": "ES-8 + Clarett"}])
        self.assertEqual(module(e, "es8")["link"], "usb")   # F7: the name rule
        self.assertEqual(module(e, "es8")["outs"], OUTS_11_18)
        self.assertEqual(module(e, "es8")["ins"], INS_13_16)

    def test_wider_hardware(self):
        e = expected("config-v3-generic")
        g = module(e, "generic")
        self.assertEqual((g["device"], g["outs"], g["ins"]), ("dev2", [3, 4], [1]))
        self.assertEqual((g["outVolts"], g["inVolts"], g["inDc"]), (8.5, 10, False))
        self.assertEqual(module(e, "ntx8cv")["outs"], list(range(1, 9)))
        self.assertNotIn("outVolts", module(e, "es8"))
        self.assertNotIn("inDc", module(e, "ntx8cv"))
        self.assertEqual([d["id"] for d in e["devices"]], ["dev1", "dev2", "dev3"])


class HostMigration(unittest.TestCase):
    """hil_host's migration (the base of every effective config from a v2 owner) agrees with the engine's."""

    def test_an_explicit_studio_is_kept_as_written(self):
        # The engine's writer adds "ins": [] to output-only modules; the host passes the file on as written.
        for name in V3:
            self.assertEqual(hil_host.v3_config(load(fixture(name))), load(fixture(name)))

    def test_v3_config_of_each_v2_fixture(self):
        for name in V2:
            with self.subTest(name):
                e = expected(name)
                got = hil_host.v3_config(load(fixture(name)))
                for key in STUDIO_KEYS + ("version", "outputTrims", "trimMs", "inputsAllowed"):
                    self.assertEqual(got[key], e[key], key)
                ident = ("deviceUid", "input", "inputPort", "gain", "offset")
                self.assertEqual([{k: t.get(k) for k in ident} for t in got["inputTrims"]],
                                 [{k: t.get(k) for k in ident} for t in e["inputTrims"]])
                for key in V2_DEVICE_KEYS:
                    self.assertNotIn(key, got)


class HostReaderTwin(unittest.TestCase):
    """M7 Task 22 fixes: hil_host reads a config as engine/src/config.cpp does (inputTrimFrom, trimUsable,
    versionAboveCap), whether the file is v2 (migrated) or v3."""

    V2 = {"version": 2, "deviceName": "Clarett 8Pre"}

    def trims(self, *entries, **kw):
        return hil_host.v3_config(dict(self.V2, inputTrims=list(entries), **kw))["inputTrims"]

    def test_a_non_array_input_trims_is_ignored(self):
        for bad in (True, 3, "x", {"input": 1}, None):
            with self.subTest(bad):
                self.assertEqual(hil_host.v3_config(dict(self.V2, inputTrims=bad))["inputTrims"], [])

    def test_a_trim_the_reader_would_skip_is_dropped(self):
        ok = {"deviceUid": "u", "input": 1, "gain": 10.0, "offset": 0.0}
        for name, bad in (("gain above the bound", dict(ok, gain=100)),
                          ("gain below the bound", dict(ok, gain=4.9)),
                          ("no gain", {"deviceUid": "u", "input": 1, "offset": 0.0}),
                          ("gain a string", dict(ok, gain="10")),
                          ("gain a bool", dict(ok, gain=True)),
                          ("offset above the bound", dict(ok, offset=1.5)),
                          ("no offset", {"deviceUid": "u", "input": 1, "gain": 10.0}),
                          ("no device", {"input": 1, "gain": 10.0, "offset": 0.0}),
                          ("empty device", dict(ok, deviceUid="")),
                          ("no identity", {"deviceUid": "u", "gain": 10.0, "offset": 0.0}),
                          ("input 5", dict(ok, input=5)),
                          ("input a float", dict(ok, input=1.0)),
                          ("not an input port", dict(ok, input=None, inputPort="es8.out1")),
                          ("a malformed port", dict(ok, input=None, inputPort="es8.in01")),
                          ("a port with a trailing newline", dict(ok, input=None, inputPort="es8.in1\n")),
                          ("not an object", 5)):
            with self.subTest(name):
                self.assertEqual(self.trims(bad), [])
        self.assertEqual(len(self.trims(ok)), 1)

    def test_port_names_match_whole(self):
        # splitPortName / validModuleId take the whole text: a trailing newline is not a port ("$" would accept it).
        self.assertEqual(hil_host._port_parts("es8.in1"), ("es8", "in", 1))
        for bad in ("es8.in1\n", "es8.in1\n\n", "es8.out2\n", "generic-2.in3\n"):
            with self.subTest(bad):
                self.assertIsNone(hil_host._port_parts(bad))
        self.assertTrue(hil_host._generic_module_id("generic-2"))
        self.assertFalse(hil_host._generic_module_id("generic-2\n"))
        self.assertFalse(hil_host._generic_module_id("generic\n"))
        t = {"deviceUid": "u", "inputPort": "generic.in1\n", "gain": 10.0, "offset": 0.0}
        self.assertEqual(self.trims(t), [])

    def test_a_generic_inputs_gain_may_be_stored_beyond_the_es8_bounds(self):
        t = {"deviceUid": "u", "inputPort": "generic.in1", "gain": 30.0, "offset": 0.0}
        self.assertEqual(len(self.trims(t)), 1)
        self.assertEqual(len(self.trims(dict(t, gain=41.0))), 0)
        self.assertEqual(len(self.trims(dict(t, inputPort="generic-2.in3", gain=0.5))), 1)
        self.assertEqual(len(self.trims(dict(t, inputPort="generic-10.in1"))), 0)
        self.assertEqual(len(self.trims(dict(t, inputPort="es8.in1"))), 0)

    def test_identity_is_normalised(self):
        got = self.trims({"deviceUid": "u", "input": 2, "gain": 10.0, "offset": 0.0},
                         {"deviceUid": "u", "input": 3, "inputPort": "es8.in4", "gain": 10.0, "offset": 0.0},
                         {"deviceUid": "u", "inputPort": "generic.in2", "gain": 10.0, "offset": 0.0})
        self.assertEqual([(t["inputPort"], t.get("input", 0)) for t in got],
                         [("es8.in2", 2), ("es8.in4", 4), ("generic.in2", 0)])

    def test_the_first_entry_of_a_device_and_port_wins(self):
        a = {"deviceUid": "u", "input": 1, "gain": 10.0, "offset": 0.1}
        got = self.trims(a, dict(a, offset=0.2), dict(a, inputPort="es8.in1", offset=0.3),
                         dict(a, deviceUid="v", offset=0.4), dict(a, gain=100, offset=0.5), dict(a, input=2, offset=0.6))
        self.assertEqual([(t["deviceUid"], t["inputPort"], t["offset"]) for t in got],
                         [("u", "es8.in1", 0.1), ("v", "es8.in1", 0.4), ("u", "es8.in2", 0.6)])

    def test_an_invalid_first_entry_does_not_shadow_a_later_valid_one(self):
        a = {"deviceUid": "u", "input": 1, "gain": 10.0, "offset": 0.1}
        self.assertEqual([t["offset"] for t in self.trims(dict(a, gain=100), a)], [0.1])

    def test_the_migrated_config_does_not_alias_the_owners_data(self):
        owner = dict(self.V2, inputTrims=[{"deviceUid": "u", "input": 1, "gain": 10.0, "offset": 0.0, "checkMv": [1.0, 2.0],
                                          "reference": "es8.out2"}])
        before = copy.deepcopy(owner)
        got = hil_host.v3_config(owner)
        got["inputTrims"][0]["checkMv"][0] = 99.0
        got["inputTrims"][0]["reference"] = "x"
        got["inputTrims"].append({})
        self.assertEqual(owner, before)

    def test_has_input_trim_reads_what_the_engine_reads(self):
        import hil_cases
        ok = {"deviceUid": "u", "input": 1, "gain": 10.0, "offset": 0.0}
        self.assertTrue(hil_cases.has_input_trim(dict(self.V2, inputTrims=[ok])))
        self.assertFalse(hil_cases.has_input_trim(dict(self.V2, inputTrims=[dict(ok, gain=100)])))
        self.assertFalse(hil_cases.has_input_trim(dict(self.V2, inputTrims=True)))
        self.assertFalse(hil_cases.has_input_trim(dict(self.V2, inputTrims=[dict(ok, gain=100), dict(ok, input=2)])))
        self.assertTrue(hil_cases.has_input_trim(dict(self.V2, inputTrims=[dict(ok, gain=100), ok])))

    def test_a_version_above_the_readers_cap_is_a_newer_file(self):
        studio = load(fixture("config-v3-generic"))
        for version in (1001, 2 ** 40, 2 ** 64 - 1):
            with self.subTest(version):
                got = hil_host.v3_config(dict(studio, version=version))
                self.assertEqual(got["modules"], studio["modules"])
        for version in (2, 1, 0, -5, 1001.0, 2 ** 64, True, "1001", None):
            with self.subTest(version):
                with self.assertRaises(ValueError):
                    hil_host.v3_config(dict(studio, version=version))
        self.assertEqual(hil_host.effective_config(dict(studio, version=1001), {})["version"], 3)


if __name__ == "__main__":
    unittest.main()
