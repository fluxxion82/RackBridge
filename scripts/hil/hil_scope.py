"""Scope layer for the hardware test rig (docs/plans/2026-10-28-hil-rig.md, Task 6).

Wraps rigol_mcp.scope (imported inside open(), so the dry run and the unit tests never need it). Every SCPI operation
goes through _op: 100 ms after the previous one, three attempts with a reconnect on a communication fault.
"""

import os
import subprocess
import sys
import time

import hil_measure as hm

RIGOL_SRC = "~/Development/tools/rigol-mcp/src"
RIGOL_ENV = "~/Development/tools/rigol-mcp/.env"
MIN_GAP_S = 0.1
DC_SETTLE_S = 0.3
DC_AVERAGES = 8
DC_TIMEBASE = 0.01
DC_READINGS = 5
DC_READING_GAP_S = 0.15
DC_RETRIES = 2        # re-queries of a later VAVG that came back invalid
DC_FIRST_S = 3.0      # how long the first VAVG may stay invalid after the wait while the restarted average fills
ARM_LIMIT_S = 5.0
POLL_S = 0.1
HOLDOFF_MAX_S = 1e-6

# Settings the rig depends on but never changes per case, so a value left from earlier use would carry over: set
# explicitly once before the first case and read back (baseline()). (report key, SCPI header, value written, value
# expected back after _norm). Bandwidth limit 20 MHz: less noise in the DC averages and VMAX/VMIN clip checks; the
# finest capture (50 us/div, 0.5 us per point) is far coarser than its 17.5 ns rise time.
CHANNEL_BASELINE = [("invert", "INV", "OFF", "0"), ("bwlimit", "BWL", "20M", "20M"), ("coupling", "COUP", "DC", "DC"),
                    ("vernier", "VERN", "OFF", "0"), ("units", "UNIT", "VOLT", "VOLT")]
TRIGGER_BASELINE = [("mode", "MODE", "EDGE", "EDGE"), ("sweep", "SWE", "AUTO", "AUTO"), ("coupling", "COUP", "DC", "DC"),
                    ("holdoff", "HOLD", "1.6e-08", "1.6e-08"), ("noiseReject", "NREJ", "OFF", "0")]


def _norm(key, v):
    v = v.strip().upper()
    if key == "holdoff":
        try:
            return "%g" % float(v)
        except ValueError:
            return v
    if v in ("ON", "1"):
        return "1"
    if v in ("OFF", "0"):
        return "0"
    return {"VOLTAGE": "VOLT", "LFREJECT": "LFR", "HFREJECT": "HFR", "SINGLE": "SING", "NORMAL": "NORM"}.get(v, v)


def expected_baseline(channels):
    out = {"CH%d" % ch: {k: want for k, _, _, want in CHANNEL_BASELINE} for ch in channels}
    out["trigger"] = {k: want for k, _, _, want in TRIGGER_BASELINE}
    return out


def baseline_mismatches(got, channels):
    """What a read-back baseline() differs in, as "CH1 invert 1 (want 0)"; holdoff only has to be at most 1 us."""
    bad = []
    for group, want in expected_baseline(channels).items():
        for key, w in want.items():
            g = (got.get(group) or {}).get(key)
            if key == "holdoff":
                try:
                    ok = float(g) <= HOLDOFF_MAX_S
                except (TypeError, ValueError):
                    ok = False
            else:
                ok = g == w
            if not ok:
                bad.append("%s %s %s (want %s)" % (group, key, g, w if key != "holdoff" else "<= %g" % HOLDOFF_MAX_S))
    return bad


class ScopeBusy(Exception):
    pass


class ScopeMissing(Exception):
    pass


def _load_env(path=RIGOL_ENV):
    """RIGOL_USB / RIGOL_USB_SERIAL from the rigol-mcp .env, when not already set (never copied anywhere)."""
    vals = {}
    try:
        from dotenv import dotenv_values
        vals = dotenv_values(path)
    except ImportError:
        try:
            with open(path) as f:
                for line in f:
                    line = line.strip()
                    if line and not line.startswith("#") and "=" in line:
                        k, v = line.split("=", 1)
                        vals[k.strip()] = v.strip().strip('"').strip("'")
        except OSError:
            pass
    for k in ("RIGOL_USB", "RIGOL_USB_SERIAL"):
        if k not in os.environ and vals.get(k):
            os.environ[k] = vals[k]


def _rigol_pids():
    r = subprocess.run(["pgrep", "-f", "rigol-mcp"], capture_output=True, text=True)
    return [p for p in r.stdout.split() if p and int(p) != os.getpid()]


