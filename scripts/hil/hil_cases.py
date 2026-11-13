"""Case registry for the hardware test rig (docs/plans/2026-10-28-hil-rig.md, Tasks 5 and 7-11).

A case is a dict with the keys rb_hil reads (name, envelope, params, transport, timeline, duration_ms) plus the
orchestrator's (group, needs, fatal, config, tables, scope, checks). Pure Python 3.9, no third-party imports.
"""

import copy
import os
import re

import hil_host
import hil_measure as hm

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


# ---- Envelope builders ----

def _slot(s):
    if isinstance(s, dict):
        return dict(s)
    pitch, gate = s[0], s[1]
    table = s[2] if len(s) > 2 else ""
    return {"pitchPort": pitch, "gatePort": gate, "table": table}


def voice_env(slots, voices=1, mode="mono", legato=False, velocity=None, velocity_range="5v", mod=None,
              mod_source="modwheel"):
    return {"version": 2, "role": "voice",
            "voice": {"voices": voices, "mode": mode, "legato": legato, "slots": [_slot(s) for s in slots],
                      "velocityPort": velocity, "velocityRange": velocity_range, "modPort": mod,
                      "modSource": mod_source}}


def cv_env(slots):
    """slots: {1-based slot: (port, range, slew_ms)}; the slots before the highest given have no port."""
    top = max(slots) if slots else 0
    out = []
    for i in range(1, top + 1):
        if i in slots:
            port, rng, slew = slots[i]
            out.append({"port": port, "range": rng, "slewMs": slew})
        else:
            out.append({"port": None, "range": "0to5", "slewMs": 0})
    return {"version": 2, "role": "cv", "cv": {"slots": out}}


def clock_env(clock=None, run=None, reset=None):
    return {"version": 2, "role": "clock", "clock": {"clockPort": clock, "runPort": run, "resetPort": reset}}


class Timeline:
    """Timeline entries in timeline time (ms). Entries at one time keep insertion order."""

    def __init__(self):
        self._e = []

    def _add(self, t, entry):
        entry = dict(entry)
        entry["t_ms"] = t
        self._e.append(entry)
        return self

    def note(self, t, n, v=100, length_ms=None):
        self._add(t, {"midi": [0x90, n, v]})
        if length_ms is not None:
            self.off(t + length_ms, n)
        return self

    def off(self, t, n):
        return self._add(t, {"midi": [0x80, n, 0]})

    def cc(self, t, c, v):
        return self._add(t, {"midi": [0xB0, c, v]})

    def bend(self, t, b14):
        return self._add(t, {"midi": [0xE0, b14 & 0x7F, (b14 >> 7) & 0x7F]})

    def at(self, t, p):
        return self._add(t, {"midi": [0xD0, p]})

    def param(self, t, pid, plain):
        return self._add(t, {"param": {"id": pid, "value": plain}})

    def transport(self, t, playing, tempo=120, ppq=0):
        return self._add(t, {"transport": {"playing": playing, "tempo": tempo, "ppq": ppq}})

    def state(self, t, payload):
        return self._add(t, {"state": payload})

    def mark(self, t, label, wait=True):
        return self._add(t, {"mark": label, "wait": wait})

    def entries(self):
        return [e for _, e in sorted(enumerate(self._e), key=lambda p: (p[1]["t_ms"], p[0]))]

    def end(self):
        return max((e["t_ms"] for e in self._e), default=0)


# ---- Check builders ----

def _r(x):
    return round(x, 6) + 0.0


def dc(cid, at, expect, mode="centred", scale=None, offset=None, ch=1, **kw):
    if abs(expect) > hm.ES8_SWING_V:
        mode, scale = "fixed", 1.0
        offset = -hm.ES8_SWING_CENTRE_V if expect > 0 else hm.ES8_SWING_CENTRE_V
    elif mode == "centred":
        scale, offset = (0.5 if abs(expect) >= 2 else 1.0), _r(-expect)
    c = {"kind": "dc", "id": cid, "ch": ch, "at": at, "expect": _r(expect), "mode": mode, "scale": scale,
         "offset": _r(offset)}
    c.update(kw)
    return c


def dc_rel(cid, a, b, expect_a, expect_delta, scale, offset=None, ch=1, clip=None):
    if offset is None:
        offset = -(expect_a + expect_delta / 2.0)
    c = {"kind": "dc_rel", "id": cid, "ch": ch, "a": a, "b": b, "expect_a": _r(expect_a),
         "expect_delta": _r(expect_delta), "scale": scale, "offset": _r(offset)}
    if clip:
        c["clip"] = clip
    return c


def fit_check(cid, points, scale, offset, ch=1, slope=1.0):
    return {"kind": "fit", "id": cid, "ch": ch, "points": [[l, _r(x), _r(e)] for l, x, e in points], "slope": slope,
            "scale": scale, "offset": _r(offset)}


def pos_at_div(tb, div):
    """Timebase offset that puts the trigger `div` divisions from the left edge of the screen."""
    return _r((hm.DIVS_H / 2.0 - div) * tb)


def capture(cid, arm, read, timebase, trigger, scale, offset, evals, position=0.0, ch=1, channels=None,
            free_running=False):
    src, slope, level = trigger
    return {"kind": "capture", "id": cid, "ch": ch, "arm": arm, "read": read, "free_running": free_running,
            "timebase": timebase, "position": _r(position),
            "trigger": {"source": src, "slope": slope, "level": level}, "scale": scale, "offset": _r(offset),
            "channels": channels or [ch], "eval": evals}


def diff(cid, a_check, b_check, ch=1, ch_b=2):
    return {"kind": "diff", "id": cid, "ch": ch, "ch_b": ch_b, "a_check": a_check, "b_check": b_check}


# ---- Config helpers ----

def _trim_of(cfg, port):
    """(scale, offset) of output `port` in a v3 config as the engine reads it (absent: the identity; bounded)."""
    trims = cfg.get("outputTrims")
    return hil_host.out_trim_values(trims.get(port) if isinstance(trims, dict) else None)


def out1_trim(cfg, case_config=None):
    """(scale, offset) of ES-8 out 1 after the case's config is merged over cfg (M7 Task 22: by name, through the
    effective config, whatever cfg's version)."""
    return _trim_of(hil_host.effective_config(cfg, case_config), "es8.out1")


def _case(name, group, envelope, timeline, checks, params=None, duration_ms=None, needs=None, fatal=False,
          config=None, tables=None, scope=None, transport=None, ch2=False, notes=None):
    entries = timeline.entries()
    dur = duration_ms if duration_ms is not None else timeline.end() + 200
    c = {"name": name, "group": group, "needs": needs or ["ch1"], "fatal": fatal, "config": config or {},
         "tables": tables or {}, "scope": scope or {"ch1": {"scale": 1.0, "offset": 0.0}},
         "envelope": envelope, "params": {str(k): v for k, v in (params or {}).items()},
         "transport": transport or {"playing": False, "tempo": 120, "ppq": 0},
         "timeline": entries, "duration_ms": dur, "checks": list(checks) + [{"kind": "summary", "id": "summary", "ch": 1}]}
    if notes:
        c["notes"] = notes
    return c


# ---- Cases ----

def probe_case(ch2, cfg):
    """Task 7: probe factor and DC sanity on a CV slot, pm10."""
    sc, so = out1_trim(cfg)
    slots = {1: ("es8.out1", "pm10", 0)}
    params = {5: 50}
    if ch2:
        slots[2] = ("es8.out2", "pm10", 0)
        params[6] = 50
    tl = Timeline()
    tl.mark(500, "zero")
    tl.param(600, 5, 75)
    if ch2:
        tl.param(600, 6, 75)
    tl.mark(1100, "plus5")
    tl.param(1200, 5, 25)
    if ch2:
        tl.param(1200, 6, 25)
    tl.mark(1700, "minus5")
    tl.param(1800, 5, 50)
    if ch2:
        tl.param(1800, 6, 50)
    checks = []
    for ch in ([1, 2] if ch2 else [1]):
        sfx = "" if ch == 1 else "-ch2"
        s_, o_ = (sc, so) if ch == 1 else out_trim_n(cfg, ch)
        checks += [
            dc("zero" + sfx, "zero", hm.out_volts(hm.cv_fraction(0.5, "pm10"), s_, o_), mode="fixed", scale=1.0,
               offset=0.0, ch=ch),
            dc("plus5-wide" + sfx, "plus5", hm.out_volts(hm.cv_fraction(0.75, "pm10"), s_, o_), mode="fixed",
               scale=5.0, offset=0.0, ch=ch, probe_guard=True),
            dc("plus5" + sfx, "plus5", hm.out_volts(hm.cv_fraction(0.75, "pm10"), s_, o_), ch=ch),
            dc("minus5" + sfx, "minus5", hm.out_volts(hm.cv_fraction(0.25, "pm10"), s_, o_), ch=ch),
        ]
    # Probe checks precede transfer verification. Preserve their wide 1 V/div setup readings.
    for check in checks:
        if check["mode"] == "centred":
            check["scale"] = 1.0
    scope = {"ch1": {"scale": 1.0, "offset": 0.0}}
    if ch2:
        scope["ch2"] = {"scale": 1.0, "offset": 0.0}
    return _case("probe", "sanity", cv_env(slots), tl, checks, params=params, duration_ms=2300,
                 fatal=True, scope=scope)


def consistency_level(scale):
    """A resolved CV reference with a supported offset at the selected V/div."""
    return min(1.5, 10 * scale) if scale < 0.5 else (2.5 if scale == 0.5 else 5.0)


