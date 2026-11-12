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
            self.assertEqual(e["version"], 3, name)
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


if __name__ == "__main__":
    unittest.main()
