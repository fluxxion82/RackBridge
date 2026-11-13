"""Pure measurement helpers for the hardware test rig (docs/plans/2026-10-28-hil-rig.md, Tolerances).

No scope, no rb_hil, no third-party imports: everything here runs on Python 3.9 and is unit tested on synthetic data.
Voltages in volts, times in seconds. `k` is --tol-scale.
"""

import math
import struct

# ---- Screen geometry and the tolerance table ----

DIVS_V = 8            # vertical divisions: full scale FS = 8 s
WINDOW_DIVS = 3.8     # usable half-window: a reading within 0.2 div of the edge is clipped
DIVS_H = 12           # horizontal divisions
POINTS = 1200         # NORM waveform points on the DS1000Z-E screen
# Only for window planning before a transfer is available. Measured offsets replace this margin at evaluation.
ES8_OFFSET_MARGIN = 0.040
ES8_GAIN_SANITY = 0.08     # transfer guard, never a measurement tolerance
ES8_OFFSET_SANITY_V = 0.10
TRANSFER_REF_V = 5.0
# The output swing the rig relies on (V). The owner's ES-8 out 1 stops at +8.33 V and -7.76 V (a 10 V level and the
# -8.7 V table notes read there); a level beyond the swing is checked as a bound: past the swing, not past the level.
ES8_SWING_V = 7.5
ES8_SWING_CENTRE_V = 8.5  # 1 V/div spans about 4.7 to 12.3 V, including a healthy full 10 V output
GATE_LEVEL = 2.5      # threshold for gates, clocks and edge timing (V)
EDGE_HYSTERESIS = 0.5
ES5_MIN_HIGH_V = 2.0   # Fixed sanity minimum. Midpoint timing needs a clear swing above the near-zero low.
ES5_POINTS = 12000     # RAW memory, not the 1200-point screen decimation
ES5_POINTS_DUAL = 6000  # Per channel with CH1 and CH2 on: the DS1202Z-E halves memory (MDEP 6k, not 12k)
ES5_MAX_WIDTH_TOL = 0.0005  # Refuse a budget this wide; never pass a 1 ms error by widening --tol-scale.


def es5_levels(high, low):
    """Timing levels from the sanity measurements. No ES-8 transfer or nominal high voltage is assumed."""
    if not all(math.isfinite(v) for v in (high, low)) or high < ES5_MIN_HIGH_V or high <= low:
        raise ValueError("high %.4g V must be at least %.3g V and above low %.4g V for reliable timing" % (
            high, ES5_MIN_HIGH_V, low))
    swing = high - low
    scale = next((s for s in (0.5, 1.0, 2.0, 5.0) if swing <= 6 * s), 5.0)
    return {"high": high, "low": low, "minimumHigh": ES5_MIN_HIGH_V, "threshold": (high + low) / 2,
            "hysteresis": 0.1 * swing, "triggerLevel": (high + low) / 2, "scale": scale, "offset": -(high + low) / 2}


def dt_of(tb, points=POINTS):
    """Waveform point spacing at timebase tb (s/div)."""
    return DIVS_H * tb / points


def tol_dc_abs(s, o, k=1.0):
    """DC gain +-3 % of FS, offset +-0.1 div +-2 mV +-1 % of the offset, one LSB (0.04 div)."""
    return k * (0.03 * DIVS_V * s + 0.1 * s + 0.002 + 0.01 * abs(o) + 0.04 * s)


def tol_dc_rel(delta, s, k=1.0):
    """Two readings at one setting: gain on the difference, 0.15 div of quantisation."""
    return k * (0.03 * abs(delta) + 0.15 * s)


def tol_lin_residual(s, k=1.0):
    return k * 0.1 * s


TOL_LIN_SLOPE = 0.03
TOL_LIN_SLOPE_VERIFIED = 0.01


def tol_t_host(rate, buf, tb, k=1.0):
    return k * (buf / rate + 2 * dt_of(tb))


def tol_t_sample(rate, tb, k=1.0):
    return k * (1.0 / rate + 2 * dt_of(tb) + 10e-6)


def tol_period(p, n, tb, k=1.0):
    return k * (0.001 * p + 2 * dt_of(tb) / max(1, n))


def tol_jitter(rate, tb, k=1.0):
    """Max minus min interval: each interpolated edge is within one point of the true one, so each interval is within
    2 dt and the spread of intervals within 4 dt."""
    return k * (2.0 / rate + 4 * dt_of(tb))


def reference_value(r, label):
    v = r.get("value") if r else None
    if r is None or r.get("invalid") or v is None or not math.isfinite(v) or abs(v) >= 9e37:
        raise ValueError("%s reading invalid: %s" % (label, r.get("invalid") or v if r else "missing"))
    return v


def reference_uncertainty(r):
    """Scope.dc() supplies the max-minus-min spread of its five VAVG readings."""
    spread = r.get("spread")
    if spread is None or not math.isfinite(spread) or spread < 0:
        raise ValueError("invalid reference spread: %s" % spread)
    return 0.04 * r["scale"] + spread / 2 + 0.002


def transfer(minus, plus, zero=None, k=1.0):
    """Gain from +/-5 V, offset from fine zero. All transfer guards are fixed, independent of k."""
    vm, vp = reference_value(minus, "minus5"), reference_value(plus, "plus5")
    b = reference_value(zero, "zero")
    g = (vp - vm) / (2 * TRANSFER_REF_V)
    if not 1 - ES8_GAIN_SANITY <= g <= 1 + ES8_GAIN_SANITY:
        raise ValueError("gain %.6g outside 1 +/- %.2f" % (g, ES8_GAIN_SANITY))
    if abs(b) > ES8_OFFSET_SANITY_V:
        raise ValueError("offset %.6g V outside +/- %.2f V" % (b, ES8_OFFSET_SANITY_V))
    um, up, ub = reference_uncertainty(minus), reference_uncertainty(plus), reference_uncertainty(zero)
    tr = {"g": g, "b": b, "spread_minus": minus["spread"], "spread_plus": plus["spread"],
          "spread_zero": zero["spread"], "u_minus": um, "u_plus": up, "u_b": ub,
          "u_g": (um + up) / (2 * TRANSFER_REF_V),
          "zero_datasheet_tol": tol_dc_abs(zero["scale"], zero["offset"]), "verified": False}
    residual = (vp + vm) / 2 - b
    budget = (um + up) / 2 + ub
    tr["linearity"] = {"midpoint": (vp + vm) / 2, "residual": residual, "tol": budget}
    if abs(residual) > budget:
        raise ValueError("zero/linearity residual %.6g V exceeds %.6g V" % (residual, budget))
    return tr


def verify_transfer(tr, references):
    """Verify only the demonstrated V/div settings. A datasheet-sized systematic error selects fallback."""
    checks = []
    for e, r in references:
        setting = "%g V at %g V/div offset %g V" % (e, r["scale"], r["offset"])
        v = reference_value(r, setting)
        expected = transferred(e, tr)
        tol = transfer_uncertainty(e, tr) + 0.04 * r["scale"] + 0.005 * abs(e)
        datasheet = tol_dc_abs(r["scale"], r["offset"])
        # The residual contains uncertainty from both readings: U(e) propagates the references' repeatability,
        # while b also carries the fine zero reading's systematic datasheet allowance. All guards are unscaled.
        abort_tol = datasheet + transfer_uncertainty(e, tr) + tr["zero_datasheet_tol"]
        residual = v - expected
        if abs(residual) > abort_tol:
            raise ValueError("consistency %s: residual %.6g V exceeds fixed abort budget %.6g V" % (setting, residual, abort_tol))
        verified = abs(residual) <= tol
        checks.append({"level": e, "scale": r["scale"], "offset": r["offset"], "measured": v,
                       "expected": expected, "residual": residual, "tol": tol, "datasheetTol": datasheet, "abortTol": abort_tol,
                       "verified": verified, "mode": "verified" if verified else "datasheet"})
    scales = {r["scale"] for r in checks}
    verified = sorted(s for s in scales if all(r["verified"] for r in checks if r["scale"] == s))
    return dict(tr, consistency=checks, verified_scales=verified,
                unverified_scales=sorted(scales - set(verified)), verified=bool(checks) and len(verified) == len(scales))


def scale_verified(tr, scale):
    """A channel-wide flag cannot verify a V/div that was never measured."""
    return tr is not None and scale in tr.get("verified_scales", [])


def channel_transfer(ctx, ch):
    return (ctx.get("transfers") or {}).get(str(ch))


def transferred(e, tr):
    return tr["g"] * e + tr["b"] if tr else e


def transfer_uncertainty(e, tr, k=1.0):
    """Fine-zero offset uncertainty plus gain uncertainty, including extrapolation beyond +/-5 V."""
    return k * (tr["u_b"] + abs(e) * tr["u_g"]) if tr else 0.0


def transfer_gain_uncertainty(tr, k=1.0):
    return k * tr["u_g"] if tr else 0.0


def tol_dc_abs_level(e, s, o, k=1.0, tr=None):
    """Datasheet tolerance until cross-setting verification passes, then use the verified transfer budget."""
    return scope_dc_tolerance(e, s, o, k, tr) + transfer_uncertainty(e, tr, k)


def scope_dc_tolerance(e, s, o, k=1.0, tr=None):
    if scale_verified(tr, s):
        return k * (0.04 * s + 0.005 * abs(e) + 0.1 * s + 0.002 + 0.01 * abs(o))
    return tol_dc_abs(s, o, k)


def tol_slew(e, tb, k=1.0):
    return k * (0.05 * e + 2 * dt_of(tb))


def window_margin(expect, s, o, tr=None, k=1.0):
    """Usable window less the transformed displayed value and its tolerance.

    Before measuring the transfer, reserve ES8_OFFSET_MARGIN for window planning. Once measured, its offset and
    reference uncertainty replace that allowance. A negative margin makes a clipped reading invalid, not a fail.
    """
    need = tol_dc_abs_level(expect, s, o, k, tr) + (ES8_OFFSET_MARGIN if tr is None else 0)
    return WINDOW_DIVS * s - abs(transferred(expect, tr) + o) - need


def offset_in_range(s, o):
    """The DS1000Z-E offset range at 1x, with 0.1 V spare below 500 mV/div."""
    return abs(o) <= (1.9 if s < 0.5 else 100.0)


def clipped(vmax, vmin, s, o):
    """VMAX/VMIN within 0.2 div of the screen edge (or the scope's invalid marker)."""
    if vmax is None or vmin is None:
        return True
    if abs(vmax) >= 9e37 or abs(vmin) >= 9e37:
        return True
    lim = WINDOW_DIVS * s
    return vmax + o >= lim or vmin + o <= -lim


# ---- Levels (engine/include/rackbridge/pitch.h) ----

def f32(x):
    """Round to a C float, as the engine stores levels and tables."""
    return struct.unpack("f", struct.pack("f", float(x)))[0]


def clamp(x, lo, hi):
    return lo if x < lo else (hi if x > hi else x)


def out_volts(fraction, scale=1.0, offset=0.0):
    """A trimmed level at the ES-8 output (engine/src/renderer.cpp writeFrame)."""
    return 10.0 * clamp(fraction * scale + offset, -1.0, 1.0)


def raw_volts(fraction):
    """A raw level (a table voice's pitch): the trim is skipped (renderer.cpp:371)."""
    return 10.0 * clamp(fraction, -1.0, 1.0)


def linear_pitch(note, octave=0, fine=0.0, bend=0.0):
    """Linear 1 V/oct as a fraction of full scale: pitchNote + linearPitch (pitch.h)."""
    n = float(note) + 12.0 * octave + fine / 100.0 + bend
    return f32((n - 60) * 0.1 / 12.0)


def bend_st(b14, rng):
    """Semitones of bend: bridge/src/voice_producer.cpp:189, (v14 - 8192) / 8192 * bendRange."""
    return float(b14 - 8192) / 8192.0 * rng


CV_RANGES = ("pm5", "0to5", "0to10", "pm10")


def cv_fraction(v01, rng):
    """pitch.h cvFraction: value01 clamped to [0, 1]."""
    v = clamp(v01, 0.0, 1.0)
    if rng == "pm5":
        return f32(v - 0.5)
    if rng == "0to5":
        return f32(v * 0.5)
    if rng == "0to10":
        return f32(v)
    if rng == "pm10":
        return f32(v * 2.0 - 1.0)
    raise ValueError("unknown CV range %r" % rng)


def velocity_cv(v, rng="5v"):
    v = int(clamp(v, 0, 127))
    return f32(v / 127.0 * (0.8 if rng == "8v" else 0.5))


def mod_cv(v):
    v = int(clamp(v, 0, 127))
    return f32(v / 127.0 * 0.5)


GATE_FRACTION = 0.5   # renderer.cpp setGate: 5 V on a +-10 V output, trimmed


# ---- Silent Way tables (engine/src/calibration_format.cpp, engine/src/pitch.cpp) ----

TABLE_NOTES = 128


def parse_silentway(text):
    """silentway::parse: header, "version: 1", then "<note> <fraction>" lines. Returns {note: fraction (float32)}."""
    lines = text.split("\n")

    def trim(s):
        return s.rstrip("\r \t")

    if len(lines) < 1 or trim(lines[0]) != "Silent Way Calibration Data":
        raise ValueError("not a Silent Way calibration file (header)")
    if len(lines) < 2 or trim(lines[1]) != "version: 1":
        raise ValueError("unsupported version (only version: 1)")
    out = {}
    for i, line in enumerate(lines[2:], start=3):
        line = trim(line)
        if not line:
            continue
        p = line.lstrip(" \t")
        j = 0
        while j < len(p) and p[j].isdigit():
            j += 1
        if j == 0 or j >= len(p) or p[j] not in " \t":
            raise ValueError("line %d: expected \"<note> <fraction>\"" % i)
        note = int(p[:j])
        if note >= TABLE_NOTES:
            raise ValueError("line %d: note out of range" % i)
        rest = p[j:].lstrip(" \t")
        try:
            cv = float(rest)
        except ValueError:
            raise ValueError("line %d: expected \"<note> <fraction>\"" % i)
        if not math.isfinite(cv) or cv < -1.5 or cv > 1.5:
            raise ValueError("line %d: value is not a fraction of full scale" % i)
        out[note] = f32(cv)
    return out


def filled(present):
    """CalibrationTable::filled (engine/src/pitch.cpp:20-46): gaps interpolated between present neighbours, each end
    extrapolated along its two nearest present notes; one note gives a flat table; none gives Linear."""
    cv = [0.0] * TABLE_NOTES
    notes = sorted(n for n in present if 0 <= n < TABLE_NOTES)
    if not notes:
        return [linear_pitch(i) for i in range(TABLE_NOTES)]
    first, last = notes[0], notes[-1]
    if first == last:
        return [present[first]] * TABLE_NOTES
    prev = first
    for i in notes[1:]:
        for k in range(prev, i + 1):
            cv[k] = f32(present[prev] + (present[i] - present[prev]) * f32(k - prev) / f32(i - prev))
        prev = i
    second, second_last = notes[1], notes[-2]
    s0 = f32((present[second] - present[first]) / float(second - first))
    for k in range(0, first):
        cv[k] = f32(present[first] - s0 * float(first - k))
    s1 = f32((present[last] - present[second_last]) / float(last - second_last))
    for k in range(last + 1, TABLE_NOTES):
        cv[k] = f32(present[last] + s1 * float(k - last))
    return cv


# ---- Waveform analysis ----

def _interp(t0, v0, t1, v1, level):
    if v1 == v0:
        return t1
    return t0 + (level - v0) * (t1 - t0) / (v1 - v0)