def transfer_case(ch2, settings=None):
    """Known CV references plus one consistency reading per required V/div on each channel."""
    channels = [1, 2] if ch2 else [1]
    settings = settings if settings is not None else {ch: {0.02, 0.05, 0.2, 0.5, 1.0, 2.0} for ch in channels}
    slots = {ch: ("es8.out%d" % ch, "pm10", 0) for ch in channels}
    tl, checks = Timeline(), []
    points = [("minus5", -5, 0.5, channels, "transfer_reference"),
              ("zero", 0, 0.05, channels, "transfer_reference"),
              ("plus5", 5, 0.5, channels, "transfer_reference")]
    for scale in sorted({s for ss in settings.values() for s in ss}):
        points.append(("verify-%g" % scale, consistency_level(scale), scale,
                       [ch for ch in channels if scale in settings.get(ch, set())], "consistency_reference"))
    for i, (label, volts, scale, used_channels, flag) in enumerate(points):
        t = 500 + 600 * i
        for ch in used_channels:
            tl.param(t - 400, 4 + ch, 50 + 5 * volts)
            checks.append(dc("%s-ch%d" % (label, ch), label, volts, mode="fixed", scale=scale,
                             offset=-volts, ch=ch, **{flag: True}))
        tl.mark(t, label)
    config = identity_trims(channels)
    case = _case("transfer", "sanity", cv_env(slots), tl, checks, params={4 + ch: 25 for ch in channels},
                 config=config, fatal=True)
    counts = {str(ch): len(settings.get(ch, [])) for ch in channels}
    case["reference_plan"] = {"scales": {str(ch): sorted(settings.get(ch, [])) for ch in channels},
                              "consistencyReadings": sum(counts.values()),
                              "estimatedConsistencySeconds": 3 * sum(counts.values())}
    return case


def prepare_transfers(cases, ch2):
    """Plan one independent reference for every selected DC/fit V/div, including the setup settings."""
    settings = {ch: set() for ch in ([1, 2] if ch2 else [1])}
    for case in cases:
        if "ch2" in case["needs"] and not ch2:
            continue
        for check in case["checks"]:
            if check["kind"] in ("dc", "dc_rel", "fit") and not check.get("consistency_reference"):
                settings[check["ch"]].add(check["scale"])
    out = []
    for case in cases:
        if case["name"] == "transfer":
            planned = transfer_case(ch2, settings)
            for key in ("envelope", "config", "survey_output", "check_trim"):
                if key in case:
                    planned[key] = case[key]
            out.append(planned)
        else:
            out.append(case)
    return out


def swing_case(ch2=False):
    channels = [1, 2] if ch2 else [1]
    tl, checks = Timeline(), []
    for t, label, percent, volts in ((500, "positive", 100, 10), (1100, "negative", 0, -10)):
        for ch in channels:
            tl.param(t - 400, 4 + ch, percent)
            checks.append(dc(label + "-ch%d" % ch, label, volts, ch=ch))
        tl.mark(t, label)
    config = identity_trims(channels)
    return _case("swing", "sanity", cv_env({ch: ("es8.out%d" % ch, "pm10", 0) for ch in channels}),
                 tl, checks, params={4 + ch: 50 for ch in channels}, config=config)


def survey_cases(output, check_trim=False):
    """One probe on one selected physical output. No voice, table, gate or timing cases."""
    if output not in range(1, 9):
        raise ValueError("survey output must be 1-8")
    tl = Timeline().mark(500, "plus5")
    probe = _case("probe", "sanity", cv_env({1: ("es8.out1", "pm10", 0)}), tl,
                  [dc("plus5-wide", "plus5", 5, mode="fixed", scale=5, offset=0, probe_guard=True)],
                  params={5: 75}, fatal=True)
    if check_trim:
        tl, checks = Timeline(), []
        for t, label, percent, nominal in ((500, "trim-minus5", 0, -5), (1100, "trim-zero", 50, 0), (1700, "trim-plus5", 100, 5)):
            tl.param(t - 400, 5, percent).mark(t, label)
            checks.append(dc(label, label, nominal, mode="fixed", scale=0.05 if nominal == 0 else 0.5,
                             offset=-nominal, absolute_nominal=True))
        final = _case("check-trim", "sanity", cv_env({1: ("es8.out1", "pm5", 0)}), tl, checks,
                      params={5: 50}, fatal=True)
    else:
        final = swing_case()
    cases = [probe, transfer_case(False), final]
    for c in cases:
        c["envelope"]["cv"]["slots"][0]["port"] = "es8.out%d" % output
        c["config"] = {} if check_trim else identity_trims([output])
        c["check_trim"] = check_trim
        # Out 7 carries ES-5 data when the ES-5 is on es8's pair 4. Release it in scratch only for this single-output
        # survey: the ES-5 module removed from the case's studio (M7 Task 22, in place of es5Enabled false).
        if output == 7:
            hil_host.remove_module(c["config"], "es5")
        c["survey_output"] = output
        c["fatal"] = c["name"] != "check-trim"
    return prepare_transfers(cases, False)


def out_trim_n(cfg, ch):
    """(scale, offset) of ES-8 out `ch` in cfg (M7 Task 22: by name, es8.out<ch>, a v2 cfg read as the engine migrates it)."""
    return _trim_of(hil_host.v3_config(cfg), "es8.out%d" % ch)


def identity_trims(channels):
    """The case config that bypasses the owner's trims of ES-8 outs `channels` (output_trim by name, identity)."""
    config = {}
    for ch in channels:
        hil_host.output_trim(config, "es8.out%d" % ch, 1.0, 0.0)
    return config


# ---- Task 8: pitch (Voice, Mono, Voices 1, pitch1 es8.out1, gate1 es5.gate1, Linear) ----

PITCH_PARAMS = {2: 0, 3: 0, 4: 2}


def _pitch_env():
    return voice_env([("es8.out1", "es5.gate1", "")])


def _pv(cfg, note, octave=0, fine=0.0, bend=0.0):
    sc, so = out1_trim(cfg)
    return hm.out_volts(hm.linear_pitch(note, octave, fine, bend), sc, so)


def _held_notes(tl, notes, t=100, label="n%d"):
    """Each note held from its note-on to past its wait mark (300 ms after the note-on), one at a time."""
    for n in notes:
        tl.note(t, n)
        tl.mark(t + 300, label % n)
        tl.off(t + 400, n)
        t += 500
    return t


def pitch_cases(cfg):
    out = []
    # pitch-linear: notes 0..120 at 2 V/div, a fit, per-octave dc_rel pairs, two zoomed absolute anchors.
    notes = list(range(0, 121, 12))
    tl = Timeline()
    _held_notes(tl, notes)
    checks = [dc("abs-n%d" % n, "n%d" % n, _pv(cfg, n), mode="fixed", scale=2.0, offset=0.0) for n in notes]
    checks.append(fit_check("fit", [("n%d" % n, (n - 60) / 12.0, _pv(cfg, n)) for n in notes], 2.0, 0.0))
    for a in notes[:-1]:
        b = a + 12
        va, vb = _pv(cfg, a), _pv(cfg, b)
        s = 0.2 if hm.offset_in_range(0.2, (va + vb) / 2.0) else 0.5
        checks.append(dc_rel("oct-%d-%d" % (a, b), "n%d" % a, "n%d" % b, va, vb - va, s))
    checks.append(dc("anchor-n60", "n60", _pv(cfg, 60), mode="fixed", scale=0.05, offset=0.0))
    checks.append(dc("anchor-n72", "n72", _pv(cfg, 72), mode="fixed", scale=0.05, offset=-1.0))
    out.append(_case("pitch-linear", "pitch", _pitch_env(), tl, checks, params=PITCH_PARAMS))

    # pitch-step: semitone steps at 50 mV/div (half a semitone, 41.7 mV, is the error to catch).
    tl = Timeline()
    _held_notes(tl, [60, 61, 71, 72])
    checks = [dc_rel("step-%d-%d" % (a, a + 1), "n%d" % a, "n%d" % (a + 1), _pv(cfg, a), _pv(cfg, a + 1) - _pv(cfg, a), 0.05)
              for a in (60, 71)]
    out.append(_case("pitch-step", "pitch", _pitch_env(), tl, checks, params=PITCH_PARAMS))

    # octave: note 60 held; the Octave parameter steps through -4..+4.
    octs = [-4, -2, -1, 0, 1, 2, 4]
    tl = Timeline()
    tl.note(100, 60)
    t = 200
    for o in octs:
        tl.param(t, 2, o)
        tl.mark(t + 300, "oct%d" % o)
        t += 400
    tl.off(t, 60)
    checks = [dc("abs-oct%d" % o, "oct%d" % o, _pv(cfg, 60, octave=o), mode="fixed", scale=2.0, offset=0.0) for o in octs]
    for a in (-2, -1, 0, 1):
        va, vb = _pv(cfg, 60, octave=a), _pv(cfg, 60, octave=a + 1)
        checks.append(dc_rel("step-oct%d-oct%d" % (a, a + 1), "oct%d" % a, "oct%d" % (a + 1), va, vb - va, 0.2))
    out.append(_case("octave", "pitch", _pitch_env(), tl, checks, params=PITCH_PARAMS))

    # fine: note 60 held; Fine 0, +50, -100 ct at 20 mV/div.
    tl = Timeline()
    tl.note(100, 60)
    tl.mark(400, "f0")
    tl.param(500, 3, 50)
    tl.mark(800, "f50")
    tl.param(900, 3, -100)
    tl.mark(1200, "fm100")
    tl.off(1300, 60)
    v0 = _pv(cfg, 60)
    checks = [dc_rel("f50", "f0", "f50", v0, _pv(cfg, 60, fine=50) - v0, 0.02),
              # Offset 0 would put -83.3 mV outside the +-76 mV window; at +41.67 mV the endpoints have no margin.
              dc_rel("fm100", "f0", "fm100", v0, _pv(cfg, 60, fine=-100) - v0, 0.02, clip="invalid")]
    out.append(_case("fine", "pitch", _pitch_env(), tl, checks, params=PITCH_PARAMS))

    # bend: note 60 held; bend centre, up, down at range 2; range 12, up.
    tl = Timeline()
    tl.note(100, 60)
    tl.bend(150, 8192)
    tl.mark(400, "b8192")
    tl.bend(500, 16383)
    tl.mark(800, "b16383")
    tl.bend(900, 0)
    tl.mark(1200, "b0")
    tl.param(1300, 4, 12)
    tl.bend(1400, 16383)
    tl.mark(1700, "r12")
    tl.off(1800, 60)
    checks = [dc_rel("bend-up", "b8192", "b16383", v0, _pv(cfg, 60, bend=hm.bend_st(16383, 2)) - v0, 0.05),
              dc_rel("bend-down", "b8192", "b0", v0, _pv(cfg, 60, bend=hm.bend_st(0, 2)) - v0, 0.05),
              dc_rel("bend-r12", "b8192", "r12", v0, _pv(cfg, 60, bend=hm.bend_st(16383, 12)) - v0, 0.2)]
    out.append(_case("bend", "pitch", _pitch_env(), tl, checks, params=PITCH_PARAMS))

    # pitch-hold: the pitch holds after the note-off.
    tl = Timeline()
    tl.note(100, 72)
    tl.mark(400, "on")
    tl.off(600, 72)
    tl.mark(900, "off1")
    tl.mark(2100, "off2")
    v72 = _pv(cfg, 72)
    checks = [dc_rel("hold1", "on", "off1", v72, 0.0, 0.02), dc_rel("hold2", "on", "off2", v72, 0.0, 0.02)]
    out.append(_case("pitch-hold", "pitch", _pitch_env(), tl, checks, params=PITCH_PARAMS))
    return out


