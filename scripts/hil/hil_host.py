"""rb_hil driver and the scratch config (docs/plans/2026-10-28-hil-rig.md, Task 5 Step 3). Python 3.9, stdlib only."""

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


def effective_config(owner, case_config):
    """The owner's config with the case's merged over it and trimMs forced to 0."""
    cfg = dict(owner)
    for key, val in (case_config or {}).items():
        if key in ("es8OutScale", "es8OutOffset"):
            continue
        cfg[key] = val
    if any(k in (case_config or {}) for k in ("es8OutScale", "es8OutOffset")):
        cfg["version"] = 2
        for key, ident in (("es8OutScale", 1.0), ("es8OutOffset", 0.0)):
            base = owner.get(key)
            arr = [float(base[i]) if isinstance(base, list) and len(base) > i else ident for i in range(8)]
            over = case_config.get(key)
            if isinstance(over, dict):
                for i, v in over.items():
                    arr[int(i)] = float(v)
            elif isinstance(over, list):
                for i, v in enumerate(over[:8]):
                    arr[i] = float(v)
            cfg[key] = arr
    # A non-zero trim moves every deadline (bridge/src/io_core.cpp:325): the host's stamps would not match.
    cfg["trimMs"] = 0.0
    return cfg


def file_config(path, case_config):
    """M7 Task 15a: a config file (topology A) with the case's keys merged over it and trimMs forced to 0."""
    with open(path) as f:
        cfg = json.load(f)
    for key, val in (case_config or {}).items():
        if isinstance(val, dict) and isinstance(cfg.get(key), dict):
            cfg[key] = dict(cfg[key], **val)
        else:
            cfg[key] = val
    cfg["trimMs"] = 0.0
    return cfg


def seed_config(case, case_dir, owner=None, repo=None, synthetic=None):
    """Write <case_dir>/config/config.json and the case's tables; return the effective config.

    `synthetic`: {name: text} tables written directly (the table case's fallback).
    M7 Task 15a: a case with "config_file" (a JSON file, relative to the repo) uses that file instead of the owner's
    config, the case's "config" merged over it (a dict value one level deep, e.g. deviceTrimMs), trimMs forced to 0.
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
