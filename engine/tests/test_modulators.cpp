// M5 modulators, the pure part (design §4, §6, §10): settings, the transport view, the LFO.
#include "doctest/doctest.h"
#include "rackbridge/modulators.h"
#include <cmath>
#include <limits>
#include <vector>
using namespace rackbridge;

namespace {
constexpr double kRate = 48000.0;
ModClock freeClock() {   // no transport: stopped at 120 BPM
  ModClock c;
  c.sampleRate = kRate;
  return c;
}
LfoSettings lfo(LfoShape shape, double hz = 93.75) {   // 93.75 Hz at 48 kHz: 2^-9 cycles per frame, exact, a 512-frame period
  LfoSettings l;
  l.shape = shape;
  l.rateHz = float(hz);
  return l;
}
// n frames of a free LFO from a fresh state; the volts per frame.
std::vector<double> run(const LfoSettings& l, int n, uint64_t seed = 1) {
  LfoState s;
  resetLfo(s, seed);
  std::vector<double> v;
  const ModClock c = freeClock();
  for (int f = 0; f < n; ++f) v.push_back(stepLfo(s, l, c, false));
  return v;
}
TransportState transport(double ppq, double tempo, bool running, int64_t at) {
  TransportState t;
  t.ppq = ppq;
  t.tempo = tempo;
  t.running = running;
  t.atSample = at;
  return t;
}
}  // namespace

TEST_CASE("modulators: note divisions in quarter notes, a bar of four") {
  CHECK(divisionBeats(NoteDivision{}) == 1.0);
  CHECK(divisionBeats({DivisionBase::Bars8, DivisionKind::Straight}) == 32.0);
  CHECK(divisionBeats({DivisionBase::Bar1, DivisionKind::Straight}) == 4.0);
  CHECK(divisionBeats({DivisionBase::ThirtySecond, DivisionKind::Straight}) == 0.125);
  CHECK(divisionBeats({DivisionBase::Quarter, DivisionKind::Dotted}) == 1.5);
  CHECK(divisionBeats({DivisionBase::Eighth, DivisionKind::Triplet}) == doctest::Approx(1.0 / 3.0));
  CHECK(divisionBeats({DivisionBase(42), DivisionKind::Straight}) == 1.0);   // a byte from nowhere: a quarter
}

TEST_CASE("modulators: normalise clamps every field and reads junk as the default") {
  LfoSettings l;
  l.shape = LfoShape(9);
  l.rateMode = LfoRateMode(3);
  l.polarity = LfoPolarity(7);
  l.rateHz = 1000.f;
  l.phaseDeg = -10.f;
  l.widthPct = 99.f;
  l.division = NoteDivision{DivisionBase(20), DivisionKind(5)};
  normaliseLfo(l);
  CHECK(l.shape == LfoShape::Sine);
  CHECK(l.rateMode == LfoRateMode::Free);
  CHECK(l.polarity == LfoPolarity::Bipolar);
  CHECK(l.rateHz == 100.f);
  CHECK(l.phaseDeg == 0.f);
  CHECK(l.widthPct == 95.f);
  CHECK(l.division.base == DivisionBase::Quarter);
  CHECK(l.division.kind == DivisionKind::Straight);
  l.rateHz = std::numeric_limits<float>::quiet_NaN();
  l.phaseDeg = 400.f;
  l.widthPct = 1.f;
  normaliseLfo(l);
  CHECK(l.rateHz == 1.f);
  CHECK(l.phaseDeg == 360.f);
  CHECK(l.widthPct == 5.f);

  EnvSettings e;
  e.trigger = EnvTrigger(4);
  e.attackMs = 0.f;
  e.decayMs = 1e9f;
  e.releaseMs = std::numeric_limits<float>::infinity();
  e.sustainPct = 120.f;
  e.curve = -3.f;
  e.input = 25;   // M7: inputs 0..24 (0 = unresolved)
  e.thresholdV = -50.f;
  normaliseEnv(e);
  CHECK(e.trigger == EnvTrigger::Loop);
  CHECK(e.attackMs == 0.5f);
  CHECK(e.decayMs == 30000.f);
  CHECK(e.releaseMs == 300.f);
  CHECK(e.sustainPct == 100.f);
  CHECK(e.curve == -1.f);
  CHECK(e.input == 1);
  CHECK(e.thresholdV == -10.f);

  ModSettings m;
  m.lfo[1].rateHz = 0.f;
  m.env[1].input = 0;
  normaliseMod(m);
  CHECK(m.lfo[1].rateHz == 0.01f);
  CHECK(m.env[1].input == 0);   // M7: an unresolved input stays (it reads low)
}