# ---- Task 9: gate, velocity, mod (Voice, Mono, Voices 1, pitch1 none, gate1 es8.out1) ----

def _gate_env(legato=False):
    return voice_env([(None, "es8.out1", "")], legato=legato)


def gate_cases(cfg):
    sc, so = out1_trim(cfg)
    hi, lo = hm.out_volts(hm.GATE_FRACTION, sc, so), hm.out_volts(0.0, sc, so)
    gate_scope = (1.0, -2.5)
    out = []
    tl = Timeline()
    tl.note(100, 60)
    tl.mark(400, "high")
    tl.off(500, 60)
    tl.mark(800, "low")
    out.append(_case("gate-level", "gate", _gate_env(), tl, [dc("high", "high", hi), dc("low", "low", lo)]))

    # gate-width: host-placed edges, timed to a sample after-host.
    tl = Timeline()
    checks = []
    t = 100
    for length, tb in ((100, 0.02), (250, 0.05), (500, 0.1)):
        tl.mark(t, "arm%d" % length)
        tl.note(t + 100, 60)
        tl.off(t + 100 + length, 60)
        tl.mark(t + 100 + length + 300, "read%d" % length)
        checks.append(capture("w%d" % length, "arm%d" % length, "read%d" % length, tb, ("CHAN1", "POS", 2.5),
                              gate_scope[0], gate_scope[1], [{"pulse_width": length / 1000.0, "tol": "host"}],
                              position=pos_at_div(tb, 1)))
        t += 100 + length + 400
    out.append(_case("gate-width", "gate", _gate_env(), tl, checks))

    # retrigger: Legato off, a second note while the first is held dips the gate for 1 ms.
    tl = Timeline()
    tl.mark(100, "arm")
    tl.note(200, 60)
    tl.note(500, 64)
    tl.mark(800, "read")
    tl.off(900, 64)
    tl.off(950, 60)
    checks = [capture("retrig", "arm", "read", 200e-6, ("CHAN1", "NEG", 2.5), gate_scope[0], gate_scope[1],
                      [{"low_width": 0.001, "tol": "sample", "dip_below": 0.5}])]
    out.append(_case("retrigger", "gate", _gate_env(), tl, checks))

    # legato: Legato on, no dip.
    tl = Timeline()
    tl.mark(100, "arm")
    tl.note(200, 60)
    tl.note(400, 64)
    tl.mark(700, "read")
    tl.off(800, 64)
    tl.off(850, 60)
    checks = [capture("legato", "arm", "read", 0.05, ("CHAN1", "POS", 2.5), gate_scope[0], gate_scope[1],
                      [{"min_after": [0.005, 0.45], "above": round(hi - 0.5, 6)}], position=pos_at_div(0.05, 1))]
    out.append(_case("legato", "gate", _gate_env(legato=True), tl, checks))

    # velocity: velocity es8.out1 at 5v, then 8v.
    vels = (127, 64, 1)
    env5 = voice_env([(None, "es5.gate1", "")], velocity="es8.out1", velocity_range="5v")
    env8 = voice_env([(None, "es5.gate1", "")], velocity="es8.out1", velocity_range="8v")
    tl = Timeline()
    t = 100
    for rng in ("5v", "8v"):
        if rng == "8v":
            tl.state(t, env8)
            t += 100
        for v in vels:
            tl.note(t, 60, v)
            tl.mark(t + 300, "v%s-%d" % (rng[0], v))
            tl.off(t + 400, 60)
            t += 500
    checks = [dc("v%s-%d" % (r[0], v), "v%s-%d" % (r[0], v), hm.out_volts(hm.velocity_cv(v, r), sc, so))
              for r in ("5v", "8v") for v in vels]
    out.append(_case("velocity", "gate", env5, tl, checks))

    # mod-wheel and mod-aftertouch: mod es8.out1; the other source must not move it.
    for name, source, step, other in (("mod-wheel", "modwheel", "cc", "at"), ("mod-aftertouch", "aftertouch", "at", "cc")):
        tl = Timeline()
        t = 100
        for v in (0, 64, 127):
            (tl.cc(t, 1, v) if step == "cc" else tl.at(t, v))
            tl.mark(t + 300, "m%d" % v)
            t += 400
        (tl.at(t, 0) if other == "at" else tl.cc(t, 1, 0))
        tl.mark(t + 300, "other0")
        env = voice_env([(None, "es5.gate1", "")], mod="es8.out1", mod_source=source)
        checks = [dc("m%d" % v, "m%d" % v, hm.out_volts(hm.mod_cv(v), sc, so)) for v in (0, 64, 127)]
        v127 = hm.out_volts(hm.mod_cv(127), sc, so)
        checks.append(dc_rel("other-source", "m127", "other0", v127, 0.0, 0.5))
        out.append(_case(name, "gate", env, tl, checks))
    return out


# ---- Task 10: CV, slew, trim and table ----

TRIM_REF = hil_host.output_trim({}, "es8.out1", 1.0, 0.0)
TRIM = hil_host.output_trim({}, "es8.out1", 1.05, -0.01)
TRIM_SCALE = TRIM["outputTrims"]["es8.out1"]["scale"]
TABLE_FILE = "SilentWay_calibration/cwjeman_VCO2RM.txt"
TABLE_SCALES = (0.02, 0.05, 0.1, 0.2)
TIE_V = 1e-6   # scores within a microvolt are a tie: the lower note wins


def table_volts(present):
    """A table voice's pitch at each note: raw, 10 x clamp(filled[n], -1, 1) (bridge/src/voice_producer.cpp:40-41)."""
    return [hm.raw_volts(f) for f in hm.filled(present)]


def table_pairs(volts, trim_scale=TRIM_SCALE):
    """Every (score, a, b, s) whose endpoints meet the margin rule at s, offset -midpoint (|midpoint| <= 1.9 V).

    score = dist - bar: dist is the pair's smaller distance from Linear (b-a)/12 V and from Linear with the seeded trim
    (a failed load plays trimmed Linear); bar is 3 x TOL_DC_REL(delta, s)."""
    out = []
    for a in range(len(volts) - 1):
        for b in range(a + 1, len(volts)):
            va, vb = volts[a], volts[b]
            mid = (va + vb) / 2.0
            d = vb - va
            lin = (b - a) / 12.0
            dist = min(abs(d - lin), abs(d - trim_scale * lin))
            for sc in TABLE_SCALES:
                if not hm.offset_in_range(sc, -mid):
                    continue
                if hm.window_margin(va, sc, -mid) < 0 or hm.window_margin(vb, sc, -mid) < 0:
                    continue
                out.append((dist - 3.0 * hm.tol_dc_rel(d, sc), a, b, sc))
    return out


def table_pick(path_or_volts, trim_scale=TRIM_SCALE):
    """The best pair: largest dist - bar, ties (within a microvolt) by the lowest note. Raises "table too close to
    linear" when no pair clears its bar."""
    if isinstance(path_or_volts, str):
        with open(path_or_volts) as f:
            volts = table_volts(hm.parse_silentway(f.read()))
    else:
        volts = path_or_volts
    best = None
    for score, a, b, sc in table_pairs(volts, trim_scale):
        if best is None or score > best[0] + TIE_V:
            best = (score, a, b, sc)
    if best is None or best[0] <= 0:
        raise ValueError("table too close to linear")
    score, a, b, sc = best
    mid = (volts[a] + volts[b]) / 2.0
    return {"a": a, "b": b, "scale": sc, "offset": _r(-mid), "va": volts[a], "vb": volts[b], "score": score}


