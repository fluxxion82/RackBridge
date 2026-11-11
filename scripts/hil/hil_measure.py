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
# Fail-closed by construction. A run's evidence (raw: the offsets with their capture times, the requested edge count, the
# capture's pulse counts, the plug-in's timestamped snapshots, the run's start, its configuration, its deliberate
# operations and, on the native path, rb_hil's own outcome) goes through validate_timing(), the only constructor of a
# TimingEvidence. Every field is checked there (present, of its type, finite, unsigned 32-bit where a counter, consistent:
# a warm-up baseline, an observation after the last edge, a constant commonDelay in each steady segment, at least the
# requested edges); anything missing or invalid is named and the verdict is "incomplete". judge_timing() takes only a
# TimingEvidence and is the only place a "pass" can come from. Definite failures that need no complete record (rb_hil's
# faults, errors, exit status and missing done event; missing or duplicated clock edges) are reported either way and make
# the verdict "fail". The --timing-live path (rb_hil's snapshot events) and the --timing-scope path (the plug-in's
# snapshots log) give the same evidence and are judged by the same rules. Times in milliseconds unless named otherwise.

CLICK_LEVEL = 0.5            # V: the click's threshold on CH1 (a line-level pulse or Live's impulse through the Clarett)
CLICK_HYSTERESIS = 0.2
CLICK_SCOPE = (1.0, -3.0)    # CH1 V/div and offset: -1 .. +7 V on screen
EDGE_SCOPE = (1.0, -2.5)     # CH2: the clock's 0 / 5 V gate
MAX_EDGE_OFFSET_S = 0.1      # pairing reach between a click and its edge (clicks are 0.5 s apart at 120 BPM)
TIMING_TIMEBASES = (0.0005, 0.001, 0.002, 0.005, 0.01, 0.02, 0.05)
SHIP_P2P_MS, SHIP_RESIDUAL_MS, SHIP_AGREE_MS = 0.5, 0.2, 0.2
DIAG_RMS_MS, DIAG_P2P_MS, DIAG_RESIDUAL_MS = 0.025, 0.050, 0.1
TIMING_WARMUP_S = 1.0        # the first second: its last snapshot is the baseline
BASELINE_BEFORE_S = 1.5      # a snapshot this long before the start may be the baseline (one a second; none may fall
                             # inside the first second); a first snapshot after the warm-up never is
SEGMENT_BASELINE_S = 2.0     # after a restart's recovery window: the segment's first snapshot within this
HELD_MAX_FRACTION = 0.01     # held in more than 1 % of the steady snapshots after the first lock fails
REVIEW_TAIL = 0.01           # the review threshold: the smallest n whose Poisson tail is under 1 %
RECOVERY_S = 5.0             # a restart operation's window: one engine restart and a relock inside it
HOLD_DEFAULT_S = 10.0        # a hold operation (a freeze, Live's stop): losses and holds excused this long
RESTART_OPS = ("buffer", "latency", "restart")   # deliberate operations that restart the engine (Decision 31)
HOLD_OPS = ("freeze", "stop")                    # deliberate operations that may hold the timeline, no restart
MAX_TRIM_MS = 50.0           # StudioConfig::kMaxTrimMs
LATE_ANCHOR_ALLOWANCE_MS = 2.5   # alignment.h kLateAnchorAllowanceNanos
U32 = 1 << 32
LOSS_REASONS = ("noRecord", "newTimeline", "rewind", "stale", "dropout", "mismatch")
FILTER_KEYS = ("liveReanchors", "liveOutliers", "deviceReanchors", "deviceOutliers", "liveLargeOutliers", "tapEarlyStarts")
COUNTERS = (("late", "late"), ("dropped", "dropped"), ("pushFailures", "push failures"), ("cuts", "cuts"),
            ("cutFenced", "cutFenced"))
# What every evaluated snapshot must carry (validate_timing): "bridge.x" and "timeline.x" key paths.
BRIDGE_REQUIRED = ("generation", "foreign", "commonDelayMs") + tuple(k for k, _ in COUNTERS)
TIMELINE_REQUIRED = ("held", "locks", "losses", "maxBlocksPerCycle", "liveBreaks", "liveGeneration") + tuple(
    "lossesBy." + r for r in LOSS_REASONS)