TEST_CASE("modulators: the transport view extrapolates, starts, jumps and stops") {
  ModTransport m;
  ModClock c = modClockAt(m, 0, kRate);
  CHECK_FALSE(c.running);   // nothing accepted yet: stopped at 120 BPM
  CHECK(c.beatsPerFrame == doctest::Approx(2.0 / kRate));
  REQUIRE(modTransportAccept(m, transport(4.0, 120.0, true, 1000)));
  c = modClockAt(m, 1000, kRate);
  CHECK(c.running);
  CHECK(c.started);
  CHECK(c.beat == 4.0);
  c = modClockAt(m, 25000, kRate);   // half a second later (frames skipped: this one reads as a jump)
  CHECK_FALSE(c.started);
  CHECK(c.beat == 5.0);
  c = modClockAt(m, 25001, kRate);
  CHECK_FALSE(c.jumped);
  REQUIRE(modTransportAccept(m, transport(16.0, 120.0, true, 25002)));   // a locate
  c = modClockAt(m, 25002, kRate);
  CHECK(c.jumped);
  CHECK(c.beat == 16.0);
  CHECK_FALSE(modTransportAccept(m, transport(1.0, 5000.0, true, 26000)));   // out of the domain: refused
  c = modClockAt(m, 26002, kRate);
  CHECK(c.beat == doctest::Approx(16.0 + 1000 * 2.0 / kRate));
  REQUIRE(modTransportAccept(m, transport(std::numeric_limits<double>::quiet_NaN(), 120.0, false, 27000)));   // a stop is always accepted
  c = modClockAt(m, 30000, kRate);
  CHECK_FALSE(c.running);
  CHECK(c.beat == 16.0);             // stopped where the last good numbers left it
  REQUIRE(modTransportAccept(m, transport(0.0, 60.0, true, 40000)));
  CHECK(m.live);
  modTransportStop(m);               // the liveness timeout
  c = modClockAt(m, 40001, kRate);
  CHECK_FALSE(c.running);
  CHECK(c.beatsPerFrame == doctest::Approx(1.0 / kRate));   // the last tempo
}

TEST_CASE("modulators: a free LFO at 93.75 Hz has a 512-frame period and design §3's peaks, per shape") {
  const std::vector<double> sine = run(lfo(LfoShape::Sine), 1024);
  CHECK(sine[0] == doctest::Approx(0.0));
  CHECK(sine[128] == doctest::Approx(5.0));
  CHECK(sine[256] == doctest::Approx(0.0));
  CHECK(sine[384] == doctest::Approx(-5.0));
  CHECK(sine[512 + 128] == doctest::Approx(5.0));   // period 512
  const std::vector<double> tri = run(lfo(LfoShape::Triangle), 512);
  CHECK(tri[0] == 0.0);
  CHECK(tri[64] == 2.5);
  CHECK(tri[128] == 5.0);
  CHECK(tri[384] == -5.0);
  const std::vector<double> up = run(lfo(LfoShape::SawUp), 513);
  CHECK(up[0] == -5.0);
  CHECK(up[256] == 0.0);
  CHECK(up[511] == doctest::Approx(5.0 - 10.0 / 512));
  CHECK(up[512] == -5.0);
  const std::vector<double> down = run(lfo(LfoShape::SawDown), 512);
  CHECK(down[0] == 5.0);
  CHECK(down[256] == 0.0);
  LfoSettings sq = lfo(LfoShape::Square);
  sq.widthPct = 25.f;
  const std::vector<double> square = run(sq, 1024);
  int high = 0, other = 0;
  for (int f = 0; f < 512; ++f) {
    high += square[size_t(f)] == 5.0 ? 1 : 0;
    other += square[size_t(f)] == 5.0 || square[size_t(f)] == -5.0 ? 0 : 1;
  }
  CHECK(high == 128);   // 25 % of the cycle
  CHECK(other == 0);    // every other frame at -5 V
  CHECK(square[127] == 5.0);
  CHECK(square[128] == -5.0);
  CHECK(square[512] == 5.0);
  LfoSettings uni = lfo(LfoShape::Sine);
  uni.polarity = LfoPolarity::Unipolar;
  const std::vector<double> u = run(uni, 512);
  CHECK(u[0] == doctest::Approx(5.0));
  CHECK(u[128] == doctest::Approx(10.0));
  CHECK(u[384] == doctest::Approx(0.0));
}