def synthetic_table():
    """All 128 notes at (n - 60) x 1.35 / 120: 1.35 V/oct through 0 V at note 60."""
    lines = ["Silent Way Calibration Data", "version: 1"] + ["%d %.8f" % (n, (n - 60) * 1.35 / 120.0) for n in range(128)]
    return "\n".join(lines) + "\n"


def cv_cases(cfg):
    sc, so = out1_trim(cfg)
    out = []
    # cv-ranges: a state per range, then CV 1 = 0, 50, 100 %.
    tl = Timeline()
    t = 100
    for i, rng in enumerate(hm.CV_RANGES):
        if i:
            tl.state(t, cv_env({1: ("es8.out1", rng, 0)}))
            t += 100
        for v in (0, 50, 100):
            tl.param(t, 5, v)
            tl.mark(t + 300, "%s-%d" % (rng, v))
            t += 400
    checks = [dc("%s-%d" % (rng, v), "%s-%d" % (rng, v), hm.out_volts(hm.cv_fraction(v / 100.0, rng), sc, so))
              for rng in hm.CV_RANGES for v in (0, 50, 100)]
    out.append(_case("cv-ranges", "cv", cv_env({1: ("es8.out1", "pm5", 0)}), tl, checks, params={5: 0}))

    # cv-slew: slewMs per full 10 V change: 250 ms over 0 -> 5 V in 0to10 (125 ms ramp, 100 ms 10-90 %), 1000 ms over
    # -5 -> +5 V in pm10 (800 ms; a 10 V change inside the ES-8 swing, hm.ES8_SWING_V, where 0 -> 10 V is not), 0 (a
    # step).
    v5, v0 = (hm.out_volts(hm.cv_fraction(x, "0to10"), sc, so) for x in (0.5, 0.0))
    vm5, vp5 = (hm.out_volts(hm.cv_fraction(x, "pm10"), sc, so) for x in (0.25, 0.75))
    tl = Timeline()
    tl.mark(500, "arm1")
    tl.param(600, 5, 50)
    tl.mark(1100, "read1")
    tl.state(1200, cv_env({1: ("es8.out1", "pm10", 1000)}))
    tl.param(1300, 5, 25)
    tl.mark(2100, "arm2")
    tl.param(2200, 5, 75)
    tl.mark(3500, "read2")
    tl.state(3600, cv_env({1: ("es8.out1", "0to10", 0)}))
    tl.param(3700, 5, 0)
    tl.mark(4000, "arm3")
    tl.param(4100, 5, 50)
    tl.mark(4400, "read3")
    checks = [capture("slew250", "arm1", "read1", 0.02, ("CHAN1", "POS", round((v0 + v5) / 2, 4)), 1.0, -(v0 + v5) / 2,
                      [{"rise_time": 0.1}]),
              capture("slew1000", "arm2", "read2", 0.1, ("CHAN1", "POS", round((vm5 + vp5) / 2, 4)), 2.0,
                      -(vm5 + vp5) / 2, [{"rise_time": 0.8}]),
              capture("slew0", "arm3", "read3", 200e-6, ("CHAN1", "POS", round((v0 + v5) / 2, 4)), 1.0, -(v0 + v5) / 2,
                      [{"rise_max": 0.001}])]
    out.append(_case("cv-slew", "cv", cv_env({1: ("es8.out1", "0to10", 250)}), tl, checks, params={5: 0}))

    # trim-ref (identity) and trim (scale 1.05, offset -0.01 on out 1): the same setting per point in both.
    pts = ((25, 0.5, 5.0), (50, 0.05, 0.0), (75, 0.5, -5.0))
    tl = Timeline()
    t = 100
    for v, _, _ in pts:
        tl.param(t, 5, v)
        tl.mark(t + 300, "p%d" % v)
        t += 400
    ref = {}
    for name, conf in (("trim-ref", TRIM_REF), ("trim", TRIM)):
        tsc, tso = out1_trim(cfg, conf)
        checks = []
        for v, s_, o_ in pts:
            e = hm.out_volts(hm.cv_fraction(v / 100.0, "pm10"), tsc, tso)
            checks.append(dc("p%d" % v, "p%d" % v, e, mode="fixed", scale=s_, offset=o_))
            if name == "trim-ref":
                ref[v] = e
            else:
                checks.append(dc_rel("rel-p%d" % v, "trim-ref:p%d" % v, "p%d" % v, ref[v], e - ref[v], s_, offset=o_))
        out.append(_case(name, "cv", cv_env({1: ("es8.out1", "pm10", 0)}), tl, checks, params={5: 50}, config=conf))

    # table: a table voice's pitch is raw (the trim is skipped).
    out.append(table_case(cfg, ref[50]))
    return out


def table_case(cfg, ref0):
    name, path = "hil-vco2rm", os.path.join(REPO, TABLE_FILE)
    note, tables, synth = "", {name: TABLE_FILE}, None
    try:
        pick = table_pick(path)
        with open(path) as f:
            volts = table_volts(hm.parse_silentway(f.read()))
        raw_note = 78
    except (OSError, ValueError) as e:
        note = "table %s unusable (%s): the synthetic 1.35 V/oct table instead" % (TABLE_FILE, e)
        name, tables, synth = "hil-synthetic", {}, {"hil-synthetic": synthetic_table()}
        volts = table_volts(hm.parse_silentway(synth["hil-synthetic"]))
        pick = table_pick(volts)
        raw_note = 60
    a, b = pick["a"], pick["b"]
    gross = [1, 40, 78, 100, 127, 0]
    order = []
    for n in [a, b] + gross + [raw_note]:
        if n not in order:
            order.append(n)
    tl = Timeline()
    _held_notes(tl, order)
    checks = [dc_rel("pair-%d-%d" % (a, b), "n%d" % a, "n%d" % b, volts[a], volts[b] - volts[a], pick["scale"],
                     offset=pick["offset"])]
    checks += [dc("g%d" % n, "n%d" % n, volts[n]) for n in gross]
    checks.append(dc_rel("raw-trim", "trim-ref:p50", "n%d" % raw_note, ref0, volts[raw_note] - ref0, 0.05, offset=0.0))
    c = _case("table", "cv", voice_env([("es8.out1", "es5.gate1", name)]), tl, checks, params=PITCH_PARAMS,
              config=TRIM, tables=tables, notes=note or None)
    if synth:
        c["synthetic_tables"] = synth
    c["pick"] = pick
    return c


# ---- Task 11: poly, unison, clock and two channels ----

def poly_cases(ch2, cfg):
    sc, so = out1_trim(cfg)
    gate_scope = (1.0, -2.5)
    out = []
    # poly-gates: Poly, 2 voices, round-robin: out 1 gates notes 1 and 3 only.
    tl = Timeline()
    tl.mark(100, "arm")
    for i, n in enumerate((60, 62, 64, 65)):
        tl.note(200 + 300 * i, n, length_ms=150)
    tl.mark(200 + 900 + 150 + 300, "read")
    env = voice_env([(None, "es8.out1", ""), (None, "es5.gate2", "")], voices=2, mode="poly")
    checks = [capture("gates", "arm", "read", 0.2, ("CHAN1", "POS", 2.5), gate_scope[0], gate_scope[1],
                      [{"rising_edges": 2, "interval": 0.6, "tol": "host"}], position=pos_at_div(0.2, 1))]
    out.append(_case("poly-gates", "poly", env, tl, checks))

    # poly-pitch: pitch 1 changes only on every other note.
    tl = Timeline()
    _held_notes(tl, (60, 62, 64, 65), label="p%d")
    env = voice_env([("es8.out1", "es5.gate1", ""), ("es8.out3", "es5.gate2", "")], voices=2, mode="poly")
    want = {60: 60, 62: 60, 64: 64, 65: 64}
    checks = [dc("p%d" % n, "p%d" % n, _pv(cfg, want[n]), mode="fixed", scale=0.2, offset=-0.2) for n in (60, 62, 64, 65)]
    out.append(_case("poly-pitch", "poly", env, tl, checks, params=PITCH_PARAMS))

    # mono-unison: Mono, 2 voices: both pitches follow the note.
    tl = Timeline()
    _held_notes(tl, (48, 72), label="u%d")
    env = voice_env([("es8.out1", "es5.gate1", ""), ("es8.out2" if ch2 else "es8.out3", "es5.gate2", "")], voices=2,
                    mode="mono")
    checks = [dc("u%d" % n, "u%d" % n, _pv(cfg, n)) for n in (48, 72)]
    scope = {"ch1": {"scale": 1.0, "offset": 0.0}}
    if ch2:
        s2, o2 = out_trim_n(cfg, 2)
        checks += [dc("u%d-ch2" % n, "u%d" % n, hm.out_volts(hm.linear_pitch(n), s2, o2), ch=2) for n in (48, 72)]
        # Two channels share neither gain nor offset error: the difference is reported, not checked.
        checks += [diff("diff-u%d" % n, "u%d" % n, "u%d-ch2" % n) for n in (48, 72)]
        scope["ch2"] = {"scale": 1.0, "offset": 0.0}
    out.append(_case("mono-unison", "poly", env, tl, checks, params=PITCH_PARAMS, scope=scope))
    return out