def edges(times, volts, level=GATE_LEVEL, hysteresis=EDGE_HYSTERESIS):
    """[(t, rising)] with a Schmitt trigger at level +- hysteresis/2; each edge interpolated at `level`."""
    hi, lo = level + hysteresis / 2.0, level - hysteresis / 2.0
    out = []
    state = None
    last_edge_idx = 0
    for i, v in enumerate(volts):
        if state is None:
            if v >= hi:
                state = True
            elif v <= lo:
                state = False
            continue
        if (not state and v >= hi) or (state and v <= lo):
            rising = not state
            j = i
            while j > last_edge_idx + 1 and ((volts[j - 1] >= level) if rising else (volts[j - 1] <= level)):
                j -= 1
            t = _interp(times[j - 1], volts[j - 1], times[j], volts[j], level) if j >= 1 else times[j]
            out.append((t, rising))
            state = rising
            last_edge_idx = i
    return out


def widths(edge_list, high=True):
    """Pulse widths: rising -> falling when high, falling -> rising otherwise."""
    out = []
    for (t0, r0), (t1, r1) in zip(edge_list, edge_list[1:]):
        if r0 == high and r1 != high:
            out.append(t1 - t0)
    return out


def periods(edge_list):
    rises = [t for t, r in edge_list if r]
    return [b - a for a, b in zip(rises, rises[1:])]


def cross_time(times, volts, level, after=None, direction=None):
    """The first crossing of `level` at or after `after` (direction +1 rising, -1 falling, None either)."""
    for i in range(1, len(volts)):
        if after is not None and times[i] < after:
            continue
        a, b = volts[i - 1] - level, volts[i] - level
        if (a < 0 <= b) and direction in (None, 1):
            return _interp(times[i - 1], volts[i - 1], times[i], volts[i], level)
        if (a > 0 >= b) and direction in (None, -1):
            return _interp(times[i - 1], volts[i - 1], times[i], volts[i], level)
    return None


