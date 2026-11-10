#include "rackbridge/routes.h"
#include <cmath>
#include <limits>
#include <type_traits>
#include "rackbridge/config.h"

namespace rackbridge {

static_assert(kRouteVoices == VoiceSettings::kMaxVoices, "one bank voice per Voice slot");
static_assert(kRouteCvSlots == CvSettings::kSlots, "one bank CV entry per CV slot");
static_assert(kMaxRouteSlewMs == CvSettings::kMaxSlewMs, "a route slews no longer than a CV slot");
static_assert(std::is_trivially_copyable_v<RouteBank>, "a bank is copied into the io core's buffers");

namespace {
double clampTo(double v, double lo, double hi) noexcept RB_NONBLOCKING { return v < lo ? lo : (v > hi ? hi : v); }
}  // namespace

UnitInfo routeUnit(uint8_t dest, uint8_t mode) noexcept RB_NONBLOCKING {
  switch (RouteDest(dest)) {
    case RouteDest::VoicePitch:
      return PitchMode(mode) == PitchMode::Raw ? UnitInfo{RouteUnit::Volts, 1.0, 10.0, 10.0}
                                               : UnitInfo{RouteUnit::Semitones, 12.0, 120.0, 120.0};
    case RouteDest::VoiceFine: return UnitInfo{RouteUnit::Cents, 100.0, 1200.0, 1000.0};
    case RouteDest::CvLevel: return UnitInfo{RouteUnit::Percent, 10.0, 100.0, 100.0};
    case RouteDest::Mixer:
    case RouteDest::VoiceAux: return UnitInfo{RouteUnit::Volts, 1.0, 10.0, 10.0};
    case RouteDest::None: break;
  }
  return UnitInfo{};
}

bool normaliseRoute(Route& r) noexcept RB_NONBLOCKING {
  if (r.id == 0 || r.source < 1 || r.source > kRouteSources) return false;
  switch (r.dest) {
    case RouteDest::VoicePitch:
    case RouteDest::VoiceFine:
    case RouteDest::VoiceAux:
      if (r.index > kRouteVoices) return false;   // 0 = all voices
      break;
    case RouteDest::CvLevel:
      if (r.index < 1 || r.index > kRouteCvSlots) return false;
      break;
    case RouteDest::Mixer:
      if (r.index < 1 || r.index > kMixerOutputs) return false;
      break;
    default:
      return false;
  }
  if (!isInputSource(r.source)) r.input = PortName{};   // M7: only an input route names a port
  if (r.dest != RouteDest::VoicePitch || r.mode != PitchMode::Raw) r.mode = PitchMode::Calibrated;
  if (r.dest != RouteDest::VoicePitch || r.mode != PitchMode::Calibrated) r.quantize = false;
  const UnitInfo u = routeUnit(r.dest, r.mode);
  r.amount = std::isfinite(r.amount) ? float(clampTo(r.amount, -kMaxRouteAmount, kMaxRouteAmount)) : 1.f;
  r.offset = std::isfinite(r.offset) ? float(clampTo(r.offset, -u.maxOffset, u.maxOffset)) : 0.f;
  r.slewMs = std::isfinite(r.slewMs) ? float(clampTo(r.slewMs, 0.0, kMaxRouteSlewMs)) : 0.f;
  return true;
}

float routeFloat(double v, double bound) noexcept RB_NONBLOCKING {
  return std::isfinite(v) ? float(clampTo(v, -bound, bound)) : std::numeric_limits<float>::quiet_NaN();
}

int normaliseBank(RouteBank& b) noexcept RB_NONBLOCKING {
  b.voices = b.voices < 0 ? 0 : (b.voices > kRouteVoices ? kRouteVoices : b.voices);
  for (RouteBank::Voice& v : b.voice) {
    if (v.out < -1 || v.out >= kMaxPorts) v.out = -1;   // M7: any port's ordinal
    if (v.aux < -1 || v.aux >= kMaxPorts) v.aux = -1;
    if (v.gate < -1 || v.gate >= kMaxPorts) v.gate = -1;
  }
  normaliseMod(b.mod);
  for (RouteBank::Cv& c : b.cv) if (c.out < -1 || c.out >= kMaxPorts) c.out = -1;
  for (int16_t& o : b.mixerOutput) if (o < -1 || o >= kMaxPorts) o = -1;
  const int n = b.count < 0 ? 0 : (b.count > kRouteBankCapacity ? kRouteBankCapacity : b.count);
  int kept = 0, others = 0;
  int perOutput[kMixerOutputs] = {0, 0, 0, 0, 0, 0, 0, 0};
  for (int i = 0; i < n; ++i) {
    Route r = b.routes[size_t(i)];
    if (!normaliseRoute(r)) continue;
    bool repeat = false;
    for (int k = 0; k < kept; ++k) repeat = repeat || b.routes[size_t(k)].id == r.id;
    if (repeat) continue;
    if (r.dest == RouteDest::Mixer) {
      const int o = r.index - 1;
      if (b.mixerOutput[size_t(o)] < 0 || perOutput[o] >= kMaxRoutesPerMixerOutput) continue;
      ++perOutput[o];
    } else {
      if (others >= kMaxRoutesPerInstance) continue;
      ++others;
    }
    b.routes[size_t(kept++)] = r;
  }
  for (int i = kept; i < kRouteBankCapacity; ++i) b.routes[size_t(i)] = Route{};
  const int dropped = n - kept;
  b.count = kept;
  return dropped;
}

double routeInput(const Route& r, const UnitInfo& u, double volts) noexcept RB_NONBLOCKING {
  return volts * u.perVolt * double(r.amount) + double(r.offset);
}

double quantizeSemitones(double x, double& held, bool& haveHeld) noexcept RB_NONBLOCKING {
  if (!haveHeld || std::fabs(x - held) > 0.5 + kQuantizeHysteresis) {
    held = std::nearbyint(x);
    haveHeld = true;
  }
  return held;
}

double routeSlewStep(const UnitInfo& u, double slewMs, double sampleRate) noexcept RB_NONBLOCKING {
  if (!(slewMs > 0.0) || !(sampleRate > 0.0)) return 0.0;
  const double frames = slewMs * sampleRate / 1000.0;
  return frames >= 1.0 ? u.span / frames : 0.0;
}

double routeFadeStep(double sampleRate) noexcept RB_NONBLOCKING {
  const double frames = kRouteFadeMs * sampleRate / 1000.0;
  return frames >= 1.0 ? 1.0 / frames : 1.0;
}

double stepRoute(RouteState& s, const Route& r, const UnitInfo& u, bool valid, double volts, double slewStep, double fadeStep,
                 bool sound) noexcept RB_NONBLOCKING {
  // M6: the amount and offset in force ramp to the route's over the fade's frames (fadeStep = 1 / frames).
  if (!s.ramped || !(fadeStep > 0.0) || fadeStep >= 1.0) {
    s.amount = r.amount;
    s.offset = r.offset;
    s.amountTo = r.amount;
    s.offsetTo = r.offset;
    s.rampLeft = 0;
    s.ramped = true;
  } else if (r.amount != s.amountTo || r.offset != s.offsetTo) {
    const double frames = std::round(1.0 / fadeStep);
    s.amountTo = r.amount;
    s.offsetTo = r.offset;
    s.amountStep = (double(r.amount) - s.amount) / frames;
    s.offsetStep = (double(r.offset) - s.offset) / frames;
    s.rampLeft = int32_t(frames);
  }
  if (s.rampLeft > 0) {
    s.amount += s.amountStep;
    s.offset += s.offsetStep;
    if (--s.rampLeft == 0) {
      s.amount = s.amountTo;
      s.offset = s.offsetTo;
    }
  }
  if (valid) {
    double x = volts * u.perVolt * s.amount + s.offset;   // routeInput, with the amount and offset in force
    if (r.quantize) x = quantizeSemitones(x, s.held, s.haveHeld);
    s.target = x;
    if (!s.primed) { s.value = x; s.primed = true; }
  }
  if (!s.primed) return 0.0;   // never had a sample: nothing to fade in yet
  if (slewStep <= 0.0) {
    s.value = s.target;
  } else {
    const double d = s.target - s.value;
    s.value = std::fabs(d) <= slewStep * (1.0 + 1e-9) ? s.target : s.value + (d > 0.0 ? slewStep : -slewStep);
  }
  const double goal = sound ? 1.0 : 0.0;
  const double g = s.gain - goal;
  s.gain = std::fabs(g) <= fadeStep * (1.0 + 1e-9) ? goal : s.gain + (g > 0.0 ? -fadeStep : fadeStep);
  return s.value * s.gain;
}

void cvRangeBounds(CvRangeMode m, double& lo, double& hi) noexcept RB_NONBLOCKING {
  switch (m) {
    case CvRangeMode::Pm5: lo = -0.5; hi = 0.5; return;
    case CvRangeMode::Zero5: lo = 0.0; hi = 0.5; return;
    case CvRangeMode::Zero10: lo = 0.0; hi = 1.0; return;
    case CvRangeMode::Pm10: lo = -1.0; hi = 1.0; return;
  }
  lo = 0.0; hi = 0.5;
}

namespace {
float fullScale(float v, bool& clipped) noexcept RB_NONBLOCKING {
  if (std::isnan(v)) { clipped = true; return 0.f; }   // never written: a NaN sum reads 0 and lights the clip
  const float c = v < -1.f ? -1.f : (v > 1.f ? 1.f : v);
  if (c != v) clipped = true;
  return c;
}
}  // namespace

float pitchThroughTable(const std::array<float, kTableNotes>& table, double note, const OutputSums& s, float scale,
                        bool& clipped) noexcept RB_NONBLOCKING {
  const float v = tableAt(table, note + s.notes) + scale * float(s.volts * kFsPerVolt);
  return fullScale(v, clipped);
}

float pitchLinear(double note, const OutputSums& s, float scale, float offset, bool& clipped) noexcept RB_NONBLOCKING {
  // The Linear level is clamped to full scale before the raw volts and the trim, as the renderer clamps the producer's
  // level (Renderer::apply, SetCv): a saturated note with nothing routed is its M3 value, and a route moves it from there.
  const float linear = fullScale(linearPitch(note + s.notes), clipped);
  const float base = float(double(linear) + s.volts * kFsPerVolt);
  return fullScale(base * scale + offset, clipped);
}

float cvSlotLevel(double level, const OutputSums& s, CvRangeMode range, float scale, float offset,
                  bool& clipped) noexcept RB_NONBLOCKING {
  double lo = 0.0, hi = 0.5;
  cvRangeBounds(range, lo, hi);
  double x = level + s.percent / 100.0 * (hi - lo);
  if (x > hi) { x = hi; clipped = true; }
  if (x < lo) { x = lo; clipped = true; }
  return fullScale(float(x) * scale + offset, clipped);
}

float mixerLevel(const OutputSums& s, float scale, float offset, bool& clipped) noexcept RB_NONBLOCKING {
  return fullScale(float(s.volts * kFsPerVolt) * scale + offset, clipped);
}

}  // namespace rackbridge