def clock_cases(cfg):
    sc, so = out1_trim(cfg)
    hi, lo = hm.out_volts(hm.GATE_FRACTION, sc, so), hm.out_volts(0.0, sc, so)
    gate_scope = (1.0, -2.5)
    out = []
    # clock-rate: per setting a period capture (>= 12 periods on screen) and a width capture at 2 ms/div.
    tl = Timeline()
    tl.transport(1000, True, 120, 0)
    settings = (("r16", 0.2, 0.125, None), ("r24", 0.05, 60.0 / (120 * 24), (1900, 0, 4)),
                ("t90", 0.05, 60.0 / (90 * 24), (2800, "tempo", 90)))
    checks = []
    t = 1500
    for label, tb, period, change in settings:
        if change and change[1] == "tempo":
            tl.transport(change[0], True, change[2], 0)
        elif change:
            tl.param(change[0], change[1], change[2])
        tl.mark(t, "pa-" + label)
        tl.mark(t + 100, "pr-" + label)
        tl.mark(t + 200, "wa-" + label)
        tl.mark(t + 300, "wr-" + label)
        checks.append(capture("period-" + label, "pa-" + label, "pr-" + label, tb, ("CHAN1", "POS", 2.5), gate_scope[0],
                              gate_scope[1], [{"period": round(period, 9), "jitter": True}], free_running=True))
        checks.append(capture("width-" + label, "wa-" + label, "wr-" + label, 0.002, ("CHAN1", "POS", 2.5), gate_scope[0],
                              gate_scope[1], [{"pulse_width": 0.005, "tol": "sample"}], position=pos_at_div(0.002, 1),
                              free_running=True))
        t += 900
    out.append(_case("clock-rate", "clock", clock_env(clock="es8.out1"), tl, checks, params={0: 2, 1: 5}))

    # clock-run: high while playing.
    tl = Timeline()
    tl.mark(700, "play1")
    tl.transport(1000, False, 120, 0)
    tl.mark(1300, "stopped")
    tl.transport(2000, True, 120, 0)
    tl.mark(2300, "play2")
    checks = [dc("play1", "play1", hi), dc("stopped", "stopped", lo), dc("play2", "play2", hi)]
    out.append(_case("clock-run", "clock", clock_env(run="es8.out1"), tl, checks, params={1: 5},
                     transport={"playing": True, "tempo": 120, "ppq": 0}))

    # clock-reset: every stop-to-start fires a reset (engine/src/clock_generator.cpp:93-95). Two captures: the width
    # at 2 ms/div (2 dt <= W/10), then no second reset within 500 ms at 50 ms/div.
    tl = Timeline()
    tl.mark(500, "arm1")
    tl.transport(1000, True, 120, 0)
    tl.mark(1300, "read1")
    tl.transport(2000, False, 120, 0)
    tl.mark(2500, "arm2")
    tl.transport(3000, True, 120, 0)
    tl.mark(3700, "read2")
    checks = [capture("reset-width", "arm1", "read1", 0.002, ("CHAN1", "POS", 2.5), gate_scope[0], gate_scope[1],
                      [{"pulse_width": 0.005, "tol": "sample"}], position=pos_at_div(0.002, 1)),
              capture("reset-once", "arm2", "read2", 0.05, ("CHAN1", "POS", 2.5), gate_scope[0], gate_scope[1],
                      [{"rising_edges": 1}], position=pos_at_div(0.05, 0.5))]
    out.append(_case("clock-reset", "clock", clock_env(reset="es8.out1"), tl, checks, params={1: 5}))
    return out


# ---- ES-5 modes: CH1 is on a gate jack, never on an ES-8 output ----

ES5_TIMING_POLICY = "capture-relative; mark-relative latency informational"


def _es5_metadata(case, jack):
    case["es5_jack"] = jack
    case["timing_policy"] = ES5_TIMING_POLICY
    case["config"] = {}  # Preserve the ES-5 module and every output trim, including the ES-5 data output 7.
    for k in case["checks"]:
        if k["kind"] == "capture":
            k.update(points=hm.ES5_POINTS, es5_timing=True)
            if case["name"] == "clock-rate":
                # The ES-8 period/jitter path already uses screen samples. At 2 ms/div, screen spacing is 20 us,
                # so even the 5 ms width check has a sub-0.1 ms budget without switching to RAW memory.
                k.update(points=hm.POINTS, es5_timing=any("pulse_width" in ev for ev in k["eval"]))
    return case


def es5_with_levels(case, levels, levels2=None):
    """Keep registry/dry-run cases as plans; the saved real case contains its measured timing settings. levels2 are
    CH2's sanity levels when a second probe shares the acquisitions."""
    c = copy.deepcopy(case)
    c["es5_levels"] = dict(levels)
    c["scope"] = {"ch1": {"scale": levels["scale"], "offset": levels["offset"]}}
    if c.get("es5_jack2"):
        if levels2 is None:
            raise ValueError("CH2 on ES-5 gate jack %d: measured sanity levels required before timing" % c["es5_jack2"])
        c["es5_levels_ch2"] = dict(levels2)
        c["scope"]["ch2"] = {"scale": levels2["scale"], "offset": levels2["offset"]}
    for k in c["checks"]:
        if k["kind"] != "capture":
            continue
        lev = levels2 if k["ch"] == 2 else levels
        k.update(scale=lev["scale"], offset=lev["offset"], edge_level=lev["threshold"], hysteresis=lev["hysteresis"])
        k["trigger"]["level"] = levels["triggerLevel"]  # The trigger is always CH1.
        if 2 in k["channels"] and k["ch"] == 1:
            k["ch_settings"] = {"1": [levels["scale"], levels["offset"]], "2": [levels2["scale"], levels2["offset"]]}
        for ev in k["eval"]:
            if "min_after" in ev:
                ev["above"] = lev["threshold"]
    return c


def es5_ch2_jack_ok(mode, jack, jack2):
    """None, or why CH2 cannot sit on jack2. The gate group drives only N and N+1, so CH2 must be on N+1 there."""
    if jack2 == jack:
        return "CH2 must be on a different jack from CH1"
    if mode == "gates" and jack2 != jack % 8 + 1:
        return "with --es5-gates %d, CH2 must be on jack %d (poly gates alternate between N and N+1)" % (jack, jack % 8 + 1)
    return None


def _es5_share_ch2(case, check, jack2, evals):
    """CH1 and CH2 in one acquisition: the parent capture reads both channels at the halved memory depth; a sibling
    check evaluates CH2 from the same capture and is never armed or read by itself."""
    check.update(channels=[1, 2], points=hm.ES5_POINTS_DUAL, probe_jack=case["es5_jack"])
    sib = copy.deepcopy(check)
    sib.update(id=check["id"] + "-ch2", ch=2, channels=[2], capture_of=check["id"], probe_jack=jack2, eval=evals)
    case["checks"].insert(case["checks"].index(check) + 1, sib)
    case["es5_jack2"] = jack2
    case["scope"].setdefault("ch2", dict(case["scope"]["ch1"]))
    return sib


def es5_sanity_case(jack, jack2=None):
    tl = Timeline().note(100, 60).mark(400, "high").off(500, 60).mark(800, "low")
    checks = [dc("high", "high", hm.ES5_MIN_HIGH_V, mode="fixed", scale=5.0, offset=0,
                 es5_high=True, es5_sanity=jack),
              dc("low", "low", 0, mode="fixed", scale=0.05, offset=0)]
    scope = {"ch1": {"scale": 5.0, "offset": 0.0}}
    if jack2:
        # Then gate jack2 alone, read on CH2: each probe proves its own jack before any timing.
        tl.state(900, voice_env([(None, "es5.gate%d" % jack2, "")]))
        tl.note(1000, 60).mark(1300, "high-ch2").off(1400, 60).mark(1700, "low-ch2")
        checks += [dc("high-ch2", "high-ch2", hm.ES5_MIN_HIGH_V, mode="fixed", scale=5.0, offset=0, ch=2,
                      es5_high=True, es5_sanity=jack2),
                   dc("low-ch2", "low-ch2", 0, mode="fixed", scale=0.05, offset=0, ch=2)]
        scope["ch2"] = {"scale": 5.0, "offset": 0.0}
    case = _es5_metadata(_case("es5-sanity", "es5", voice_env([(None, "es5.gate%d" % jack, "")]),
                               tl, checks, fatal=True, scope=scope), jack)
    if jack2:
        case["es5_jack2"] = jack2
    return case


def es5_map_cases(jack, jack2=None):
    """One run, eight forced captures. State settling happens before each capture, never inside one. With jack2, CH2
    maps that jack from the same eight acquisitions."""
    if jack not in range(1, 9) or (jack2 is not None and (jack2 not in range(1, 9) or es5_ch2_jack_ok("map", jack, jack2))):
        raise ValueError("ES-5 jack must be 1-8 (CH2 on another jack)")
    env = voice_env([(None, "es5.gate1", "")])
    tl, checks, t = Timeline(), [], 100
    for gate in range(1, 9):
        tl.state(t, voice_env([(None, "es5.gate%d" % gate, "")]))
        arm, read = "arm%d" % gate, "read%d" % gate
        tl.mark(t + 100, arm)
        first = t + 200
        for pulse in range(gate):
            tl.note(first + pulse * 100, 60, length_ms=50)
        last = first + (gate - 1) * 100 + 50
        tl.mark(last + 100, read)
        spec = {"jack": jack, "slot": gate, "pulse_width": 0.05, "period": 0.1,
                "first_ms": first, "last_ms": last}
        c = capture("slot%d" % gate, arm, read, 0.1, ("CHAN1", "POS", hm.GATE_LEVEL), 2.0, -5.0,
                    [{"es5_map": spec}], position=pos_at_div(0.1, 1))
        c["force_trigger"] = True
        checks.append(c)
        t = last + 200
    case = _es5_metadata(_case("es5-map", "es5", env, tl, checks), jack)
    case["notes"] = "Slot k emits exactly k 50 ms pulses. Each capture is forced while gates are low, after routing settles."
    if jack2:
        for k in [k for k in case["checks"] if k["kind"] == "capture"]:
            spec = dict(k["eval"][0]["es5_map"], jack=jack2)
            _es5_share_ch2(case, k, jack2, [{"es5_map": spec}])
        case["notes"] += " CH1 maps jack %d and CH2 maps jack %d from the same captures." % (jack, jack2)
    return [es5_sanity_case(jack, jack2), case]