class Scope:
    def __init__(self, sc=None, sleep=time.sleep, clock=time.monotonic):
        self.sc = sc
        self.dev = None
        self.sleep = sleep
        self.clock = clock
        self._last_op = 0.0
        self._last_change = 0.0
        self._chan = {}         # ch -> (scale, offset) as read back
        self._asked = {}        # ch -> (scale, offset) as requested
        self._mode = None       # "dc" | "capture"
        self._retryable = (OSError, UnicodeDecodeError)
        self.idn_str = None
        self.warnings = []

    # ---- connection ----

    def open(self):
        _load_env()
        if self.sc is None:
            try:
                import rigol_mcp.scope as sc
            except ImportError:
                sys.path.insert(0, RIGOL_SRC)
                import rigol_mcp.scope as sc
            self.sc = sc
        try:
            import pyvisa
            self._retryable = (pyvisa.errors.VisaIOError, OSError, UnicodeDecodeError)
        except ImportError:
            pass
        try:
            self.dev = self.sc.get_scope()
            self.idn_str = self.sc.idn(self.dev)
        except Exception as e:
            pids = _rigol_pids()
            if pids:
                raise ScopeBusy("the rigol MCP server (pid %s) may hold the scope's USB interface: run this from a Claude "
                                "session that has not used the rigol tools, or end that server (%s: %s)"
                                % (", ".join(pids), type(e).__name__, e))
            raise ScopeMissing("%s: %s" % (type(e).__name__, e))
        if "DS1202Z-E" not in self.idn_str:
            if "DS1" in self.idn_str:
                self.warnings.append("scope is %s, not a DS1202Z-E: tolerances assume the DS1000Z-E" % self.idn_str)
            else:
                raise ScopeMissing("not a DS1000Z scope: %s" % self.idn_str)
        self._op(lambda d: d.write(":TIM:MODE MAIN"))
        return self

    def _op(self, fn):
        wait = MIN_GAP_S - (self.clock() - self._last_op)
        if wait > 0:
            self.sleep(wait)
        try:
            for attempt in range(1, 4):
                try:
                    if self.dev is None:
                        self.dev = self.sc.get_scope()
                    return fn(self.dev)
                except self._retryable:
                    self.sc.invalidate_scope()
                    self.dev = None
                    if attempt == 3:
                        raise
                    self.sleep(0.2)
        finally:
            self._last_op = self.clock()

    def _changed(self):
        self._last_change = self.clock()

    def idn(self):
        return self.idn_str

    def close(self):
        try:
            self._op(lambda d: d.write(":RUN"))
        except Exception:
            pass
        try:
            self.sc.invalidate_scope()
        except Exception:
            pass
        self.dev = None

    # ---- channels ----

    def probe(self, ch):
        return float(self._op(lambda d: d.query(":CHAN%d:PROB?" % ch)).strip())

    def channel(self, ch, scale, offset):
        """Display on, DC coupling, the given scale and offset (probe untouched). Returns the read-back values."""
        if self._asked.get(ch) == (scale, offset) and ch in self._chan:
            return self._chan[ch]

        def go(d):
            self.sc.set_channel(d, "CHAN%d" % ch, display=True, scale=scale, offset=offset, coupling="DC")
            return float(d.query(":CHAN%d:SCAL?" % ch)), float(d.query(":CHAN%d:OFFS?" % ch))
        got = self._op(go)
        self._asked[ch] = (scale, offset)
        self._chan[ch] = got
        self._changed()
        return got

    def baseline(self, channels):
        """Writes CHANNEL_BASELINE for each channel and TRIGGER_BASELINE, then reads them back (normalised)."""
        def go(d):
            for ch in channels:
                for _, hdr, val, _ in CHANNEL_BASELINE:
                    d.write(":CHAN%d:%s %s" % (ch, hdr, val))
            for _, hdr, val, _ in TRIGGER_BASELINE:
                d.write(":TRIG:%s %s" % (hdr, val))
            err = self.sc.check_scpi_error(d)
            if err:
                raise RuntimeError("SCPI error in baseline: %s" % err)
            out = {"CH%d" % ch: {k: _norm(k, d.query(":CHAN%d:%s?" % (ch, hdr))) for k, hdr, _, _ in CHANNEL_BASELINE}
                   for ch in channels}
            out["trigger"] = {k: _norm(k, d.query(":TRIG:%s?" % hdr)) for k, hdr, _, _ in TRIGGER_BASELINE}
            return out
        got = self._op(go)
        self._mode = None
        self._changed()
        return got

    def hide(self, ch):
        self._op(lambda d: d.write(":CHAN%d:DISP OFF" % ch))
        self._asked.pop(ch, None)
        self._chan.pop(ch, None)
        self._changed()

    # ---- DC readings ----

    def dc_mode(self):
        if self._mode == "dc":
            return

        def go(d):
            d.write(":ACQ:TYPE AVER")
            d.write(":ACQ:AVER %d" % DC_AVERAGES)
            self.sc.set_timebase(d, DC_TIMEBASE, 0.0)
            d.write(":TRIG:SWE AUTO")
            d.write(":RUN")
            err = self.sc.check_scpi_error(d)
            if err:
                raise RuntimeError("SCPI error in dc_mode: %s" % err)
        self._op(go)
        self._mode = "dc"
        self._changed()

    def settle_time(self, settle_s=0.0):
        """300 ms plus the slew plus nine acquisitions, so the average holds only fresh data."""
        return DC_SETTLE_S + settle_s + 9 * hm.DIVS_H * DC_TIMEBASE

    def measure(self, ch, item):
        # The query alone, without rigol_mcp's ":MEAS:ITEM <item>,<ch>" register write: after that write every later
        # :SYST:ERR? on the DS1202Z-E (00.06.03.SP1) hangs for the whole USB timeout until the session reconnects,
        # which cost about 10 s per channel change and per arm.
        v = float(self._op(lambda d: d.query(":MEAS:ITEM? %s,CHAN%d" % (item, ch))).strip())
        return None if abs(v) >= 9e37 else v

    def restart_average(self):
        """The DS1000Z-E average is a running one (each acquisition weighs 1/N once N are in), so a level that changed
        under unchanged settings still shows about 0.875^9 = 30 % of the old level after nine acquisitions. Switching
        the acquisition type off and back restarts it."""
        def go(d):
            d.write(":ACQ:TYPE NORM")
            d.write(":ACQ:TYPE AVER")
        self._op(go)
        self._changed()

    def dc(self, ch, settle_s=0.0):
        """Median of five VAVG readings 150 ms apart, after the average is restarted and the fresh-average wait (the
        stimulus changed before the mark that asks for the reading)."""
        self.restart_average()
        start = max(self._last_change, self.clock())
        wait = start + self.settle_time(settle_s) - self.clock()
        if wait > 0:
            self.sleep(wait)
        # A restarted average can take longer than the wait to become valid (seen after a 200 ms/div capture: one or
        # two leading 9.9E37 readings, then steady values), so the first reading is polled for; a reading still invalid
        # after DC_FIRST_S counts as clipped below, as before.
        first = self.measure(ch, "VAVG")
        limit = self.clock() + DC_FIRST_S
        while first is None and self.clock() < limit:
            self.sleep(DC_READING_GAP_S)
            first = self.measure(ch, "VAVG")
        vals = [first]
        for i in range(1, DC_READINGS):
            self.sleep(DC_READING_GAP_S)
            v = self.measure(ch, "VAVG")
            # A lone 9.9E37 inside a steady, unclipped sequence (table n78: 8.6 mV, 8.6 mV, invalid, 9.3 mV, 9.9 mV) is
            # a dropout of the scope's measurement; a clipped trace stays invalid through the retries.
            for _ in range(DC_RETRIES):
                if v is not None:
                    break
                self.sleep(DC_READING_GAP_S)
                v = self.measure(ch, "VAVG")
            vals.append(v)
        vmax = self.measure(ch, "VMAX")
        vmin = self.measure(ch, "VMIN")
        s, o = self._chan.get(ch, (None, None))
        asked = self._asked.get(ch, (s, o))
        good = sorted(v for v in vals if v is not None)
        r = {"value": good[len(good) // 2] if good else None, "vmax": vmax, "vmin": vmin,
             "spread": (good[-1] - good[0]) if good else None, "readings": vals, "invalid": None,
             "scale": s, "offset": o}
        if s is None:
            r["invalid"] = "channel not set"
        elif abs(s - asked[0]) > 1e-6 * max(1.0, abs(asked[0])):
            r["invalid"] = "scale not accepted (asked %g, scope %g)" % (asked[0], s)
        elif abs(o - asked[1]) > max(0.02 * s, 1e-3):
            r["invalid"] = "offset clamped (asked %g, scope %g)" % (asked[1], o)
        elif len(good) < DC_READINGS:
            r["invalid"] = "clipped (no VAVG)" if good == [] else "clipped (some VAVG invalid)"
        elif hm.clipped(vmax, vmin, s, o):
            hi = vmax is None or vmax + o >= hm.WINDOW_DIVS * s
            r["invalid"] = "clipped %s" % ("high" if hi else "low")
        return r

    # ---- captures ----

    def _status(self):
        return self._op(lambda d: d.query(":TRIG:STAT?")).strip().upper()

    def arm(self, timebase, position, source, slope, level, free_running=False, points=hm.POINTS):
        """Single-shot capture armed and waiting. Returns {"state": "armed"|"captured"|"invalid", "why"}."""
        self._mode = "capture"
        for attempt in range(2):
            def go(d):
                d.write(":ACQ:TYPE NORM")
                if points != hm.POINTS:
                    d.write(":RUN")  # Apply memory depth to a live acquisition before starting the single sweep.
                self.sc.set_timebase(d, timebase, position)
                if points != hm.POINTS:
                    d.write(":ACQ:MDEP %d" % points)
                    if int(float(d.query(":ACQ:MDEP?"))) != points:
                        raise RuntimeError("ES-5 memory depth not accepted; need %d points with CH2 hidden" % points)
                self.sc.set_trigger(d, source=source, slope=slope, level=level)
                d.write(":TRIG:SWE SING")
                d.write(":SING")
                return float(d.query(":TIM:OFFS?")), float(d.query(":TIM:SCAL?"))
            offs, scal = self._op(go)
            self._changed()
            if abs(scal - timebase) > 1e-6 * timebase:
                return {"state": "invalid", "why": "timebase not accepted (asked %g, scope %g)" % (timebase, scal)}
            if abs(offs - position) > max(1e-9, 0.01 * timebase):
                return {"state": "invalid", "why": "timebase position clamped (asked %g, scope %g)" % (position, offs)}
            pre = max(0.0, hm.DIVS_H / 2.0 * timebase - position)
            t0 = self.clock()
            stops = tds = 0
            while True:
                st = self._status()
                el = self.clock() - t0
                if st == "WAIT" or (st == "RUN" and el >= pre + 0.2) or (st == "TD" and free_running):
                    return {"state": "armed", "why": None}
                # The stimulus is released only after arm() returns, so TD (triggered) here is a trigger before the
                # stimulus, unless free running (a running clock triggers at once). A single TD may be the previous
                # acquisition's status, so it must be read twice.
                tds = tds + 1 if st == "TD" else 0
                if tds >= 2:
                    self._op(lambda d: d.write(":STOP"))
                    break   # triggered before the stimulus: re-arm once
                # A capture needs at least a screen's time (pre-trigger fill, then post-trigger): a STOP sooner, or a
                # single STOP reading, may be the previous acquisition's status, so it must be read twice, late enough.
                stops = stops + 1 if st == "STOP" else 0
                if stops >= 2 and el >= 0.9 * hm.DIVS_H * timebase:
                    if free_running:
                        return {"state": "captured", "why": None}
                    break   # triggered before the stimulus: re-arm once
                if el > ARM_LIMIT_S + pre:
                    return {"state": "invalid", "why": "did not arm (trigger status %s)" % st}
                self.sleep(POLL_S)
        return {"state": "invalid", "why": "triggered before the stimulus (twice)"}

    def force_trigger(self):
        """Capture silent ES-5 map slots too. DS1000Z-E programming guide, :TFORce, single sweep."""
        self._op(lambda d: d.write(":TFOR"))

    def wait_stop(self, timeout):
        t0 = self.clock()
        while True:
            if self._status() == "STOP":
                return True
            if self.clock() - t0 > timeout:
                return False
            self.sleep(POLL_S)

    def waveform(self, ch, timebase=None, points=hm.POINTS):
        """Screen samples by default, or the ES-5 RAW record. Reject records that do not cover the whole window."""
        def go(d):
            d.write(":WAV:SOUR CHAN%d" % ch)
            if points != hm.POINTS:
                # ASCII is already in volts. Use rigol_mcp's backend-aware block reader, which avoids USBTMC
                # message framing hangs. 12000 points fit the DS1000Z-E's 15625-point ASCII transfer limit.
                d.write(":WAV:MODE RAW")
                d.write(":WAV:FORM ASC")
                d.write(":WAV:STAR 1")
                d.write(":WAV:STOP %d" % points)
                pre = [float(x) for x in d.query(":WAV:PRE?").strip().split(",")]
                volts = [float(x) for x in self.sc.get_driver(d).read_waveform_data(d).split(",")]
                times = [pre[5] + (i - pre[6]) * pre[4] for i in range(len(volts))]
                return {"times_s": times, "voltages_v": volts, "mode": "RAW", "preamble": pre}
            d.write(":WAV:MODE NORM")
            d.write(":WAV:FORM ASC")
            self.sc.send_raw(d, ":WAV:STAR 1")
            self.sc.send_raw(d, ":WAV:STOP %d" % hm.POINTS)
            return self.sc.get_waveform(d, "CHAN%d" % ch)
        wf = self._op(go)
        wf["invalid"] = None
        n = len(wf.get("voltages_v") or [])
        if n < points:
            wf["invalid"] = "waveform did not cover the screen (%d points)" % n
        elif timebase is not None:
            dt = hm.dt_of(timebase, points)
            span = wf["times_s"][-1] - wf["times_s"][0]
            if abs(span - (hm.DIVS_H * timebase - dt)) > dt * 1.01:
                wf["invalid"] = "waveform did not cover the screen (span %g s at %g s/div)" % (span, timebase)
        return wf
