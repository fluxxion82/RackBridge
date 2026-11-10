#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "rackbridge/routes.h"
#include <algorithm>
#include <cmath>
#include <limits>
using namespace rackbridge;

namespace {
Route route(uint16_t id, RouteDest d, uint8_t index, uint8_t source = 1) {
  Route r;
  r.id = id;
  r.dest = d;
  r.index = index;
  r.source = source;
  return r;
}
// Runs `frames` frames of one route at a constant input; returns the last contribution.
double run(RouteState& s, const Route& r, double volts, int frames, double slew, double fade, bool sound = true, bool valid = true) {
  const UnitInfo u = routeUnit(r.dest, r.mode);
  double c = 0.0;
  for (int f = 0; f < frames; ++f) c = stepRoute(s, r, u, valid, volts, slew, fade, sound);
  return c;
}
std::array<float, kTableNotes> doubledTable() {   // 2 V per octave: a table far from Linear, so table and Linear differ
  std::array<float, kTableNotes> t{};
  for (int n = 0; n < kTableNotes; ++n) t[size_t(n)] = float((n - 60) * 0.2 / 12.0);
  return t;
}
}  // namespace

TEST_CASE("routes: the units table of design §3") {
  const UnitInfo cal = routeUnit(RouteDest::VoicePitch, PitchMode::Calibrated);
  CHECK(cal.unit == RouteUnit::Semitones);
  CHECK(cal.perVolt == 12.0);
  const UnitInfo raw = routeUnit(RouteDest::VoicePitch, PitchMode::Raw);
  CHECK(raw.unit == RouteUnit::Volts);
  CHECK(raw.perVolt == 1.0);
  const UnitInfo fine = routeUnit(RouteDest::VoiceFine, PitchMode::Calibrated);
  CHECK(fine.unit == RouteUnit::Cents);
  CHECK(fine.perVolt == 100.0);
  const UnitInfo cv = routeUnit(RouteDest::CvLevel, PitchMode::Calibrated);
  CHECK(cv.unit == RouteUnit::Percent);
  CHECK(cv.perVolt == 10.0);
  const UnitInfo mix = routeUnit(RouteDest::Mixer, PitchMode::Raw);   // the mode means nothing off pitch
  CHECK(mix.unit == RouteUnit::Volts);
  CHECK(mix.perVolt == 1.0);
  CHECK(routeUnit(uint8_t(99), uint8_t(7)).unit == RouteUnit::Volts);   // a byte from nowhere reads as volts
  CHECK(fine.maxOffset == kMaxRouteOffset);                              // routeFloat()'s offset bound: the widest
  for (const UnitInfo& u : {cal, raw, fine, cv, mix}) CHECK(u.maxOffset <= kMaxRouteOffset);
  CHECK(routeFloat(1e100, kMaxRouteAmount) == 2.f);
  CHECK(routeFloat(-1e100, kMaxRouteSlewMs) == -10000.f);
  CHECK(std::isnan(routeFloat(std::numeric_limits<double>::infinity(), kMaxRouteAmount)));
  // 1 V in at amount 1 and 0.5, offset added in the destination's unit.
  Route r = route(1, RouteDest::VoicePitch, 1);
  CHECK(routeInput(r, cal, 1.0) == 12.0);
  r.amount = 0.5f;
  r.offset = 2.f;
  CHECK(routeInput(r, cal, 1.0) == 8.0);
  Route c = route(2, RouteDest::CvLevel, 3);
  CHECK(routeInput(c, cv, -2.5) == -25.0);
}