def es5_gate_cases(jack, jack2=None):
    """Retarget only the gate/clock checks; no pitch, ES-8 probe or transfer checks. With CH2 on jack N+1, poly-gates
    reads both alternating jacks from one acquisition; every other capture stays CH1-only at full RAW depth."""
    if jack not in range(1, 9) or (jack2 is not None and (jack2 not in range(1, 9) or es5_ch2_jack_ok("gates", jack, jack2))):
        raise ValueError("ES-5 jack must be 1-8 (CH2 on jack N+1)")
    names = {"gate-level", "gate-width", "retrigger", "legato", "poly-gates", "clock-rate", "clock-run", "clock-reset"}
    source = gate_cases({}) + poly_cases(False, {}) + clock_cases({})
    out = [es5_sanity_case(jack, jack2)]
    for original in source:
        if original["name"] not in names:
            continue
        c = copy.deepcopy(original)
        envs = [c["envelope"]] + [e["state"] for e in c["timeline"] if "state" in e]
        for env in envs:
            if env["role"] == "voice":
                for i, slot in enumerate(env["voice"]["slots"]):
                    slot["pitchPort"] = None
                    slot["gatePort"] = "es5.gate%d" % (jack if i == 0 else jack % 8 + 1)
            elif env["role"] == "clock":
                for key in ("clockPort", "runPort", "resetPort"):
                    if env["clock"].get(key):
                        env["clock"][key] = "es5.gate%d" % jack
        c["scope"] = {"ch1": {"scale": 2.0, "offset": -5.0}}
        for k in c["checks"]:
            if k["kind"] == "dc":
                high = k["expect"] > hm.GATE_LEVEL
                k.update(mode="fixed", scale=5.0 if high else 0.05, offset=0.0, expect=hm.GATE_LEVEL if high else 0.0)
                if high:
                    k["es5_high"] = True
            if k["kind"] == "capture":
                k.update(scale=2.0, offset=-5.0)
                for ev in k["eval"]:
                    if "min_after" in ev:
                        ev["above"] = hm.GATE_LEVEL
        if c["name"] == "retrigger":
            # The edge under test may be absent: force a full window before the first note, not on the dip.
            k = c["checks"][0]
            for e in c["timeline"]:
                if e["t_ms"] >= 500:
                    e["t_ms"] -= 100
            c["duration_ms"] -= 100
            k.update(timebase=0.05, position=pos_at_div(0.05, 1), force_trigger=True,
                     stimulus={"first_ms": 200, "last_ms": 400})
        c["notes"] = "ES-5 decoder latency is not a mark-to-edge verdict. Widths, intervals and windows are capture-relative."
        _es5_metadata(c, jack)
        if jack2 and c["name"] == "poly-gates":
            # 6000 points per channel at 200 ms/div would be 400 us apart, too coarse for the RAW spacing guard.
            # 100 ms/div (200 us) still shows notes 1-4 and their releases: CH1 edges at 0 and 0.6 s, CH2 at 0.3
            # and 0.9 s, the last release at 1.05 s of a window ending at 1.15 s.
            k = c["checks"][0]
            k.update(timebase=0.1, position=pos_at_div(0.1, 0.5))
            _es5_share_ch2(c, k, jack2, copy.deepcopy(k["eval"]))
            c["notes"] += " CH1 sees notes 1 and 3 on jack %d; CH2 sees notes 2 and 4 on jack %d." % (jack, jack2)
        out.append(c)
    return out


def ch2_cases(cfg):
    """ch2-order: pitch on CH1 (out 1), gate on CH2 (out 2)."""
    v48, v60, v72 = _pv(cfg, 48), _pv(cfg, 60), _pv(cfg, 72)
    tl = Timeline()
    tl.note(100, 48, length_ms=300)
    tl.mark(600, "arm1")
    tl.note(700, 72)
    tl.mark(1000, "read1")
    tl.off(1100, 72)
    tl.note(1200, 60)
    tl.mark(1500, "arm2")
    tl.note(1600, 72)
    tl.mark(1900, "read2")
    tl.off(2000, 72)
    tl.off(2050, 60)
    gate2 = {"2": [1.0, -2.5]}
    checks = [
        # A non-legato note after a gap: the pitch crosses its midpoint no later than the gate's 2.5 V (+ 1 sample).
        dict(capture("order", "arm1", "read1", 50e-6, ("CHAN2", "POS", 2.5), 1.0, -(v48 + v72) / 2,
                     [{"order": {"first": "CHAN1", "first_level": round((v48 + v72) / 2, 6), "then": "CHAN2",
                                 "then_level": 2.5, "max_lag_s": round(1 / 44100.0, 9)}}], channels=[1, 2]),
             ch_settings=gate2),
        # A retrigger: the pitch step leads the gate's rise by the 1 ms gap.
        dict(capture("retrig-lead", "arm2", "read2", 500e-6, ("CHAN2", "POS", 2.5), 1.0, -(v60 + v72) / 2,
                     [{"order": {"first": "CHAN1", "first_level": round((v60 + v72) / 2, 6), "then": "CHAN2",
                                 "then_level": 2.5, "lead_s": 0.001}}], channels=[1, 2]),
             ch_settings=gate2),
    ]
    env = voice_env([("es8.out1", "es8.out2", "")], legato=False)
    return [_case("ch2-order", "ch2", env, tl, checks, params=PITCH_PARAMS, needs=["ch1", "ch2"],
                  scope={"ch1": {"scale": 1.0, "offset": 0.0}, "ch2": {"scale": 1.0, "offset": -2.5}})]


# ---- M4: the loopback (ES-8 out 2 patched into ES-8 in 1; run.py --loopback) ----
#
# The ES-8 inputs arrive over the ADAT return (ES-8 in 1 = Clarett input 13). A route that reads an input turns the
# inputs on: the bridge restarts once with the duplex IOProc, after the microphone check. rb_hil is a command-line
# host, so the permission is the terminal's that runs it: the first run asks (the prompt waits for an answer; deny
# and the inputs stay off, every check fails). Untrimmed, an ES-8 input reads about 4.5 % low, beyond the rig's 3 %
# tolerances, so the two level cases are built only once config.json holds a trim of ES-8 in 1 (Calibrate page, Trim
# inputs, ES-8 out 2 as the reference: docs/testing/m4-live-checklist.md); the delay case needs none.

def route_json(rid, dest, index, amount=1.0, offset=0.0, mode="calibrated", source=1, slew_ms=0.0, on=True,
               quantize=False):
    """A route as the instance state keeps it (engine/src/config.cpp routeJson). source: ES-8 in 1-4, or (M5) a source
    name ("lfo1", "env2")."""
    return {"id": rid, "source": source if isinstance(source, str) else "es8.in%d" % source, "dest": dest, "index": index,
            "mode": mode,
            "quantize": quantize, "on": on, "amount": float(amount), "offset": float(offset), "slewMs": float(slew_ms)}


def mixer_env(outputs, routes):
    return {"version": 2, "role": "mixer", "mixer": {"outputs": list(outputs), "routes": list(routes)}}


def has_input_trim(cfg, n=1):
    """config.json holds a trim of ES-8 in n the engine keeps (any device: the rig runs on the studio's one interface);
    M7: by its input port (es8.in<n>) or v0.1's input number; hil_host.read_input_trims is the engine's reader."""
    return any(t["inputPort"] == "es8.in%d" % n for t in hil_host.read_input_trims(cfg))


def out_jack_volts(fraction, scale=1.0, offset=0.0):
    """Volts at an ES-8 output's jack through its physical transfer, as its (DMM-measured) trim models it.

    The trim is the inverse of the output's measured transfer: it makes jack = 10 x fraction (unclamped). The jack is
    therefore the trimmed level less the trim's offset, divided by its gain: the clamp at +/-10 V of the trimmed
    level is kept. The loopback's ES-8 in 1 reads this jack (its own trim was fitted against these volts).
    """
    return (hm.out_volts(fraction, scale, offset) - 10.0 * offset) / scale


LOOP_NEEDS = ["ch1", "loopback"]


# The loopback cases read ES-8 in 1: the Device page's inputs switch is forced on for them (merged over the owner's
# config by hil_host.effective_config), whatever the owner left it at (fable review, v7).
LOOP_CONFIG = {"inputsAllowed": True}