TEST_CASE("modulators: the phase offset shifts the cycle; a reset starts it at the offset") {
  LfoSettings l = lfo(LfoShape::Sine);
  l.phaseDeg = 90.f;
  const std::vector<double> v = run(l, 512);
  CHECK(v[0] == doctest::Approx(5.0));
  CHECK(v[256] == doctest::Approx(-5.0));
  // Reset on transport start: at the start frame the phase restarts.
  l.resetOnTransport = true;
  LfoState s;
  resetLfo(s, 1);
  ModClock c = freeClock();
  for (int f = 0; f < 100; ++f) stepLfo(s, l, c, false);
  c.running = c.started = true;
  CHECK(stepLfo(s, l, c, false) == doctest::Approx(5.0));
  c.started = false;
  CHECK(stepLfo(s, l, c, false) == doctest::Approx(5.0 * std::cos(2.0 * 3.14159265358979 / 512)));
  // Without the option a start changes nothing.
  l.resetOnTransport = false;
  c.started = true;
  const double before = s.p;
  stepLfo(s, l, c, false);
  CHECK(s.p == before + 1.0 / 512);
  // A note resets only with resetOnNote.
  CHECK(stepLfo(s, l, freeClock(), true) != doctest::Approx(5.0));
  l.resetOnNote = true;
  CHECK(stepLfo(s, l, freeClock(), true) == doctest::Approx(5.0));
}

TEST_CASE("modulators: stepLfo records the output phase it read, the offset included (M6: the editor's phase cursor)") {
  LfoSettings l = lfo(LfoShape::SawUp);
  l.phaseDeg = 90.f;
  LfoState s;
  resetLfo(s, 1);
  const ModClock c = freeClock();
  stepLfo(s, l, c, false);
  CHECK(s.y == doctest::Approx(0.25));
  for (int f = 1; f < 384; ++f) stepLfo(s, l, c, false);
  CHECK(s.y == doctest::Approx(383.0 / 512 + 0.25));   // frame 383
  stepLfo(s, l, c, false);
  CHECK(s.y == doctest::Approx(0.0));                  // frame 384 wraps
}

TEST_CASE("modulators: stepLfo records its rate in cycles per second, free and synced (M6: the editor's phase cursor)") {
  // Codex plan round 1 #6: a synced 1/16 at 120 BPM runs at 8 Hz, two cycles between two 4 Hz snapshots, so the editor
  // cannot tell its speed from two phases: the engine publishes the rate.
  LfoSettings l = lfo(LfoShape::Sine);
  LfoState s;
  resetLfo(s, 1);
  ModClock c = freeClock();
  stepLfo(s, l, c, false);
  CHECK(s.hz == doctest::Approx(93.75));
  l.rateMode = LfoRateMode::Sync;
  l.division = NoteDivision{DivisionBase::Sixteenth, DivisionKind::Straight};
  c.running = true;
  c.beatsPerFrame = 120.0 / 60.0 / kRate;
  c.beat = 10.0;
  stepLfo(s, l, c, false);
  CHECK(s.hz == doctest::Approx(8.0));
  c.running = false;   // stopped: the last tempo's rate, as the phase moves on
  stepLfo(s, l, c, false);
  CHECK(s.hz == doctest::Approx(8.0));
  l.division = NoteDivision{DivisionBase::Eighth, DivisionKind::Dotted};   // 0.75 beats: 2.67 Hz
  stepLfo(s, l, c, false);
  CHECK(s.hz == doctest::Approx(8.0 / 3.0));
}