TEST_CASE("routes: normaliseRoute clamps fields and refuses what cannot route") {
  Route r = route(7, RouteDest::VoicePitch, 0);
  r.amount = 5.f;
  r.offset = -500.f;
  r.slewMs = 1e9f;
  r.quantize = true;
  REQUIRE(normaliseRoute(r));
  CHECK(r.amount == 2.f);
  CHECK(r.offset == -120.f);
  CHECK(r.slewMs == 10000.f);
  CHECK(r.quantize);   // a Calibrated pitch route keeps it
  r.mode = PitchMode::Raw;
  r.offset = 50.f;
  REQUIRE(normaliseRoute(r));
  CHECK_FALSE(r.quantize);   // raw volts are never quantized
  CHECK(r.offset == 10.f);
  Route f = route(8, RouteDest::VoiceFine, 2);
  f.mode = PitchMode::Raw;
  f.amount = std::numeric_limits<float>::quiet_NaN();
  f.offset = std::numeric_limits<float>::infinity();
  f.slewMs = -3.f;
  f.quantize = true;
  REQUIRE(normaliseRoute(f));
  CHECK(f.mode == PitchMode::Calibrated);
  CHECK_FALSE(f.quantize);
  CHECK(f.amount == 1.f);
  CHECK(f.offset == 0.f);
  CHECK(f.slewMs == 0.f);
  Route bad = route(0, RouteDest::Mixer, 1);
  CHECK_FALSE(normaliseRoute(bad));            // id 0 is an empty slot
  bad = route(1, RouteDest::Mixer, 1, 29);
  CHECK_FALSE(normaliseRoute(bad));            // sources 1..28: inputs 1..4, two LFOs, two envelopes (M5), inputs 5..24 (M7)
  bad = route(1, RouteDest::Mixer, 1, 0);
  CHECK_FALSE(normaliseRoute(bad));
  bad = route(1, RouteDest::Mixer, 9);
  CHECK_FALSE(normaliseRoute(bad));
  bad = route(1, RouteDest::CvLevel, 0);
  CHECK_FALSE(normaliseRoute(bad));            // a CV route names its slot
  bad = route(1, RouteDest::VoicePitch, 5);
  CHECK_FALSE(normaliseRoute(bad));
  bad = route(1, RouteDest::None, 1);
  CHECK_FALSE(normaliseRoute(bad));
  bad = route(1, RouteDest(9), 1);
  CHECK_FALSE(normaliseRoute(bad));
}

