#include "rackbridge/modulators.h"
#include <cmath>
#include <type_traits>

namespace rackbridge {

static_assert(std::is_trivially_copyable_v<ModSettings>, "the settings ride in a RouteBank");

namespace {
constexpr double kPi = 3.14159265358979323846;
double clampTo(double v, double lo, double hi) noexcept RB_NONBLOCKING { return v < lo ? lo : (v > hi ? hi : v); }
float boundedOr(float v, double lo, double hi, float def) noexcept RB_NONBLOCKING {
  return std::isfinite(v) ? float(clampTo(double(v), lo, hi)) : def;
}
void normaliseDivision(NoteDivision& d) noexcept RB_NONBLOCKING {
  if (uint8_t(d.base) > uint8_t(DivisionBase::ThirtySecond)) d.base = DivisionBase::Quarter;
  if (uint8_t(d.kind) > uint8_t(DivisionKind::Triplet)) d.kind = DivisionKind::Straight;
}
uint64_t splitmix(uint64_t& state) noexcept RB_NONBLOCKING {
  uint64_t z = (state += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}
double uniform(uint64_t& state) noexcept RB_NONBLOCKING {   // -1..1
  return double(splitmix(state) >> 11) * (2.0 / 9007199254740992.0) - 1.0;
}
}  // namespace

double divisionBeats(NoteDivision d) noexcept RB_NONBLOCKING {
  // Bars8 = 32 quarter notes, halving per step down to ThirtySecond = 0.125.
  const double b = uint8_t(d.base) <= uint8_t(DivisionBase::ThirtySecond) ? std::ldexp(32.0, -int(uint8_t(d.base))) : 1.0;
  switch (d.kind) {
    case DivisionKind::Dotted: return b * 1.5;
    case DivisionKind::Triplet: return b * 2.0 / 3.0;
    case DivisionKind::Straight: break;
  }
  return b;
}

void normaliseLfo(LfoSettings& l) noexcept RB_NONBLOCKING {
  const LfoSettings def;
  if (uint8_t(l.shape) > uint8_t(LfoShape::SmoothRandom)) l.shape = def.shape;
  if (uint8_t(l.rateMode) > uint8_t(LfoRateMode::Sync)) l.rateMode = def.rateMode;
  if (uint8_t(l.polarity) > uint8_t(LfoPolarity::Unipolar)) l.polarity = def.polarity;
  l.rateHz = boundedOr(l.rateHz, kLfoMinHz, kLfoMaxHz, def.rateHz);
  l.phaseDeg = boundedOr(l.phaseDeg, 0.0, 360.0, def.phaseDeg);
  l.widthPct = boundedOr(l.widthPct, kLfoMinWidth, kLfoMaxWidth, def.widthPct);
  normaliseDivision(l.division);
}

void normaliseEnv(EnvSettings& e) noexcept RB_NONBLOCKING {
  const EnvSettings def;
  if (uint8_t(e.trigger) > uint8_t(EnvTrigger::Grid)) e.trigger = def.trigger;
  e.attackMs = boundedOr(e.attackMs, kEnvMinMs, kEnvMaxMs, def.attackMs);
  e.decayMs = boundedOr(e.decayMs, kEnvMinMs, kEnvMaxMs, def.decayMs);
  e.releaseMs = boundedOr(e.releaseMs, kEnvMinMs, kEnvMaxMs, def.releaseMs);
  e.sustainPct = boundedOr(e.sustainPct, 0.0, 100.0, def.sustainPct);
  e.curve = boundedOr(e.curve, -1.0, 1.0, def.curve);
  if (e.input > kMaxDeviceInputs) e.input = def.input;   // M7: 0 is an unresolved input (reads low)
  e.thresholdV = boundedOr(e.thresholdV, -kEnvMaxThresholdV, kEnvMaxThresholdV, def.thresholdV);
  normaliseDivision(e.division);
}

void normaliseMod(ModSettings& m) noexcept RB_NONBLOCKING {
  for (LfoSettings& l : m.lfo) normaliseLfo(l);
  for (EnvSettings& e : m.env) normaliseEnv(e);
}

bool modTransportAccept(ModTransport& m, const TransportState& t) noexcept RB_NONBLOCKING {
  const bool numbersOk = t.tempo >= kMinTempo && t.tempo <= kMaxTempo && std::isfinite(t.ppq) && std::fabs(t.ppq) <= 1e12 &&
                         t.atSample <= kMaxSampleMagnitude && t.atSample >= -kMaxSampleMagnitude;
  if (t.running && !numbersOk) return false;
  if (numbersOk) {
    m.t = t;
  } else {
    m.t.running = false;   // a stop with numbers out of domain: stopped where the last ones left it
  }
  m.have = true;
  m.live = t.running;
  m.lastSample = t.atSample;
  if (m.held && t.running) m.wasRunning = true;   // the end of a hold, Live still playing: not a start (a jump at most)
  m.held = false;
  return true;
}

void modTransportStop(ModTransport& m) noexcept RB_NONBLOCKING {
  m.t.running = false;
  m.live = false;
}

void modTransportHold(ModTransport& m) noexcept RB_NONBLOCKING {
  m.held = m.held || m.t.running;   // one per cycle while suspended: the first decides
  modTransportStop(m);
}

ModClock modClockAt(ModTransport& m, int64_t s, double sampleRate) noexcept RB_NONBLOCKING {
  ModClock c;
  c.sampleRate = sampleRate;
  c.beatsPerFrame = m.t.tempo / (60.0 * sampleRate);
  c.running = m.have && m.t.running;
  // Frames x tempo before the division: whole beats at whole frames come out exact (24000 x 120 / 2880000 = 1).
  c.beat = c.running ? m.t.ppq + double(s - m.t.atSample) * m.t.tempo / (60.0 * sampleRate) : m.t.ppq;
  c.started = c.running && !m.wasRunning;
  c.jumped = c.running && m.wasRunning && m.haveLast && std::fabs(c.beat - (m.lastBeat + c.beatsPerFrame)) > kModJumpBeats;
  m.wasRunning = c.running;
  m.lastBeat = c.beat;
  m.haveLast = true;
  return c;
}

uint64_t lfoSeed(uint32_t instanceId, int lfo) noexcept RB_NONBLOCKING {
  uint64_t s = (uint64_t(instanceId) << 8) | uint64_t(lfo & 0xff);
  return splitmix(s);
}

void resetLfo(LfoState& s, uint64_t seed) noexcept RB_NONBLOCKING {
  s = LfoState{};
  s.rng = seed;
}

namespace {
double smoothAt(const LfoState& s, double y) noexcept RB_NONBLOCKING {
  // The glide's progress from where it began (a reset part way through the cycle) to the cycle's end.
  const double x = s.start < 1.0 ? clampTo((y - s.start) / (1.0 - s.start), 0.0, 1.0) : 1.0;
  return s.from + (s.to - s.from) * (1.0 - std::cos(kPi * x)) * 0.5;
}
}  // namespace

double lfoWave(const LfoState& s, const LfoSettings& l, double y) noexcept RB_NONBLOCKING {
  switch (l.shape) {
    case LfoShape::Sine: return std::sin(2.0 * kPi * y);
    case LfoShape::Triangle: return y < 0.25 ? 4.0 * y : (y < 0.75 ? 2.0 - 4.0 * y : 4.0 * y - 4.0);
    case LfoShape::SawUp: return 2.0 * y - 1.0;
    case LfoShape::SawDown: return 1.0 - 2.0 * y;
    case LfoShape::Square: return y < double(l.widthPct) / 100.0 ? 1.0 : -1.0;
    case LfoShape::Random: return s.to;
    case LfoShape::SmoothRandom: return smoothAt(s, y);
  }
  return 0.0;
}

double stepLfo(LfoState& s, const LfoSettings& l, const ModClock& c, bool noteOn) noexcept RB_NONBLOCKING {
  const bool synced = l.rateMode == LfoRateMode::Sync;
  const double div = divisionBeats(l.division);
  const double off = double(l.phaseDeg) / 360.0;
  const double offset = off >= 1.0 ? 0.0 : off;
  bool reset = false, hold = false;
  double glideFrom = 0.0;
  if (synced && c.running) {
    const double total = c.beat / div;
    const double whole = std::floor(total);
    double p = total - whole;
    if (p >= 1.0) p = 0.0;   // rounding at the top edge
    // The cycle of the output phase (offset included), counted as below.
    const int64_t effCycle = int64_t(whole) + (p + offset >= 1.0 ? 1 : 0);
    if (s.primed && effCycle < s.cycle && !c.started && !c.jumped &&
        (double(s.cycle) - offset) * div - c.beat < c.beatsPerFrame) {
      // A step back across the (offset) cycle's start smaller than one frame's worth of beats (a re-anchor's jitter,
      // Grid's rule, decision 8): the cycle stays at its start, so random draws no value for it twice.
      hold = true;
      s.wraps = offset > 0.0 ? s.cycle - 1 : s.cycle;
      s.p = offset > 0.0 ? 1.0 - offset : 0.0;
    } else {
      s.wraps = int64_t(whole);
      s.p = p;
    }
  } else if ((noteOn && l.resetOnNote) || (c.started && l.resetOnTransport)) {
    // A reset starts a new cycle (decision 4: a new random value at each cycle's start); smooth random glides to it
    // from the level it had at this frame.
    double y0 = s.p + offset;
    const int64_t carry0 = y0 >= 1.0 ? 1 : 0;
    y0 -= double(carry0);
    glideFrom = s.wraps + carry0 == s.cycle ? smoothAt(s, y0) : s.to;   // a cycle not drawn yet starts at `to`
    s.p = 0.0;
    reset = true;
  }
  double y = s.p + offset;
  const int64_t carry = y >= 1.0 ? 1 : 0;
  y -= double(carry);
  const int64_t cycle = hold ? s.cycle : s.wraps + carry;
  if (hold) y = 0.0;   // at the held cycle's start exactly (p + offset may round below 1)
  if (!s.primed) {
    s.from = uniform(s.rng);
    s.to = uniform(s.rng);
    s.cycle = cycle;
    s.start = 0.0;
    s.primed = true;
  } else if (reset || cycle != s.cycle) {   // a new cycle (or a jump to another one): the next random value
    s.from = reset ? glideFrom : s.to;
    s.to = uniform(s.rng);
    s.cycle = cycle;
    s.start = reset ? y : 0.0;   // a reset glides from here over what is left of the cycle: never a step
  }
  s.y = y;   // M6: the editor's phase cursor
  const double w = lfoWave(s, l, y);
  const double volts = l.polarity == LfoPolarity::Unipolar ? 5.0 * w + 5.0 : 5.0 * w;
  // On one frame (synced and running, the next frame reads the song position again; the step matters when it stops).
  const double inc = synced ? c.beatsPerFrame / div : double(l.rateHz) / c.sampleRate;
  s.p += std::isfinite(inc) && inc > 0.0 ? inc : 0.0;
  s.hz = std::isfinite(inc) && inc > 0.0 ? inc * c.sampleRate : 0.0;   // M6: the editor's cursor speed (Codex plan round 1 #6)
  if (s.p >= 1.0) {
    const double whole = std::floor(s.p);
    s.p -= whole;
    s.wraps += int64_t(whole);
  }
  return volts;
}

double envCurve(double u, double curve) noexcept RB_NONBLOCKING {
  const double x = clampTo(u, 0.0, 1.0);
  const double k = kEnvCurveK * curve;
  if (!(std::fabs(k) > 1e-6)) return x;
  return std::expm1(k * x) / std::expm1(k);
}

double envCurveInverse(double v, double curve) noexcept RB_NONBLOCKING {
  const double x = clampTo(v, 0.0, 1.0);
  const double k = kEnvCurveK * curve;
  if (!(std::fabs(k) > 1e-6)) return x;
  return clampTo(std::log1p(x * std::expm1(k)) / k, 0.0, 1.0);
}

int32_t envInputDebounceFrames(double sampleRate) noexcept RB_NONBLOCKING {
  const double f = std::round(kEnvInputDebounceMs * sampleRate / 1000.0);
  return f >= 1.0 && f < 1e6 ? int32_t(f) : 1;
}

namespace {
double stageFrames(float ms, double sampleRate) noexcept RB_NONBLOCKING {
  const double f = double(ms) * sampleRate / 1000.0;
  return f >= 1.0 ? f : 1.0;
}
constexpr double kStageEps = 1e-9;   // a stage ends within this of its target: whole-frame stage lengths despite rounding
constexpr double kGridTolBeats = 1e-9;   // a Grid point fires within this many beats before it (decision 8)
}  // namespace

double stepEnv(EnvState& s, const EnvSettings& e, const ModClock& c, const EnvInputs& in) noexcept RB_NONBLOCKING {
  const bool sustains = e.trigger == EnvTrigger::Gate || e.trigger == EnvTrigger::Input;
  // A trigger change takes over from the running stage and level (decision 8): no edge, the new trigger's level now.
  const bool changed = s.stepped && s.trigger != e.trigger;
  s.trigger = e.trigger;
  s.stepped = true;
  bool attack = false, release = false, settle = false;
  switch (e.trigger) {
    case EnvTrigger::Loop:
      attack = s.stage == EnvStage::Idle || (e.resetOnTransport && c.started);
      break;
    case EnvTrigger::Gate:
    case EnvTrigger::Input: {
      bool high = in.gate || in.manual;   // M6: the Trigger button holds a Gate envelope high
      if (e.trigger == EnvTrigger::Input && in.manual) {
        high = true;      // M6: held high by the button; released, the input's level counts as usual (a lost one at once)
        s.inputRun = 0;
      } else if (e.trigger == EnvTrigger::Input) {
        const bool ok = in.inputValid && std::isfinite(in.inputVolts);
        const bool wasHigh = s.high && !changed;   // a change reads the input afresh: above the threshold
        const bool level = ok && (wasHigh ? in.inputVolts >= double(e.thresholdV) - kEnvHysteresisV : in.inputVolts > double(e.thresholdV));
        if (!ok || changed || level == s.high) {
          // Lost or not finite: low at once (design §9); a trigger change reads the level at once (decision 8); the same
          // level: the debounce starts over.
          high = level;
          s.inputRun = 0;
        } else if (++s.inputRun >= envInputDebounceFrames(c.sampleRate)) {
          high = level;   // the other level for kEnvInputDebounceMs: it counts (M6 Phase 0, L9)
          s.inputRun = 0;
        } else {
          high = s.high;  // not yet: a converter's ringing after a step lasts a few samples
        }
      }
      if (changed) {
        release = !high;   // low: released from the current level
        settle = high;     // high: an attack runs on, any other stage moves to the sustain level (below)
      } else {
        attack = high && !s.high;
        release = !high && s.high;
      }
      s.high = high;
      break;
    }
    case EnvTrigger::Grid: {
      if (!c.running) { s.gridPrimed = false; break; }
      const double div = divisionBeats(e.division);
      // The point at or just below the position (the tolerance in beats, before the division), and how far past it the
      // position is: grid-relative, so no sub-ULP frame is subtracted from a large song position.
      const int64_t g = int64_t(std::floor((c.beat + kGridTolBeats) / div));
      const double into = c.beat - double(g) * div;   // from -kGridTolBeats
      if (changed || (s.gridPrimed && div != s.gridDiv)) {
        // A trigger change or a division edit: the grid counts from the current position in the new division, so its
        // next point fires and the change itself never does.
        s.grid = g;
      } else if (!s.gridPrimed || c.started || c.jumped || s.gridBeat - c.beat >= c.beatsPerFrame) {
        // A start, a locate, or a step back of a frame's worth of beats or more (a loop wrap, however short): a grid
        // point between the previous frame's position and this one fires now (point g, unless the position a frame
        // earlier had reached it). A smaller step back (reporting jitter) is ignored, so a point never fires twice.
        s.grid = into + kGridTolBeats >= c.beatsPerFrame ? g : g - 1;
      }
      s.gridPrimed = true;
      s.gridDiv = div;
      s.gridBeat = c.beat;
      if (g > s.grid) {
        attack = true;
        s.grid = g;
      }
      break;
    }
  }
  if (attack) {
    s.stage = EnvStage::Attack;
    s.settleStep = 0.0;
  } else if (release && s.stage != EnvStage::Idle) {
    s.stage = EnvStage::Release;
    s.releaseStep = s.u / stageFrames(e.releaseMs, c.sampleRate);
    s.settleStep = 0.0;
  }
  const double decayFrames = stageFrames(e.decayMs, c.sampleRate);
  if (sustains && (!s.haveEnd || s.endSustainPct != e.sustainPct || s.endCurve != e.curve)) {   // an edit, or the first frame
    const bool levelEdit = s.haveEnd && s.endSustainPct != e.sustainPct;
    const float held = s.endSustainPct;
    s.end = envCurveInverse(double(e.sustainPct) / 100.0, double(e.curve));
    s.endSustainPct = e.sustainPct;
    s.endCurve = e.curve;
    s.haveEnd = true;
    if (levelEdit && s.stage == EnvStage::Sustain) {
      // A sustain edit while sustaining: from the level it held (in the current curve) to the new one in decayMs, as a
      // takeover does; no retrigger. A curve edit alone keeps the held level (u moves to the new curve's position).
      s.u = envCurveInverse(double(held) / 100.0, double(e.curve));
      s.stage = EnvStage::Decay;
      s.settleStep = std::fabs(s.u - s.end) / decayFrames;
    }
  }
  const double end = sustains ? s.end : 0.0;
  if (settle && (s.stage == EnvStage::Decay || s.stage == EnvStage::Release || s.stage == EnvStage::Idle)) {
    // A high trigger's takeover: from the current level to the sustain level in decayMs, from above or below; never a
    // jump and never a synthesised attack.
    s.stage = EnvStage::Decay;
    s.settleStep = std::fabs(s.u - end) / decayFrames;
  }
  if (changed && !sustains) s.settleStep = 0.0;   // Loop, Grid: the decay at its own rate, to 0
  if (s.stage == EnvStage::Sustain && !sustains) s.stage = EnvStage::Decay;   // the trigger changed under a held level
  switch (s.stage) {
    case EnvStage::Idle:
      s.u = 0.0;
      break;
    case EnvStage::Attack:
      s.u += 1.0 / stageFrames(e.attackMs, c.sampleRate);
      if (s.u >= 1.0 - kStageEps) {
        s.u = 1.0;
        s.stage = EnvStage::Decay;
      }
      break;
    case EnvStage::Decay: {
      // Below the sustain level (an edit raised it): up to it in decayMs from here.
      if (!(s.settleStep > 0.0) && s.u < end - kStageEps) s.settleStep = (end - s.u) / decayFrames;
      bool arrived = false;
      if (s.settleStep > 0.0) {
        const double gap = end - s.u;
        arrived = std::fabs(gap) <= s.settleStep + kStageEps;
        if (!arrived) s.u += gap > 0.0 ? s.settleStep : -s.settleStep;
      } else {
        s.u -= (1.0 - end) / decayFrames;
        arrived = s.u <= end + kStageEps;
      }
      if (arrived) {
        s.u = end;
        s.settleStep = 0.0;
        s.stage = sustains ? EnvStage::Sustain : (e.trigger == EnvTrigger::Loop ? EnvStage::Attack : EnvStage::Idle);
      }
      break;
    }
    case EnvStage::Sustain:
      s.u = end;
      break;
    case EnvStage::Release:
      s.u -= s.releaseStep;
      if (s.u <= kStageEps || !(s.releaseStep > 0.0)) {
        s.u = 0.0;
        s.stage = EnvStage::Idle;
      }
      break;
  }
  return 10.0 * envCurve(s.u, double(e.curve));
}

}  // namespace rackbridge
