"""rb_hil driver and the scratch config (docs/plans/2026-10-28-hil-rig.md, Task 5 Step 3). Python 3.9, stdlib only."""

import copy
import json
import os
import queue
import re
import shutil
import signal
import subprocess
import sys
import threading
import time

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OWNER_DIR = os.path.expanduser("~/Library/Application Support/RackBridge")
OWNER_CONFIG = os.path.join(OWNER_DIR, "config.json")


def mono_ns():
    return time.clock_gettime_ns(time.CLOCK_MONOTONIC)


def _under(path, root):
    path, root = os.path.realpath(path), os.path.realpath(root)
    return path == root or path.startswith(root + os.sep)


def read_owner_config(path=OWNER_CONFIG):
    """The owner's config.json, opened read-only ({} when missing)."""
    try:
        fd = os.open(path, os.O_RDONLY)
    except FileNotFoundError:
        return {}
    with os.fdopen(fd, "r") as f:
        return json.load(f)


def table_file_name(name):
    n = name.lower()
    if not re.match(r"^[a-z0-9 -]+$", n):
        raise ValueError("table name %r: only [a-z0-9 -]" % name)
    return n + ".txt"


# ---- M7 Task 22: v3 studios (design §5, §12) ----

# v2's device keys: a v3 file carries none of them (design §5.3), and a case config may not override them (the
# module-aware overrides below replace the per-index ones).
V2_DEVICE_KEYS = ("deviceName", "es8OutDeviceChannels", "es8InDeviceChannels", "es5Enabled", "es8OutScale", "es8OutOffset")
STUDIO_KEYS = ("devices", "nextDeviceId", "liveDevice", "modules")
V2_OUTS, V2_INS = list(range(11, 19)), [13, 14, 15, 16]
SCALE_BOUNDS, OFFSET_BOUNDS = (0.9, 1.1), (-0.05, 0.05)   # StudioConfig::kMinScale/kMaxScale, kMaxOffset


def _int_in(v, lo, hi):
    return isinstance(v, int) and not isinstance(v, bool) and lo <= v <= hi