SNAPSHOT_REQUIRED = tuple("bridge." + k for k in BRIDGE_REQUIRED) + tuple("timeline." + k for k in TIMELINE_REQUIRED)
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
    clock edge is absent: a missing pulse, or an edge beyond the window), "duplicate" (more than one edge: an extra
    pulse), or "acquisition" (not exactly one click on screen: the scope's, retried), "why"}. Every CH2 rising edge on
    screen counts (the window is far shorter than a beat)."""
    clicks = [t for t, r in edges(ch1["times_s"], ch1["voltages_v"], click_level, CLICK_HYSTERESIS) if r]
    rises = [t for t, r in edges(ch2["times_s"], ch2["voltages_v"], edge_level, EDGE_HYSTERESIS) if r]
    if len(clicks) != 1:
        return {"kind": "acquisition", "why": "%d clicks on screen (one expected)" % len(clicks)}
    span = ch2["times_s"][-1] - ch2["times_s"][0] if ch2["times_s"] else 0.0
    offsets, missing, duplicates, strays = pair_clicks(clicks, rises, max(span, MAX_EDGE_OFFSET_S))
    if missing:
        return {"kind": "missing", "why": "no clock edge on screen with the click (a missing pulse, or beyond the window)"}
    if duplicates or strays:
        return {"kind": "duplicate", "why": "%d clock edges with one click" % len(rises)}
    return {"kind": "ok", "offset_s": offsets[0], "why": None}


def timing_timebase(expected_ms):
    """(s/div, position) for a capture triggered on the click one division from the left that holds the click and an edge
    expected_ms later with 3 ms to spare."""
    need = (max(0.0, expected_ms) + 3.0) / 1000.0
    tb = next((t for t in TIMING_TIMEBASES if (DIVS_H - 1) * t >= need), TIMING_TIMEBASES[-1])
    return tb, (DIVS_H / 2.0 - 1) * tb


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
    """The Clarett's measured rate of genuine breaks per minute (Live closed, a trivial IOProc, Task 12a): 0.15 at 64
    frames, 0.059 at 128 and above; None when Live's buffer is not known."""
    if live_buffer is None:
        return None
    return 0.15 if live_buffer <= 64 else 0.059


def poisson_review_threshold(mean, tail=REVIEW_TAIL):
    """The smallest n whose Poisson tail P(X >= n) at `mean` is under `tail` (Gate D's review threshold)."""
    if not _finite(mean) or mean < 0:
        return None
    term = math.exp(-mean)
    below = 0.0   # P(X < n)
    n = 0
    while 1.0 - below >= tail and n <= 10000:
        below += term
        n += 1
        term *= mean / n
    return n


def late_anchor_margin_ms(engine_buffer, rate, device_trim_ms=0.0, trim_ms=0.0):
    """Decision 60 residual (2): a foreign engine's slack, max(B/F, 2.5 ms), net of the negative trims (a negative device
    trim or trimMs moves every due time earlier by as much); None when the buffer or the rate is not known."""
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
    """The snapshot lines of instance `label` ("<stamp> <json>", the JSON's instance.label) as snapshot events
    {"t_ns" (epoch), "bridge", "timeline"}, within [t_from_ns, t_to_ns] when given."""
    import json as _json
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
        out.append({"ev": "snapshot", "t_ns": t, "bridge": snap.get("bridge"), "timeline": snap.get("timeline")})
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


# ---- validation: the only constructor of TimingEvidence ----

class TimingEvidence(object):
    """A fully validated run (validate_timing builds it; judge_timing accepts nothing else)."""
    _token = object()

    def __init__(self, token, **fields):
        if token is not TimingEvidence._token:
            raise TypeError("TimingEvidence comes from validate_timing() only")
        self.__dict__.update(fields)


def _operations(raw_ops, incomplete):
    ops = []
    for k, op in enumerate(raw_ops or []):
        t, what = (op or {}).get("t_s"), (op or {}).get("what")
        dur = (op or {}).get("duration_s", HOLD_DEFAULT_S if what in HOLD_OPS else RECOVERY_S)
        if not _finite(t) or what not in RESTART_OPS + HOLD_OPS or not _finite(dur) or dur <= 0:
            incomplete.append("operation %d is not a timed %s operation: %r" % (k + 1, "/".join(RESTART_OPS + HOLD_OPS), op))
            continue
        ops.append({"t_s": float(t), "what": what, "duration_s": float(dur)})
    return sorted(ops, key=lambda o: o["t_s"])


def _host_problems(host):
    """rb_hil's own outcome on the native path: definite failures."""
    out = []
    if host.get("exit") != 0:
        out.append("rb_hil exited %s" % host.get("exit"))
    for f in host.get("faults") or []:
        out.append("rb_hil fault: %s" % f)
    for e in host.get("errors") or []:
        out.append("rb_hil error: %s" % e)
    if host.get("completed") is not True:
        out.append("rb_hil ended without its done event")
    return out


def validate_timing(raw):
    """(TimingEvidence or None, incomplete reasons, definite failures). None unless every field is present, typed, finite
    and consistent; definite failures (rb_hil's outcome, missing or duplicated clock edges) are found either way."""
    incomplete, definite = [], []
    path = raw.get("path")
    if path not in ("live", "scope"):
        incomplete.append("path is not live or scope")
    # rb_hil's outcome (native path only; the scope path has no host).
    host = raw.get("host")
    if path == "live":
        if not isinstance(host, dict) or any(k not in host for k in HOST_REQUIRED):
            incomplete.append("rb_hil's outcome (exit, done, faults, errors) not recorded")
            host = None
        else:
            definite += _host_problems(host)
    # The capture.
    pulses = raw.get("pulses")
    if not isinstance(pulses, dict) or not _u32(pulses.get("missing")) or not _u32(pulses.get("duplicate")):
        incomplete.append("the capture's pulse counts (missing, duplicate) not recorded")
        pulses = None
    else:
        if pulses["missing"]:
            definite.append("missing clock pulses: %d" % pulses["missing"])
        if pulses["duplicate"]:
            definite.append("duplicate clock edges: %d" % pulses["duplicate"])
    acq = raw.get("acquisitionFailures")
    if not isinstance(acq, list):
        incomplete.append("acquisitionFailures not recorded")
        acq = []
    requested = raw.get("edgesRequested")
    if not _u32(requested) or requested < 1:
        incomplete.append("edgesRequested not given")
        requested = None
    offs, times = raw.get("offsetsMs"), raw.get("offsetTimesNs")
    if not isinstance(offs, list) or not isinstance(times, list) or len(offs) != len(times):
        incomplete.append("offsetsMs and offsetTimesNs not given as two lists of one length")
        offs, times = [], []
    bad = [i for i, (o, t) in enumerate(zip(offs, times)) if not _finite(o) or not _finite(t)]
    if bad:
        incomplete.append("offset %d (and %d more) is not a finite number" % (bad[0], len(bad) - 1))
    if requested is not None and len(offs) < requested:
        incomplete.append("%d of %d requested edges measured (%d acquisition failures)" % (len(offs), requested, len(acq)))
    start = raw.get("startNs")
    if not _finite(start):
        incomplete.append("startNs not given")
    config = raw.get("config") if isinstance(raw.get("config"), dict) else {}
    ops = _operations(raw.get("operations"), incomplete)
    # The snapshots: every one carries every required field, typed.
    snaps = []
    for k, s in enumerate(raw.get("snapshots") or []):
        if not isinstance(s, dict) or not _finite(s.get("t_ns")):
            incomplete.append("snapshot %d has no time" % k)
            continue
        miss = []
        for key in SNAPSHOT_REQUIRED:
            v = _path(s, key)
            ok = (isinstance(v, bool) if key in ("timeline.held", "bridge.foreign")
                  else (_finite(v) and v >= 0) if key == "bridge.commonDelayMs" else _u32(v))
            if not ok:
                miss.append(key)
        if miss:
            incomplete.append("snapshot at %+.1f s: %s missing or invalid" % (
                (s["t_ns"] - start) / 1e9 if _finite(start) else 0.0, ", ".join(miss)))
            continue
        if _path(s, "bridge.foreign") is not True:
            incomplete.append("snapshot at %+.1f s: the engine is not foreign" % (
                (s["t_ns"] - start) / 1e9 if _finite(start) else 0.0))
        snaps.append(s)
    if not snaps:
        incomplete.append("no snapshots")
    if incomplete or bad:
        return None, incomplete, definite
    snaps.sort(key=lambda s: s["t_ns"])
    ts = [(s["t_ns"] - start) / 1e9 for s in snaps]
    edge = sorted(((t - start) / 1e9, o) for o, t in zip(offs, times))
    # Steady segments around the restart operations.
    restarts = [o for o in ops if o["what"] in RESTART_OPS]
    bounds, t0 = [], 0.0
    for o in restarts:
        bounds.append((t0, o["t_s"]))
        t0 = o["t_s"] + o["duration_s"]
    bounds.append((t0, float("inf")))
    segments = []
    for n, (a, b) in enumerate(bounds):
        if n == 0:
            cand = [i for i, t in enumerate(ts) if -BASELINE_BEFORE_S <= t <= TIMING_WARMUP_S]
            if not cand:
                incomplete.append("no snapshot in the warm-up (the first second): no baseline")
                continue
            base = cand[-1]
        else:
            cand = [i for i, t in enumerate(ts) if a <= t <= a + SEGMENT_BASELINE_S]
            if not cand:
                incomplete.append("no snapshot within %g s after the recovery window ending at %.1f s" % (SEGMENT_BASELINE_S, a))
                continue
            base = cand[0]
        inside = [i for i, t in enumerate(ts) if i > base and t < b]
        if not inside:
            incomplete.append("no observation after the baseline at %.1f s" % ts[base])
            continue
        last = inside[-1]
        cds = [_path(snaps[i], "bridge.commonDelayMs") for i in range(base, last + 1)]
        if max(cds) - min(cds) > 1e-6:
            incomplete.append("commonDelay changed within the steady segment from %.1f s (%.3f .. %.3f ms)"
                              % (ts[base], min(cds), max(cds)))
            continue
        seg_edges = [(t, o) for t, o in edge if max(a, ts[base]) <= t < b]
        if not seg_edges:
            incomplete.append("no edges in the steady segment from %.1f s" % ts[base])
            continue
        if seg_edges[-1][0] > ts[last]:
            incomplete.append("no snapshot after the last edge at %.1f s" % seg_edges[-1][0])
            continue
        segments.append({"from_s": ts[base], "to_s": ts[last], "base": base, "last": last, "commonDelayMs": cds[-1],
                         "edges": seg_edges})
    for o in restarts:   # the restart itself needs a snapshot before it and one after its window
        if not any(t < o["t_s"] for t in ts) or not any(t >= o["t_s"] + o["duration_s"] for t in ts):
            incomplete.append("%s at %.1f s: no snapshot before it and after its %g s window"
                              % (o["what"], o["t_s"], o["duration_s"]))
    if incomplete:
        return None, incomplete, definite
    used = sum(len(s["edges"]) for s in segments)
    filt = {}
    for key in FILTER_KEYS:   # recorded only: whole run, None when a snapshot lacks it
        a, b = _path(snaps[segments[0]["base"]], "timeline.filter." + key), _path(snaps[-1], "timeline.filter." + key)
        filt[key] = u32_delta(a, b) if _u32(a) and _u32(b) else None
    ev = TimingEvidence(TimingEvidence._token, path=path, host=host, pulses=pulses, acquisitionFailures=acq,
                        requested=requested, measured=len(offs), used=used, snapshots=snaps, times=ts,
                        segments=segments, operations=ops, config=config, filter=filt)
    return ev, [], definite


# ---- judging a validated record ----

def _intervals(ev):
    """Every consecutive snapshot pair with its unsigned increments; `steady` when both ends lie in one steady segment."""
    out = []
    seg_of = {}
    for n, s in enumerate(ev.segments):
        for i in range(s["base"], s["last"] + 1):
            seg_of[i] = n
    holds = [o for o in ev.operations if o["what"] in HOLD_OPS]
    for i in range(1, len(ev.snapshots)):
        a, b = ev.snapshots[i - 1], ev.snapshots[i]
        tl = lambda s, k: _path(s, "timeline." + k)   # noqa: E731
        excuse = next((o for o in holds if o["t_s"] <= ev.times[i] and ev.times[i - 1] <= o["t_s"] + o["duration_s"]), None)
        out.append({"t0_s": ev.times[i - 1], "t1_s": ev.times[i], "index": i,
                    "steady": seg_of.get(i - 1) is not None and seg_of.get(i - 1) == seg_of.get(i),
                    "excuse": excuse,
                    "losses": u32_delta(tl(a, "losses"), tl(b, "losses")),
                    "locks": u32_delta(tl(a, "locks"), tl(b, "locks")),
                    "lossesBy": {r: u32_delta(tl(a, "lossesBy." + r), tl(b, "lossesBy." + r)) for r in LOSS_REASONS},
                    "liveBreaks": u32_delta(tl(a, "liveBreaks"), tl(b, "liveBreaks")),
                    "tapRestart": tl(a, "liveGeneration") != tl(b, "liveGeneration"),
                    "engineRestart": _path(a, "bridge.generation") != _path(b, "bridge.generation"),
                    "liveOutliers": u32_delta(*(_path(s, "timeline.filter.liveOutliers") or 0 for s in (a, b))),
                    "liveReanchors": u32_delta(*(_path(s, "timeline.filter.liveReanchors") or 0 for s in (a, b))),
                    "late": u32_delta(_path(a, "bridge.late"), _path(b, "bridge.late"))
                            if _path(a, "bridge.generation") == _path(b, "bridge.generation") else 0})
    return out


def _match_losses(ivs):
    """Corroboration as a maximum matching with one-use breaks. Each steady loss in interval i may take one unit of the
    tap's breaks or generation changes in interval i-1, i or i+1. Processing losses in interval order and giving each the
    earliest eligible unit is a maximum matching: the eligible windows [i-1, i+1] are intervals whose left and right ends
    both grow with i, and for such windows (sorted by right end) the leftmost-available-point rule is optimal by the
    standard exchange argument (a unit left of the one chosen is unusable by every later loss, whose windows start no
    earlier, so taking the leftmost never removes an option a later loss had and the chosen one did not).
    Returns (records, uncorroborated, genuine)."""
    cap = [iv["liveBreaks"] + (1 if iv["tapRestart"] else 0) for iv in ivs]
    out, uncorroborated, genuine = [], 0, 0
    for i, iv in enumerate(ivs):
        if not iv["steady"] or iv["losses"] == 0:
            continue
        need, by = iv["losses"], []
        if iv["excuse"] is not None:
            out.append({"tS": iv["t1_s"], "count": need, "reasons": {r: n for r, n in iv["lossesBy"].items() if n},
                        "corroborated": 0, "by": ["operation: %s" % iv["excuse"]["what"]],
                        "outliersBefore": i > 0 and ivs[i - 1]["liveOutliers"] > 0})
            continue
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


def _restart_checks(ev):
    """Each restart operation: exactly one engine restart (bridge.generation) from the snapshot before it to the first
    after its window, and the timeline locked again (held false, a new lock) inside the window."""
    fails, notes = [], []
    for o in (x for x in ev.operations if x["what"] in RESTART_OPS):
        i0 = max(i for i, t in enumerate(ev.times) if t < o["t_s"])
        i1 = min(i for i, t in enumerate(ev.times) if t >= o["t_s"] + o["duration_s"])
        gens = sum(1 for i in range(i0 + 1, i1 + 1)
                   if _path(ev.snapshots[i], "bridge.generation") != _path(ev.snapshots[i - 1], "bridge.generation"))
        if gens != 1:
            fails.append("%s at %.1f s: the engine restarted %d times (once expected)" % (o["what"], o["t_s"], gens))
        locks0 = _path(ev.snapshots[i0], "timeline.locks")
        relock = next((ev.times[i] for i in range(i0 + 1, i1 + 1)
                       if _path(ev.snapshots[i], "timeline.held") is False
                       and u32_delta(locks0, _path(ev.snapshots[i], "timeline.locks")) > 0
                       and ev.times[i] <= o["t_s"] + o["duration_s"]), None)
        if relock is None:
            fails.append("%s at %.1f s: not locked again within %g s" % (o["what"], o["t_s"], o["duration_s"]))
        else:
            notes.append("%s at %.1f s: restarted once, locked again by %.1f s (snapshots one a second)"
                         % (o["what"], o["t_s"], relock - o["t_s"]))
    return fails, notes


def _tier(reasons):
    return {"verdict": "fail" if reasons else "pass", "reasons": list(reasons)}


def judge_timing(ev):
    """Gate D's two tiers on a validated run. Ship: peak-to-peak jitter <= 0.5 ms; each steady segment's residual (mean
    offset - its commonDelay) within +-0.2 ms. Diagnostic: <= 25 us RMS, <= 50 us peak-to-peak, residuals within +-0.1 ms.
    Both fail on (correctness): rb_hil's faults, errors, exit status or missing done event; missing or duplicated clock
    edges; any increment in a steady segment of late, dropped, pushFailures, cuts or cutFenced (each on its own); an
    uncorroborated loss ("relocked"); a rewind or a mismatch; an engine or tap restart outside a restart operation; a
    restart operation without exactly one restart and a relock; held in more than 1 % of the steady snapshots after the
    first lock; not locked at the end. Genuine breaks: a rate and a review flag, never a failure."""
    if not isinstance(ev, TimingEvidence):
        raise TypeError("judge_timing takes a TimingEvidence (validate_timing)")
    ship, diag, notes = [], [], []
    residual_series, residuals = [], []
    for s in ev.segments:
        mean = sum(o for _, o in s["edges"]) / len(s["edges"])
        s["meanMs"], s["residualMs"] = mean, mean - s["commonDelayMs"]
        residuals.append(s["residualMs"])
        residual_series += [o - s["commonDelayMs"] for _, o in s["edges"]]
    st = timing_stats(residual_series)
    if len(ev.segments) == 1:
        st["meanMs"] = ev.segments[0]["meanMs"]
    else:
        st["meanMs"] = None
    if st["p2pMs"] > SHIP_P2P_MS + _EPS:
        ship.append("jitter %.3f ms peak-to-peak (more than 0.5 ms)" % st["p2pMs"])
    if st["rmsMs"] > DIAG_RMS_MS + _EPS or st["p2pMs"] > DIAG_P2P_MS + _EPS:
        diag.append("jitter %.1f us RMS, %.1f us peak-to-peak (more than 25 / 50 us)" % (1000 * st["rmsMs"], 1000 * st["p2pMs"]))
    for s in ev.segments:
        if abs(s["residualMs"]) > SHIP_RESIDUAL_MS + _EPS:
            ship.append("residual %+.2f ms beyond +-0.2 ms (mean offset %.3f ms, commonDelay %.3f ms, from %.1f s)"
                        % (s["residualMs"], s["meanMs"], s["commonDelayMs"], s["from_s"]))
        if abs(s["residualMs"]) > DIAG_RESIDUAL_MS + _EPS:
            diag.append("residual %+.2f ms beyond +-0.1 ms (from %.1f s)" % (s["residualMs"], s["from_s"]))
    correct = list(_host_problems(ev.host)) if ev.host is not None else []
    if ev.pulses["missing"]:
        correct.append("missing clock pulses: %d" % ev.pulses["missing"])
    if ev.pulses["duplicate"]:
        correct.append("duplicate clock edges: %d" % ev.pulses["duplicate"])
    counters = {key: 0 for key, _ in COUNTERS}
    for s in ev.segments:
        a, b = ev.snapshots[s["base"]], ev.snapshots[s["last"]]
        for key, _ in COUNTERS:
            counters[key] += u32_delta(_path(a, "bridge." + key), _path(b, "bridge." + key))
    for key, label in COUNTERS:
        if counters[key]:
            correct.append("%s: %d" % (label, counters[key]))
    ivs = _intervals(ev)
    steady = [iv for iv in ivs if iv["steady"]]
    for reason in ("rewind", "mismatch"):
        n = sum(iv["lossesBy"][reason] for iv in steady)
        if n:
            correct.append("%s: %d" % (reason, n))
    losses, uncorroborated, genuine = _match_losses(ivs)
    if uncorroborated:
        correct.append("relocked: %d loss%s not corroborated by a break of Live's device"
                       % (uncorroborated, "" if uncorroborated == 1 else "es"))
    for iv in steady:
        if iv["engineRestart"]:
            correct.append("engine restarted (bridge.generation changed) at %.1f s without a restart operation" % iv["t1_s"])
        if iv["tapRestart"]:
            correct.append("liveGeneration changed at %.1f s in a steady run (a tap restart)" % iv["t1_s"])
    rfails, rnotes = _restart_checks(ev)
    correct += rfails
    notes += rnotes
    holds = [o for o in ev.operations if o["what"] in HOLD_OPS]
    first_lock = next((i for i, s in enumerate(ev.snapshots) if _path(s, "timeline.locks") >= 1), None)
    in_steady = set(i for s in ev.segments for i in range(s["base"], s["last"] + 1))
    counted = [i for i in sorted(in_steady) if first_lock is not None and i >= first_lock
               and not any(o["t_s"] <= ev.times[i] <= o["t_s"] + o["duration_s"] for o in holds)]
    held_fraction = (sum(1 for i in counted if _path(ev.snapshots[i], "timeline.held")) / float(len(counted))
                     if counted else 1.0)
    if held_fraction > HELD_MAX_FRACTION + _EPS:
        correct.append("held in %.1f%% of the steady snapshots after the first lock (more than 1%%)" % (100 * held_fraction))
    last = ev.snapshots[-1]
    if _path(last, "timeline.held") or _path(last, "timeline.locks") < 1:
        correct.append("not locked at the end")
    ship += correct
    diag += correct
    minutes = sum(s["to_s"] - s["from_s"] for s in ev.segments) / 60.0
    rate = clarett_break_rate(ev.config.get("liveBuffer"))
    threshold = poisson_review_threshold(rate * minutes) if rate is not None and minutes > 0 else None
    flag = threshold is not None and genuine >= threshold
    if genuine or flag:
        notes.append("genuine breaks: %d in %.1f min (%.3f per minute; the Clarett's measured rate %s per minute)%s"
                     % (genuine, minutes, genuine / minutes if minutes else 0.0, rate,
                        ": at or above the review threshold %d: for the owner's review" % threshold if flag else ""))
    for rec in losses:
        notes.append("loss at %.1f s: %s; %s%s" % (
            rec["tS"], ", ".join("%s x%d" % kv for kv in sorted(rec["reasons"].items())) or "reason not recorded",
            ("corroborated by " + ", ".join(rec["by"])) if rec["by"] else "uncorroborated",
            "; liveOutliers moved just before it" if rec["outliersBefore"] else ""))
    mb = max(_path(s, "timeline.maxBlocksPerCycle") for s in ev.snapshots)
    if mb > 2:
        notes.append("maxBlocksPerCycle %d > 2: a fix task raises the budget's factor to it (Decision 33)" % mb)
    filt = ev.filter
    for key in ("liveReanchors", "deviceReanchors"):
        if filt.get(key):
            notes.append("%s +%d: examine (a true host step, a break, or an anchor period longer than 1 s)" % (key, filt[key]))
    if filt.get("tapEarlyStarts"):
        notes.append("tapEarlyStarts +%d: a driver reporting the scheduled start (Decision 60 residual (1))" % filt["tapEarlyStarts"])
    if filt.get("liveOutliers") == 0:
        notes.append("no liveOutliers increment: the runs behind a ship verdict must show the filter at work "
                     "(repeat longer, 10 minutes)")
    for iv in steady:
        if iv["late"] > 0 and iv["liveOutliers"] > 0:
            notes.append("late +%d at %.1f s beside liveOutliers +%d: examine (Decision 60 residual (2))"
                         % (iv["late"], iv["t1_s"], iv["liveOutliers"]))
    if ev.acquisitionFailures:
        notes.append("%d acquisition failures (retried; first: %s)" % (len(ev.acquisitionFailures), ev.acquisitionFailures[0]))
    if ev.used < ev.measured:
        notes.append("%d edges inside deliberate operations' windows left out" % (ev.measured - ev.used))
    c = ev.config
    margin = late_anchor_margin_ms(c.get("engineBuffer"), c.get("rate"), c.get("deviceTrimMs"), c.get("trimMs"))
    if margin is not None:
        notes.append("late-anchor margin %.2f ms net of trims (device trim %+.2f ms, trimMs %+.2f ms): a late anchor "
                     "period up to it makes no command late (Decision 60 residual (2))"
                     % (margin, c.get("deviceTrimMs") or 0.0, c.get("trimMs") or 0.0))
    counters.update({"maxBlocksPerCycle": mb, "locks": sum(iv["locks"] for iv in steady),
                     "losses": sum(iv["losses"] for iv in steady),
                     "lossesBy": {r: sum(iv["lossesBy"][r] for iv in steady) for r in LOSS_REASONS},
                     "liveBreaks": sum(iv["liveBreaks"] for iv in steady),
                     "liveGenerationChanged": any(iv["tapRestart"] for iv in steady),
                     "missingPulses": ev.pulses["missing"], "duplicateEdges": ev.pulses["duplicate"]})
    return {"path": ev.path, "evidence": "complete", "stats": st, "edgesRequested": ev.requested,
            "edgesMeasured": ev.measured, "commonDelayMs": ev.segments[0]["commonDelayMs"] if len(ev.segments) == 1 else None,
            "residualMs": residuals[0] if len(residuals) == 1 else max(residuals, key=abs),
            "segments": [{k: s[k] for k in ("from_s", "to_s", "commonDelayMs", "meanMs", "residualMs")} for s in ev.segments],
            "residuals": residuals, "counters": counters, "losses": losses, "genuineBreaks": genuine,
            "durationS": 60.0 * minutes, "breakRatePerMin": genuine / minutes if minutes else None,
            "clarettRatePerMin": rate, "reviewThreshold": threshold, "reviewFlag": flag, "heldFraction": held_fraction,
            "filter": filt, "lateAnchorMarginMs": margin, "ship": _tier(ship), "diagnostic": _tier(diag), "notes": notes}


def evaluate_timing(raw):
    """validate_timing, then judge_timing; evidence that does not validate is never a pass: "incomplete" with every
    missing or invalid item named, or "fail" when a definite failure (rb_hil's outcome, clock edges) was found."""
    ev, incomplete, definite = validate_timing(raw)
    if ev is not None:
        return judge_timing(ev)
    reasons = list(definite) + ["incomplete: " + r for r in incomplete]
    tier = {"verdict": "fail" if definite else "incomplete", "reasons": reasons}
    offs = [o for o in (raw.get("offsetsMs") or []) if _finite(o)]
    return {"path": raw.get("path"), "evidence": "incomplete", "stats": timing_stats(offs),
            "edgesRequested": raw.get("edgesRequested"), "edgesMeasured": len(raw.get("offsetsMs") or []),
            "commonDelayMs": None, "residualMs": None, "residuals": [], "segments": [], "counters": {}, "losses": [],
            "genuineBreaks": 0, "durationS": None, "breakRatePerMin": None, "clarettRatePerMin": None,
            "reviewThreshold": None, "reviewFlag": False, "heldFraction": None, "filter": None,
            "lateAnchorMarginMs": None, "ship": tier, "diagnostic": dict(tier, reasons=list(reasons)), "notes": []}


def evaluate_timing_runs(results):
    """A set of runs (Gate D's four HIL runs, or the real-Live runs): every run's own tiers (anything but pass keeps the
    set from passing), the residuals within 0.2 ms of each other (raw offsets are never compared across runs: commonDelay
    moves with the buffer), and the genuine breaks against the review threshold over the runs' total time."""
    residuals = [x for r in results for x in (r.get("residuals") or [])]
    spread = max(residuals) - min(residuals) if len(residuals) >= 2 else 0.0
    out = {}
    for tier in ("ship", "diagnostic"):
        reasons, worst = [], "pass" if results else "incomplete"
        if not results:
            reasons.append("incomplete: no runs")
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
    out.update({"residualSpreadMs": spread, "genuineBreaks": genuine, "minutes": minutes, "reviewThreshold": threshold,
                "reviewFlag": threshold is not None and genuine >= threshold})
    return out