def loopback_cases(ch2, cfg):
    """loop-trim-check, loop-pitch (with a trim of ES-8 in 1) and loop-delay (with CH2 on ES-8 out 2)."""
    out = []
    sc1, so1 = out_trim_n(cfg, 1)
    sc2, so2 = out_trim_n(cfg, 2)
    if has_input_trim(cfg):
        # loop-trim-check (design §7's check voltages): a Mixer holds out 1 and out 2. Out 2 is a constant (a route on
        # ES-8 in 1 with amount 0: its offset alone, -3, 0, +3 V, stepped by state loads); out 1 is ES-8 in 1, amount 1,
        # so out 1 repeats out 2's jack volts (read by the trimmed ES-8 in 1) through out 1's trim.
        tl = Timeline()
        t = 500
        for v in (-3, 0, 3):
            tl.state(t, mixer_env([1, 2], [route_json(1, "mixer", 1), route_json(2, "mixer", 2, amount=0.0, offset=v)]))
            tl.mark(t + 400, "v%s" % ("m3" if v < 0 else "p3" if v > 0 else "0"))
            t += 600
        checks = []
        for v in (-3, 0, 3):
            label = "v%s" % ("m3" if v < 0 else "p3" if v > 0 else "0")
            in_volts = out_jack_volts(v / 10.0, sc2, so2)   # out 2 at its jack, read back by the trimmed in 1
            checks.append(dc("check-" + label, label, hm.out_volts(in_volts / 10.0, sc1, so1)))
        env = mixer_env([1, 2], [route_json(1, "mixer", 1), route_json(2, "mixer", 2, amount=0.0, offset=0.0)])
        out.append(_case("loop-trim-check", "loopback", env, tl, checks, needs=list(LOOP_NEEDS), config=dict(LOOP_CONFIG),
                         notes="needs ES-8 out 2 patched into ES-8 in 1 and a trim of ES-8 in 1 in config.json"))

        # loop-pitch: a Voice whose mod output (out 2, mod wheel) is patched into ES-8 in 1, added to voice 1's pitch
        # (out 1) by a raw route: out 1 = Linear(60) + the input's volts (design §3: scale x (linear + raw / 10) + offset).
        tl = Timeline()
        tl.note(500, 60)
        t = 600
        for v in (0, 64, 127):
            tl.cc(t, 1, v)
            tl.mark(t + 400, "m%d" % v)
            t += 600
        tl.off(t, 60)
        env = voice_env([("es8.out1", "es5.gate1", "")], mod="es8.out2")
        env["voice"]["routes"] = [route_json(1, "pitch", 1, mode="raw")]
        checks = [dc("m%d" % v, "m%d" % v,
                     hm.out_volts(hm.linear_pitch(60) + out_jack_volts(hm.mod_cv(v), sc2, so2) / 10.0, sc1, so1))
                  for v in (0, 64, 127)]
        out.append(_case("loop-pitch", "loopback", env, tl, checks, params=PITCH_PARAMS, needs=list(LOOP_NEEDS), config=dict(LOOP_CONFIG),
                         notes="needs ES-8 out 2 patched into ES-8 in 1 and a trim of ES-8 in 1 in config.json"))

    # loop-delay: the input-to-output delay from a step (design §11: CV latency of about 10-20 ms at 512 frames is the
    # promise). The mod output (out 2, CH2) steps 0 -> 127; out 1 (CH1) follows through ES-8 in 1 and a raw pitch
    # route. Both rise from 0 V to about 5 V: CH1's 2.5 V crossing minus CH2's is the delay, between 0 (out 1 cannot
    # lead its input) and 30 ms, and reported. No trim needed: the crossing is half way whatever the input's gain.
    tl = Timeline()
    tl.note(500, 60)
    tl.cc(600, 1, 0)
    tl.mark(1000, "arm")
    tl.cc(1100, 1, 127)
    tl.mark(1400, "read")
    tl.off(1500, 60)
    env = voice_env([("es8.out1", "es5.gate1", "")], mod="es8.out2")
    env["voice"]["routes"] = [route_json(1, "pitch", 1, mode="raw")]
    tb = 5e-3
    both = {"2": [1.0, -2.5]}
    checks = [dict(capture("delay", "arm", "read", tb, ("CHAN2", "POS", 2.5), 1.0, -2.5,
                           [{"order": {"first": "CHAN1", "first_level": 2.5, "then": "CHAN2", "then_level": 2.5,
                                       "min_lag_s": 0.0, "max_lag_s": 0.030}}],
                           position=pos_at_div(tb, 2), channels=[1, 2]), ch_settings=both)]
    out.append(_case("loop-delay", "loopback", env, tl, checks, params=PITCH_PARAMS, needs=LOOP_NEEDS + ["ch2"],
                     config=dict(LOOP_CONFIG),
                     scope={"ch1": {"scale": 1.0, "offset": -2.5}, "ch2": {"scale": 1.0, "offset": -2.5}},
                     notes="needs ES-8 out 2 patched into ES-8 in 1, CH2 on ES-8 out 2 (a stackable cable or a mult)"))
    return out


# ---- M5: the modulators (docs/plans/2026-11-03-m5-lfo-envelope.md, Task 14) ----
#
# CH1 on ES-8 out 1, as every case. The LFO cases put LFO 1 onto a Mixer output (out 1) at amount 0.5, so the +-5 V
# wave is +-2.5 V at the jack (inside the ES-8's swing); the envelope cases put Env 1 onto voice 1's Aux output (out 1)
# at amount 0.5 (0..5 V). Expectations go through out 1's trim (mixerLevel: scale x volts / 10 + offset). The rates,
# times and levels are those of engine/src/modulators.cpp (stepLfo, stepEnv): a free 2 Hz sine has a 0.5 s period; a
# synced 1/4 at 100 BPM a 0.6 s one; a linear attack (curve 0) from 0 to 10 V crosses 10 % to 90 % in 0.8 x attackMs, a
# decay to 0 V (sustain 0) 90 % to 10 % in 0.8 x decayMs.

LFO_TB = 0.2   # s/div: 2.4 s on screen, at least four periods of either LFO


def lfo_env(lfo, amount=0.5):
    """A Mixer on ES-8 out 1 carrying LFO 1 x amount."""
    env = mixer_env([1], [route_json(1, "mixer", 1, amount=amount, source="lfo1")])
    env["mixer"]["mod"] = {"lfo": [lfo]}
    return env


def aux_env(routes, envs=None):
    """A Voice whose voice 1 has its gate on ES-5 gate 1 and its Aux output on ES-8 out 1 (no pitch port)."""
    env = voice_env([{"pitchPort": None, "gatePort": "es5.gate1", "table": "", "auxPort": "es8.out1"}])
    env["voice"]["routes"] = list(routes)
    if envs:
        env["voice"]["mod"] = {"env": list(envs)}
    return env


def mod_cases(cfg):
    """lfo-free, lfo-sync, env-gate and aux-level (design §10)."""
    sc, so = out1_trim(cfg)
    out = []
    amp_hi, amp_lo = hm.out_volts(0.25, sc, so), hm.out_volts(-0.25, sc, so)   # +-5 V x 0.5, through the trim

    def lfo_case(name, lfo, period, tempo=None):
        tl = Timeline()
        if tempo:
            tl.transport(200, True, tempo, 0)
        tl.mark(1000, "arm")
        tl.mark(1100, "read")
        checks = [capture("lfo", "arm", "read", LFO_TB, ("CHAN1", "POS", 0.0), 1.0, 0.0,
                          [{"period": round(period, 9)}, {"extremes": {"max": _r(amp_hi), "min": _r(amp_lo)}}],
                          free_running=True)]
        return _case(name, "mod", lfo_env(lfo), tl, checks,
                     transport={"playing": False, "tempo": tempo or 120, "ppq": 0})

    out.append(lfo_case("lfo-free", {"shape": "sine", "rateMode": "free", "rateHz": 2.0}, 0.5))
    # Synced: the period follows the song position (1/4 = one beat), not a rate.
    out.append(lfo_case("lfo-sync", {"shape": "sine", "rateMode": "sync", "division": "1/4", "rateHz": 7.0}, 0.6, tempo=100))

    # env-gate: a Gate envelope (attack 100 ms, decay 200 ms to sustain 0) onto voice 1's Aux, one note.
    attack, decay = 0.1, 0.2
    lo10, hi90 = hm.out_volts(0.05, sc, so), hm.out_volts(0.45, sc, so)   # 10 % and 90 % of 5 V at the jack
    tl = Timeline()
    tl.mark(200, "arm")
    tl.note(300, 60, length_ms=600)
    tl.mark(1100, "read")
    tb = 0.05
    checks = [capture("ad", "arm", "read", tb, ("CHAN1", "POS", _r(lo10)), 1.0, -2.5,
                      [{"interval": {"from": [_r(lo10), 1], "to": [_r(hi90), 1], "expect": _r(0.8 * attack)}},
                       {"interval": {"from": [_r(hi90), -1], "to": [_r(lo10), -1], "expect": _r(0.8 * decay)}}],
                      position=pos_at_div(tb, 1))]
    gate_env = {"trigger": "gate", "attackMs": 1000 * attack, "decayMs": 1000 * decay, "sustain": 0.0,
                "releaseMs": 50.0, "curve": 0.0}
    out.append(_case("env-gate", "mod", aux_env([route_json(1, "aux", 1, amount=0.5, source="env1")], [gate_env]), tl,
                     checks))

    # aux-level: the Aux output with no route writes 0 V through its trim; a route at amount 0 is its offset alone
    # (+2.5 V, then -2.5 V by a state load), in volts as a Mixer output.
    tl = Timeline()
    tl.mark(500, "none")
    tl.state(600, aux_env([route_json(1, "aux", 1, amount=0.0, offset=2.5, source="lfo1")]))
    tl.mark(1000, "p25")
    tl.state(1100, aux_env([route_json(1, "aux", 0, amount=0.0, offset=-2.5, source="lfo1")]))
    tl.mark(1500, "m25")
    checks = [dc("none", "none", hm.out_volts(0.0, sc, so)), dc("p25", "p25", hm.out_volts(0.25, sc, so)),
              dc("m25", "m25", hm.out_volts(-0.25, sc, so))]
    out.append(_case("aux-level", "mod", aux_env([]), tl, checks))
    return out


# ---- M7 Task 15a: the phase-D timing case (Gate D's Part 1; run.py --timing-live) ----