TEST_CASE("modulators: a rate edit carries the phase on") {
  LfoSettings l = lfo(LfoShape::SawUp, 10.0);
  LfoState s;
  resetLfo(s, 1);
  const ModClock c = freeClock();
  double last = 0.0;
  for (int f = 0; f < 1200; ++f) last = stepLfo(s, l, c, false);   // a quarter cycle of 10 Hz minus a frame
  l.rateHz = 1.f;
  const double next = stepLfo(s, l, c, false);
  CHECK(next == doctest::Approx(last + 10.0 * 10.0 / kRate));   // the frame at the old rate's phase, no jump
  CHECK(stepLfo(s, l, c, false) == doctest::Approx(next + 10.0 * 1.0 / kRate));
}

TEST_CASE("modulators: a synced LFO follows the song position, a locate and a tempo change") {
  LfoSettings l = lfo(LfoShape::SawUp);
  l.rateMode = LfoRateMode::Sync;
  l.division = NoteDivision{DivisionBase::Quarter, DivisionKind::Straight};
  ModTransport m;
  LfoState s;
  resetLfo(s, 1);
  REQUIRE(modTransportAccept(m, transport(0.0, 120.0, true, 0)));
  std::vector<double> v;
  for (int64_t f = 0; f < 30000; ++f) v.push_back(stepLfo(s, l, modClockAt(m, f, kRate), false));
  CHECK(v[0] == doctest::Approx(-5.0));
  CHECK(v[12000] == doctest::Approx(0.0).epsilon(1e-9));   // half a beat at 120 BPM
  CHECK(v[24000] == doctest::Approx(-5.0));                 // the next beat
  // A locate to 8.25: the phase jumps to a quarter of the cycle.
  REQUIRE(modTransportAccept(m, transport(8.25, 120.0, true, 30000)));
  CHECK(stepLfo(s, l, modClockAt(m, 30000, kRate), false) == doctest::Approx(-2.5));
  // A tempo change to 60 BPM at 9.0: a beat is now 48000 frames.
  REQUIRE(modTransportAccept(m, transport(9.0, 60.0, true, 40000)));
  for (int64_t f = 30001; f < 40000; ++f) stepLfo(s, l, modClockAt(m, f, kRate), false);
  CHECK(stepLfo(s, l, modClockAt(m, 40000, kRate), false) == doctest::Approx(-5.0));
  for (int64_t f = 40001; f < 64000; ++f) stepLfo(s, l, modClockAt(m, f, kRate), false);
  CHECK(stepLfo(s, l, modClockAt(m, 64000, kRate), false) == doctest::Approx(0.0).epsilon(1e-9));
  // The phase offset: a quarter cycle ahead of the beat.
  l.phaseDeg = 90.f;
  CHECK(stepLfo(s, l, modClockAt(m, 64001, kRate), false) == doctest::Approx(2.5 + 10.0 / 48000));
}

TEST_CASE("modulators: a synced LFO runs on at the last tempo while stopped and jumps back to the song on start") {
  LfoSettings l = lfo(LfoShape::SawUp);
  l.rateMode = LfoRateMode::Sync;
  l.division = NoteDivision{DivisionBase::Half, DivisionKind::Straight};   // 2 beats: 48000 frames at 120 BPM
  ModTransport m;
  LfoState s;
  resetLfo(s, 1);
  REQUIRE(modTransportAccept(m, transport(0.0, 120.0, true, 0)));
  for (int64_t f = 0; f < 12000; ++f) stepLfo(s, l, modClockAt(m, f, kRate), false);
  REQUIRE(modTransportAccept(m, transport(0.5, 120.0, false, 12000)));   // stopped at a quarter of the cycle
  double v = 0.0;
  for (int64_t f = 12000; f < 24000; ++f) v = stepLfo(s, l, modClockAt(m, f, kRate), false);
  CHECK(v == doctest::Approx(0.0 - 10.0 / 48000).epsilon(1e-6));   // half the cycle: it kept going
  REQUIRE(modTransportAccept(m, transport(3.5, 120.0, true, 24000)));    // starts at beat 3.5: three quarters of the cycle
  CHECK(stepLfo(s, l, modClockAt(m, 24000, kRate), false) == doctest::Approx(2.5));
}