def plateau(volts, n=50, end=False):
    seg = volts[-n:] if end else volts[:n]
    s = sorted(seg)
    return s[len(s) // 2] if s else None


def rise_time(times, volts, v0=None, v1=None):
    """10-90 % time of a step from v0 to v1 (each defaults to the waveform's end plateaus). The 90 % point is the
    first time the trace reaches it; the 10 % point is the last crossing before that, so noise near the start does
    not lengthen the result."""
    if v0 is None:
        v0 = plateau(volts)
    if v1 is None:
        v1 = plateau(volts, end=True)
    if v0 is None or v1 is None or v1 == v0:
        return None
    up = v1 > v0
    l10, l90 = v0 + 0.1 * (v1 - v0), v0 + 0.9 * (v1 - v0)
    i90 = None
    for i in range(1, len(volts)):
        if (volts[i] >= l90) if up else (volts[i] <= l90):
            i90 = i
            break
    if i90 is None:
        return None
    t90 = _interp(times[i90 - 1], volts[i90 - 1], times[i90], volts[i90], l90)
    t10 = None
    for i in range(i90, 0, -1):
        a, b = volts[i - 1], volts[i]
        if (a <= l10 <= b) if up else (a >= l10 >= b):
            t10 = _interp(times[i - 1], a, times[i], b, l10)
            break
    if t10 is None:
        return None
    return t90 - t10


def fit(xs, ys):
    """Least squares line: (slope, intercept, max |residual|)."""
    n = len(xs)
    if n < 2:
        raise ValueError("fit needs two points")
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    sxy = sum((x - mx) * (y - my) for x, y in zip(xs, ys))
    slope = sxy / sxx
    icpt = my - slope * mx
    res = max(abs(y - (slope * x + icpt)) for x, y in zip(xs, ys))
    return slope, icpt, res


# ---- Evaluation ----

def _res(ok, measured=None, expected=None, tol=None, note=""):
    return {"pass": ok, "measured": measured, "expected": expected, "tol": tol, "note": note}


def _timing_tol(ev_tol, tb, ctx):
    k = ctx.get("tol_scale", 1.0)
    rate = ctx.get("rate") or 44100.0
    if ev_tol == "sample" or ctx.get("render_order") == "after-host":
        return tol_t_sample(rate, tb, k), "sample"
    return tol_t_host(rate, ctx.get("buffer") or 512, tb, k), "host timing to one buffer"


def _eval_dc(check, r, ctx):
    k = ctx.get("tol_scale", 1.0)
    s, o, nominal = check["scale"], check["offset"], check["expect"]
    tr = channel_transfer(ctx, check["ch"])
    if check.get("es5_high"):
        if r is None or r.get("invalid"):
            return _res(None, None, ES5_MIN_HIGH_V, None, "no reading" if r is None else r["invalid"])
        v = r.get("value")
        if v is None or not math.isfinite(v) or abs(v) >= 9e37:
            return _res(None, v, ES5_MIN_HIGH_V, None, "invalid ES-5 high reading")
        return _res(v >= ES5_MIN_HIGH_V, v, ES5_MIN_HIGH_V, None,
                    "ES-5 hardware high recorded; timing minimum %.3g V" % ES5_MIN_HIGH_V)
    if check.get("absolute_nominal"):
        # Check the trimmed physical voltage against nominal, without subtracting or dividing out its error.
        tol = scope_dc_tolerance(nominal, s, o, k, tr)
        mode = "verified" if scale_verified(tr, s) else "datasheet"
        if r is None or r.get("invalid"):
            return _res(None, None, nominal, tol, "no reading" if r is None else r["invalid"])
        error = r["value"] - nominal
        return _res(abs(error) <= tol, r["value"], nominal, tol,
                    "error %+.6g V; %s tolerance %.6g V" % (error, mode, tol))
    e = transferred(nominal, tr)
    tol = tol_dc_abs_level(nominal, s, o, k, tr)
    # Reference collection does not compare against nominal a second time: transfer()/verify_transfer() enforce
    # fixed gain, offset, linearity and per-setting budgets after all reference readings are available.
    reference = check.get("transfer_reference") or check.get("consistency_reference")
    if reference:
        tol = tol_dc_abs(s, o)
    if r is None:
        return _res(None, None, e, tol, "no reading")
    if r.get("invalid"):
        why = r["invalid"]
        if why.startswith("clipped"):
            fb = r.get("fallback")
            if check.get("mode") == "centred" and fb is not None:
                if fb.get("invalid"):
                    return _res(None, None, e, tol, "%s; 5 V/div reading %s" % (why, fb["invalid"]))
                ftol = tol_dc_abs_level(nominal, 5.0, 0.0, k, tr)
                if abs(fb["value"] - e) > ftol:
                    return _res(False, fb["value"], e, ftol, "%s; 5 V/div reads %.3f V" % (why, fb["value"]))
                return _res(None, fb["value"], e, tol, "%s; 5 V/div reads %.3f V (within its tolerance)" % (why, fb["value"]))
            if check.get("mode") == "fixed" and window_margin(nominal, s, o, tr, k) >= 0:
                return _res(False, r.get("value"), e, tol, "out of window (%s)" % why)
        return _res(None, r.get("value"), e, tol, why)
    v = r["value"]
    if reference:
        return _res(True, v, e, tol, "reference collected; evaluated by fixed transfer guards")
    if abs(e) > ES8_SWING_V:
        sv = v if e > 0 else -v
        # The lower limit's uncertainty belongs to the guaranteed swing, not the larger requested level.
        lower_tol = tol_dc_abs_level(ES8_SWING_V if e > 0 else -ES8_SWING_V, s, o, k, tr)
        lower, upper = ES8_SWING_V - lower_tol, abs(e) + tol
        result = _res(lower <= sv <= upper, v, e, tol,
                      "beyond the ES-8 swing: magnitude between %.4f V and %.4f V" % (lower, upper))
        result["bounds"] = {"lower": lower, "upper": upper, "lowerTol": lower_tol}
        return result
    return _res(abs(v - e) <= tol, v, e, tol, "")


def _endpoint_invalid(check, r, expect, tr=None, k=1.0):
    """None when the endpoint is usable, else (pass, note) for the dc_rel check."""
    if r is None:
        return None, "no reading"
    why = r.get("invalid")
    if not why:
        return "ok", ""
    if why.startswith("clipped") and check.get("clip") != "invalid" and window_margin(expect, check["scale"], check["offset"], tr, k) >= 0:
        return False, "out of window (%s)" % why
    return None, why


def _eval_dc_rel(check, data, ctx):
    k = ctx.get("tol_scale", 1.0)
    s = check["scale"]
    tr = channel_transfer(ctx, check["ch"])
    nominal = check["expect_delta"]
    d = (tr["g"] if tr else 1) * nominal
    tol = tol_dc_rel(d, s, k) + transfer_gain_uncertainty(tr, k) * abs(nominal)
    ra, rb = data.get("a"), data.get("b")
    for name, r, ex in (("a", ra, check["expect_a"]), ("b", rb, check["expect_a"] + nominal)):
        st, note = _endpoint_invalid(check, r, ex, tr, k)
        if st != "ok":
            label = check[name]
            if r is None and ":" in label:
                note = "%s did not run or was not read" % label.split(":")[0]
            return _res(st if st is False else None, None, d, tol, "%s (%s)" % (note, label))
    delta = rb["value"] - ra["value"]
    return _res(abs(delta - d) <= tol, delta, d, tol, "")


def _eval_fit(check, data, ctx):
    k = ctx.get("tol_scale", 1.0)
    s = check["scale"]
    tr = channel_transfer(ctx, check["ch"])
    expected = (tr["g"] if tr else 1) * check["slope"]
    xs, ys = [], []
    verified = scale_verified(tr, s)
    for label, x, _e in check["points"]:
        r = data.get(label)
        if r is None or r.get("invalid"):
            return _res(None, None, expected, None, "point %s: %s" % (label, "no reading" if r is None else r["invalid"]))
        verified = verified and scale_verified(tr, r.get("scale", s))
        xs.append(x)
        ys.append(r["value"])
    slope, icpt, res = fit(xs, ys)
    slope_fraction = TOL_LIN_SLOPE_VERIFIED if verified else TOL_LIN_SLOPE
    stol = slope_fraction * k * abs(expected) + transfer_gain_uncertainty(tr, k) * abs(check["slope"])
    rtol = tol_lin_residual(s, k)
    ok = abs(slope - expected) <= stol and res <= rtol
    return _res(ok, {"slope": slope, "intercept": icpt, "residual": res}, expected,
                {"slope": stol, "residual": rtol}, "")


def _wf(data, ch):
    return (data.get("waveforms") or {}).get("CHAN%d" % ch if isinstance(ch, int) else ch)


def _es5_width_tol(check, ev_tol, dt, ctx):
    if ev_tol == "host" and ctx.get("render_order") != "after-host":
        return None, "ES-5 sub-ms host timing requires after-host render order"
    tol = ctx.get("tol_scale", 1.0) * (1 / (ctx.get("rate") or 44100) + 2 * dt + 10e-6)
    if tol >= ES5_MAX_WIDTH_TOL:
        return None, "ES-5 width budget %.6g s is too wide for 1 ms fault detection" % tol
    return tol, "sample; actual point spacing %.6g s" % dt


def _eval_es5_map(check, spec, times, volts, es, data, ctx, dt):
    """Count the complete slot, including silent captures; widths are relative to measured edges."""
    tol, why = _es5_width_tol(check, "host", dt, ctx)
    expected = spec["slot"] if spec["slot"] == spec["jack"] else 0
    if tol is None:
        return _res(None, None, expected, None, why)
    if not times:
        return _res(None, None, expected, tol, "empty ES-5 slot capture")
    rises = [i for i, (_, up) in enumerate(es) if up]
    complete = volts[0] < check.get("edge_level", GATE_LEVEL) and volts[-1] < check.get("edge_level", GATE_LEVEL)
    widths = []
    for i in rises:
        if i + 1 >= len(es) or es[i + 1][1]:
            complete = False
            continue
        width = es[i + 1][0] - es[i][0]
        widths.append({"slot": spec["slot"], "width": width, "requested": spec["pulse_width"],
                       "error": width - spec["pulse_width"]})
    worst = max((w["error"] for w in widths), key=abs, default=0.0)
    ok = len(rises) == expected and complete and abs(worst) <= tol
    measured = {"slot": spec["slot"], "count": len(rises), "widths": widths, "widthError": worst}
    note = "slot %d: %d pulses; expected %d" % (spec["slot"], len(rises), expected)
    if not complete:
        note += "; incomplete pulse"
    return _res(ok, measured, expected, tol, note)


def _eval_capture_part(check, ev, data, ctx):
    k = ctx.get("tol_scale", 1.0)
    tb = check["timebase"]
    dt = dt_of(tb)
    rate = ctx.get("rate") or 44100.0
    wf = _wf(data, check["ch"])
    if wf is None:
        return _res(None, None, None, None, "no waveform")
    t, v = wf["times_s"], wf["voltages_v"]
    if check.get("es5_timing"):
        required = check.get("points", ES5_POINTS)
        if len(t) < required or len(t) != len(v):
            return _res(None, None, None, None, "ES-5 timing requires a %d-point waveform" % required)
        intervals = [b - a for a, b in zip(t, t[1:])]
        if not all(math.isfinite(x) and x > 0 for x in intervals):
            return _res(None, None, None, None, "invalid waveform spacing")
        dt = max(intervals)
        if dt >= 0.00025:
            return _res(None, None, None, None, "waveform spacing too coarse to resolve a 1 ms dip")
        # The host and force command share CLOCK_MONOTONIC. Include USB uncertainty and 20 ms at each boundary
        # before treating silence as evidence that a pulse/dip is absent. Applies to map AND retrigger windows.
        if data.get("stimulusWindow"):
            first, last = data["stimulusWindow"]
            start, end = data["force_start_ns"], data["force_end_ns"]
            if first < end + (t[0] + 0.02) * 1e9 or last > start + (t[-1] - 0.02) * 1e9:
                return _res(None, None, None, None, "ES-5 %s stimulus is not fully on screen" % check["id"])
    level = ev.get("level", check.get("edge_level", check["trigger"]["level"] if check["trigger"]["source"] == "CHAN%d" % check["ch"] else GATE_LEVEL))
    es = edges(t, v, level, check.get("hysteresis", EDGE_HYSTERESIS))
    if "es5_map" in ev:
        return _eval_es5_map(check, ev["es5_map"], t, v, es, data, ctx, dt)
    if "pulse_width" in ev or "low_width" in ev:
        high = "pulse_width" in ev
        w = ev["pulse_width"] if high else ev["low_width"]
        tol, mode = (_es5_width_tol(check, ev.get("tol", "sample"), dt, ctx) if check.get("es5_timing") else
                     _timing_tol(ev.get("tol", "sample"), tb, ctx))
        if tol is None:
            return _res(None, None, w, None, mode)
        if check.get("es5_timing") and not check.get("force_trigger"):
            # RAW trigger zero and the interpolated crossing can differ by several RAW samples (13-250 us in
            # es5b). Associate the nearest edge within two SCREEN points. This is not a width error allowance:
            # the edge-to-edge width still uses the much finer actual RAW dt above.
            association = 2 * dt_of(tb)
            start = sorted((i for i, (te, r) in enumerate(es) if r == high and abs(te) <= association),
                           key=lambda i: abs(es[i][0]))
        else:
            # ES-8 keeps its original rule; forced ES-5 windows look for the dip after the stimulus begins.
            start = [i for i, (te, r) in enumerate(es) if r == high and te >= -2 * dt]
        if not start or start[0] + 1 >= len(es):
            if not high and check.get("es5_timing"):
                return _res(False, None, w, tol, "required 1 ms retrigger dip absent or incomplete in the forced waveform")
            return _res(False, None, w, tol, "no complete %s pulse on screen (%d edges)" % ("high" if high else "low", len(es)))
        i = start[0]
        m = es[i + 1][0] - es[i][0]
        note = "" if mode == "sample" else mode
        part = _res(abs(m - w) <= tol, m, w, tol, note)
        if not high and "dip_below" in ev:
            lo = min(vv for tt, vv in zip(t, v) if es[i][0] <= tt <= es[i + 1][0]) if m > 0 else None
            if lo is None or lo >= ev["dip_below"]:
                part["pass"] = False
                part["note"] = (note + "; " if note else "") + "dip minimum %s V not below %.2f V" % (lo, ev["dip_below"])
        return part
    if "min_after" in ev:
        t0, t1 = ev["min_after"]
        seg = [vv for tt, vv in zip(t, v) if t0 <= tt <= t1]
        if not seg:
            return _res(None, None, ev["above"], None, "window not on screen")
        m = min(seg)
        return _res(m > ev["above"], m, ev["above"], None, "minimum over [%g, %g] s" % (t0, t1))
    if "rising_edges" in ev:
        rises = [te for te, r in es if r]
        n = ev["rising_edges"]
        ok = len(rises) == n
        note = "%d rising edges" % len(rises)
        tol = None
        if ok and "interval" in ev and n >= 2:
            tol, mode = _timing_tol(ev.get("tol", "sample"), tb, ctx)
            ivs = [b - a for a, b in zip(rises, rises[1:])]
            worst = max(ivs, key=lambda x: abs(x - ev["interval"]))
            ok = abs(worst - ev["interval"]) <= tol
            note += "" if mode == "sample" else "; " + mode
            return _res(ok, worst, ev["interval"], tol, note)
        return _res(ok, len(rises), n, None, note)
    if "period" in ev:
        p = ev["period"]
        rises = [te for te, r in es if r]
        if len(rises) < 3:
            return _res(False, None, p, None, "%d rising edges" % len(rises))
        n = len(rises) - 1
        mean = (rises[-1] - rises[0]) / n
        tol = tol_period(p, n, tb, k)
        ok = abs(mean - p) <= tol
        ivs = [b - a for a, b in zip(rises, rises[1:])]
        meas = {"mean": mean, "n": n}
        note = "%d periods" % n
        if ev.get("jitter"):
            jit = max(ivs) - min(ivs)
            jtol = tol_jitter(rate, tb, k)
            meas["jitter"] = jit
            ok = ok and jit <= jtol
            note += "; jitter tol %.6f s; bufferFrames %s" % (jtol, ctx.get("buffer"))
        return _res(ok, meas, p, tol, note)
    if "rise_time" in ev or "rise_max" in ev:
        m = rise_time(t, v, ev.get("v0"), ev.get("v1"))
        if m is None:
            return _res(False, None, ev.get("rise_time", ev.get("rise_max")), None, "no 10-90 % rise on screen")
        if "rise_time" in ev:
            tol = tol_slew(ev["rise_time"], tb, k)
            return _res(abs(m - ev["rise_time"]) <= tol, m, ev["rise_time"], tol, "")
        return _res(m < ev["rise_max"], m, ev["rise_max"], None, "upper bound")
    if "extremes" in ev:
        # M5: a waveform's highest and lowest point on screen (an LFO's amplitude), each within the DC tolerance of the
        # check's scale and offset.
        x = ev["extremes"]
        hi, lo = max(v), min(v)
        tol = tol_dc_abs(check["scale"], check["offset"], k)
        ok = abs(hi - x["max"]) <= tol and abs(lo - x["min"]) <= tol
        return _res(ok, {"max": hi, "min": lo}, {"max": x["max"], "min": x["min"]}, tol, "screen maximum and minimum")
    if "interval" in ev:
        # M5: the time from the first crossing of one level to the next crossing of another after it (an envelope's
        # attack or decay between its 10 % and 90 % levels), each [level, direction +1 rising / -1 falling]. The levels
        # are volts at the jack; the channel's measured transfer (when the run has one) maps them onto the scope's
        # volts first, as for a DC level, so the ES-8's gain and offset do not move the crossings.
        x = ev["interval"]
        tr = channel_transfer(ctx, check["ch"])
        (la, da), (lb, db) = x["from"], x["to"]
        la, lb = transferred(la, tr), transferred(lb, tr)
        ta = cross_time(t, v, la, None, da)
        tb_ = cross_time(t, v, lb, ta, db) if ta is not None else None
        if ta is None or tb_ is None:
            return _res(False, None, x["expect"], None, "no crossing (%s V: %s, %s V: %s)" % (la, ta, lb, tb_))
        tol = tol_slew(x["expect"], tb, k)
        m = tb_ - ta
        return _res(abs(m - x["expect"]) <= tol, m, x["expect"], tol, "%g V to %g V" % (la, lb))
    if "order" in ev:
        o = ev["order"]
        w1, w2 = _wf(data, o["first"]), _wf(data, o["then"])
        if w1 is None or w2 is None:
            return _res(None, None, None, None, "missing waveform")
        t1 = cross_time(w1["times_s"], w1["voltages_v"], o["first_level"])
        t2 = cross_time(w2["times_s"], w2["voltages_v"], o["then_level"], direction=1)
        if t1 is None or t2 is None:
            return _res(False, None, None, None, "no crossing (%s %s, %s %s)" % (o["first"], t1, o["then"], t2))
        if "lead_s" in o:
            tol = tol_t_sample(rate, tb, k)
            lead = t2 - t1
            return _res(abs(lead - o["lead_s"]) <= tol, lead, o["lead_s"], tol, "%s leads %s" % (o["first"], o["then"]))
        lag = t1 - t2
        if "min_lag_s" in o:   # optional lower bound: a follower (loop-delay's out 1) cannot cross before its source
            return _res(o["min_lag_s"] <= lag <= o["max_lag_s"], lag, o["max_lag_s"], None,
                        "%s crossing minus %s crossing, bounds [%g, %g] s" % (o["first"], o["then"], o["min_lag_s"], o["max_lag_s"]))
        return _res(lag <= o["max_lag_s"], lag, o["max_lag_s"], None, "%s crossing minus %s crossing, upper bound" % (o["first"], o["then"]))
    raise ValueError("unknown capture evaluation %r" % ev)


def _eval_capture(check, data, ctx):
    if data is None:
        return _res(None, None, None, None, "not captured")
    if data.get("invalid"):
        return _res(None, None, None, None, data["invalid"])
    parts = [_eval_capture_part(check, ev, data, ctx) for ev in check["eval"]]
    if any(p["pass"] is False for p in parts):
        ok = False
    elif any(p["pass"] is None for p in parts):
        ok = None
    else:
        ok = True
    out = _res(ok, [p["measured"] for p in parts], [p["expected"] for p in parts], [p["tol"] for p in parts],
               "; ".join(p["note"] for p in parts if p["note"]))
    out["parts"] = parts
    return out


def _eval_summary(check, data, ctx):
    exit_code = data.get("exit")
    done = data.get("done") or {}
    delta = done.get("delta") or {}
    meas = {"exit": exit_code, "delta": delta, "skips": done.get("skips"), "overruns": done.get("overruns")}
    fails = []
    if exit_code != 0:
        fails.append("rb_hil exit %s" % exit_code)
    if not delta:
        fails.append("no done.delta")
    for key in ("dropped", "overflow", "pushFailures"):
        if delta.get(key, 0) != 0:
            fails.append("%s %s" % (key, delta[key]))
    if done.get("overruns"):
        fails.append("overruns %s" % done["overruns"])
    notes = []
    if ctx.get("render_order") == "after-host":
        for key in ("late", "lateAnchors"):
            if delta.get(key, 0) != 0:
                fails.append("%s %s" % (key, delta[key]))
    else:
        notes.append("render order %s: late %s, lateAnchors %s reported only" % (ctx.get("render_order"), delta.get("late"), delta.get("lateAnchors")))
    if data.get("skips_outside"):
        notes.append("%d skip(s) outside every capture window" % data["skips_outside"])
    return _res(not fails, meas, None, None, "; ".join(fails + notes))


def _eval_diff(check, data, ctx):
    a, b = data.get("a"), data.get("b")
    if a is None or b is None or a.get("invalid") or b.get("invalid"):
        return _res(True, None, None, None, "reported only: a reading is missing")
    return _res(True, a["value"] - b["value"], None, None, "reported only (CH%s minus CH%s)" % (check["ch"], check.get("ch_b", 2)))


def evaluate(check, data, ctx=None):
    """A check's result: {"pass": True|False|None (invalid), "measured", "expected", "tol", "note"}."""
    ctx = ctx or {}
    kind = check["kind"]
    if kind == "dc":
        return _eval_dc(check, data, ctx)
    if kind == "dc_rel":
        return _eval_dc_rel(check, data or {}, ctx)
    if kind == "fit":
        return _eval_fit(check, data or {}, ctx)
    if kind == "capture":
        return _eval_capture(check, data, ctx)
    if kind == "summary":
        return _eval_summary(check, data or {}, ctx)
    if kind == "diff":
        return _eval_diff(check, data or {}, ctx)
    raise ValueError("unknown check kind %r" % kind)


# ---- M7 Task 15a: the phase-D timing case (Gate D's two tiers, Decision 36) ----
#
# Fail-closed by construction, one steady run per evaluation. A run's raw evidence (the offsets with their capture times,
# the requested edge count, the capture's pulse counts, the run's start and end, the plug-in's timestamped snapshots of
# one instance, the configuration and, on the native path, rb_hil's own outcome) goes through _validate(), the one
# validator: validate_timing() wraps evidence that passed it in a frozen TimingEvidence, and judge_timing() runs the same
# validator again on it before judging, so no record reaches the rules unvalidated. Anything missing, mistyped,
# non-finite, out of order, outside the run, from another instance, not covered by snapshots or too short is named and
# the verdict is "incomplete"; rb_hil's faults, errors, exit status and missing done event, and missing or duplicated
# clock edges, are definite failures ("fail") either way. Every judged interval is checked on its own: an increment fails
# even if a later reset hides it, and a counter going down fails. A restart, a hold beyond the held-fraction rule or a
# generation change inside the window fails the run; a deliberate restart (checklist T7) is checked by evaluate_restart(),
# which selects its snapshots with the same _window().
# Times in milliseconds unless named otherwise.

import json as _json
from dataclasses import dataclass as _dataclass

CLICK_LEVEL = 0.3            # V: the click's threshold on CH1 (Task 15a fixes 10: the click reaches CH1 at about 0.6 V
                             # through the Clarett's monitor knob at normal volume, Gate D T1; 0.5 V left 0.6 V as the
                             # Schmitt trigger's upper level)
HOST_CLICK_S = 0.050         # rb_hil's click (hil_case.h kClickMs): at least two sweep points at every tempo the sweep
                             # timebases cover (Gate D T1: 1 ms clicks were lost between the 10 ms points)
CLICK_HYSTERESIS = 0.2
CLICK_SCOPE = (1.0, -3.0)    # CH1 V/div and offset: -1 .. +7 V on screen
EDGE_SCOPE = (1.0, -2.5)     # CH2: the clock's 0 / 5 V gate
MAX_EDGE_OFFSET_S = 0.1      # pairing reach between a click and its edge (clicks are 0.5 s apart at 120 BPM)
TIMING_TIMEBASES = (0.0005, 0.001, 0.002, 0.005, 0.01, 0.02, 0.05)
SHIP_P2P_MS, SHIP_RESIDUAL_MS, SHIP_AGREE_MS = 0.5, 0.2, 0.2
DIAG_RMS_MS, DIAG_P2P_MS, DIAG_RESIDUAL_MS = 0.025, 0.050, 0.1
TIMING_WARMUP_S = 1.0        # the first second: its last snapshot is the baseline
BASELINE_BEFORE_S = 1.5      # a snapshot this long before the start may be the baseline; one after the warm-up never is
MAX_GAP_S = 2.5              # snapshots come one a second: a gap over 2.5 intervals leaves losses, breaks and holds
                             # unassessable, so the evidence is incomplete
HELD_MAX_FRACTION = 0.01     # held in more than 1 % of the snapshots after the first lock fails
REVIEW_TAIL = 0.01           # the review threshold: the smallest n whose Poisson tail is under 1 %
# Pulse-count evidence (Task 15a fixes 5): the jitter captures sample whichever click the scope's cadence meets, so they
# cannot show a clock that skips beats. Long single sweeps of at least PULSE_SWEEP_BEATS consecutive beats count CH1's
# clicks and CH2's clock edges: equal in number, strictly alternating click, edge (each edge within MAX_EDGE_OFFSET_S of
# its click), every click-to-click and edge-to-edge interval within PULSE_INTERVAL_TOLERANCE of a beat. The sweeps cover
# at least PULSE_COVERAGE of the judged span; less, or none, is incomplete evidence. A sweep is a plain (normal, not peak
# detect) record of PULSE_SWEEP_POINTS points per channel, RAW memory with both channels on (2 ms at 120 BPM: a 5 ms gate
# is two or three points, a 50 ms click twenty-five). Peak detect is not used (GD-3 rerun, Gate D T1): its record holds
# the minimum and the maximum of an interval in neighbouring points, so a rise can read high, low, high (every second
# click read twice), and smoothing that away hides a real doubled gate up to 44 ms apart. The resolution is the point
# spacing: two gates closer than pulse_resolved_spacing_s() may merge in a sweep, where the jitter captures' window
# covers them on the beats they sample; farther apart they are counted in every sweep.
PULSE_SWEEP_BEATS = 16
PULSE_SWEEP_POINTS = ES5_POINTS_DUAL   # per channel, CH1 and CH2 on (the DS1202Z-E halves its memory: 6k, not 12k)
CLOCK_GATE_S = 0.005   # RackBridge's clock pulse (renderer.h pulseWidthMs), 5 V on CH2
PULSE_INTERVAL_TOLERANCE = 0.1   # of a beat (a missing pulse doubles an interval, a doubled one halves it)
PULSE_COVERAGE = 0.10
PULSE_TIMEBASES = (0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0)
MIN_JUDGED_S = 10.0          # the judged span (baseline to closing snapshot) is at least this, and 0.9 beat per
                             # requested edge (one click per beat: TIMING_TEMPO unless the config names the tempo)
TIMING_TEMPO = 120.0         # the timing case's transport (hil_cases.TIMING_TEMPO)
# T7: locked again within RELOCK_MAX_S of the last snapshot of the old generation (Codex on 1b9c24f #2: derived, was 3 s).
TAP_START_MAX_S = 3.0        # a filter's worst start-up without timestamp gaps (timeline_filter.h): the fast-down window
                             # kFastDownSeconds (1 s) + a restarted start-up's cap 2 x kReadySeconds (2 s)
FRAMELOCK_ACQUIRE_S = 0.1    # FrameLock's acquisition: two Live cycles (at most 2048 frames at 44.1 kHz each: 93 ms)
SNAPSHOT_INTERVAL_S = 1.0    # rb_hil's snapshot period: the restart starts up to one interval after the last old snapshot,
                             # and the lock shows up to one interval after it happens (twice in the deadline)
ENGINE_RESTART_S = 0.9       # the device stop/start itself (the old 3 s rule's margin beyond 1 s, two cycles, 1 s)
RELOCK_MAX_S = TAP_START_MAX_S + FRAMELOCK_ACQUIRE_S + 2 * SNAPSHOT_INTERVAL_S + ENGINE_RESTART_S   # 6.0 s
MAX_TRIM_MS = 50.0           # StudioConfig::kMaxTrimMs
LATE_ANCHOR_ALLOWANCE_MS = 2.5   # alignment.h kLateAnchorAllowanceNanos
U32 = 1 << 32
LOSS_REASONS = ("noRecord", "newTimeline", "rewind", "stale", "dropout", "mismatch")
FILTER_KEYS = ("liveReanchors", "liveOutliers", "deviceReanchors", "deviceOutliers", "liveLargeOutliers", "tapEarlyStarts")
# Gate D rerun (2026-11-11): the tap filter's period in ppm from nominal and the rule of its newest line (newest values, not
# counters; absent from older builds). Reported, never judged: a healthy Clarett's period is within about 10 ppm; beyond
# PERIOD_REVIEW_PPM (below the filter loop's capture edge, about 140 ppm) the period was wrong (the 650 ppm loop: a start-up
# that handed over a period from one HAL anchor period, every Step restoring it).
PERIOD_REVIEW_PPM = 100.0
# M7 Task 15c (S12-B): the io thread classifies every cut where it decides it and publishes one coherent record
# (bridge.cutRecord). Eligible cuts are breaks of the destination device itself (destination breaks: one per `events`
# increment, a rate like Live's breaks); failing cuts, their discards and every other drop fail the run; the undecided
# gauges (cuts in cycles without timestamps awaiting the next valid cycle) go up and down and must be 0 at the end.
FAILING_BY = ("invalidContinuous", "invalidTimeout", "continuousReanchor", "pendingFull", "unplaceable", "overBound")
CUT_GAUGES = ("undecidedCuts", "undecidedDiscards")
# Codex confirmation of 4870de7 #1: cuts the io thread's undecided table had no room for: unclassified, monotonic; any
# increment makes the evidence incomplete (never a pass, never a failing cut).
CUT_UNTRACKED = ("untrackedCuts", "untrackedDiscards")
CUT_RECORD_KEYS = ("eligibleCuts", "eligibleDiscards", "events", "failingCuts", "failingDiscards", "overBound",
                   "unanchoredOther", "cutFenced", "rendererDropped", "mismatched", "rewindDropped") + CUT_GAUGES + tuple(
    "failingBy." + k for k in FAILING_BY) + CUT_UNTRACKED
# Any increment fails, each named (the bridge's late and pushFailures, and the record's failing counts and drops).
COUNTERS = (("late", "late"), ("pushFailures", "push failures"), ("cutRecord.failingCuts", "failing cuts"),
            ("cutRecord.failingDiscards", "failing discards"), ("cutRecord.unanchoredOther", "unanchored drops"),
            ("cutRecord.cutFenced", "cutFenced"), ("cutRecord.rendererDropped", "renderer drops"),
            ("cutRecord.mismatched", "mismatched"), ("cutRecord.rewindDropped", "rewind drops"))
# Cumulative: never down in a steady run (the gauges are not counters and are never judged as such).
MONOTONIC = ("late", "dropped", "pushFailures", "cuts", "cutFenced") + tuple(
    "cutRecord." + k for k in CUT_RECORD_KEYS if k not in CUT_GAUGES)
# The reference for destination breaks (Step 12s: the ES-8 on USB at 128 frames inside Live's process, 1 in 35.3
# minutes); the owner confirms it and whether a rate is acceptable (design section 14 q12).
DESTINATION_BREAK_RATE = 1.0 / 35.3
BRIDGE_REQUIRED = ("generation", "foreign", "commonDelayMs", "instances", "late", "dropped", "pushFailures", "cuts",
                   "cutFenced") + tuple("cutRecord." + k for k in CUT_RECORD_KEYS)
TIMELINE_REQUIRED = ("held", "locks", "losses", "maxBlocksPerCycle", "liveBreaks", "liveGeneration") + tuple(
    "lossesBy." + r for r in LOSS_REASONS)
# What every snapshot must carry, as dotted paths ("instanceId" is the instance's identity).
SNAPSHOT_REQUIRED = ("instanceId",) + tuple("bridge." + k for k in BRIDGE_REQUIRED) + tuple(
    "timeline." + k for k in TIMELINE_REQUIRED)
HOST_REQUIRED = ("exit", "completed", "faults", "errors")
_EPS = 1e-9


def _finite(x):
    return isinstance(x, (int, float)) and not isinstance(x, bool) and math.isfinite(x)


def _u32(x):
    return isinstance(x, int) and not isinstance(x, bool) and 0 <= x < U32


def u32_delta(a, b):
    """b - a of two unsigned 32-bit counters, across one wrap (the plug-in's and the bridge's counters are uint32)."""
    return (b - a) % U32


# ---- the capture: clicks and clock edges ----

def pair_clicks(clicks, rises, max_offset_s=MAX_EDGE_OFFSET_S):
    """One-to-one pairing of clicks (CH1) and clock edges (CH2), times in seconds: each edge belongs to its nearest click
    within max_offset_s. Returns (offsets edge - click, one per click with exactly one edge; missing: clicks with none;
    duplicates: clicks with more than one; strays: edges near no click)."""
    owned = [[] for _ in clicks]
    strays = 0
    for e in rises:
        near = [(abs(e - c), i) for i, c in enumerate(clicks) if abs(e - c) <= max_offset_s]
        if near:
            owned[min(near)[1]].append(e)
        else:
            strays += 1
    offsets, missing, duplicates = [], 0, 0
    for c, es in zip(clicks, owned):
        if not es:
            missing += 1
        elif len(es) > 1:
            duplicates += 1
        else:
            offsets.append(es[0] - c)
    return offsets, missing, duplicates, strays


def classify_capture(ch1, ch2, click_level=CLICK_LEVEL, edge_level=GATE_LEVEL):
    """One single-shot capture (CH1 the click, CH2 RackBridge's clock): {"kind": "ok" (offset_s), "missing" (the click's
    clock edge is absent: a missing pulse, or an edge beyond the window), "duplicate" (more than one edge), or
    "acquisition" (not exactly one click on screen: the scope's, retried), "why"}."""
    c1 = edges(ch1["times_s"], ch1["voltages_v"], click_level, CLICK_HYSTERESIS)
    clicks = [t for t, r in c1 if r]
    rises = [t for t, r in edges(ch2["times_s"], ch2["voltages_v"], edge_level, EDGE_HYSTERESIS) if r]
    if len(clicks) != 1:
        return {"kind": "acquisition", "why": "%d clicks on screen (one expected)" % len(clicks)}
    # evidence only: the clicks and rises found, and the click's high time (None when its fall is off screen)
    fall = next((t for t, r in c1 if not r and t > clicks[0]), None)
    ev = {"clicksS": clicks, "risesS": rises, "clickWidthS": None if fall is None else fall - clicks[0]}
    span = ch2["times_s"][-1] - ch2["times_s"][0] if ch2["times_s"] else 0.0
    offsets, missing, duplicates, strays = pair_clicks(clicks, rises, max(span, MAX_EDGE_OFFSET_S))
    if missing:
        return dict(ev, kind="missing", why="no clock edge on screen with the click (a missing pulse, or beyond the window)")
    if duplicates or strays:
        return dict(ev, kind="duplicate", why="%d clock edges with one click" % len(rises))
    return {"kind": "ok", "offset_s": offsets[0], "why": None}


RESIDUAL_WINDOW_MS = 10.0   # a normal run's capture and pairing half-width beyond the trims in force: fifty times the
                            # ship tier's 0.2 ms, so a residual out of the tier fails as a residual, never as a missing pulse


def capture_window_ms(mode, common_delay_ms, device_trim_ms, trim_ms):
    """(earliest, latest) clock-edge offset after its click a capture must hold, in ms. "timing" (the trim is set and
    given): commonDelay +- (|device trim + trimMs| + RESIDUAL_WINDOW_MS) (a calibrated trim cancels the converter latency,
    so the offset is commonDelay; the band covers a trim set wrong and every residual the tiers judge). "calibration"
    (--measure-trim, the converter latency unknown): commonDelay + the net trim +- (MAX_TRIM_MS + 1), every latency the
    admitted trim range (StudioConfig::kMaxTrimMs, +-50 ms) could correct."""
    net = (device_trim_ms or 0.0) + (trim_ms or 0.0)
    if mode == "calibration":
        return common_delay_ms + net - MAX_TRIM_MS - 1.0, common_delay_ms + net + MAX_TRIM_MS + 1.0
    half = abs(net) + RESIDUAL_WINDOW_MS
    return common_delay_ms - half, common_delay_ms + half


def timing_timebase(lo_ms, hi_ms):
    """(s/div, position) for a capture triggered on the click that holds clock edges from lo_ms to hi_ms after it (lo may
    be negative: an edge before the click) with 1 ms before and 3 ms after: the trigger as far left as that allows."""
    before = (max(0.0, -lo_ms) + 1.0) / 1000.0
    total = before + (max(0.0, hi_ms) + 3.0) / 1000.0
    tb = next((t for t in TIMING_TIMEBASES if DIVS_H * t >= total), TIMING_TIMEBASES[-1])
    return tb, DIVS_H / 2.0 * tb - before


def device_trim_after_measurement(current, measured, common_delay, max_trim_ms=MAX_TRIM_MS):
    """The Python twin of alignment.h deviceTrimAfterMeasurement: current + (commonDelay - measured), clamped to
    +-max_trim_ms; a measurement or commonDelay that is not a finite number keeps the current trim."""
    if not _finite(measured) or not _finite(common_delay):
        return current
    return max(-max_trim_ms, min(max_trim_ms, current + (common_delay - measured)))


def timing_stats(values_ms):
    """n, mean, RMS jitter (around the mean) and peak-to-peak, in ms (None without values; callers pass finite values)."""
    n = len(values_ms)
    if n == 0:
        return {"n": 0, "meanMs": None, "rmsMs": None, "p2pMs": None}
    mean = sum(values_ms) / n
    rms = math.sqrt(sum((x - mean) ** 2 for x in values_ms) / n)
    return {"n": n, "meanMs": mean, "rmsMs": rms, "p2pMs": max(values_ms) - min(values_ms)}


def clarett_break_rate(live_buffer):
    """The Clarett's measured rate of genuine breaks per minute (Task 12a): 0.15 at 64 frames, 0.059 at 128 and above."""
    if live_buffer is None:
        return None
    return 0.15 if live_buffer <= 64 else 0.059


def poisson_review_threshold(mean, tail=REVIEW_TAIL):
    """The smallest n whose Poisson tail P(X >= n) at `mean` is under `tail` (Gate D's review threshold)."""
    if not _finite(mean) or mean < 0:
        return None
    term, below, n = math.exp(-mean), 0.0, 0
    while 1.0 - below >= tail and n <= 10000:
        below += term
        n += 1
        term *= mean / n
    return n


def late_anchor_margin_ms(engine_buffer, rate, device_trim_ms=0.0, trim_ms=0.0):
    """Decision 60 residual (2): max(B/F, 2.5 ms) net of the negative trims; None when the buffer or rate is unknown."""
    if not engine_buffer or not rate:
        return None
    return (max(1000.0 * engine_buffer / rate, LATE_ANCHOR_ALLOWANCE_MS) + min(0.0, device_trim_ms or 0.0)
            + min(0.0, trim_ms or 0.0))


# ---- the plug-in's snapshots log (the --timing-scope path) ----

def parse_stamp_ns(stamp):
    """A snapshots.log stamp ("2026-11-11T14:02:03.125-0800") as epoch nanoseconds; None when it does not parse."""
    import datetime
    try:
        d = datetime.datetime.strptime(stamp, "%Y-%m-%dT%H:%M:%S.%f%z")
    except ValueError:
        return None
    return int(round(d.timestamp() * 1e9))


def snapshots_from_log(lines, label, t_from_ns=None, t_to_ns=None):
    """The snapshot lines whose instance.label is `label` ("<stamp> <json>") as snapshot events {"t_ns" (epoch),
    "instanceId", "bridge", "timeline"}, within [t_from_ns, t_to_ns] when given. Every instance carrying the label is
    returned: validate_timing refuses more than one identity."""
    out = []
    for line in lines:
        sp = line.find(" ")
        if sp <= 0 or "{" not in line[sp:sp + 3]:
            continue
        t = parse_stamp_ns(line[:sp])
        if t is None or (t_from_ns is not None and t < t_from_ns) or (t_to_ns is not None and t > t_to_ns):
            continue
        try:
            snap = _json.loads(line[sp + 1:])
        except ValueError:
            continue
        if not isinstance(snap, dict) or _get(snap, "instance", "label") != label:
            continue
        out.append({"ev": "snapshot", "t_ns": t, "instanceId": snap.get("instanceId"), "bridge": snap.get("bridge"),
                    "timeline": snap.get("timeline")})
    return out


def _get(ev, *path):
    node = ev
    for k in path:
        if not isinstance(node, dict) or k not in node:
            return None
        node = node[k]
    return node


def _path(snap, dotted):
    return _get(snap, *dotted.split("."))


def _compact(s, origin_ns):
    """One snapshot, typed and flattened: (compact or None, problem or None). Identities are nonzero; a snapshot that
    claims a locked timeline (held false) also has a nonzero engine and tap generation (a held snapshot may be a restart's
    transient)."""
    if not isinstance(s, dict) or not _finite(s.get("t_ns")):
        return None, "a snapshot has no time"
    where = "snapshot at %+.1f s" % ((s["t_ns"] - origin_ns) / 1e9)
    bad = [key for key in SNAPSHOT_REQUIRED
           if not (isinstance(_path(s, key), bool) if key in ("timeline.held", "bridge.foreign")
                   else (_finite(_path(s, key)) and _path(s, key) >= 0) if key == "bridge.commonDelayMs"
                   else _u32(_path(s, key)))]
    if bad:
        return None, "%s: %s missing or invalid" % (where, ", ".join(bad))
    if _path(s, "bridge.foreign") is not True:
        return None, "%s: the engine is not foreign" % where
    if _path(s, "instanceId") == 0:
        return None, "%s: instanceId 0" % where
    if _path(s, "timeline.held") is False and (_path(s, "bridge.generation") == 0 or _path(s, "timeline.liveGeneration") == 0):
        return None, "%s: locked with a zero engine or tap generation" % where
    broken = _record_identity(s)
    if broken:
        return None, "%s: %s (a broken record)" % (where, broken)
    c = {key: _path(s, key) for key in SNAPSHOT_REQUIRED}
    c["t_s"] = (s["t_ns"] - origin_ns) / 1e9
    rs = _path(s, "bridge.restarts")   # Task 15c (GD-3): not required (reported, never judged)
    c["restarts"] = [x for x in rs if isinstance(x, dict)] if isinstance(rs, list) else None
    for key in FILTER_KEYS:
        v = _path(s, "timeline.filter." + key)
        c["filter." + key] = v if _u32(v) else None
    v = _path(s, "timeline.filter.livePeriodPpm")   # Gate D rerun: not required (older builds lack it)
    c["filter.livePeriodPpm"] = v if _finite(v) else None
    v = _path(s, "timeline.filter.liveLastRestart")
    c["filter.liveLastRestart"] = v if isinstance(v, str) else None
    return c, None


def filter_period(snaps):
    """Gate D rerun: the tap filter's period over the run's snapshots: the newest, the largest magnitude and when (s from
    the run's start), and the newest line's rule; None where no snapshot carried them."""
    vals = [(s["t_s"], s.get("filter.livePeriodPpm")) for s in snaps if s.get("filter.livePeriodPpm") is not None]
    rules = [s.get("filter.liveLastRestart") for s in snaps if s.get("filter.liveLastRestart") is not None]
    worst = max(vals, key=lambda tv: abs(tv[1])) if vals else None
    return {"livePeriodPpm": vals[-1][1] if vals else None, "maxAbsPpm": abs(worst[1]) if worst else None,
            "maxAbsAtS": worst[0] if worst else None, "maxPpm": worst[1] if worst else None,
            "liveLastRestart": rules[-1] if rules else None}


def restart_attempt_text(c):
    """Task 15c (GD-3): the restart attempt that explains a compacted snapshot's engine generation: the newest whose
    toGeneration is that generation (rb_hil's restartText): "attempt 4: buffer, ES-8, buffer 128 -> 256; started", or
    "no attempt recorded" when none reached it (Codex review of 43aee1c #5: never an unrelated older attempt; a
    device-loss stop to generation 0 has none)."""
    rs = c.get("restarts") or []
    # Codex confirmation of 4870de7 #2: only an attempt at or after the latest successful start can explain the current
    # generation (an older refused attempt cannot explain a later stop to 0).
    started = [i for i, x in enumerate(rs) if x.get("result") == "started"]
    a = next((x for x in reversed(rs[started[-1] if started else 0:]) if x.get("toGeneration") == c["bridge.generation"]),
             None)
    if a is None:
        return "no attempt recorded"
    text = "attempt %s: %s" % (a.get("attempt"), a.get("cause") or "?")
    for k in ("device", "detail"):
        if a.get(k):
            text += ", " + str(a[k])
    return text + ("; " + str(a["result"]) if a.get("result") else "")


def _generation_change(snaps, i):
    """Interval i's engine generation change with the attempt that explains it ("generation 3 -> 6, attempt ...")."""
    return "generation %d -> %d, %s" % (snaps[i]["bridge.generation"], snaps[i + 1]["bridge.generation"],
                                        restart_attempt_text(snaps[i + 1]))


def _record_identity(s):
    """Task 15c: the cut record's identities in one snapshot (io_core.h CutRecord): dropped = the renderer's drops +
    mismatched + rewind drops + unanchored drops + every cut's discards (eligible, failing, undecided); cuts = eligible +
    failing + undecided cuts; the failing cuts by cause add up to the failing cuts; cutFenced is the record's. "" or what
    disagrees."""
    r = lambda k: _path(s, "bridge.cutRecord." + k)
    dropped = (r("rendererDropped") + r("mismatched") + r("rewindDropped") + r("unanchoredOther") + r("eligibleDiscards")
               + r("failingDiscards") + r("undecidedDiscards") + r("untrackedDiscards")) % U32
    cuts = (r("eligibleCuts") + r("failingCuts") + r("undecidedCuts") + r("untrackedCuts")) % U32
    out = []
    if dropped != _path(s, "bridge.dropped"):
        out.append("dropped %d, the cut record's drops %d" % (_path(s, "bridge.dropped"), dropped))
    if cuts != _path(s, "bridge.cuts"):
        out.append("cuts %d, the cut record's cuts %d" % (_path(s, "bridge.cuts"), cuts))
    if sum(r("failingBy." + k) for k in FAILING_BY) % U32 != r("failingCuts"):
        out.append("the failing cuts by cause do not add up to failingCuts")
    if r("failingBy.overBound") != r("overBound"):
        out.append("overBound disagrees with failingBy.overBound")
    if r("undecidedDiscards") and not r("undecidedCuts"):   # Codex review of 43aee1c #1: a discard belongs to a cut
        out.append("undecided discards %d without an undecided cut" % r("undecidedDiscards"))
    if r("cutFenced") != _path(s, "bridge.cutFenced"):
        out.append("cutFenced %d, the cut record's %d" % (_path(s, "bridge.cutFenced"), r("cutFenced")))
    return "; ".join(out)


def _event_problems(snaps, ivs, lo, hi):
    """Task 15c: in every interval lo..hi-1 without an engine restart, the eligible cuts arrive with their events and
    their discards with them (one publication carries a cut, its discards and its event): an event has at least one
    eligible cut, an eligible cut belongs to an event, an eligible discard belongs to an eligible cut. What disagrees is a
    broken record (incomplete evidence). How many cuts one event may hold is the io thread's to decide (OverBound, failing),
    never inferred here from the instance counts the snapshots happen to show (Codex review of 43aee1c #4)."""
    out = []
    for i in range(lo, hi):
        iv = ivs[i]
        if iv["engineRestart"]:
            continue
        ev = iv["steps"]["bridge.cutRecord.events"][0]
        cuts = iv["steps"]["bridge.cutRecord.eligibleCuts"][0]
        discards = iv["steps"]["bridge.cutRecord.eligibleDiscards"][0]
        if ev > cuts or (cuts > 0 and ev == 0) or (discards > 0 and cuts == 0):
            out.append("at %.1f s: eligible cuts +%d, their discards +%d, events +%d (a broken record)"
                       % (iv["t1_s"], cuts, discards, ev))
        untracked = [k for k in CUT_UNTRACKED if iv["steps"]["bridge.cutRecord." + k][0]]
        if untracked:   # Codex confirmation of 4870de7 #1: cuts nobody could classify
            out.append("at %.1f s: cuts the io thread could not track (%s): their cause is unknown" % (iv["t1_s"], ", ".join(
                "%s +%d" % (k, iv["steps"]["bridge.cutRecord." + k][0]) for k in untracked)))
    return out


def _window(raw_snaps, origin_ns, base_lo_s, base_hi_s, end_s):
    """The evaluated snapshots and their support, shared by the timing evaluator and the T7 check: the baseline (the last
    snapshot timed in [base_lo_s, base_hi_s)), the closing snapshot (the first at or after end_s, within MAX_GAP_S of it,
    strictly after the baseline), every snapshot between them (typed, one nonzero identity, strictly increasing times, no
    gap over MAX_GAP_S), plus at most one snapshot before the baseline and one after the closing snapshot as support (they
    lend breaks to corroboration only; dropped when absent, invalid, of another instance or too far away). Snapshots
    outside that span are not judged. Before any of it, the whole supplied log must be in order: every record timed and
    strictly later than the one before it (a duplicated, reordered or untimed record anywhere is incomplete evidence), so
    no record can be cropped out of the window by its place. The evidence is our own tools' output, possibly partial or
    buggy; nothing here tries to detect a forger who rewrites times consistently. Returns (snapshots lead..support, base,
    close, problems)."""
    if not isinstance(raw_snaps, list) or not raw_snaps:
        return None, 0, 0, ["no snapshots"]
    times = [(s["t_ns"] - origin_ns) / 1e9 if isinstance(s, dict) and _finite(s.get("t_ns")) else None for s in raw_snaps]
    disorder = [k for k, t in enumerate(times) if t is None or (k > 0 and (times[k - 1] is None or t <= times[k - 1]))]
    if disorder:
        return None, 0, 0, ["the snapshot log is not in time order: record %d (and %d more) untimed, repeated or earlier "
                            "than the one before it" % (disorder[0], len(disorder) - 1)]
    base = [i for i, t in enumerate(times) if t is not None and base_lo_s <= t < base_hi_s]
    if not base:
        return None, 0, 0, ["no snapshot from %+.1f s to %+.1f s: no baseline" % (base_lo_s, base_hi_s)]
    b = base[-1]
    close = [i for i in range(b + 1, len(times)) if times[i] is not None and times[i] >= end_s]
    if not close or times[close[0]] - end_s > MAX_GAP_S + _EPS:
        return None, 0, 0, ["no snapshot after the baseline within %g s after the end (%.1f s)" % (MAX_GAP_S, end_s)]
    c = close[0]
    snaps, problems = [], []
    for i in range(b, c + 1):
        comp, why = _compact(raw_snaps[i], origin_ns)
        if why:
            problems.append(why)
        elif snaps and comp["t_s"] <= snaps[-1]["t_s"]:
            problems.append("snapshot at %+.1f s: not after the one before it (out of order or duplicated)" % comp["t_s"])
        else:
            snaps.append(comp)
    if problems:
        return None, 0, 0, problems
    ids = sorted(set(x["instanceId"] for x in snaps))
    if len(ids) > 1:
        return None, 0, 0, ["snapshots of more than one instance (ids %s): an ambiguous label or an identity change"
                            % ", ".join(map(str, ids))]
    problems = ["no snapshot from %.1f s to %.1f s (more than %g s)" % (snaps[i - 1]["t_s"], snaps[i]["t_s"], MAX_GAP_S)
                for i in range(1, len(snaps)) if snaps[i]["t_s"] - snaps[i - 1]["t_s"] > MAX_GAP_S + _EPS]
    if problems:
        return None, 0, 0, problems

    def support(i, before):
        if not 0 <= i < len(raw_snaps):
            return None
        comp, why = _compact(raw_snaps[i], origin_ns)
        if why or comp["instanceId"] != ids[0]:
            return None
        gap = snaps[0]["t_s"] - comp["t_s"] if before else comp["t_s"] - snaps[-1]["t_s"]
        return comp if _EPS < gap <= MAX_GAP_S + _EPS else None
    lead, tail = support(b - 1, True), support(c + 1, False)
    out = ([lead] if lead else []) + snaps + ([tail] if tail else [])
    return out, (1 if lead else 0), (1 if lead else 0) + len(snaps) - 1, []


def _counter_steps(a, b):
    """The increment of a cumulative uint32 counter between two snapshots, one wrap allowed: (increment, decreased). A
    step back of more than half the range is a decrease (a reset, or evidence that cannot be trusted)."""
    d = u32_delta(a, b)
    return (0, True) if d > U32 // 2 else (d, False)


def _intervals(snaps):
    """Interval k: snapshots k -> k+1, each counter's increment and whether it went down."""
    out = []
    for k in range(len(snaps) - 1):
        a, b = snaps[k], snaps[k + 1]
        steps = {key: _counter_steps(a[key], b[key]) for key in
                 ["bridge." + x for x in MONOTONIC] + ["timeline.losses", "timeline.locks", "timeline.liveBreaks"]
                 + ["timeline.lossesBy." + r for r in LOSS_REASONS]}
        lo = _counter_steps(a["filter.liveOutliers"] or 0, b["filter.liveOutliers"] or 0)[0]
        out.append({"t1_s": b["t_s"], "steps": steps,
                    "losses": steps["timeline.losses"][0], "locks": steps["timeline.locks"][0],
                    "lossesBy": {r: steps["timeline.lossesBy." + r][0] for r in LOSS_REASONS},
                    "liveBreaks": steps["timeline.liveBreaks"][0],
                    "tapRestart": a["timeline.liveGeneration"] != b["timeline.liveGeneration"],
                    "engineRestart": a["bridge.generation"] != b["bridge.generation"],
                    "liveOutliers": lo, "late": steps["bridge.late"][0],
                    "events": steps["bridge.cutRecord.events"][0]})
    return out


def _lock_balance(snaps, i):
    """Interval i's locks - losses - change of locked (locked = not held): 0 when every new lock follows a counted loss."""
    a, b = snaps[i], snaps[i + 1]
    return (_counter_steps(a["timeline.locks"], b["timeline.locks"])[0]
            - _counter_steps(a["timeline.losses"], b["timeline.losses"])[0]
            - (int(not b["timeline.held"]) - int(not a["timeline.held"])))


def _accounting(snaps, i):
    """The loss accounting of interval i, from the code. engine/src/live_timeline.cpp: FrameLock::confirm increments
    locks() each time it locks; unlock() increments losses() only when a held lock is lost; reset() (an offline render,
    the plug-in's reset) unlocks without counting a loss. bridge/timeline_hold.h: TimelineLossTally adds every increment
    of losses() to the reason lastUnlock() names (never None for a counted loss), and held is "foreign and not locked".
    So in every interval: (1) the reasons' increments add up to the losses' increment; (2) locks - losses - change of
    locked = 0, a positive balance being a lock no counted loss explains (a reset in a steady run). The plug-in stores
    losses before the reasons in one render block; a snapshot taken between the two stores would show (1) torn for one
    interval, a window of nanoseconds a second."""
    out = []
    a, b = snaps[i], snaps[i + 1]
    total = _counter_steps(a["timeline.losses"], b["timeline.losses"])[0]
    by = sum(_counter_steps(a["timeline.lossesBy." + r], b["timeline.lossesBy." + r])[0] for r in LOSS_REASONS)
    if by != total:
        out.append("loss accounting at %.1f s: losses +%d, by reason +%d" % (b["t_s"], total, by))
    bal = _lock_balance(snaps, i)
    if bal > 0:
        out.append("unexplained relock at %.1f s: a lock no counted loss explains (locks, losses and held disagree)" % b["t_s"])
    elif bal < 0:
        out.append("lock accounting at %.1f s: locks, losses and held disagree" % b["t_s"])
    return out


def _steady_failures(snaps, ivs, judged, b, c):
    """The steady-run rules over snapshots b..c, every judged interval on its own (an increment that a later reset hides
    still fails; a counter that goes down fails): (failures, counters, losses, genuine, held fraction)."""
    fails, counters = [], {key: 0 for key, _ in COUNTERS}
    by = {k: 0 for k in FAILING_BY}
    restarts = []   # Task 15c (GD-3): every observed generation change with its attempt
    for i in judged:
        iv = ivs[i]
        for key, (inc, down) in sorted(iv["steps"].items()):
            if down:
                fails.append("%s went down at %.1f s (a reset, or evidence that cannot be trusted)" % (key, iv["t1_s"]))
        fails += _accounting(snaps, i)
        for key, _ in COUNTERS:
            counters[key] += iv["steps"]["bridge." + key][0]
        for k in FAILING_BY:
            by[k] += iv["steps"]["bridge.cutRecord.failingBy." + k][0]
        if iv["engineRestart"]:
            change = _generation_change(snaps, i)
            restarts.append("%.1f s: %s" % (iv["t1_s"], change))
            fails.append("engine restarted (bridge.generation changed) at %.1f s: %s" % (iv["t1_s"], change))
        if iv["tapRestart"]:
            fails.append("liveGeneration changed at %.1f s (a tap restart)" % iv["t1_s"])
    for key, label in COUNTERS:
        extra = ""
        if key == "cutRecord.failingCuts" and counters[key]:   # Task 15c: the failing cuts by cause
            extra = " (%s)" % ", ".join("%s %d" % (k, n) for k, n in by.items() if n)
        fails += ["%s: %d%s" % (label, counters[key], extra)] * bool(counters[key])
    counters["failingBy"] = by
    counters["restarts"] = restarts
    for key in ("eligibleCuts", "eligibleDiscards", "events"):   # Task 15c: destination breaks, recorded
        counters[key] = sum(ivs[i]["steps"]["bridge.cutRecord." + key][0] for i in judged)
    for reason in ("rewind", "mismatch"):
        n = sum(ivs[i]["lossesBy"][reason] for i in judged)
        fails += ["%s: %d" % (reason, n)] * bool(n)
    losses, uncorroborated, genuine = _match_losses(ivs, judged)
    if uncorroborated:
        fails.append("relocked: %d loss%s not corroborated by a break of Live's device"
                     % (uncorroborated, "" if uncorroborated == 1 else "es"))
    span = snaps[b:c + 1]
    first = next((i for i, s in enumerate(span) if s["timeline.locks"] >= 1), 0)
    counted = span[first:]
    held = sum(1 for s in counted if s["timeline.held"]) / float(len(counted))
    if held > HELD_MAX_FRACTION + _EPS:
        fails.append("held in %.1f%% of the snapshots after the first lock (more than 1%%)" % (100 * held))
    if snaps[c]["timeline.held"] or snaps[c]["timeline.locks"] < 1:
        fails.append("not locked at the end")
    return fails, counters, losses, genuine, held


# ---- validation: one validator, run again by the judge ----

@_dataclass(frozen=True)
class TimingEvidence(object):
    """A run's raw evidence as canonical JSON (an immutable deep copy) that validated once. judge_timing validates it
    again, completely, before judging: a TimingEvidence built any other way gains nothing."""
    raw: str


PULSE_EDGE_SLACK_S = 0.002   # a clock edge's place around its expected offset: at least this plus two sweep points


def pulse_edge_half_ms(half_ms, dt_s):
    """The window around a click's expected clock edge (ms) that pulse_sweep_problems pairs within: the evaluator's own
    half width, or at least PULSE_EDGE_SLACK_S plus two sweep points (a click and a gate each read up to a point off)."""
    return max(half_ms, PULSE_EDGE_SLACK_S * 1000 + 2000 * dt_s)


PULSE_GRID_TEMPO = 0.0002   # the clicks' beat against the scope's timebase over a window: 200 ppm (the scope's is 25 ppm)


def pulse_grid_tolerance_s(dt_s, span_s):
    """How far a click's rise may sit from the sweep's one beat grid: two sweep points (a rise lands on either side of
    a point, and a 256-frame buffer moves a click by a few ms at most: the real sweeps stayed within one point) plus the
    tempo tolerance over the window (2.4 ms in 12 s). Much tighter than PULSE_INTERVAL_TOLERANCE (a tenth of a beat, 50 ms:
    it let a 0.469 s interval pass as a 0.5 s beat), so a dip's re-rise a few points after a click's own is off the grid."""
    return 2.0 * dt_s + PULSE_GRID_TEMPO * span_s


def _off_grid(clicks, beat, tol):
    """[(click, deviation)] of the rises that sit more than tol from the beat grid whose phase is the median residual."""
    ref = clicks[len(clicks) // 2]
    res = [((c - ref + beat / 2.0) % beat) - beat / 2.0 for c in clicks]
    phase = sorted(res)[len(res) // 2]
    return [(c, r - phase) for c, r in zip(clicks, res) if abs(r - phase) > tol]


def pulse_resolved_spacing_s(dt_s):
    """The smallest start-to-start spacing at which two clock gates are always two pulses in a sweep: the gate's width
    and one point (a low sample then falls between them whatever the phase). Closer ones may merge there; the jitter
    captures' window (capture_window_ms) reaches RESIDUAL_WINDOW_MS beyond the expected edge, so it covers them on the
    beats they sample. Farther: pulse_sweep_problems counts them (a doubled pulse inside its edge window, a stray one
    outside), on every beat the sweeps hold."""
    return CLOCK_GATE_S + dt_s


def sweep_dt_problem(beat):
    """None, or why the sweep that holds PULSE_SWEEP_BEATS beats at this beat has points too far apart to hold a clock
    gate (a plain record samples instantaneously, so a gate narrower than the spacing may fall between two points)."""
    dt = dt_of(pulse_sweep_timebase(beat)[0], PULSE_SWEEP_POINTS)
    if dt > CLOCK_GATE_S:
        return ("the sweep for a %.2f s beat has %.1f ms points, more than the clock gate's %.0f ms: a gate could fall "
                "between two of them (slowest supported: 45 BPM)" % (beat, 1000 * dt, 1000 * CLOCK_GATE_S))
    return None


def gate_fails_of(edges_s, beat, tol, lo=None, hi=None):
    """CH2 judged on its own (a sweep whose clicks are in doubt): consecutive clock edges a beat apart within tol; an
    interval off a beat is a missing or doubled pulse whatever CH1 did. With lo and hi given (CH1's clicks reach both
    boundaries, so the record is whole and only the reference is broken) also coverage: the first edge within a beat of the
    window's start and the last within a beat of its end (a pulse clipped by a boundary is not an edge, and a healthy clock's
    next one is a beat after it began), and some edge at all: a clock that stopped, or omitted its first or last gate."""
    fails = ["clock edges at %.3f s and %.3f s are %.3f s apart (a beat is %.3f s): a missing or doubled pulse"
             % (a, b, b - a, beat) for a, b in zip(edges_s, edges_s[1:]) if abs((b - a) - beat) > tol]
    if lo is not None:
        if not edges_s:
            fails.append("no clock edges in the %.2f s window (a clock that stopped)" % (hi - lo))
        else:
            if edges_s[0] - lo > beat + tol:
                fails.append("the first clock edge is at %.3f s, %.3f s after the window's start (a beat is %.3f s): "
                             "a missing pulse" % (edges_s[0], edges_s[0] - lo, beat))
            if hi - edges_s[-1] > beat + tol:
                fails.append("the last clock edge is at %.3f s, %.3f s before the window's end (a beat is %.3f s): "
                             "a missing pulse" % (edges_s[-1], hi - edges_s[-1], beat))
    return fails


def _fit_period(clicks, tol):
    """(period, rises on the fitted grid): one period fitted to the click rises, robustly: the median interval numbers the
    rises (whole steps from the middle one), a least-squares line through (number, time) gives the period, and the rises
    farther than tol from it are left out and the line refitted (twice more). The support is the rises within tol of the
    final line: none if no rise is (an unsupported fit), and (period, 0) for degenerate rises (a nonpositive interval), so
    one stray rise does not make another tempo of a clean reference and a broken one is never called a tempo."""
    steps = [b - a for a, b in zip(clicks, clicks[1:])]
    mid = sorted(steps)[len(steps) // 2] if steps else 0.0
    if mid <= 0:
        return mid, 0
    ref = clicks[len(clicks) // 2]
    num = [round((c - ref) / mid) for c in clicks]
    keep = list(range(len(clicks)))
    period = mid
    for _ in range(3):
        xs, ys = [num[i] for i in keep], [clicks[i] for i in keep]
        mx, my = sum(xs) / len(xs), sum(ys) / len(ys)
        sxx = sum((x - mx) ** 2 for x in xs)
        if sxx == 0:
            return period, 0
        period = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
        icpt = my - period * mx
        keep = [i for i in range(len(clicks)) if abs(clicks[i] - (icpt + period * num[i])) <= tol]
        if not keep:
            return period, 0
    return (period, len(keep)) if period > 0 else (period, 0)


def _clicks_reach_both_ends(clicks, beat, tol, lo, hi):
    return len(clicks) >= PULSE_SWEEP_BEATS and clicks[0] - lo <= beat + tol and hi - clicks[-1] <= beat + tol


def pulse_sweep_problems(sweep, beat, expected_ms, half_ms):
    """One pulse-count sweep: (failures (definite), incomplete). The sweep is evidence only when Live's clicks fill it:
    at least PULSE_SWEEP_BEATS of them, the first within a beat of the window's start, the last within a beat of its end,
    every interval within PULSE_INTERVAL_TOLERANCE of a beat (so the count is the one the window holds at that phase) and all
    on one beat grid (pulse_grid_tolerance_s); otherwise it is incomplete (an empty, sparse or truncated extraction, a broken
    reference, or a regular one at another tempo than the configured beat: a wrong configuration), and CH2 is then judged
    on its own where that is unambiguous (gate_fails_of). Each click's clock edge
    is due at click + expected_ms (either sign), within half_ms: every click must have exactly one edge there. One to
    one at the boundaries too: only the first or the last click may lack its edge, when that edge is due outside the
    window; only the first or the last edge may lack its click, when that click lies outside it. A missing, doubled or
    stray clock edge fails."""
    clicks, edges_s = sweep["clicksS"], sweep["edgesS"]
    lo, hi = sweep["startS"], sweep["startS"] + sweep["spanS"]
    tol = PULSE_INTERVAL_TOLERANCE * beat
    steps = [b - a for a, b in zip(clicks, clicks[1:])]
    if len(steps) >= 3:
        grid_tol = pulse_grid_tolerance_s(sweep["dtS"], sweep["spanS"])
        period, on_fit = _fit_period(clicks, grid_tol)
        # Another tempo than the configured one: the record shows one consistent different cadence (nearly all rises on
        # one fitted grid, within the grid's tolerance) whose period differs from the nominal beat, or a whole number of
        # beats of it (lost clicks at a steady phase), by more than the tolerance allows over the window (63, 60.5, 40.4 BPM
        # against --tempo 120). That is a wrong configuration: CH2 is not judged against the wrong beat. A few rises off a
        # grid that is the nominal one (a dip inside a click) are the broken reference below, with its CH2 checks.
        n = max(1, round(period / beat))
        if (period > 0 and on_fit >= 0.9 * len(clicks) and abs(period - n * beat) * (sweep["spanS"] / period) > grid_tol):
            return [], ["its clicks are regular at %.3f s (%.1f BPM), not on the %.3f s beat grid (%.1f BPM) the run is "
                        "configured for (--tempo): a wrong configuration, not judged against the wrong beat"
                        % (period, 60.0 / period, beat, 60.0 / beat)]
    ends = _clicks_reach_both_ends(clicks, beat, tol, lo, hi)
    if (len(clicks) < PULSE_SWEEP_BEATS or clicks[0] - lo > beat + tol or hi - clicks[-1] > beat + tol
            or any(abs((b - a) - beat) > tol for a, b in zip(clicks, clicks[1:]))):
        why = "its clicks do not fill it (%d clicks over %.2f s; a beat is %.3f s)" % (len(clicks), hi - lo, beat)
        steps = [(b - a) / beat for a, b in zip(clicks, clicks[1:])]
        if steps and all(abs(x - round(x)) * beat <= tol for x in steps) and max(steps) > 1.5:
            # Gate D T1: whole beats missing at a steady phase is the record losing a click narrower than its points.
            why += ("; whole beats are missing, so the sweep lost clicks between its points (%.0f ms apart): the click "
                    "must stay above its level for two points (rb_hil's is %.0f ms; Live's: a pulse clip that long)"
                    % (1000 * sweep["dtS"], 1000 * HOST_CLICK_S))
        # The clicks are in doubt (a dip inside one re-rises, a click is lost): the sweep is incomplete, but CH2 is
        # judged on its own: a clock edge a beat or so apart from the next is unambiguous whatever CH1 did.
        return gate_fails_of(edges_s, beat, tol, lo, hi) if ends else gate_fails_of(edges_s, beat, tol), [why]
    off = _off_grid(clicks, beat, pulse_grid_tolerance_s(sweep["dtS"], sweep["spanS"]))
    if off:
        c, dev = off[0]
        why = ("its click rises do not sit on one beat grid (%d of %d off it, the first at %.3f s by %.1f ms, more than %.1f ms): "
               "the reference is broken%s (a dip inside a click, clipped by the window or not), not a missing pulse"
               % (len(off), len(clicks), c, 1000 * dev, 1000 * pulse_grid_tolerance_s(sweep["dtS"], sweep["spanS"]),
                  " at the window's start" if c - lo < 0.25 * beat else ""))
        return gate_fails_of(edges_s, beat, tol, lo, hi), [why]
    exp, u = expected_ms / 1000.0, half_ms / 1000.0
    fails, used, unpaired = [], set(), []
    for k, c in enumerate(clicks):
        mine = [i for i, e in enumerate(edges_s) if abs(e - (c + exp)) <= u]
        used.update(mine)
        if len(mine) > 1:
            fails.append("click %d at %.3f s has %d clock edges (a doubled pulse)" % (k, c, len(mine)))
        elif not mine:
            unpaired.append(k)
    # One to one at the boundaries, whatever the sign of the expected offset: the first click may lack its edge only
    # when that edge is due before the window's start, the last only when it is due after the end; the first edge may
    # lack its click only when that click lies before the start, the last edge only when it lies after the end.
    for k in unpaired:
        c = clicks[k]
        clipped = (k == 0 and c + exp - u < lo) or (k == len(clicks) - 1 and c + exp + u > hi)
        if not clipped:
            fails.append("click %d at %.3f s has no clock edge (due at %.3f s, inside the window: a missing pulse)"
                         % (k, c, c + exp))
    stray = [i for i in range(len(edges_s)) if i not in used]
    for i in stray:
        e = edges_s[i]
        clipped = (i == 0 and e - exp - u < lo) or (i == len(edges_s) - 1 and e - exp + u > hi)
        if not clipped:
            fails.append("a clock edge at %.3f s belongs to no click (an extra pulse)" % e)
    return fails, []


def _pulse_sweeps(raw_sweeps, start, end, beat):
    """(sweeps, incomplete) for the pulse-count evidence, typed: timeNs inside the run after the warm-up and strictly
    after the previous sweep; startS, spanS, dtS finite, span and dt positive, the span at least PULSE_SWEEP_BEATS beats;
    clicksS and edgesS sorted lists of finite times inside the sweep. Their pulses are judged once commonDelay is known
    (pulse_sweep_problems)."""
    if not isinstance(raw_sweeps, list) or not raw_sweeps:
        return [], ["no pulse-count sweeps (pulseSweeps)"]
    out, inc, last = [], [], None
    for k, sw in enumerate(raw_sweeps):
        ok = isinstance(sw, dict) and all(_finite(sw.get(f)) for f in ("timeNs", "startS", "spanS", "dtS"))
        ok = ok and sw["spanS"] > 0 and sw["dtS"] > 0 and all(
            isinstance(sw.get(f), list) and all(_finite(x) for x in sw[f]) for f in ("clicksS", "edgesS"))
        ok = ok and all(all(a < b for a, b in zip(sw[f], sw[f][1:])) and all(sw["startS"] - _EPS <= x <= sw["startS"] + sw["spanS"] + _EPS
                                                                           for x in sw[f]) for f in ("clicksS", "edgesS"))
        if not ok:
            inc.append("pulse-count sweep %d is not a typed, ordered record" % k)
            continue
        if sw.get("acqType") != "NORM" or sw.get("points") != PULSE_SWEEP_POINTS or isinstance(sw.get("points"), bool):
            inc.append("pulse-count sweep %d was not acquired as a plain %d-point record (acqType %r, points %r): a peak-detect "
                       "or coarser record can hide a doubled clock gate" % (k, PULSE_SWEEP_POINTS, sw.get("acqType"), sw.get("points")))
            continue
        if sw["dtS"] > CLOCK_GATE_S + _EPS:
            inc.append("pulse-count sweep %d has %.2f ms points, more than the %.0f ms clock gate: a gate could fall between two"
                       % (k, 1000 * sw["dtS"], 1000 * CLOCK_GATE_S))
            continue
        t = sw["timeNs"]
        if (t - start) / 1e9 <= TIMING_WARMUP_S or t > end or (last is not None and t <= last):
            inc.append("pulse-count sweep %d: not inside the run after the warm-up, or not after the one before it" % k)
            continue
        last = t
        if sw["spanS"] < PULSE_SWEEP_BEATS * beat - _EPS:
            inc.append("pulse-count sweep %d spans %.1f s, less than %d beats" % (k, sw["spanS"], PULSE_SWEEP_BEATS))
            continue
        out.append(sw)
    return out, inc


def pulse_sweep_timebase(beat):
    """(s/div, position) for a pulse-count sweep triggered on a click one division from the left that holds
    PULSE_SWEEP_BEATS beats and half a beat to spare."""
    need = (PULSE_SWEEP_BEATS + 0.5) * beat
    tb = next((t for t in PULSE_TIMEBASES if (DIVS_H - 1) * t >= need), PULSE_TIMEBASES[-1])
    return tb, (DIVS_H / 2.0 - 1) * tb


def sweep_record(w1, w2, t_ns, click_level=CLICK_LEVEL, edge_level=GATE_LEVEL, acq_type="NORM"):
    """A pulse-count sweep from its two waveforms: the rising clicks and clock edges, the window and its sample spacing.
    The record is plain samples (PULSE_SWEEP_POINTS over the window), read as they are: no smoothing, so two pulses
    separated by a low point stay two. The record says how it was acquired (acqType, points: _pulse_sweeps accepts only a
    plain PULSE_SWEEP_POINTS-point record, so a legacy peak-detect or coarser one is incomplete evidence on every path,
    including a saved record read back with --edges-from). Every rise is kept: a pulse clipped by the window's start has
    none of its own, but a re-rise inside it is evidence (pulse_sweep_problems judges it: CH1 by the beat grid, CH2 by its
    boundary and interval rules)."""
    times = w1["times_s"]
    return {"timeNs": t_ns, "acqType": acq_type, "points": len(times), "startS": times[0], "spanS": times[-1] - times[0],
            "dtS": (times[-1] - times[0]) / max(1, len(times) - 1),
            "clicksS": [t for t, r in edges(w1["times_s"], w1["voltages_v"], click_level, CLICK_HYSTERESIS) if r],
            "edgesS": [t for t, r in edges(w2["times_s"], w2["voltages_v"], edge_level, EDGE_HYSTERESIS) if r]}


def _validate(raw):
    """(validated record or None, incomplete reasons, definite failures): the one validator."""
    if not isinstance(raw, dict):
        return None, ["the evidence is not an object"], []
    inc, definite = [], []
    path = raw.get("path")
    if path not in ("live", "scope"):
        inc.append("path is not live or scope")
    mode = raw.get("mode")
    if mode not in ("timing", "calibration"):
        inc.append("mode is not timing or calibration")
    host = raw.get("host")
    if path == "live":
        i, d = _host_check(host)
        inc += i
        definite += d
    pulses = raw.get("pulses")
    if not isinstance(pulses, dict) or not _u32(pulses.get("missing")) or not _u32(pulses.get("duplicate")):
        inc.append("the capture's pulse counts (missing, duplicate) not recorded")
    else:
        definite += ["missing clock pulses: %d" % pulses["missing"]] * bool(pulses["missing"])
        definite += ["duplicate clock edges: %d" % pulses["duplicate"]] * bool(pulses["duplicate"])
    acq = raw.get("acquisitionFailures")
    if not isinstance(acq, list) or not all(isinstance(x, str) for x in acq):
        inc.append("acquisitionFailures not recorded as a list of texts")
    requested = raw.get("edgesRequested")
    if not _u32(requested) or requested < 1:
        inc.append("edgesRequested not given")
    start, end = raw.get("startNs"), raw.get("endNs")
    bounds = _finite(start) and _finite(end) and end > start
    if not bounds:
        inc.append("startNs and endNs not given as the run's bounds (end after start)")
    config, cinc = _config_check(raw.get("config"))
    inc += cinc
    if cinc:
        return None, inc, definite   # no arithmetic on a configuration that did not validate
    beat = 60.0 / (config.get("tempo") or TIMING_TEMPO)
    offs, times = raw.get("offsetsMs"), raw.get("offsetTimesNs")
    edges_ok = []
    if not isinstance(offs, list) or not isinstance(times, list) or len(offs) != len(times):
        inc.append("offsetsMs and offsetTimesNs not given as two lists of one length")
    elif bounds:
        last = None
        for k, (o, t) in enumerate(zip(offs, times)):   # every record valid, or the evidence is incomplete
            # Strictly increasing, unique, inside the run (no beat-spacing rule: the scope's cadence decides which click
            # a capture meets; the pulse-count sweeps answer whether pulses are missing).
            why = ("its offset is not a finite number" if not _finite(o) else "no capture time" if not _finite(t)
                   else "captured before the warm-up ended" if (t - start) / 1e9 <= TIMING_WARMUP_S
                   else "captured after the run's end" if t > end
                   else "not after the capture before it (repeated or out of order)" if last is not None and t <= last
                   else None)
            if why:
                inc.append("capture %d: %s" % (k, why))
            else:
                edges_ok.append(((t - start) / 1e9, o))
                last = t
        if len(inc) > 10:
            inc[10:] = ["... %d more" % (len(inc) - 10)]
        if _u32(requested) and len(offs) < requested:
            inc.append("%d of %d requested edges measured" % (len(offs), requested))
    sweeps, sinc = (_pulse_sweeps(raw.get("pulseSweeps"), start, end, beat) if bounds
                    else ([], ["pulseSweeps not checked: no run bounds"]))
    inc += sinc
    swf = raw.get("pulseSweepFailures")
    if not isinstance(swf, list) or not all(isinstance(x, str) for x in swf):
        inc.append("pulseSweepFailures not recorded as a list of texts")
    else:
        inc += ["a scheduled pulse-count sweep could not be acquired: %s" % x for x in swf]
    if inc:
        return None, inc, definite
    end_s = (end - start) / 1e9
    snaps, b, c, problems = _window(raw.get("snapshots"), start, -BASELINE_BEFORE_S, TIMING_WARMUP_S + _EPS, end_s)
    if problems:
        return None, problems, definite
    # Task 15c: a cut still undecided at the closing snapshot has no cause yet; the eligible cuts arrive with their events.
    gauges = [k for k in CUT_GAUGES if snaps[c]["bridge.cutRecord." + k]]
    if gauges:
        inc.append("a cut still undecided at the end (%s)" % ", ".join(
            "%s %d" % (k, snaps[c]["bridge.cutRecord." + k]) for k in gauges))
    inc += _event_problems(snaps, _intervals(snaps), b, c)
    need = max(MIN_JUDGED_S, 0.9 * (requested - 1) * beat)
    if snaps[c]["t_s"] - snaps[b]["t_s"] < need:
        inc.append("judged %.1f s, less than %.1f s (at least %g s, and 0.9 beat per requested edge)"
                   % (snaps[c]["t_s"] - snaps[b]["t_s"], need, MIN_JUDGED_S))
    covered = sum(sw["spanS"] for sw in sweeps)
    if covered < PULSE_COVERAGE * (snaps[c]["t_s"] - snaps[b]["t_s"]) - _EPS:
        inc.append("pulse-count sweeps cover %.1f s of the %.1f s judged (%d%% needed)"
                   % (covered, snaps[c]["t_s"] - snaps[b]["t_s"], int(100 * PULSE_COVERAGE)))
    cds = [s["bridge.commonDelayMs"] for s in snaps[b:c + 1]]
    if max(cds) - min(cds) > 1e-6:
        inc.append("commonDelay changed during the run (%.3f .. %.3f ms)" % (min(cds), max(cds)))
        return None, inc, definite
    offs_ok = [o for _, o in edges_ok]
    mean = sum(offs_ok) / len(offs_ok)   # the gate's estimator (judge_timing's mean offset)
    if mode == "calibration":
        expected, half = mean, SHIP_P2P_MS   # the latency is what is measured: the sweeps paired around it
    else:
        expected = cds[-1]
        half = abs(config["deviceTrimMs"] + config["trimMs"]) + RESIDUAL_WINDOW_MS
    sfail = []
    for k, sw in enumerate(sweeps):
        f, i = pulse_sweep_problems(sw, beat, expected, pulse_edge_half_ms(half, sw["dtS"]))
        sfail += ["pulse count, sweep %d: %s" % (k, x) for x in f]
        inc += ["pulse-count sweep %d: %s" % (k, x) for x in i]
    definite += sfail
    if inc:
        return None, inc, definite
    return {"path": path, "host": host if path == "live" else None, "pulses": pulses, "acquisitionFailures": acq,
            "requested": requested, "edges": edges_ok, "snapshots": snaps, "base": b, "close": c,
            "config": config, "pulseSweeps": len(sweeps), "pulseFailures": sfail, "pulseCoveredS": covered,
            "mode": mode}, [], definite


def validate_timing(raw):
    """(TimingEvidence or None, incomplete reasons, definite failures)."""
    d, inc, definite = _validate(raw)
    if d is None:
        return None, inc, definite
    return TimingEvidence(_json.dumps(raw, sort_keys=True, allow_nan=False)), [], definite


def judge_timing(ev):
    """Gate D's two tiers on validated evidence (validated again here, in full). Ship: peak-to-peak jitter <= 0.5 ms and
    |mean offset - commonDelay| <= 0.2 ms; diagnostic: <= 25 us RMS, <= 50 us peak-to-peak, the residual <= 0.1 ms. Both
    fail on (correctness): rb_hil's faults, errors, exit status or missing done event; missing or duplicated clock edges;
    any increment of late, pushFailures or (Task 15c) the cut record's failing cuts, failing discards, unanchored drops,
    cutFenced, renderer drops, mismatched or rewind drops in any judged interval, and any counter going down;
    an uncorroborated loss ("relocked"); a rewind or a mismatch; an engine or tap restart; held in more than 1 % of the
    snapshots after the first lock; not locked at the end. Genuine breaks (Live's) and destination breaks (eligible
    cuts, one per event): rates and review flags, never failures."""
    if not isinstance(ev, TimingEvidence):
        raise TypeError("judge_timing takes a TimingEvidence from validate_timing")
    d, inc, _ = _validate(_json.loads(ev.raw))
    if d is None:
        raise ValueError("the evidence does not validate: " + "; ".join(inc))
    return _judge(d)


def _judge(d):
    snaps, b, c = d["snapshots"], d["base"], d["close"]
    ivs = _intervals(snaps)   # interval k ends at snapshot k + 1
    judged = list(range(b, c))
    cd = snaps[c]["bridge.commonDelayMs"]
    st = timing_stats([o for _, o in d["edges"]])
    residual = st["meanMs"] - cd
    ship, diag, notes = [], [], []
    calibration = d["mode"] == "calibration"
    # Calibration exempts only the mean residual (what the trim corrects); the jitter rules and every counter and pulse
    # rule apply as in the gate.
    if st["p2pMs"] > SHIP_P2P_MS + _EPS:
        ship.append("jitter %.3f ms peak-to-peak (more than 0.5 ms)" % st["p2pMs"])
    if st["rmsMs"] > DIAG_RMS_MS + _EPS or st["p2pMs"] > DIAG_P2P_MS + _EPS:
        diag.append("jitter %.1f us RMS, %.1f us peak-to-peak (more than 25 / 50 us)" % (1000 * st["rmsMs"], 1000 * st["p2pMs"]))
    if not calibration and abs(residual) > SHIP_RESIDUAL_MS + _EPS:
        ship.append("residual %+.2f ms beyond +-0.2 ms (mean offset %.3f ms, commonDelay %.3f ms)" % (residual, st["meanMs"], cd))
    if not calibration and abs(residual) > DIAG_RESIDUAL_MS + _EPS:
        diag.append("residual %+.2f ms beyond +-0.1 ms" % residual)
    correct = (_host_check(d["host"])[1] if d["path"] == "live" else [])
    correct += ["missing clock pulses: %d" % d["pulses"]["missing"]] * bool(d["pulses"]["missing"])
    correct += ["duplicate clock edges: %d" % d["pulses"]["duplicate"]] * bool(d["pulses"]["duplicate"])
    correct += d["pulseFailures"]
    fails, counters, losses, genuine, held = _steady_failures(snaps, ivs, judged, b, c)
    correct += fails
    ship += correct
    diag += correct
    minutes = (snaps[c]["t_s"] - snaps[b]["t_s"]) / 60.0
    rate = clarett_break_rate(d["config"].get("liveBuffer"))
    threshold = poisson_review_threshold(rate * minutes) if rate is not None and minutes > 0 else None
    flag = threshold is not None and genuine >= threshold
    dest = counters["events"]   # Task 15c: destination breaks, beside Live's
    dthreshold = poisson_review_threshold(DESTINATION_BREAK_RATE * minutes) if minutes > 0 else None
    dflag = dthreshold is not None and dest >= dthreshold
    if dest or dflag:
        notes.append("destination breaks: %d in %.1f min (%.3f per minute; %d eligible cuts, %d discards; the reference "
                     "%.4f per minute, the ES-8 in Live at 128 frames, owner to confirm)%s"
                     % (dest, minutes, dest / minutes if minutes else 0.0, counters["eligibleCuts"],
                        counters["eligibleDiscards"], DESTINATION_BREAK_RATE,
                        ": at or above the review threshold %d: for the owner's review" % dthreshold if dflag else ""))
    if genuine or flag:
        notes.append("genuine breaks: %d in %.1f min (%.3f per minute; the Clarett's measured rate %s per minute)%s"
                     % (genuine, minutes, genuine / minutes if minutes else 0.0, rate,
                        ": at or above the review threshold %d: for the owner's review" % threshold if flag else ""))
    for rec in losses:
        notes.append("loss at %.1f s: %s; %s%s" % (
            rec["tS"], ", ".join("%s x%d" % kv for kv in sorted(rec["reasons"].items())) or "reason not recorded",
            ("corroborated by " + ", ".join(rec["by"])) if rec["by"] else "uncorroborated",
            "; liveOutliers moved just before it" if rec["outliersBefore"] else ""))
    mb = max(s["timeline.maxBlocksPerCycle"] for s in snaps[b:c + 1])
    if mb > 2:
        notes.append("maxBlocksPerCycle %d > 2: a fix task raises the budget's factor to it (Decision 33)" % mb)
    filt = {k: (u32_delta(snaps[b]["filter." + k], snaps[c]["filter." + k])
                if snaps[b]["filter." + k] is not None and snaps[c]["filter." + k] is not None else None) for k in FILTER_KEYS}
    for key in ("liveReanchors", "deviceReanchors"):
        if filt[key]:
            notes.append("%s +%d: examine (a true host step, a break, or an anchor period longer than 1 s)" % (key, filt[key]))
    period = filter_period(snaps)
    if period["maxAbsPpm"] is not None and period["maxAbsPpm"] > PERIOD_REVIEW_PPM:
        notes.append("livePeriodPpm reached %+.0f ppm at %.1f s (a healthy Clarett is within about 10 ppm; review above %.0f): "
                     "the tap filter's period was wrong%s" % (
                         period["maxPpm"], period["maxAbsAtS"], PERIOD_REVIEW_PPM,
                         "; with liveReanchors +%d, a Step loop (Gate D rerun: the 650 ppm loop)" % filt["liveReanchors"]
                         if filt["liveReanchors"] else ""))
    if filt["tapEarlyStarts"]:
        notes.append("tapEarlyStarts +%d: a driver reporting the scheduled start (Decision 60 residual (1))" % filt["tapEarlyStarts"])
    if filt["liveOutliers"] == 0:
        notes.append("no liveOutliers increment: the runs behind a ship verdict must show the filter at work (repeat longer)")
    for i in judged:
        if ivs[i]["late"] > 0 and ivs[i]["liveOutliers"] > 0:
            notes.append("late +%d at %.1f s beside liveOutliers +%d: examine (Decision 60 residual (2))"
                         % (ivs[i]["late"], ivs[i]["t1_s"], ivs[i]["liveOutliers"]))
    if d["acquisitionFailures"]:
        notes.append("%d acquisition failures (retried; first: %s)" % (len(d["acquisitionFailures"]), d["acquisitionFailures"][0]))
    conf = d["config"]
    margin = late_anchor_margin_ms(conf.get("engineBuffer"), conf.get("rate"), conf.get("deviceTrimMs"), conf.get("trimMs"))
    if margin is not None:
        notes.append("late-anchor margin %.2f ms net of trims (device trim %+.2f ms, trimMs %+.2f ms): a late anchor "
                     "period up to it makes no command late (Decision 60 residual (2))"
                     % (margin, conf["deviceTrimMs"], conf["trimMs"]))
    steady = [ivs[i] for i in judged]
    counters.update({"maxBlocksPerCycle": mb, "locks": sum(iv["locks"] for iv in steady),
                     "losses": sum(iv["losses"] for iv in steady),
                     "lossesBy": {r: sum(iv["lossesBy"][r] for iv in steady) for r in LOSS_REASONS},
                     "liveBreaks": sum(iv["liveBreaks"] for iv in steady),
                     "liveGenerationChanged": any(iv["tapRestart"] for iv in steady),
                     "missingPulses": d["pulses"]["missing"], "duplicateEdges": d["pulses"]["duplicate"]})
    return {"path": d["path"], "evidence": "complete", "stats": st, "edgesRequested": d["requested"],
            "edgesMeasured": len(d["edges"]), "commonDelayMs": cd, "residualMs": residual, "counters": counters,
            "losses": losses, "genuineBreaks": genuine, "durationS": 60.0 * minutes,
            "breakRatePerMin": genuine / minutes if minutes else None, "clarettRatePerMin": rate,
            "reviewThreshold": threshold, "reviewFlag": flag, "heldFraction": held, "filter": filt, "filterPeriod": period,
            "destinationBreaks": dest, "destinationRatePerMin": dest / minutes if minutes else None,
            "destinationReferencePerMin": DESTINATION_BREAK_RATE, "destinationReviewThreshold": dthreshold,
            "destinationReviewFlag": dflag,
            "pulseSweeps": d["pulseSweeps"], "pulseCoveredS": d["pulseCoveredS"], "mode": d["mode"],
            "calibration": _calibration(st["meanMs"], cd, d["config"]["deviceTrimMs"]) if calibration else None,
            "lateAnchorMarginMs": margin, "ship": _tier(ship), "diagnostic": _tier(diag), "notes": notes}


def evaluate_timing(raw):
    """validate, then judge; evidence that does not validate is never a pass: "incomplete" with every missing or invalid
    item named, or "fail" when a definite failure (rb_hil's outcome, clock edges) was found."""
    d, incomplete, definite = _validate(raw)
    if d is not None:
        return _judge(d)
    reasons = list(definite) + ["incomplete: " + r for r in incomplete]
    tier = {"verdict": "fail" if definite else "incomplete", "reasons": reasons}
    raw = raw if isinstance(raw, dict) else {}
    offs = [o for o in raw.get("offsetsMs") if _finite(o)] if isinstance(raw.get("offsetsMs"), list) else []
    return {"path": raw.get("path"), "evidence": "incomplete", "stats": timing_stats(offs),
            "edgesRequested": raw.get("edgesRequested"), "edgesMeasured": len(offs), "commonDelayMs": None,
            "residualMs": None, "counters": {}, "losses": [], "genuineBreaks": 0, "durationS": None,
            "breakRatePerMin": None, "clarettRatePerMin": None, "reviewThreshold": None, "reviewFlag": False,
            "destinationBreaks": 0, "destinationRatePerMin": None, "destinationReferencePerMin": DESTINATION_BREAK_RATE,
            "destinationReviewThreshold": None, "destinationReviewFlag": False,
            "heldFraction": None, "filter": None, "filterPeriod": None, "lateAnchorMarginMs": None, "ship": tier,
            "diagnostic": dict(tier, reasons=list(reasons)), "notes": []}


def _host_check(host):
    """(incomplete, definite) for rb_hil's outcome: each field typed on its own; a known failure counts even when a
    companion field is missing or mistyped."""
    if not isinstance(host, dict):
        return ["rb_hil's outcome (exit, completed, faults, errors) not recorded"], []
    inc, definite = [], []
    ex = host.get("exit")
    if not isinstance(ex, int) or isinstance(ex, bool):
        inc.append("rb_hil's exit status not recorded as an integer")
    elif ex != 0:
        definite.append("rb_hil exited %d" % ex)
    done = host.get("completed")
    if not isinstance(done, bool):
        inc.append("rb_hil's completion not recorded as true or false")
    elif not done:
        definite.append("rb_hil ended without its done event")
    for key, label in (("faults", "fault"), ("errors", "error")):
        v = host.get(key)
        if not isinstance(v, list) or not all(isinstance(x, str) for x in v):
            inc.append("rb_hil's %s not recorded as a list of texts" % key)
            v = [x for x in v if isinstance(x, str)] if isinstance(v, list) else []
        definite += ["rb_hil %s: %s" % (label, x) for x in v]
    return inc, definite


def _config_check(config):
    if not isinstance(config, dict):
        return {}, ["config is not an object"]
    inc = []
    for key in ("liveBuffer", "engineBuffer"):
        v = config.get(key)
        if v is not None and not (_u32(v) and v > 0):
            inc.append("config.%s is not a positive integer" % key)
    v = config.get("rate")
    if v is not None and not _finite(v):
        inc.append("config.rate is not a finite number")
    # The trims in force (Task 15a fixes 9) are required evidence in every mode: explicit, finite, within the engine's
    # admitted range (StudioConfig::kMaxTrimMs; test_hil_timing asserts MAX_TRIM_MS against config.h).
    for key in ("deviceTrimMs", "trimMs"):
        v = config.get(key)
        if not _finite(v) or abs(v) > MAX_TRIM_MS:
            inc.append("config.%s, the trim in force, is not given as a number within +-%g ms (a normal run follows the "
                       "calibration: --measure-trim, then --device-trim-ms)" % (key, MAX_TRIM_MS))
    v = config.get("tempo")
    if v is not None and not (_finite(v) and v > 0):
        inc.append("config.tempo is not a positive number")
    return {k: config.get(k) for k in ("liveBuffer", "engineBuffer", "rate", "deviceTrimMs", "trimMs", "tempo")}, inc



def _match_losses(ivs, judged):
    """Corroboration as a maximum matching with one-use breaks: each loss in a judged interval i may take one unit of
    the tap's breaks or generation changes in interval i-1, i or i+1. Losses in interval order, each taking the earliest
    eligible unit: for windows whose both ends grow with i this leftmost-available rule is a maximum matching (exchange
    argument: a unit left of the one taken is out of reach of every later loss). Returns (records, uncorroborated,
    genuine)."""
    cap = [iv["liveBreaks"] + (1 if iv["tapRestart"] else 0) for iv in ivs]
    out, uncorroborated, genuine = [], 0, 0
    for i in judged:
        iv = ivs[i]
        if iv["losses"] == 0:
            continue
        need, by = iv["losses"], []
        for j, where in ((i - 1, "previous"), (i, "same"), (i + 1, "following")):
            if 0 <= j < len(ivs) and need > 0 and cap[j] > 0:
                take = min(need, cap[j])
                cap[j] -= take
                need -= take
                by.append("%s (%s interval)" % ("liveBreaks" if ivs[j]["liveBreaks"] else "liveGeneration", where))
        genuine += iv["losses"] - need
        uncorroborated += need
        out.append({"tS": iv["t1_s"], "count": iv["losses"], "reasons": {r: n for r, n in iv["lossesBy"].items() if n},
                    "corroborated": iv["losses"] - need, "by": by,
                    "outliersBefore": i > 0 and ivs[i - 1]["liveOutliers"] > 0})
    return out, uncorroborated, genuine


def _tier(reasons):
    return {"verdict": "fail" if reasons else "pass", "reasons": list(reasons)}


TRIM_STEP_MS = 0.01            # the recommended trim is rounded to this (what the owner types into config.json)
TRIM_RESIDUAL_MARGIN = 0.5     # the predicted residual after the trim stays within this share of the ship limit


def _calibration(mean_ms, cd_ms, current_ms):
    """The trim a calibration run calls for, from the gate's own estimator (the mean offset): required = current +
    (commonDelay - mean) = -(mean - commonDelay - current); rounded to TRIM_STEP_MS; the residual it predicts after it is
    applied (mean + (trim - current) - commonDelay). Refused (trimMs None, why) when the required trim lies outside the
    admitted range (+-MAX_TRIM_MS) or the predicted residual exceeds TRIM_RESIDUAL_MARGIN of the ship limit."""
    required = current_ms + (cd_ms - mean_ms)
    trim = round(required / TRIM_STEP_MS) * TRIM_STEP_MS
    predicted = mean_ms + (trim - current_ms) - cd_ms
    out = {"meanMs": mean_ms, "commonDelayMs": cd_ms, "deviceTrimMs": current_ms, "requiredTrimMs": required,
           "trimMs": trim, "predictedResidualMs": predicted, "why": ""}
    if abs(required) > MAX_TRIM_MS + _EPS:
        out.update(trimMs=None, why="the required trim %.2f ms is outside the admitted range (+-%g ms): the latency cannot "
                                    "be corrected by deviceTrimMs" % (required, MAX_TRIM_MS))
    elif abs(predicted) > TRIM_RESIDUAL_MARGIN * SHIP_RESIDUAL_MS + _EPS:
        out.update(trimMs=None, why="the trim %.2f ms would leave a residual of %+.3f ms" % (trim, predicted))
    return out


def trim_recommendation(res, current=None):
    """--measure-trim: the trim to set, only after a complete calibration run that passed every rule but the mean residual
    (jitter within the ship tier, every pulse there, no counter moving, rb_hil clean), and only when it is in range and
    predicted to pass the residual rule (_calibration). The trim in force is the run's own (config.deviceTrimMs); `current`
    is kept for callers and ignored. (trim or None, why)."""
    if res.get("evidence") != "complete":
        return None, "the run's evidence is %s" % res.get("evidence")
    if res.get("mode") != "calibration":
        return None, "not a calibration run (--measure-trim)"
    if res["ship"]["verdict"] != "pass":
        return None, "the calibration run failed: " + "; ".join(res["ship"]["reasons"])
    cal = res["calibration"]
    return (cal["trimMs"], cal["why"]) if cal["trimMs"] is not None else (None, cal["why"])


def evaluate_timing_runs(results):
    """A set of runs (Gate D's four HIL runs, or the real-Live runs): every run's own tiers (anything but pass keeps the
    set from passing), the residuals within 0.2 ms of each other (raw offsets are never compared across runs), and the
    genuine breaks against the review threshold over the runs' total time."""
    residuals = [r["residualMs"] for r in results if _finite(r.get("residualMs"))]
    spread = max(residuals) - min(residuals) if len(residuals) >= 2 else 0.0
    out = {}
    for tier in ("ship", "diagnostic"):
        reasons, worst = ([], "pass") if results else (["incomplete: no runs"], "incomplete")
        for i, r in enumerate(results):
            v = r[tier]["verdict"]
            if v != "pass":
                reasons.append("run %d: %s" % (i + 1, v))
                worst = "fail" if v == "fail" or worst == "fail" else "incomplete"
        if tier == "ship" and spread > SHIP_AGREE_MS + _EPS:
            reasons.append("residuals differ by %.2f ms (more than 0.2 ms)" % spread)
            worst = "fail"
        out[tier] = {"verdict": worst, "reasons": reasons}
    genuine = sum(r.get("genuineBreaks") or 0 for r in results)
    minutes = sum((r.get("durationS") or 0.0) / 60.0 for r in results)
    rated = [((r.get("durationS") or 0.0) / 60.0) * r["clarettRatePerMin"] for r in results
             if r.get("clarettRatePerMin") is not None]
    threshold = poisson_review_threshold(sum(rated)) if rated else None
    dest = sum(r.get("destinationBreaks") or 0 for r in results)   # Task 15c
    dthreshold = poisson_review_threshold(DESTINATION_BREAK_RATE * minutes) if minutes > 0 else None
    out.update({"residualSpreadMs": spread, "genuineBreaks": genuine, "minutes": minutes, "reviewThreshold": threshold,
                "reviewFlag": threshold is not None and genuine >= threshold, "destinationBreaks": dest,
                "destinationReviewThreshold": dthreshold, "destinationReviewFlag": dthreshold is not None and dest >= dthreshold})
    return out


# ---- checklist T7: a deliberate restart (no timing verdict) ----

def evaluate_restart(snapshots, op_ns, end_ns, relock_max_s=RELOCK_MAX_S):
    """A deliberate restart (a buffer or latency change, Restart audio) at op_ns, judged up to end_ns from one instance's
    snapshots (the same window as the timing evaluator: the last snapshot before the operation, every snapshot to the
    first at or after end_ns, one support snapshot on either side): exactly one engine restart (bridge.generation) after
    the operation; locked again (held false, a new lock) within relock_max_s of the last snapshot before that restart;
    no rewind or mismatch after the operation; from the relock on, the ordinary steady-run rules with the relock snapshot
    as baseline (nothing after it is swallowed). The recovery's own cuts, late, dropped and missing pulses are expected
    and not judged. {"verdict", "reasons", "restartS", "relockS"}."""
    res = {"verdict": "incomplete", "reasons": [], "restartS": None, "relockS": None, "attempt": None}
    if not _finite(op_ns) or not _finite(end_ns) or end_ns <= op_ns:
        res["reasons"] = ["incomplete: the operation's time and the end after it not given"]
        return res
    snaps, p, n, problems = _window(snapshots, op_ns, -MAX_GAP_S, 0.0, (end_ns - op_ns) / 1e9)
    if problems:
        res["reasons"] = ["incomplete: " + x for x in problems]
        return res
    ivs = _intervals(snaps)   # interval k ends at snapshot k + 1
    # Restarts: changes between nonzero engine generations (a held snapshot may catch the engine stopped, generation 0,
    # in the middle of its restart: a transient, not a restart of its own).
    changes, gen = [], snaps[p]["bridge.generation"]
    for i in range(p + 1, n + 1):
        g = snaps[i]["bridge.generation"]
        if g != 0 and g != gen:
            if gen != 0 or not changes:
                changes.append(i)
            gen = g
    if snaps[p]["bridge.generation"] == 0:
        res["reasons"] = ["incomplete: the engine was not running before the operation (generation 0)"]
        return res
    fails = ["restarted %d times after the operation (once expected)" % len(changes)] if len(changes) != 1 else []
    for reason in ("rewind", "mismatch"):
        m = sum(ivs[k]["lossesBy"][reason] for k in range(p, n))
        fails += ["%s: %d" % (reason, m)] * bool(m)
    # Throughout (recovery included): the timeline's counters never go down (the plug-in's and the tap's are cumulative
    # for the instance's life), the bridge's only where the engine's generation changed (a new start counts from 0), the
    # loss reasons add up to the losses.
    for k in range(p, n):
        for key, (inc, down) in sorted(ivs[k]["steps"].items()):
            if down and not (key.startswith("bridge.") and ivs[k]["engineRestart"]):
                fails.append("%s went down at %.1f s (a reset, or evidence that cannot be trusted)" % (key, ivs[k]["t1_s"]))
        fails += [x for x in _accounting(snaps, k) if x.startswith("loss accounting")]
    gaps = []
    if len(changes) == 1:
        c = changes[0]
        # The restart began after the last snapshot of the old generation (q); the relock is measured from there.
        q = next(i for i in range(p + 1, n + 1) if snaps[i]["bridge.generation"] != snaps[p]["bridge.generation"]) - 1
        res["restartS"] = snaps[c]["t_s"]
        res["attempt"] = restart_attempt_text(snaps[c])   # Task 15c (GD-3): the cause of the restart judged
        r = next((i for i in range(c, n + 1) if not snaps[i]["timeline.held"]
                  and _counter_steps(snaps[q]["timeline.locks"], snaps[i]["timeline.locks"])[0] > 0), None)
        res["relockS"] = None if r is None else snaps[r]["t_s"] - snaps[q]["t_s"]
        # The relocks the restart explains: before it every lock follows a counted loss; from its start to the relock
        # at most one more (Live re-activates the plug-in at a buffer change: FrameLock::reset, no loss counted).
        for k in range(p, q):
            if _lock_balance(snaps, k) != 0:
                fails.append("unexplained relock (or lock accounting) at %.1f s before the restart" % ivs[k]["t1_s"])
        if r is not None and sum(_lock_balance(snaps, k) for k in range(q, r)) not in (0, 1):
            fails.append("unexplained relock during the recovery: more locks than the restart explains")
        if r is None or res["relockS"] > relock_max_s + _EPS:
            fails.append("not locked again within %g s of the restart" % relock_max_s)
        elif r == n:
            gaps.append("no snapshot after the relock: the run after it cannot be judged")
        else:
            fails += _steady_failures(snaps, ivs, list(range(r, n)), r, n)[0]
            gaps += _event_problems(snaps, ivs, r, n)   # Task 15c: the same record rules after the relock
            if any(snaps[n]["bridge.cutRecord." + k] for k in CUT_GAUGES):
                gaps.append("a cut still undecided at the end")
    fails = list(dict.fromkeys(fails))   # an interval both checks saw once
    res["reasons"] = fails + ["incomplete: " + g for g in gaps]
    res["verdict"] = "fail" if fails else ("incomplete" if gaps else "pass")
    return res