TEST_CASE("routes: normaliseBank keeps 8 routes per instance, 4 per Mixer output, unique ids, mixed outputs only") {
  RouteBank b;
  b.voices = 9;
  b.voice[1].out = 128;   // M7: ordinals 0..kMaxPorts-1
  b.cv[0].out = -4;
  for (int i = 0; i < 10; ++i) b.routes[size_t(i)] = route(uint16_t(i + 1), RouteDest::VoiceFine, 1);
  b.routes[2].id = 1;   // repeats route 1
  b.count = 10;
  CHECK(normaliseBank(b) == 2);   // the repeat, and the tenth (the ninth kept would be one too many)
  CHECK(b.count == 8);
  CHECK(b.voices == 4);
  CHECK(b.voice[1].out == -1);
  CHECK(b.cv[0].out == -1);
  CHECK(b.routes[2].id == 4);    // packed in order
  CHECK(b.routes[8].id == 0);    // cleared behind the kept ones

  RouteBank m;
  mixWith(m, 0b0000'0110);   // outs 2 and 3
  int n = 0;
  for (int i = 0; i < 6; ++i) m.routes[size_t(n++)] = route(uint16_t(10 + i), RouteDest::Mixer, 2);
  m.routes[size_t(n++)] = route(30, RouteDest::Mixer, 3);
  m.routes[size_t(n++)] = route(31, RouteDest::Mixer, 4);   // out 4 is not this Mixer's
  m.count = n;
  CHECK(normaliseBank(m) == 3);
  CHECK(m.count == 5);
  CHECK(m.routes[4].id == 30);
}

TEST_CASE("routes: the chain starts at its first sample, slews at its rate and fades over 10 ms") {
  const double rate = 48000.0;
  const double fade = routeFadeStep(rate);
  CHECK(fade == doctest::Approx(1.0 / 480.0));
  Route r = route(1, RouteDest::Mixer, 1);
  const UnitInfo u = routeUnit(r.dest, r.mode);
  RouteState s;
  CHECK(stepRoute(s, r, u, false, 3.0, 0.0, fade, true) == 0.0);   // no sample yet: nothing to fade in
  CHECK_FALSE(s.primed);
  run(s, r, 1.0, 1, 0.0, fade);
  CHECK(s.primed);
  CHECK(s.value == 1.0);                       // no slew up from 0: the first sample is the value
  CHECK(s.gain == doctest::Approx(1.0 / 480.0));
  CHECK(run(s, r, 1.0, 479, 0.0, fade) == doctest::Approx(1.0));   // 480 frames = 10 ms
  CHECK(s.gain == 1.0);
  // A 100 ms slew over the 10 V span: a 1 V step takes 10 ms.
  const double slew = routeSlewStep(u, 100.0, rate);
  CHECK(slew == doctest::Approx(10.0 / 4800.0));
  CHECK(run(s, r, 2.0, 240, slew, fade) == doctest::Approx(1.5));
  CHECK(run(s, r, 2.0, 240, slew, fade) == doctest::Approx(2.0));
  CHECK(routeSlewStep(u, 0.0, rate) == 0.0);
  CHECK(routeSlewStep(u, 0.01, rate) == 0.0);  // shorter than a frame: a jump
  // Fade out holds the value; the contribution goes to zero in 10 ms and back in 10 ms.
  CHECK(run(s, r, 2.0, 240, slew, fade, false) == doctest::Approx(1.0));
  CHECK(run(s, r, 2.0, 240, slew, fade, false) == doctest::Approx(0.0));
  CHECK(s.value == 2.0);
  CHECK(run(s, r, 2.0, 480, slew, fade, true) == doctest::Approx(2.0));
  // An invalid input holds the target where it was.
  CHECK(run(s, r, 9.0, 100, slew, fade, true, false) == doctest::Approx(2.0));
}

TEST_CASE("routes: quantize holds whole semitones with hysteresis") {
  double held = 0.0;
  bool have = false;
  CHECK(quantizeSemitones(0.4, held, have) == 0.0);
  CHECK(have);
  CHECK(quantizeSemitones(0.6, held, have) == 0.0);   // past half-way, inside the hysteresis
  CHECK(quantizeSemitones(0.64, held, have) == 0.0);
  CHECK(quantizeSemitones(0.66, held, have) == 1.0);
  CHECK(quantizeSemitones(0.4, held, have) == 1.0);   // back down: holds until 0.35
  CHECK(quantizeSemitones(0.34, held, have) == 0.0);
  CHECK(quantizeSemitones(7.2, held, have) == 7.0);   // a jump lands on the nearest note at once
  CHECK(quantizeSemitones(-12.9, held, have) == -13.0);
  // Through the chain: a calibrated route at amount 1, 1/12 V per semitone, quantized.
  Route r = route(1, RouteDest::VoicePitch, 1);
  r.quantize = true;
  RouteState s;
  s.gain = 1.0;
  CHECK(run(s, r, 0.5 / 12.0, 1, 0.0, 1.0) == 0.0);           // half a semitone: held at 0
  CHECK(run(s, r, 0.66 / 12.0, 1, 0.0, 1.0) == 1.0);
  CHECK(run(s, r, 0.40 / 12.0, 1, 0.0, 1.0) == 1.0);
  CHECK(run(s, r, 2.0 / 12.0 + 0.0001, 1, 0.0, 1.0) == 2.0);
}

TEST_CASE("routes: the output algebra of design §3") {
  OutputSums none;
  bool clipped = false;
  // Linear with nothing routed is the M2 level, bit for bit (scale and offset as the renderer applies them).
  const double note = 67.25;
  const float legacy = linearPitch(note) * 0.98f + 0.01f;
  CHECK(pitchLinear(note, none, 0.98f, 0.01f, clipped) == legacy);
  CHECK_FALSE(clipped);
  // Calibrated semitones go before the table, raw volts after it.
  const std::array<float, kTableNotes> t = doubledTable();
  CHECK(pitchThroughTable(t, 60.0, none, 1.f, clipped) == 0.f);
  OutputSums s;
  s.notes = 12.0;   // an octave up through the table: +2 V on this oscillator
  CHECK(pitchThroughTable(t, 60.0, s, 1.f, clipped) == doctest::Approx(0.2));
  s.volts = 1.0;    // plus 1 V raw, scaled by the output's gain, no offset
  CHECK(pitchThroughTable(t, 60.0, s, 0.98f, clipped) == doctest::Approx(0.2 + 0.098));
  CHECK_FALSE(clipped);
  OutputSums lin;
  lin.notes = 12.0;
  lin.volts = 0.5;   // Linear: one octave is 1 V, plus 0.5 V raw, all through the trim
  CHECK(pitchLinear(60.0, lin, 0.98f, 0.01f, clipped) == doctest::Approx(0.98 * 0.15 + 0.01));
  // Fine routes reach the note as cents / 100: the caller adds them into notes.
  OutputSums fine;
  fine.notes = 50.0 / 100.0;
  CHECK(pitchLinear(60.0, fine, 1.f, 0.f, clipped) == doctest::Approx(0.5 / 120.0));
  // A clamp sets the clip flag.
  OutputSums big;
  big.notes = 240.0;
  CHECK(pitchLinear(60.0, big, 1.f, 0.f, clipped) == 1.f);
  CHECK(clipped);
  // A saturated Linear note is clamped before the trim, as the renderer clamps the producer's level: with nothing routed
  // it is the M3 value bit for bit (note 192 at scale 0.9 is 0.9 FS, not 0.99), and a small raw route moves it from there.
  for (const double n : {192.0, -72.0}) {
    const float m3 = std::min(1.f, std::max(-1.f, std::min(1.f, std::max(-1.f, linearPitch(n))) * 0.9f + 0.013f));
    CHECK(pitchLinear(n, none, 0.9f, 0.013f, clipped) == m3);
  }
  OutputSums down;
  down.volts = -0.1;   // -0.1 V raw from a saturated +1 FS: 0.99 FS through the 0.9 scale
  CHECK(pitchLinear(192.0, down, 0.9f, 0.f, clipped) == doctest::Approx(0.9 * 0.99));
  // CV slot: percent of the slot's range, clamped to the range, then the trim.
  clipped = false;
  OutputSums pct;
  pct.percent = 20.0;   // 20 % of 0..5 V is 1 V
  CHECK(cvSlotLevel(0.25, pct, CvRangeMode::Zero5, 1.f, 0.f, clipped) == doctest::Approx(0.35));
  CHECK_FALSE(clipped);
  pct.percent = 60.0;
  CHECK(cvSlotLevel(0.25, pct, CvRangeMode::Zero5, 1.f, 0.f, clipped) == doctest::Approx(0.5));
  CHECK(clipped);
  clipped = false;
  pct.percent = -10.0;   // 10 % of +-10 V is 2 V
  CHECK(cvSlotLevel(0.0, pct, CvRangeMode::Pm10, 0.9f, 0.02f, clipped) == doctest::Approx(-0.2 * 0.9 + 0.02));
  CHECK(cvSlotLevel(0.37f, none, CvRangeMode::Zero10, 0.97f, -0.01f, clipped) == 0.37f * 0.97f - 0.01f);   // unrouted: the M2 level
  CHECK_FALSE(clipped);
  // Mixer: the volts sum through the trim.
  OutputSums mix;
  mix.volts = 3.0;
  CHECK(mixerLevel(mix, 1.02f, -0.005f, clipped) == doctest::Approx(0.3 * 1.02 - 0.005));
  mix.volts = -14.0;
  CHECK(mixerLevel(mix, 1.f, 0.f, clipped) == -1.f);
  CHECK(clipped);
  double lo = 0, hi = 0;
  cvRangeBounds(CvRangeMode::Pm5, lo, hi);
  CHECK(lo == -0.5);
  CHECK(hi == 0.5);
}

TEST_CASE("routes: every unit's offset bound and slew span (decision 9)") {
  const UnitInfo cal = routeUnit(RouteDest::VoicePitch, PitchMode::Calibrated);
  CHECK(cal.maxOffset == 120.0);
  CHECK(cal.span == 120.0);
  const UnitInfo raw = routeUnit(RouteDest::VoicePitch, PitchMode::Raw);
  CHECK(raw.maxOffset == 10.0);
  CHECK(raw.span == 10.0);
  const UnitInfo fine = routeUnit(RouteDest::VoiceFine, PitchMode::Calibrated);
  CHECK(fine.maxOffset == 1200.0);
  CHECK(fine.span == 1000.0);
  const UnitInfo cv = routeUnit(RouteDest::CvLevel, PitchMode::Calibrated);
  CHECK(cv.maxOffset == 100.0);
  CHECK(cv.span == 100.0);
  const UnitInfo mix = routeUnit(RouteDest::Mixer, PitchMode::Calibrated);
  CHECK(mix.maxOffset == 10.0);
  CHECK(mix.span == 10.0);
  // normaliseRoute clamps each to its own bound.
  Route f = route(1, RouteDest::VoiceFine, 1);
  f.offset = -5000.f;
  REQUIRE(normaliseRoute(f));
  CHECK(f.offset == -1200.f);
  Route c = route(2, RouteDest::CvLevel, 1);
  c.offset = 250.f;
  REQUIRE(normaliseRoute(c));
  CHECK(c.offset == 100.f);
  Route m = route(3, RouteDest::Mixer, 1);
  m.offset = -11.f;
  REQUIRE(normaliseRoute(m));
  CHECK(m.offset == -10.f);
  // A 1 s slew crosses the span in 48000 frames.
  CHECK(routeSlewStep(fine, 1000.0, 48000.0) == doctest::Approx(1000.0 / 48000.0));
  CHECK(routeSlewStep(cv, 1000.0, 48000.0) == doctest::Approx(100.0 / 48000.0));
  CHECK(routeSlewStep(mix, 1000.0, 48000.0) == doctest::Approx(10.0 / 48000.0));
}

TEST_CASE("routes: normaliseBank reads at most 32 routes, and a negative count as none") {
  RouteBank b;
  mixWith(b, 0xff);
  for (int i = 0; i < kRouteBankCapacity; ++i) b.routes[size_t(i)] = route(uint16_t(i + 1), RouteDest::Mixer, uint8_t(i / 4 + 1));
  b.count = 40;
  CHECK(normaliseBank(b) == 0);   // there is nothing past the capacity to drop
  CHECK(b.count == kRouteBankCapacity);
  CHECK(b.routes[31].id == 32);
  RouteBank n;
  n.routes[0] = route(1, RouteDest::VoicePitch, 1);
  n.count = -3;
  CHECK(normaliseBank(n) == 0);
  CHECK(n.count == 0);
  CHECK(n.routes[0].id == 0);
}

TEST_CASE("routes: a table output clips at full scale") {
  const std::array<float, kTableNotes> t = doubledTable();
  OutputSums s;
  s.notes = 66.0;   // note 126 on a 2 V/oct table: +11 V
  bool clipped = false;
  CHECK(pitchThroughTable(t, 60.0, s, 1.f, clipped) == 1.f);
  CHECK(clipped);
  clipped = false;
  s.notes = -60.0;
  s.volts = -0.5;
  CHECK(pitchThroughTable(t, 60.0, s, 1.f, clipped) == -1.f);
  CHECK(clipped);
}

TEST_CASE("routes: a NaN reaching the algebra writes 0 and lights the clip") {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const std::array<float, kTableNotes> t = doubledTable();
  OutputSums s;
  s.volts = nan;
  bool clipped = false;
  CHECK(mixerLevel(s, 1.f, 0.f, clipped) == 0.f);
  CHECK(clipped);
  clipped = false;
  CHECK(pitchThroughTable(t, 60.0, s, 1.f, clipped) == 0.f);
  CHECK(clipped);
  clipped = false;
  CHECK(pitchLinear(60.0, s, 1.f, 0.f, clipped) == 0.f);
  CHECK(clipped);
  OutputSums n;
  n.notes = nan;
  clipped = false;
  CHECK(pitchLinear(60.0, n, 1.f, 0.f, clipped) == 0.f);
  CHECK(clipped);
  OutputSums p;
  p.percent = nan;
  clipped = false;
  CHECK(cvSlotLevel(0.25, p, CvRangeMode::Zero5, 1.f, 0.f, clipped) == 0.f);
  CHECK(clipped);
}

TEST_CASE("routes (M5): the sources widen past the inputs, and a voice's Aux output is volts") {
  CHECK(isInputSource(1));
  CHECK(isInputSource(4));
  CHECK_FALSE(isInputSource(5));
  CHECK_FALSE(isInputSource(0));
  CHECK(lfoOfSource(uint8_t(RouteSource::Lfo1)) == 0);
  CHECK(lfoOfSource(uint8_t(RouteSource::Lfo2)) == 1);
  CHECK(lfoOfSource(uint8_t(RouteSource::Env1)) == -1);
  CHECK(envOfSource(uint8_t(RouteSource::Env1)) == 0);
  CHECK(envOfSource(uint8_t(RouteSource::Env2)) == 1);
  CHECK(envOfSource(3) == -1);
  const UnitInfo aux = routeUnit(RouteDest::VoiceAux, PitchMode::Raw);
  CHECK(aux.unit == RouteUnit::Volts);
  CHECK(aux.perVolt == 1.0);
  CHECK(aux.maxOffset == 10.0);
  for (uint8_t src = 1; src <= kRouteSources; ++src) {
    Route r = route(1, RouteDest::VoiceAux, 0, src);
    r.mode = PitchMode::Raw;
    r.quantize = true;
    r.offset = 30.f;
    REQUIRE(normaliseRoute(r));
    CHECK(r.mode == PitchMode::Calibrated);
    CHECK_FALSE(r.quantize);
    CHECK(r.offset == 10.f);
  }
  Route bad = route(1, RouteDest::VoiceAux, 5, 7);
  CHECK_FALSE(normaliseRoute(bad));   // voices 1..4, 0 = all
  bool clipped = false;
  OutputSums s;
  s.volts = 4.0;
  CHECK(mixerLevel(s, 1.f, 0.f, clipped) == doctest::Approx(0.4f));   // the Aux output's algebra
}

TEST_CASE("routes (M5): normaliseBank cleans the gate and Aux ports and the generators' settings") {
  RouteBank b;
  b.voices = 2;
  b.voice[0].gate = 15;    // ES-5 gate 8
  b.voice[1].gate = 128;
  b.voice[2].aux = 7;
  b.voice[3].aux = 128;
  b.voice[3].gate = -2;
  b.mod.lfo[0].rateHz = 500.f;
  b.mod.env[1].trigger = EnvTrigger(9);
  for (int i = 0; i < 9; ++i) b.routes[size_t(i)] = route(uint16_t(i + 1), i % 2 ? RouteDest::VoiceAux : RouteDest::VoicePitch, 0, uint8_t(5 + i % 4));
  b.count = 9;
  CHECK(normaliseBank(b) == 1);   // an Aux route counts in the instance's eight
  CHECK(b.count == 8);
  CHECK(b.voice[0].gate == 15);
  CHECK(b.voice[1].gate == -1);
  CHECK(b.voice[2].aux == 7);
  CHECK(b.voice[3].aux == -1);
  CHECK(b.voice[3].gate == -1);
  CHECK(b.mod.lfo[0].rateHz == 100.f);
  CHECK(b.mod.env[1].trigger == EnvTrigger::Loop);
  CHECK(b.routes[1].dest == RouteDest::VoiceAux);
  CHECK(b.routes[1].source == uint8_t(RouteSource::Lfo2));
}

// Fix H8 (the M6 Live checklist, Note 6): the clip test is strict (> full scale), so +-10 V reaches the rails unclipped
// through an untrimmed output; a trim that scales or offsets past a rail clips (the rig's ES-8 out 2: scale 1.00806,
// offset +0.00202, so +10 V asks for 1.0101 of full scale and clamps; E13 step 4 uses Depth 9).
TEST_CASE("routes: a Mixer output at +-10 V clips only when its trim pushes it past a rail") {
  OutputSums s;
  bool clipped = false;
  s.volts = 10.0;
  CHECK(mixerLevel(s, 1.f, 0.f, clipped) == 1.f);
  CHECK_FALSE(clipped);
  s.volts = -10.0;
  CHECK(mixerLevel(s, 1.f, 0.f, clipped) == -1.f);
  CHECK_FALSE(clipped);
  s.volts = 10.0;
  CHECK(mixerLevel(s, 1.008f, 0.f, clipped) == 1.f);
  CHECK(clipped);
  clipped = false;
  s.volts = -10.0;
  CHECK(mixerLevel(s, 1.008f, 0.f, clipped) == -1.f);
  CHECK(clipped);
  clipped = false;
  s.volts = 10.0;
  CHECK(mixerLevel(s, 1.f, 0.002f, clipped) == 1.f);   // an offset over the upper rail
  CHECK(clipped);
  clipped = false;
  s.volts = -10.0;
  CHECK(mixerLevel(s, 1.f, -0.002f, clipped) == -1.f);   // and under the lower one
  CHECK(clipped);
  clipped = false;
  CHECK(mixerLevel(s, 1.f, 0.002f, clipped) == doctest::Approx(-0.998f));   // the same offset at the other rail: inside
  CHECK_FALSE(clipped);
  s.volts = 10.0;
  CHECK(mixerLevel(s, 1.00806f, 0.00202f, clipped) == 1.f);   // the rig's ES-8 out 2
  CHECK(clipped);
  clipped = false;
  s.volts = 9.0;
  CHECK(mixerLevel(s, 1.00806f, 0.00202f, clipped) == doctest::Approx(0.9 * 1.00806 + 0.00202));   // Depth 9: no clip
  CHECK_FALSE(clipped);
}