TEST_CASE("modulators: random holds a value per cycle, repeats per seed, and smooth random glides between them") {
  LfoSettings r = lfo(LfoShape::Random);
  const std::vector<double> a = run(r, 5120, lfoSeed(3, 0));
  const std::vector<double> b = run(r, 5120, lfoSeed(3, 0));
  const std::vector<double> c = run(r, 5120, lfoSeed(3, 1));
  const std::vector<double> d = run(r, 5120, lfoSeed(4, 0));
  CHECK(a == b);   // the same instance and LFO: the same sequence
  CHECK(a != c);
  CHECK(a != d);
  int changes = 0, misplaced = 0;
  for (size_t f = 1; f < a.size(); ++f) {
    if (a[f] == a[f - 1]) continue;
    ++changes;
    misplaced += f % 512 == 0 ? 0 : 1;   // only at a cycle's start
  }
  CHECK(changes == 9);
  CHECK(misplaced == 0);
  for (double x : a) CHECK(std::fabs(x) <= 5.0);
  LfoSettings sm = lfo(LfoShape::SmoothRandom);
  const std::vector<double> g = run(sm, 5120, lfoSeed(3, 0));
  double maxStep = 0.0;
  for (size_t f = 1; f < g.size(); ++f) maxStep = std::max(maxStep, std::fabs(g[f] - g[f - 1]));
  CHECK(maxStep <= 5.0 * 3.1416 / 512);   // a cosine across at most 10 V per cycle: never a step
  CHECK(g[512] == a[0]);                  // the second cycle starts at the value random holds in the first
}

namespace {
std::vector<size_t> changesAt(const std::vector<double>& v) {
  std::vector<size_t> at;
  for (size_t f = 1; f < v.size(); ++f)
    if (v[f] != v[f - 1]) at.push_back(f);
  return at;
}
}  // namespace

TEST_CASE("modulators: a synced random LFO ignores a step back under a frame across a cycle's start (re-anchor jitter)") {
  // Quarters at 120 BPM from beat 0; a re-anchor at frame 24001 puts the song half a frame behind beat 1 (frame 24000):
  // no new value for it, and smooth random never steps.
  const double bpf = 120.0 / (60.0 * kRate);
  for (LfoShape shape : {LfoShape::Random, LfoShape::SmoothRandom}) {
    LfoSettings l = lfo(shape);
    l.rateMode = LfoRateMode::Sync;
    ModTransport m;
    LfoState s;
    resetLfo(s, lfoSeed(1, 0));
    REQUIRE(modTransportAccept(m, transport(0.0, 120.0, true, 0)));
    std::vector<double> v;
    for (int64_t f = 0; f < 50000; ++f) {
      if (f == 24001) REQUIRE(modTransportAccept(m, transport(1.0 - 0.5 * bpf, 120.0, true, 24001)));
      v.push_back(stepLfo(s, l, modClockAt(m, f, kRate), false));
    }
    if (shape == LfoShape::Random) {
      CHECK(changesAt(v) == std::vector<size_t>{24000, 48002});   // beat 2 half a frame late, as the song is
    } else {
      double maxStep = 0.0;
      for (size_t f = 1; f < v.size(); ++f) maxStep = std::max(maxStep, std::fabs(v[f] - v[f - 1]));
      CHECK(maxStep <= 5.0 * 3.1416 / 24000);
    }
  }
}

TEST_CASE("modulators: a reset starts a new random cycle: random draws a value, smooth random glides on from its level") {
  // 375/512 Hz: 2^-16 cycle per frame, exact; a 65536-frame cycle.
  const double hz = 375.0 / 512.0;
  // Random with resetOnNote, notes at 1000, 13000 and 25000, all inside the first cycle: a new value at each.
  LfoSettings r = lfo(LfoShape::Random, hz);
  r.resetOnNote = true;
  LfoState s;
  resetLfo(s, lfoSeed(2, 0));
  std::vector<double> v;
  for (int f = 0; f < 40000; ++f) v.push_back(stepLfo(s, r, freeClock(), f == 1000 || f == 13000 || f == 25000));
  CHECK(changesAt(v) == std::vector<size_t>{1000, 13000, 25000});
  // A 180 degree offset: the cycle starts half way through the phase (frame 32768); a reset there after (40000, where
  // the offset carried) and one before the next start (50000) each draw.
  r.phaseDeg = 180.f;
  resetLfo(s, lfoSeed(2, 0));
  v.clear();
  for (int f = 0; f < 70000; ++f) v.push_back(stepLfo(s, r, freeClock(), f == 40000 || f == 50000));
  CHECK(changesAt(v) == std::vector<size_t>{32768, 40000, 50000});
  // Smooth random with resetOnTransport, a start at frame 20000 (mid-glide): it glides on from where it stood to a new
  // value; never a step.
  LfoSettings sm = lfo(LfoShape::SmoothRandom, hz);
  sm.resetOnTransport = true;
  resetLfo(s, lfoSeed(2, 0));
  v.clear();
  for (int f = 0; f < 150000; ++f) {
    ModClock c = freeClock();
    c.running = f >= 20000;
    c.started = f == 20000;
    v.push_back(stepLfo(s, sm, c, false));
  }
  double maxStep = 0.0;
  for (size_t f = 1; f < v.size(); ++f) maxStep = std::max(maxStep, std::fabs(v[f] - v[f - 1]));
  CHECK(maxStep <= 5.0 * 3.1416 / 65536);
  CHECK(v[20000 + 65536] == doctest::Approx(5.0 * s.from).epsilon(1e-12));   // the new cycle ended on its own value
}