TOPOLOGY_A = "scripts/hil/fixtures/config-topology-a.json"   # relative to the repo: v3, no v2 device keys
TIMING_TEMPO = 120
TIMING_DURATION_MS = 3600000   # an hour: run.py stops rb_hil once it has the edges


def timing_live_case(device_trim_ms=0.0, click_out=1, duration_ms=TIMING_DURATION_MS):
    """Topology A (the ES-8 on USB with the ES-3 on its ADAT out and the ES-5 on pair 4, liveDevice the Clarett) with
    deviceTrimMs.dev1 from the run's options; the plug-in's clock on es8.out1 at 1/4 (Clock: Rate index 0, 5 ms pulses),
    the transport playing at 120 BPM from the start; rb_hil, the host as Live, clicks on Clarett out 1. No checks: the
    timing evaluator (hil_measure.evaluate_timing) judges the run. Not part of all_cases(). Live's reference channel
    (liveDevice.channel, the stream the alignment measures against) is the click's channel, which rb_hil checks."""
    tl = Timeline()
    c = _case("timing-live", "timing", clock_env(clock="es8.out1"), tl, [], params={0: 0, 1: 5},
              duration_ms=duration_ms, needs=["ch1", "ch2"],
              scope={"ch1": {"scale": hm.CLICK_SCOPE[0], "offset": hm.CLICK_SCOPE[1]},
                     "ch2": {"scale": hm.EDGE_SCOPE[0], "offset": hm.EDGE_SCOPE[1]}},
              transport={"playing": True, "tempo": TIMING_TEMPO, "ppq": 0})
    c["checks"] = []
    c["config_file"] = TOPOLOGY_A
    c["config"] = {"deviceTrimMs": {"dev1": float(device_trim_ms)}, "liveDevice": {"channel": int(click_out)}}
    return c


def all_cases(ch2, cfg):
    """Every case, in run order. `cfg` is the owner's config (read-only), used for out-1 expectations."""
    cases = [probe_case(ch2, cfg), transfer_case(ch2), swing_case(ch2)]
    cases += pitch_cases(cfg)
    cases += gate_cases(cfg)
    cases += cv_cases(cfg)
    cases += poly_cases(ch2, cfg)
    cases += clock_cases(cfg)
    cases += ch2_cases(cfg)
    cases += loopback_cases(ch2, cfg)
    cases += mod_cases(cfg)
    return prepare_transfers(cases, ch2)


GROUP_ORDER = ["sanity", "pitch", "gate", "cv", "poly", "clock", "ch2", "loopback", "mod"]


def select(cases, name):
    """Cases matching a case or group name (all when name is None)."""
    if name is None:
        return list(cases)
    return [c for c in cases if c["name"] == name or c["group"] == name]


# ---- Validation (used by the unit tests and the dry run) ----

ALLOWED_ES8 = {"es8.out1", "es8.out3"}
PORT_RE = re.compile(r"^(es8\.out[1-8]|es5\.gate[1-8])$")
LABEL_RE = re.compile(r"^[A-Za-z0-9_.-]+$")


def payload_ports(env):
    out = []
    v = env.get("voice") or {}
    for s in v.get("slots") or []:
        out += [s.get("pitchPort"), s.get("gatePort"), s.get("auxPort")]   # M5: a voice's Aux output
    out += [v.get("velocityPort"), v.get("modPort")]
    for s in (env.get("cv") or {}).get("slots") or []:
        out.append(s.get("port"))
    c = env.get("clock") or {}
    out += [c.get("clockPort"), c.get("runPort"), c.get("resetPort")]
    # M4: a Mixer claims its outputs ("mix<n>" on ES-8 out n).
    out += ["es8.out%d" % n for n in (env.get("mixer") or {}).get("outputs") or [] if isinstance(n, int)]
    return [p for p in out if p is not None]


def case_marks(case):
    return {e["mark"]: bool(e.get("wait", False)) for e in case["timeline"] if "mark" in e}


def check_labels(check):
    k = check["kind"]
    if k == "dc":
        return [check["at"]]
    if k == "dc_rel":
        return [check["a"], check["b"]]
    if k == "fit":
        return [p[0] for p in check["points"]]
    if k == "capture":
        return [check["arm"], check["read"]]
    return []


def readings_of(check):
    """The (label, expect) points of a fixed reading: a `fixed` dc, each dc_rel endpoint."""
    if check["kind"] == "dc" and check["mode"] == "fixed":
        return [(check["at"], check["expect"])]
    if check["kind"] == "dc_rel":
        return [(check["a"], check["expect_a"]), (check["b"], check["expect_a"] + check["expect_delta"])]
    return []


def validate(cases, ch2):
    """Problems with a case list, one string each (empty: valid). Also returns the clip-exempt checks."""
    problems, exempt = [], []
    names = [c["name"] for c in cases]
    if len(set(names)) != len(names):
        problems.append("duplicate case names")
    by_name = {c["name"]: c for c in cases}
    allowed = set(ALLOWED_ES8) | ({"es8.out2"} if ch2 else set())
    for c in cases:
        n = c["name"]
        if not re.match(r"^[a-z0-9-]+$", n):
            problems.append("%s: bad name" % n)
        ids = [k["id"] for k in c["checks"]]
        if len(set(ids)) != len(ids):
            problems.append("%s: duplicate check ids" % n)
        envs = [c["envelope"]] + [e["state"] for e in c["timeline"] if "state" in e]
        ok_ports = ({"es8.out%d" % c["survey_output"]} if c.get("survey_output") else
                    allowed | ({"es8.out2"} if "ch2" in c["needs"] or "loopback" in c["needs"] else set()))
        for env in envs:
            for p in payload_ports(env):
                if not PORT_RE.match(p):
                    problems.append("%s: bad port %s" % (n, p))
                elif p.startswith("es8.") and p not in ok_ports:
                    problems.append("%s: port %s not allowed" % (n, p))
        marks = case_marks(c)
        labels = [e["mark"] for e in c["timeline"] if "mark" in e]
        if len(set(labels)) != len(labels):
            problems.append("%s: duplicate marks" % n)
        for l in labels:
            if not LABEL_RE.match(l):
                problems.append("%s: bad mark %s" % (n, l))
        ts = [e["t_ms"] for e in c["timeline"]]
        if ts != sorted(ts) or (ts and ts[-1] > c["duration_ms"]):
            problems.append("%s: timeline times" % n)
        used = set()
        for k in c["checks"]:
            for l in check_labels(k):
                if ":" in l:
                    other, ol = l.split(":", 1)
                    if other not in by_name or ol not in case_marks(by_name[other]):
                        problems.append("%s/%s: %s is not a mark of a known case" % (n, k["id"], l))
                    elif names.index(other) > names.index(n):
                        problems.append("%s/%s: %s runs after this case" % (n, k["id"], other))
                    continue
                if l not in marks:
                    problems.append("%s/%s: unknown mark %s" % (n, k["id"], l))
                elif not marks[l]:
                    problems.append("%s/%s: mark %s does not wait" % (n, k["id"], l))
                used.add(l)
            if k["kind"] in ("dc", "dc_rel", "fit", "capture"):
                s, o = k["scale"], k["offset"]
                if s < 0.02:
                    problems.append("%s/%s: scale %g below 20 mV/div" % (n, k["id"], s))
                if not hm.offset_in_range(s, o):
                    problems.append("%s/%s: offset %g out of range at %g V/div" % (n, k["id"], o, s))
            if k["kind"] == "dc" and k["mode"] == "centred" and k["scale"] not in (0.5, 1.0):
                problems.append("%s/%s: centred reading not at 0.5 or 1 V/div" % (n, k["id"]))
            pts = readings_of(k)
            if pts and k.get("clip") == "invalid":
                exempt.append("%s/%s" % (n, k["id"]))
            elif pts:
                for l, e in pts:
                    # Swing checks deliberately centre the guaranteed analog swing rather than the unattainable request.
                    displayed = (hm.ES8_SWING_CENTRE_V * (1 if e > 0 else -1)) if abs(e) > hm.ES8_SWING_V else e
                    m = hm.window_margin(displayed, k["scale"], k["offset"])
                    if m < 0:
                        problems.append("%s/%s: %s at %g V/div offset %g lacks the window margin by %.4f V"
                                        % (n, k["id"], l, k["scale"], k["offset"], -m))
            if k["kind"] == "capture":
                dt = hm.dt_of(k["timebase"], k.get("points", hm.POINTS))
                for ev in k["eval"]:
                    if "es5_map" in ev:
                        spec = ev["es5_map"]
                        if min(spec["pulse_width"], spec["period"] - spec["pulse_width"]) < 5 * dt - 1e-12:
                            problems.append("%s/%s: ES-5 map pulses and gaps need at least five waveform points" % (n, k["id"]))
                    for key in ("pulse_width", "low_width"):
                        if key in ev and 2 * dt > ev[key] / 10.0 + 1e-12:
                            problems.append("%s/%s: %s %g s needs 2 dt <= W/10 (dt %g s)" % (n, k["id"], key, ev[key], dt))
                if k["trigger"]["source"] not in ("CHAN1", "CHAN2"):
                    problems.append("%s/%s: trigger source" % (n, k["id"]))
            chans = [k.get("ch", 1)] + (k.get("channels") or [])
            if not ch2 and any(x == 2 for x in chans) and "ch2" not in c["needs"] and not c.get("es5_jack2"):
                problems.append("%s/%s: reads CH2 without --ch2" % (n, k["id"]))
        for l, w in marks.items():
            if w and l not in used:
                problems.append("%s: wait mark %s used by no check" % (n, l))
    return problems, exempt