def _number(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and v == v and abs(v) != float("inf")


def _version(cfg):
    """The file's version as the engine reads it (readVersion): an integer 0..1000, else 1."""
    v = cfg.get("version")
    return v if _int_in(v, 0, 1000) else 1


def _channels(cfg, key, default, lo):
    """es8OutDeviceChannels / es8InDeviceChannels as the engine reads them: an array of exactly len(default), each
    entry an integer lo..64 or else its default."""
    arr = cfg.get(key)
    out = list(default)
    if isinstance(arr, list) and len(arr) == len(default):
        for i, v in enumerate(arr):
            if _int_in(v, lo, 64):
                out[i] = v
    return out


def _trims(cfg, key, ident, bounds):
    arr = cfg.get(key)
    out = [ident] * 8
    if isinstance(arr, list):
        for i, v in enumerate(arr[:8]):
            if _number(v):
                out[i] = min(max(float(v), bounds[0]), bounds[1])
    return out


def _above_cap(cfg):
    """engine/src/config.cpp versionAboveCap(): an integer "version" above readVersion's cap (1000), up to what the
    JSON reader keeps as an integer (a larger literal is a float there): a newer file, "version 3 or more"."""
    v = cfg.get("version")
    return isinstance(v, int) and not isinstance(v, bool) and 1000 < v <= 2 ** 64 - 1


def _port_parts(name):
    """splitPortName: (module, word, jack) of "<module>.<out|gate|in><n>" (n 1..99, no leading zero), else None. The whole
    text (fullmatch: "$" would accept a trailing newline, which the C++ refuses)."""
    m = re.fullmatch(r"([a-z0-9-]+)\.(out|gate|in)([1-9][0-9]?)", name) if isinstance(name, str) else None
    return (m.group(1), m.group(2), int(m.group(3))) if m else None


def _generic_module_id(mid):
    """validModuleId(mid, Generic): "generic" or "generic-N", N 2..9."""
    return mid == "generic" or bool(re.fullmatch(r"generic-[2-9]", mid))


def _input_trim_from(o):
    """engine/src/config.cpp inputTrimFrom() + fillTrimIdentity() + trimUsable(): the trim `o` as the reader keeps it (a
    deep copy with inputPort filled from input, input only for es8.in1..4), or None when the reader skips it."""
    if not isinstance(o, dict):
        return None
    uid = o.get("deviceUid")
    uid = uid if isinstance(uid, str) and uid else ""
    inp = o.get("input")
    inp = inp if _int_in(inp, 1, 4) else 0
    port = o.get("inputPort")
    port = port if isinstance(port, str) and port else ""
    if not port and 1 <= inp <= 4:
        port = "es8.in%d" % inp
    parts = _port_parts(port)
    if not uid or parts is None or parts[1] != "in":
        return None
    es8_in = parts[2] if parts[0] == "es8" and 1 <= parts[2] <= 4 else 0
    generic = _generic_module_id(parts[0])
    lo, hi = (0.5, 40.0) if generic else (5.0, 20.0)   # InputTrim::kMinStoredGain..kMaxStoredGain, kMinTrimGain..kMaxTrimGain
    gain, offset = o.get("gain"), o.get("offset")
    if not (_number(gain) and lo <= gain <= hi and _number(offset) and abs(offset) <= 1.0):
        return None
    t = copy.deepcopy(o)
    t["inputPort"] = port
    if es8_in:
        t["input"] = es8_in
    else:
        t.pop("input", None)
    return t


def read_input_trims(cfg):
    """The input trims the engine's reader keeps from `cfg` (studioConfigFromJson): a non-array is ignored, an entry the
    reader skips is dropped (_input_trim_from), and the first entry for a (device, input port) wins. Deep copies."""
    arr = cfg.get("inputTrims")
    out, seen = [], set()
    if isinstance(arr, list):
        for o in arr:
            t = _input_trim_from(o)
            if t is not None and (t["deviceUid"], t["inputPort"]) not in seen:
                seen.add((t["deviceUid"], t["inputPort"]))
                out.append(t)
    return out


def out_trim_values(t):
    """(scale, offset) of an output trim entry as the engine reads it (readOutputTrims): a finite number is clamped to
    0.9..1.1 / +-0.05, anything else leaves the identity; an entry that is not an object is skipped (the identity)."""
    t = t if isinstance(t, dict) else {}
    scale, offset = t.get("scale"), t.get("offset")
    return (min(max(float(scale), SCALE_BOUNDS[0]), SCALE_BOUNDS[1]) if _number(scale) else 1.0,
            min(max(float(offset), OFFSET_BOUNDS[0]), OFFSET_BOUNDS[1]) if _number(offset) else 0.0)


def migrate_v2(cfg):
    """A v1/v2 config (or a version 3 one without "modules") as the config the engine migrates it to (version 4 since
    phase H: an ES-8 and an ES-5 record no wiring beyond what v3 had, so the studio is unchanged): the Python twin
    of engine/src/studio.cpp migratedStudio() and migratedOutputTrims() (design §5.2), which test_hil_migration.py checks
    against bridge_cli --print-studio on the frozen v2 fixtures. Device dev1 = deviceName (uid ""), Live's device the
    same; module es8 (link usb when the name holds "es-8", case-insensitive: F7; else adat) on the v2 channels; module
    es5 on es8's pair 4 when es5Enabled; es8.out<n> trims for every output whose trim is not the identity; each input
    trim gains its inputPort ("es8.in<n>"). Every other key is kept; v2's device keys are dropped."""
    name = cfg.get("deviceName")
    name = name if isinstance(name, str) and name else "Clarett"
    es5 = cfg.get("es5Enabled")
    es5 = es5 if isinstance(es5, bool) else True
    out = {k: copy.deepcopy(v) for k, v in cfg.items() if k not in V2_DEVICE_KEYS and k not in STUDIO_KEYS and k != "outputTrims"}
    out["version"] = max(_version(cfg), 4)   # phase H: the engine writes version 4 (the wiring recorded)
    out["devices"] = [{"id": "dev1", "uid": "", "name": name}]
    out["nextDeviceId"] = 2
    out["liveDevice"] = {"uid": "", "name": name, "channel": 1}
    out["modules"] = [{"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1",
                       "link": "usb" if "es-8" in name.lower() else "adat",
                       "outs": _channels(cfg, "es8OutDeviceChannels", V2_OUTS, 1),
                       "ins": _channels(cfg, "es8InDeviceChannels", V2_INS, 0)}]
    if es5:
        out["modules"].append({"id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4})
    scale, offset = _trims(cfg, "es8OutScale", 1.0, SCALE_BOUNDS), _trims(cfg, "es8OutOffset", 0.0, OFFSET_BOUNDS)
    out["outputTrims"] = {"es8.out%d" % (i + 1): {"scale": scale[i], "offset": offset[i]}
                          for i in range(8) if scale[i] != 1.0 or offset[i] != 0.0}
    out["inputTrims"] = read_input_trims(cfg)
    for key, val in (("trimMs", 0.0), ("inputsAllowed", True), ("deviceTrimMs", {})):
        out.setdefault(key, val)
    return out


def v3_config(cfg):
    """`cfg` as the v3 config the engine reads it as: an explicit studio (version 3 or later with "modules") as it is,
    less any v2 device key; anything else migrated (migrate_v2). A version above the reader's cap (1000) counts as 3 or
    later (versionAboveCap). "modules" under a version below 3 is refused by the engine (the studio is never migrated
    over it): ValueError here."""
    cfg = cfg or {}
    if "modules" not in cfg:
        return migrate_v2(cfg)
    if _version(cfg) < 3 and not _above_cap(cfg):
        raise ValueError("config: \"modules\" needs \"version\" 3 or later (the engine refuses this studio)")
    return {k: copy.deepcopy(v) for k, v in cfg.items() if k not in V2_DEVICE_KEYS}


def output_trim(cfg, port, scale, offset):
    """Module-aware override (in place of es8OutScale[i] / es8OutOffset[i]): the trim of output `port` ("es8.out1") in a
    case config, merged by name over the studio's trims. Returns cfg."""
    cfg.setdefault("outputTrims", {})[port] = {"scale": float(scale), "offset": float(offset)}
    return cfg


def remove_module(cfg, module_id):
    """Module-aware override (in place of es5Enabled: False): the case's studio without module `module_id`, the modules
    it hosts or whose ADAT port it is (transitively), and their output trims. Returns cfg (a case config)."""
    ids = cfg.setdefault("removeModules", [])
    if module_id not in ids:
        ids.append(module_id)
    return cfg


def add_generic(cfg, device, outs, volts, ins=(), in_volts=None, in_dc=False, label=None, device_name=None):
    """Decision 56: a generic interface module on studio device `device` (outputs `outs` at `volts` V full scale; inputs
    `ins` at `in_volts`, DC-coupled when `in_dc`), added to the studio of a case config (its "studio") or of a config
    (its "modules"). The device is added ({uid: "", name: device_name}) when the studio has none of that id. Its id
    and label follow the engine's freeModuleId (generic, generic-2, ... generic-9; "Interface", "Interface 2", ...).
    Returns cfg. The engine validates it (volts 1-20 V for the jacks it has; no default)."""
    studio = cfg.get("studio") if isinstance(cfg.get("studio"), dict) else cfg
    if not isinstance(studio.get("modules"), list):
        raise ValueError("add_generic: no studio to add a module to (give the case config a \"studio\")")
    devices = studio.setdefault("devices", [])
    if not any(d.get("id") == device for d in devices):
        if device_name is None:
            raise ValueError("add_generic: the studio has no device %s (name it with device_name)" % device)
        devices.append({"id": device, "uid": "", "name": device_name})
    used = {m.get("id") for m in studio["modules"]}
    n = 1 if "generic" not in used else next(k for k in range(2, 11) if "generic-%d" % k not in used)
    if n > 9:
        raise ValueError("add_generic: generic-9 is the last generic interface id")
    studio["modules"].append({"id": "generic" if n == 1 else "generic-%d" % n, "type": "generic",
                              "label": label or ("Interface" if n == 1 else "Interface %d" % n), "device": device,
                              "outs": list(outs), "ins": list(ins), "outVolts": volts, "inVolts": in_volts, "inDc": bool(in_dc)})
    return cfg


def _without_modules(cfg, removed):
    """cfg's modules less `removed` and, transitively, the modules hosted on a removed one or using its ADAT port (Phase
    H, config v4: "host", "adatPort"); the removed modules' output trims go with them."""
    gone = set(removed)
    while True:
        more = {m.get("id") for m in cfg.get("modules") or []
                if m.get("host") in gone or m.get("adatPort") in gone} - gone
        if not more:
            break
        gone |= more
    cfg["modules"] = [m for m in cfg.get("modules") or [] if m.get("id") not in gone]
    if isinstance(cfg.get("outputTrims"), dict):
        cfg["outputTrims"] = {n: t for n, t in cfg["outputTrims"].items() if n.split(".")[0] not in gone}


def effective_config(owner, case_config):
    """M7 Task 22: the v3 config a case runs on: `owner` as v3 (v3_config: the rig's studio, migrated when the file is
    v2), the case's studio in place of the rig's when it gives one ("studio": devices, liveDevice, modules,
    nextDeviceId; the per-device trims and buffer sizes of devices it does not have are dropped), its module-aware
    overrides ("removeModules", remove_module; "outputTrims" by name, output_trim), and every other key of the case
    merged over it (a dict one level deep: liveDevice.channel, deviceTrimMs.dev1). Version 3, trimMs forced to 0.
    A case config with v2's per-index keys (es5Enabled, es8OutScale, ...) is refused (ValueError)."""
    cc = dict(case_config or {})
    legacy = sorted(k for k in cc if k in V2_DEVICE_KEYS)
    if legacy:
        raise ValueError("case config: %s are v2's per-index keys: use remove_module / output_trim" % ", ".join(legacy))
    cfg = v3_config(owner)
    studio = cc.pop("studio", None)
    if studio is not None:
        for key in STUDIO_KEYS:
            cfg.pop(key, None)
            if key in studio:
                cfg[key] = copy.deepcopy(studio[key])
        ids = {d.get("id") for d in cfg.get("devices") or []}
        for key in ("deviceTrimMs", "deviceBufferFrames"):
            if isinstance(cfg.get(key), dict):
                cfg[key] = {k: v for k, v in cfg[key].items() if k in ids}
    _without_modules(cfg, cc.pop("removeModules", []))
    for key, val in cc.items():
        if isinstance(val, dict) and isinstance(cfg.get(key), dict):
            cfg[key] = dict(cfg[key], **copy.deepcopy(val))
        else:
            cfg[key] = copy.deepcopy(val)
    cfg["version"] = max(_version(cfg), 3)
    # A non-zero trim moves every deadline (bridge/src/io_core.cpp:325): the host's stamps would not match.
    cfg["trimMs"] = 0.0
    return cfg


def file_config(path, case_config):
    """M7 Task 15a: a config file (topology A: the case's studio) with the case's keys merged over it and trimMs forced
    to 0; Task 22: through effective_config like every other case."""
    with open(path) as f:
        return effective_config(json.load(f), case_config)


def seed_config(case, case_dir, owner=None, repo=None, synthetic=None):
    """Write <case_dir>/config/config.json and the case's tables; return the effective config.

    `synthetic`: {name: text} tables written directly (the table case's fallback).
    M7 Task 15a: a case with "config_file" (a JSON file, relative to the repo) uses that file instead of the owner's
    config, the case's "config" merged over it (a dict value one level deep, e.g. deviceTrimMs), trimMs forced to 0.
    M7 Task 22: either way the file is v3, written by effective_config (file_config goes through it too).
    """
    cdir = os.path.join(case_dir, "config")
    if _under(cdir, OWNER_DIR):
        raise RuntimeError("scratch config dir %s is under the owner's %s" % (cdir, OWNER_DIR))
    os.makedirs(os.path.join(cdir, "calibrations"), exist_ok=True)
    if case.get("config_file"):
        cfg = file_config(os.path.join(repo or REPO, case["config_file"]), case.get("config"))
    else:
        if owner is None:
            owner = read_owner_config()
        cfg = effective_config(owner, case.get("config"))
    with open(os.path.join(cdir, "config.json"), "w") as f:
        json.dump(cfg, f, sort_keys=True)
    for name, src in (case.get("tables") or {}).items():
        path = src if os.path.isabs(src) else os.path.join(repo or "", src)
        shutil.copyfile(path, os.path.join(cdir, "calibrations", table_file_name(name)))
    for name, text in (synthetic or {}).items():
        with open(os.path.join(cdir, "calibrations", table_file_name(name)), "w") as f:
            f.write(text)
    return cfg


def host_env(case_dir):
    env = dict(os.environ)
    env.pop("RACKBRIDGE_NO_DEVICE", None)
    env.pop("RACKBRIDGE_LOCK_DIR", None)
    env["RACKBRIDGE_HIL"] = "1"
    env["RACKBRIDGE_CONFIG_DIR"] = os.path.join(case_dir, "config")
    env["RACKBRIDGE_LOG"] = "1"
    env["TMPDIR"] = os.path.join(case_dir, "tmp")
    os.makedirs(env["TMPDIR"], exist_ok=True)
    return env


class HostExited(Exception):
    pass


class RbHil:
    """One rb_hil --hardware process: JSON events in, stdin commands out."""

    def __init__(self, binary, bundle):
        self.binary = binary
        self.bundle = bundle
        self.proc = None
        self.q = queue.Queue()
        self.events = []
        self.exit_code = None
        self._reader = None
        self._log = None

    def start(self, case_path, env, args=(), case_dir=None):
        case_dir = case_dir or os.path.dirname(case_path)
        self._stderr = open(os.path.join(case_dir, "rb_hil.stderr"), "w")
        self._log = open(os.path.join(case_dir, "events.jsonl"), "w")
        cmd = [self.binary, "--hardware", "--bundle", self.bundle, "--case", case_path] + list(args)
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self._stderr,
                                     env=env, text=True, bufsize=1)
        self._reader = threading.Thread(target=self._read, daemon=True)
        self._reader.start()

    def _read(self):
        for line in self.proc.stdout:
            line = line.strip()
            if not line:
                continue
            self._log.write(line + "\n")
            self._log.flush()
            try:
                ev = json.loads(line)
            except ValueError:
                ev = {"ev": "garbage", "line": line}
            ev["_rx_ns"] = mono_ns()
            self.q.put(ev)
        self.q.put({"ev": "_eof"})

    def next_event(self, timeout):
        """The next event, or None on timeout. Raises HostExited after the last event."""
        try:
            ev = self.q.get(timeout=timeout)
        except queue.Empty:
            return None
        if ev["ev"] == "_eof":
            self.q.put(ev)
            raise HostExited()
        self.events.append(ev)
        return ev

    def wait_event(self, ev, label=None, timeout=20.0):
        """Wait for an event of kind `ev` (and `label`); returns it, or None on timeout. Also stops at error/done."""
        deadline = time.monotonic() + timeout
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return None
            e = self.next_event(left)
            if e is None:
                return None
            if e["ev"] == ev and (label is None or e.get("label") == label):
                return e
            if e["ev"] in ("error", "done") and ev not in ("error", "done"):
                return e

    def _send(self, line):
        try:
            self.proc.stdin.write(line + "\n")
            self.proc.stdin.flush()
        except (BrokenPipeError, OSError, ValueError):
            pass

    def go(self):
        self._send("go")

    def resume(self, label):
        self._send("continue " + label)

    def stop(self):
        self._send("stop")

    def finish(self, timeout=30.0):
        """Close rb_hil's stdin (EOF: a parent-controlled run ends through its normal teardown, which restores the
        devices) and wait for the exit; on timeout SIGTERM (the same teardown), then SIGKILL after 5 s as a last resort,
        which skips the teardown: the device settings may then be left changed (said on stderr). Returns the exit code."""
        try:
            self.proc.stdin.close()
        except (OSError, ValueError, AttributeError):
            pass
        self.killed = False
        try:
            self.exit_code = self.proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.exit_code = self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.exit_code = self.proc.wait()
                self.killed = True
                sys.stderr.write("rb_hil did not end after SIGTERM and was killed: the ES-8's and Live's device settings "
                                 "(rate, buffer) may be left changed; check them in Audio MIDI Setup\n")
        if self._reader:
            self._reader.join(timeout=5)
        # Drain what the reader queued after the last next_event.
        while True:
            try:
                ev = self.q.get_nowait()
            except queue.Empty:
                break
            if ev["ev"] != "_eof":
                self.events.append(ev)
        for f in (self._log, self._stderr):
            try:
                f.close()
            except Exception:
                pass
        return self.exit_code

    def kill(self):
        if self.proc and self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
