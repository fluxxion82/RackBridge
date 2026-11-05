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
  if (e.input < 1 || e.input > 4) e.input = def.input;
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
  return true;
}

void modTransportStop(ModTransport& m) noexcept RB_NONBLOCKING {
  m.t.running = false;
  m.live = false;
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

double lfoWave(const LfoState& s, const LfoSettings& l, double y) noexcept RB_NONBLOCKING {
  switch (l.shape) {
    case LfoShape::Sine: return std::sin(2.0 * kPi * y);
    case LfoShape::Triangle: return y < 0.25 ? 4.0 * y : (y < 0.75 ? 2.0 - 4.0 * y : 4.0 * y - 4.0);
    case LfoShape::SawUp: return 2.0 * y - 1.0;
    case LfoShape::SawDown: return 1.0 - 2.0 * y;
    case LfoShape::Square: return y < double(l.widthPct) / 100.0 ? 1.0 : -1.0;
    case LfoShape::Random: return s.to;
    case LfoShape::SmoothRandom: return s.from + (s.to - s.from) * (1.0 - std::cos(kPi * y)) * 0.5;
  }
  return 0.0;
}

double stepLfo(LfoState& s, const LfoSettings& l, const ModClock& c, bool noteOn) noexcept RB_NONBLOCKING {
  const bool synced = l.rateMode == LfoRateMode::Sync;
  const double div = divisionBeats(l.division);
  if (synced && c.running) {
    const double total = c.beat / div;
    const double whole = std::floor(total);
    s.wraps = int64_t(whole);
    s.p = total - whole;
    if (s.p >= 1.0) s.p = 0.0;   // rounding at the top edge
  } else if ((noteOn && l.resetOnNote) || (c.started && l.resetOnTransport)) {
    s.p = 0.0;
  }
  const double off = double(l.phaseDeg) / 360.0;
  double y = s.p + (off >= 1.0 ? 0.0 : off);
  const int64_t carry = y >= 1.0 ? 1 : 0;
  y -= double(carry);
  const int64_t cycle = s.wraps + carry;
  if (!s.primed) {
    s.from = uniform(s.rng);
    s.to = uniform(s.rng);
    s.cycle = cycle;
    s.primed = true;
  } else if (cycle != s.cycle) {   // a new cycle (or a jump to another one): the next random value
    s.from = s.to;
    s.to = uniform(s.rng);
    s.cycle = cycle;
  }
  const double w = lfoWave(s, l, y);
  const double volts = l.polarity == LfoPolarity::Unipolar ? 5.0 * w + 5.0 : 5.0 * w;
  // On one frame (synced and running, the next frame reads the song position again; the step matters when it stops).
  const double inc = synced ? c.beatsPerFrame / div : double(l.rateHz) / c.sampleRate;
  s.p += std::isfinite(inc) && inc > 0.0 ? inc : 0.0;
  if (s.p >= 1.0) {
    const double whole = std::floor(s.p);
    s.p -= whole;
    s.wraps += int64_t(whole);
  }
  return volts;
}

}  // namespace rackbridge