TEST_CASE("modulators: a smooth random reset never steps, whatever the phase offset") {
  // A 512-frame cycle; notes at 1000, 1300 and 2050. After a reset the glide runs from the level it had to a new value
  // over what is left of the cycle ((1 - offset) x 512 frames): a cosine across at most 10 V over that, never a step.
  for (float deg : {0.f, 90.f, 180.f, 270.f}) {
    CAPTURE(deg);
    LfoSettings sm = lfo(LfoShape::SmoothRandom);
    sm.resetOnNote = true;
    sm.phaseDeg = deg;
    LfoState s;
    resetLfo(s, lfoSeed(4, 1));
    std::vector<double> v;
    for (int f = 0; f < 4096; ++f) v.push_back(stepLfo(s, sm, freeClock(), f == 1000 || f == 1300 || f == 2050));
    double maxStep = 0.0;
    for (size_t f = 1; f < v.size(); ++f) maxStep = std::max(maxStep, std::fabs(v[f] - v[f - 1]));
    const double left = (1.0 - double(deg) / 360.0) * 512.0;
    CHECK(maxStep <= 5.0 * 3.1416 / left);
    CHECK(std::fabs(v[1000] - v[999]) <= 5.0 * 3.1416 / left);   // the reset itself
  }
}

TEST_CASE("modulators: synced random jitter is judged at the offset cycle's start") {
  // Quarters at 120 BPM from beat 0 with a phase offset: the random cycle starts where beat + offset crosses a whole
  // quarter (90 degrees: beat 0.75, frame 18000; 180: 0.5, 12000; 270: 0.25, 6000). A re-anchor a frame later puts the
  // song half a frame behind that start: no new value for it; the next start comes 1.5 frames late, as the song is.
  const double bpf = 120.0 / (60.0 * kRate);
  for (float deg : {90.f, 180.f, 270.f}) {
    CAPTURE(deg);
    const double startBeat = 1.0 - double(deg) / 360.0;
    const int64_t startFrame = int64_t(startBeat * 24000.0);
    for (LfoShape shape : {LfoShape::Random, LfoShape::SmoothRandom}) {
      LfoSettings l = lfo(shape);
      l.rateMode = LfoRateMode::Sync;
      l.phaseDeg = deg;
      ModTransport m;
      LfoState s;
      resetLfo(s, lfoSeed(1, 0));
      REQUIRE(modTransportAccept(m, transport(0.0, 120.0, true, 0)));
      std::vector<double> v;
      for (int64_t f = 0; f < 50000; ++f) {
        if (f == startFrame + 1) REQUIRE(modTransportAccept(m, transport(startBeat - 0.5 * bpf, 120.0, true, startFrame + 1)));
        v.push_back(stepLfo(s, l, modClockAt(m, f, kRate), false));
      }
      if (shape == LfoShape::Random) {
        CHECK(changesAt(v) == std::vector<size_t>{size_t(startFrame), size_t(startFrame + 24002)});
      } else {
        double maxStep = 0.0;
        for (size_t f = 1; f < v.size(); ++f) maxStep = std::max(maxStep, std::fabs(v[f] - v[f - 1]));
        CHECK(maxStep <= 5.0 * 3.1416 / 24000);
      }
    }
  }
}
