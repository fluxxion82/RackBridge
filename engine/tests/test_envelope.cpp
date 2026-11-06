// M5 envelopes, the pure part (design §5, §10): stages, curve, retrigger, every trigger kind, the hysteresis.
#include "doctest/doctest.h"
#include "rackbridge/modulators.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>
using namespace rackbridge;

namespace {
constexpr double kRate = 48000.0;
EnvSettings adsr(EnvTrigger t, float a, float d, float s, float r) {
  EnvSettings e;
  e.trigger = t;
  e.attackMs = a;
  e.decayMs = d;
  e.sustainPct = s;
  e.releaseMs = r;
  return e;
}
// n frames from a fresh state, the inputs per frame from `in` (no transport unless `clock` gives one).
std::vector<double> run(const EnvSettings& e, int n, const std::function<EnvInputs(int)>& in,
                        const std::function<ModClock(int)>& clock = nullptr) {
  EnvState s;
  std::vector<double> v;
  for (int f = 0; f < n; ++f) {
    ModClock c;
    c.sampleRate = kRate;
    if (clock) c = clock(f);
    v.push_back(stepEnv(s, e, c, in(f)));
  }
  return v;
}
EnvInputs gate(bool on) {
  EnvInputs i;
  i.gate = on;
  return i;
}
EnvInputs input(double volts, bool valid = true) {
  EnvInputs i;
  i.inputValid = valid;
  i.inputVolts = volts;
  return i;
}
}  // namespace

TEST_CASE("envelope: the curve maps the linear position, and back") {
  CHECK(envCurve(0.5, 0.0) == 0.5);
  CHECK(envCurve(0.0, 1.0) == 0.0);
  CHECK(envCurve(1.0, 1.0) == doctest::Approx(1.0));
  CHECK(envCurve(0.5, 1.0) == doctest::Approx(std::expm1(2.5) / std::expm1(5.0)));   // exp: a slow start
  CHECK(envCurve(0.5, -1.0) > 0.9);                                                  // log: a fast start
  for (double c : {-1.0, -0.3, 0.0, 0.4, 1.0})
    for (double v : {0.0, 0.1, 0.5, 0.93, 1.0}) CHECK(envCurve(envCurveInverse(v, c), c) == doctest::Approx(v));
  CHECK(envCurve(2.0, 0.0) == 1.0);   // clamped
}

TEST_CASE("envelope: a gate's ADSR, linear: stage times and levels") {
  // attack 10 ms (480 frames), decay 20 ms (960), sustain 50 %, release 40 ms (1920); the gate high for 5000 frames.
  const EnvSettings e = adsr(EnvTrigger::Gate, 10.f, 20.f, 50.f, 40.f);
  const std::vector<double> v = run(e, 8000, [](int f) { return gate(f < 5000); });
  CHECK(v[0] == doctest::Approx(10.0 / 480));
  CHECK(v[239] == doctest::Approx(5.0));
  CHECK(v[478] < 10.0);
  CHECK(v[479] == 10.0);                       // the 480th frame of the attack
  CHECK(v[479 + 480] == doctest::Approx(7.5)); // half the decay: half way to the sustain level
  CHECK(v[479 + 959] > 5.0);
  CHECK(v[479 + 960] == doctest::Approx(5.0));
  CHECK(v[4999] == doctest::Approx(5.0));      // sustain while the gate is high
  CHECK(v[5000 + 959] == doctest::Approx(2.5));
  CHECK(v[5000 + 1918] > 0.0);
  CHECK(v[5000 + 1919] == 0.0);                // the release's 1920th frame
  CHECK(v[7999] == 0.0);
}

TEST_CASE("envelope: the curve shapes every stage, ends on the same levels and keeps the stage times") {
  for (float curve : {-1.f, 0.6f, 1.f}) {
    EnvSettings e = adsr(EnvTrigger::Gate, 10.f, 20.f, 50.f, 40.f);
    e.curve = curve;
    const std::vector<double> v = run(e, 8000, [](int f) { return gate(f < 5000); });
    CHECK(v[479] == doctest::Approx(10.0));
    CHECK(v[239] == doctest::Approx(10.0 * envCurve(0.5, curve)));
    CHECK(v[479 + 960] == doctest::Approx(5.0));   // the sustain level is the output's, whatever the curve
    CHECK(v[5000 + 1919] == 0.0);
    if (curve > 0) CHECK(v[239] < 5.0);   // exp: the attack starts slowly...
    if (curve > 0) CHECK(v[5000 + 959] < 2.5);   // ... and the release falls fast first
    if (curve < 0) CHECK(v[239] > 5.0);
  }
}

TEST_CASE("envelope: a retrigger restarts the attack from the current level; legato keeps it running") {
  for (float curve : {0.f, 1.f}) {
    EnvSettings e = adsr(EnvTrigger::Gate, 10.f, 20.f, 50.f, 40.f);
    e.curve = curve;
    // High 0..2999, low 3000..3959 (half the release), high again from 3960.
    const std::vector<double> v = run(e, 6000, [](int f) { return gate(f < 3000 || f >= 3960); });
    CHECK(v[3959] == doctest::Approx(10.0 * envCurve(envCurveInverse(0.5, curve) * (1.0 - 960.0 / 1920), curve)));
    CHECK(v[3960] > v[3959]);                                       // rising at once, no jump to 0
    CHECK(v[3960] - v[3959] < 10.0 * 2.0 / 480 + 1e-9);             // one attack frame, not a jump to 10 V
    double peak = 0.0;
    int at = 0;
    for (int f = 3960; f < 6000; ++f) if (v[size_t(f)] > peak) { peak = v[size_t(f)]; at = f; }
    CHECK(peak == doctest::Approx(10.0));
    CHECK(at < 3960 + 480);                                          // from part way up: shorter than a full attack
    CHECK(v[5999] == doctest::Approx(5.0));
  }
  // The voice producer's retrigger: the gate low for 1 ms (48 frames) inside a held note counts as a new rise.
  const EnvSettings e = adsr(EnvTrigger::Gate, 10.f, 20.f, 50.f, 40.f);
  const std::vector<double> v = run(e, 4000, [](int f) { return gate(!(f >= 2000 && f < 2048)); });
  CHECK(v[2047] < 5.0);                       // releasing in the gap
  CHECK(v[2048] > v[2047]);                   // attacking again
  CHECK(*std::max_element(v.begin() + 2048, v.end()) == doctest::Approx(10.0));
  // Legato (no gate edge): nothing restarts.
  const std::vector<double> l = run(e, 4000, [](int) { return gate(true); });
  CHECK(l[3999] == doctest::Approx(5.0));
}

TEST_CASE("envelope: Loop cycles attack + decay to 0 V, ignoring sustain and release") {
  const EnvSettings e = adsr(EnvTrigger::Loop, 10.f, 10.f, 80.f, 5000.f);
  const std::vector<double> v = run(e, 3000, [](int) { return gate(false); });
  CHECK(v[0] == doctest::Approx(10.0 / 480));   // it starts at the first frame
  CHECK(v[479] == 10.0);
  CHECK(v[959] == 0.0);                         // decay to 0, not to 80 %
  CHECK(v[960] == doctest::Approx(10.0 / 480)); // and again: a 960-frame cycle
  CHECK(v[960 + 479] == 10.0);
  CHECK(v[1919] == 0.0);
  // Reset on transport start: the attack restarts from the current level at the start frame.
  EnvSettings r = e;
  r.resetOnTransport = true;
  const std::vector<double> w = run(r, 1000, [](int) { return gate(false); }, [](int f) {
    ModClock c;
    c.sampleRate = kRate;
    c.running = f >= 700;
    c.started = f == 700;
    return c;
  });
  CHECK(w[699] < w[698]);                       // decaying
  CHECK(w[700] > w[699]);                       // attacking from there
  CHECK(w[700] - w[699] == doctest::Approx(10.0 / 480));
}

TEST_CASE("envelope: Grid fires on the song position's grid while Live plays, at the start and after a locate") {
  const EnvSettings e = [] {
    EnvSettings x = adsr(EnvTrigger::Grid, 1.f, 10.f, 50.f, 300.f);   // 48 + 480 frames
    x.division = NoteDivision{DivisionBase::Quarter, DivisionKind::Straight};
    return x;
  }();
  // 120 BPM from beat 0 at frame 0: a quarter every 24000 frames; stopped from 60000; a locate to beat 10 at 80000.
  ModTransport m;
  TransportState t;
  t.tempo = 120.0;
  t.running = true;
  REQUIRE(modTransportAccept(m, t));
  const std::vector<double> v = run(e, 100000, [](int) { return gate(false); }, [&](int f) {
    if (f == 60000) { TransportState x = m.t; x.ppq = 2.5; x.running = false; x.atSample = 60000; modTransportAccept(m, x); }
    if (f == 70000) { TransportState x = m.t; x.ppq = 2.5; x.running = true; x.atSample = 70000; modTransportAccept(m, x); }
    if (f == 80000) { TransportState x = m.t; x.ppq = 10.0; x.atSample = 80000; modTransportAccept(m, x); }
    return modClockAt(m, f, kRate);
  });
  CHECK(v[0] == doctest::Approx(10.0 / 48));    // beat 0 at the start: fires
  CHECK(v[47] == 10.0);
  CHECK(v[47 + 480] == 0.0);
  CHECK(v[23999] == 0.0);
  CHECK(v[24000] == doctest::Approx(10.0 / 48));
  CHECK(v[48047] == 10.0);
  // Stopped at 60000 (beat 2.5), started again at 70000 from 2.5: no point at the start, the next at beat 3 (frame 82000
  // had the song run on, but the locate to beat 10 at 80000 fires there instead: a grid point).
  CHECK(std::all_of(v.begin() + 60000, v.begin() + 80000, [](double x) { return x == 0.0; }));
  CHECK(v[80000] == doctest::Approx(10.0 / 48));
  CHECK(v[99999] == 0.0);   // the next point, beat 11, is at frame 104000: past the run
}

TEST_CASE("envelope: Input fires above the threshold and releases 0.2 V below it; a lost input reads low") {
  EnvSettings e = adsr(EnvTrigger::Input, 1.f, 1.f, 100.f, 1.f);   // a gate follower: 48 frames each way
  e.thresholdV = 1.f;
  // 0 V, 1.05 V from 100, 0.9 V from 300 (inside the hysteresis), 0.79 V from 500, 1.1 V from 700, lost from 900.
  const std::vector<double> v = run(e, 1200, [](int f) {
    if (f < 100) return input(0.0);
    if (f < 300) return input(1.05);
    if (f < 500) return input(0.9);
    if (f < 700) return input(0.79);
    if (f < 900) return input(1.1);
    return input(5.0, false);
  });
  CHECK(v[122] == 0.0);    // M6: a level change counts after 24 frames (kEnvInputDebounceMs at 48 kHz)
  CHECK(v[123] > 0.0);
  CHECK(v[299] == 10.0);
  CHECK(v[499] == 10.0);   // 0.9 V: still above 1.0 - 0.2
  CHECK(v[522] == 10.0);
  CHECK(v[523] < 10.0);    // 0.79 V for 24 frames: released
  CHECK(v[699] == 0.0);
  CHECK(v[899] == 10.0);
  CHECK(v[900] < 10.0);    // lost: low
  CHECK(v[1199] == 0.0);
  // A negative threshold works the same way.
  e.thresholdV = -2.f;
  const std::vector<double> n = run(e, 400, [](int f) { return input(f < 100 ? -3.0 : (f < 200 ? -1.9 : -2.1)); });
  CHECK(n[99] == 0.0);
  CHECK(n[199] == 10.0);
  CHECK(n[399] == 10.0);   // -2.1 V: above -2.2
}

TEST_CASE("envelope: Input ignores a converter's ringing: a band-limited step to just above the release level holds") {
  // M6 Phase 0, L9 step 4: ES-8 in 3 read +0.86 V after a step down from +1.92 V, the release level is 0.8 V, and the
  // envelope released. The input's samples ring after a step (the ES-8's converters are linear-phase: the M5 run's input
  // meter peaked at 2.092 V on a 0 -> 1.917 V step and at 2.013 V on a 0.86 -> 1.918 V step, 9 % of the step), so the
  // step down undershoots to about 0.76 V for a sample or two. The comparator must disagree for 0.5 ms
  // (kEnvInputDebounceMs, 24 frames at 48 kHz) before it counts.
  EnvSettings e = adsr(EnvTrigger::Input, 1.f, 1.f, 50.f, 1.f);
  e.thresholdV = 1.f;
  const std::vector<double> ring = {0.76, 0.90, 0.83, 0.88, 0.845, 0.87};   // the first lobes after the step, then 0.86 V
  const std::vector<double> v = run(e, 3000, [&](int f) {
    if (f < 1000) return input(1.92);
    const size_t k = size_t(f - 1000);
    return input(k < ring.size() ? ring[k] : 0.86);
  });
  CHECK(v[999] == doctest::Approx(5.0));
  CHECK(v[1000] == doctest::Approx(5.0));
  CHECK(v[2999] == doctest::Approx(5.0));   // held: 0.86 V is above 1.0 - 0.2
}

TEST_CASE("envelope: Input's debounce: a level change counts after 0.5 ms; a 1 ms gate gap still retriggers; a lost input is low at once") {
  EnvSettings e = adsr(EnvTrigger::Input, 1.f, 1.f, 50.f, 1.f);   // 48 frames each way
  e.thresholdV = 1.f;
  CHECK(envInputDebounceFrames(48000.0) == 24);
  CHECK(envInputDebounceFrames(44100.0) == 22);
  CHECK(envInputDebounceFrames(1000.0) == 1);   // never under a frame
  // 0 V; 5 V from 100; a 1 ms gap (0 V, 48 frames) from 1000; 5 V from 1048; 0.7 V from 2000; lost from 3000 (5 V).
  const std::vector<double> v = run(e, 3200, [](int f) {
    if (f < 100) return input(0.0);
    if (f < 1000) return input(5.0);
    if (f < 1048) return input(0.0);
    if (f < 2000) return input(5.0);
    if (f < 3000) return input(0.7);
    return input(5.0, false);
  });
  CHECK(v[122] == 0.0);                       // 23 frames above: not yet
  CHECK(v[123] > 0.0);                        // the 24th: the attack starts
  CHECK(v[999] == doctest::Approx(5.0));
  CHECK(v[1022] == doctest::Approx(5.0));     // the gap: 23 frames low, still held
  CHECK(v[1023] < 5.0);                       // the 24th: released
  CHECK(v[1048 + 22] < 5.0);                  // high again, not yet counted
  CHECK(v[1048 + 23 + 47] == doctest::Approx(10.0));   // a new attack from the release's level reaches 10 V
  CHECK(v[2022] == doctest::Approx(5.0));
  CHECK(v[2023] < 5.0);                       // 0.7 V for 0.5 ms: released
  CHECK(v[2999] == 0.0);
  // A lost input reads low at once (design §9), with no debounce.
  const std::vector<double> w = run(e, 400, [](int f) { return f < 300 ? input(5.0) : input(5.0, false); });
  CHECK(w[299] == doctest::Approx(5.0));
  CHECK(w[300] < 5.0);
}

TEST_CASE("envelope: the Trigger button (manual) holds a Gate or an Input envelope high, whatever the gate or the input") {
  // M6 (owner decision 8): pressed, a Gate envelope's gate and an Input envelope's level read high; released, low (the
  // gate or the input decide again).
  const EnvSettings g = adsr(EnvTrigger::Gate, 1.f, 1.f, 50.f, 1.f);   // 48 frames each way
  const auto manual = [](bool on, EnvInputs i = EnvInputs{}) {
    i.manual = on;
    return i;
  };
  const std::vector<double> v = run(g, 1200, [&](int f) { return manual(f >= 100 && f < 1000); });
  CHECK(v[99] == 0.0);
  CHECK(v[100] == doctest::Approx(10.0 / 48));
  CHECK(v[147] == doctest::Approx(10.0));
  CHECK(v[999] == doctest::Approx(5.0));
  CHECK(v[1047] == 0.0);
  // A gate that is already high keeps it high after the button is released.
  const std::vector<double> held = run(g, 600, [&](int f) { return manual(f < 300, gate(f >= 200)); });
  CHECK(held[599] == doctest::Approx(5.0));
  // Input: high while pressed even with the input lost; released, the input decides at once (lost: low).
  EnvSettings in = g;
  in.trigger = EnvTrigger::Input;
  const std::vector<double> w = run(in, 1200, [&](int f) { return manual(f >= 100 && f < 1000, input(0.0, false)); });
  CHECK(w[147] == doctest::Approx(10.0));
  CHECK(w[999] == doctest::Approx(5.0));
  CHECK(w[1000] < 5.0);
  CHECK(w[1047] == 0.0);
}

TEST_CASE("envelope: edits keep the stage and the level; a trigger change takes over from there") {
  EnvSettings e = adsr(EnvTrigger::Gate, 10.f, 20.f, 50.f, 40.f);
  EnvState s;
  ModClock c;
  c.sampleRate = kRate;
  double v = 0.0;
  for (int f = 0; f < 240; ++f) v = stepEnv(s, e, c, gate(true));
  CHECK(v == doctest::Approx(5.0));
  e.attackMs = 20.f;   // half way up: the rest at the new rate
  CHECK(stepEnv(s, e, c, gate(true)) == doctest::Approx(5.0 + 10.0 / 960));
  for (int f = 0; f < 5000; ++f) v = stepEnv(s, e, c, gate(true));
  CHECK(v == doctest::Approx(5.0));
  e.sustainPct = 30.f;   // the held level follows, over the decay time (960 frames)
  for (int f = 0; f < 959; ++f) stepEnv(s, e, c, gate(true));
  CHECK(stepEnv(s, e, c, gate(true)) == doctest::Approx(3.0));
  CHECK(s.stage == EnvStage::Sustain);
  e.curve = 0.5f;   // a curve edit keeps the held level (the cached sustain position follows sustain and curve)
  CHECK(stepEnv(s, e, c, gate(true)) == doctest::Approx(3.0));
  e.trigger = EnvTrigger::Loop;   // a held level under Loop decays to 0 V and the loop starts
  stepEnv(s, e, c, gate(true));
  CHECK(s.stage == EnvStage::Decay);
  for (int f = 0; f < 20000 && s.stage != EnvStage::Attack; ++f) stepEnv(s, e, c, gate(false));
  CHECK(s.stage == EnvStage::Attack);
  CHECK(s.u == 0.0);
}

TEST_CASE("envelope: a trigger change reads the new trigger at once: low releases from the running level, high sustains") {
  // A Loop (10 ms attack, 10 ms decay: 480 frames each) stopped 700 frames in, 220 frames into its decay, then changed.
  EnvSettings loop = adsr(EnvTrigger::Loop, 10.f, 10.f, 50.f, 20.f);   // release 960 frames, sustain 50 %
  const double u699 = 1.0 - 220.0 / 480;
  auto after = [&](EnvTrigger to, const EnvInputs& in, int n) {
    EnvState s;
    ModClock c;
    c.sampleRate = kRate;
    for (int f = 0; f < 700; ++f) stepEnv(s, loop, c, in);
    EnvSettings e = loop;
    e.trigger = to;
    std::vector<double> v;
    for (int f = 0; f < n; ++f) v.push_back(stepEnv(s, e, c, in));
    return v;
  };
  // Gate with no gate, Input below its threshold, Input lost: released from the loop's level over the release time.
  for (const auto& [to, in] : {std::pair{EnvTrigger::Gate, gate(false)}, std::pair{EnvTrigger::Input, input(0.0)},
                               std::pair{EnvTrigger::Input, input(5.0, false)}}) {
    const std::vector<double> v = after(to, in, 2000);
    CHECK(v[0] == doctest::Approx(10.0 * (u699 - u699 / 960)));   // one release frame from where the loop stood
    CHECK(v[958] > 0.0);
    CHECK(v[959] == 0.0);                                          // the release's 960th frame
    CHECK(v[1999] == 0.0);                                         // and it stays there (no sustain without a gate)
  }
  // Gate held, Input above its threshold: towards the sustain level over the decay time, then held; no attack.
  for (const auto& [to, in] : {std::pair{EnvTrigger::Gate, gate(true)}, std::pair{EnvTrigger::Input, input(2.0)}}) {
    const std::vector<double> v = after(to, in, 2000);
    CHECK(v[0] == doctest::Approx(10.0 * (u699 - (u699 - 0.5) / 480)));   // one frame of decayMs towards 50 %
    CHECK(v[479] == doctest::Approx(5.0));
    CHECK(v[1999] == doctest::Approx(5.0));
  }
  // Gate held, then changed to Grid with Live stopped: the stage runs on (down to 0 V) and waits for a grid point.
  EnvState s;
  ModClock c;
  c.sampleRate = kRate;
  EnvSettings g = adsr(EnvTrigger::Gate, 10.f, 10.f, 50.f, 20.f);
  for (int f = 0; f < 2000; ++f) stepEnv(s, g, c, gate(true));
  REQUIRE(s.stage == EnvStage::Sustain);
  g.trigger = EnvTrigger::Grid;
  CHECK(stepEnv(s, g, c, gate(true)) == doctest::Approx(5.0 - 10.0 / 480));
  for (int f = 0; f < 5000; ++f) stepEnv(s, g, c, gate(true));
  CHECK(s.stage == EnvStage::Idle);
}

namespace {
TransportState transport(double ppq, double tempo, int64_t at) {   // running
  TransportState t;
  t.ppq = ppq;
  t.tempo = tempo;
  t.running = true;
  t.atSample = at;
  return t;
}
// The frames at which a Grid envelope starts an attack over n frames of `clock`.
std::vector<int> gridFires(const EnvSettings& e, int n, const std::function<ModClock(int)>& clock) {
  EnvState s;
  std::vector<int> at;
  for (int f = 0; f < n; ++f) {
    const EnvStage before = s.stage;
    stepEnv(s, e, clock(f), EnvInputs{});
    if (s.stage == EnvStage::Attack && before != EnvStage::Attack) at.push_back(f);
  }
  return at;
}
}  // namespace

TEST_CASE("envelope: a Grid division edit or a change to Grid rebases the grid: the next point fires, the change never does") {
  // 120 BPM from beat 16 at frame 0 (a quarter is 24000 frames); 1 ms attack and decay.
  EnvSettings e = adsr(EnvTrigger::Grid, 1.f, 1.f, 50.f, 300.f);
  ModTransport m;
  TransportState t;
  t.ppq = 16.0;
  t.tempo = 120.0;
  t.running = true;
  REQUIRE(modTransportAccept(m, t));
  // 1/4, then 8 bars at beat 16.25 (frame 6000): the next point is beat 32 (frame 384000), not 32 x 17 = beat 544.
  EnvState s;
  std::vector<int> fires;
  for (int f = 0; f < 400000; ++f) {
    if (f == 6000) e.division = NoteDivision{DivisionBase::Bars8, DivisionKind::Straight};
    const EnvStage before = s.stage;
    stepEnv(s, e, modClockAt(m, f, kRate), EnvInputs{});
    if (s.stage == EnvStage::Attack && before != EnvStage::Attack) fires.push_back(f);
  }
  CHECK(fires == std::vector<int>{0, 384000});   // beat 16 at the start; then beat 32
  // 8 bars, then 1/16 at beat 33.1 (frame 2400 from beat 33): nothing at the edit, then every sixteenth from 33.25.
  ModTransport m2;
  t.ppq = 33.0;
  REQUIRE(modTransportAccept(m2, t));
  EnvState s2;
  EnvSettings f8 = e;
  std::vector<int> fires2;
  for (int f = 0; f < 20000; ++f) {
    if (f == 2400) f8.division = NoteDivision{DivisionBase::Sixteenth, DivisionKind::Straight};
    const EnvStage before = s2.stage;
    stepEnv(s2, f8, modClockAt(m2, f, kRate), EnvInputs{});
    if (s2.stage == EnvStage::Attack && before != EnvStage::Attack) fires2.push_back(f);
  }
  CHECK(fires2 == std::vector<int>{6000, 12000, 18000});   // beats 33.25, 33.5, 33.75
  // A Loop changed to Grid (1/4) at beat 33.1 (frame 2400 from beat 33): the loop's stage runs out, nothing fires until
  // beat 34 (frame 24000).
  ModTransport m3;
  REQUIRE(modTransportAccept(m3, t));
  EnvState s3;
  EnvSettings l = adsr(EnvTrigger::Loop, 1.f, 1.f, 50.f, 300.f);
  std::vector<int> fires3;
  for (int f = 0; f < 30000; ++f) {
    if (f == 2400) l.trigger = EnvTrigger::Grid;
    const EnvStage before = s3.stage;
    stepEnv(s3, l, modClockAt(m3, f, kRate), EnvInputs{});
    if (f >= 2400 && s3.stage == EnvStage::Attack && before != EnvStage::Attack) fires3.push_back(f);
  }
  CHECK(fires3 == std::vector<int>{24000});
}

TEST_CASE("envelope: Grid fires at every pass of a short loop; a step back under a frame (jitter) never fires twice") {
  // A 1/32 triplet (1/12 beat: 2000 frames at 120 BPM) inside a loop of the same length from beat 0: every pass starts
  // on a grid point and fires there.
  EnvSettings e = adsr(EnvTrigger::Grid, 1.f, 1.f, 50.f, 300.f);
  e.division = NoteDivision{DivisionBase::ThirtySecond, DivisionKind::Triplet};
  ModTransport m;
  const std::vector<int> loop = gridFires(e, 8000, [&](int f) {
    if (f % 2000 == 0) modTransportAccept(m, transport(0.0, 120.0, f));
    return modClockAt(m, f, kRate);
  });
  CHECK(loop == std::vector<int>{0, 2000, 4000, 6000});
  // Quarters at a 1 kHz rate, so the 1 ms attack and decay take one frame each: a fire lifts u from 0 to 1 in its
  // frame, the next frame decays it to 0, and every fire shows as a rise of u (at 48 kHz a second fire inside the
  // attack would not show). 120 BPM: 0.002 beat per frame, a quarter every 500 frames. A re-anchor at frame 501 puts
  // the song half a frame behind the previous frame's position (just under beat 1, which fired at 500): ignored, beat 1
  // does not fire again at 502.
  e.division = NoteDivision{};
  ModTransport q;
  EnvState s;
  std::vector<int> jitter;
  for (int f = 0; f < 1500; ++f) {
    if (f == 0) modTransportAccept(q, transport(0.0, 120.0, 0));
    if (f == 501) modTransportAccept(q, transport(1.0 - 0.001, 120.0, 501));
    const double u = s.u;
    stepEnv(s, e, modClockAt(q, f, 1000.0), EnvInputs{});
    if (s.u > u) jitter.push_back(f);
  }
  CHECK(jitter == std::vector<int>{0, 500, 1002});   // beat 2, half a frame later than without the re-anchor
}

TEST_CASE("envelope: Grid, then Loop, then Grid again rebases at the second change: the change never fires") {
  // Quarters from beat 0 at 120 BPM (a quarter every 24000 frames); 1 ms attack, 300 ms decay. Grid fires at beat 1
  // (frame 24000); Loop from beat 1.25 (frame 30000) runs across beat 2; Grid again from beat 2.5 (frame 60000), in the
  // loop's decay: nothing fires at the change (the grid's last point, beat 1, is stale), the next point is beat 3.
  EnvSettings e = adsr(EnvTrigger::Grid, 1.f, 300.f, 50.f, 300.f);
  ModTransport m;
  REQUIRE(modTransportAccept(m, transport(0.0, 120.0, 0)));
  EnvState s;
  std::vector<int> fires;
  for (int f = 0; f < 100000; ++f) {
    if (f == 30000) e.trigger = EnvTrigger::Loop;
    if (f == 60000) e.trigger = EnvTrigger::Grid;
    const EnvStage before = s.stage;
    stepEnv(s, e, modClockAt(m, f, kRate), EnvInputs{});
    if (f >= 60000 && s.stage == EnvStage::Attack && before != EnvStage::Attack) fires.push_back(f);
    if (f == 59999) REQUIRE(s.stage == EnvStage::Decay);   // a fire at the change would show
  }
  CHECK(fires == std::vector<int>{72000, 96000});
}

TEST_CASE("envelope: the Grid tolerance is 1e-9 beat whatever the division") {
  // A start 5e-10 beat before a 1/32 triplet point fires that point at once (within 1e-9 beat).
  EnvSettings e = adsr(EnvTrigger::Grid, 1.f, 1.f, 50.f, 300.f);
  e.division = NoteDivision{DivisionBase::ThirtySecond, DivisionKind::Triplet};
  ModTransport m;
  std::vector<int> fires = gridFires(e, 100, [&](int f) {
    if (f == 0) modTransportAccept(m, transport(-5e-10, 120.0, 0));
    return modClockAt(m, f, kRate);
  });
  CHECK(fires == std::vector<int>{0});
  // A locate to 5e-10 beat before the 1/32 triplet point at beat 10 fires it there.
  ModTransport m2;
  fires = gridFires(e, 3001, [&](int f) {
    if (f == 0) modTransportAccept(m2, transport(0.5, 120.0, 0));
    if (f == 1000) modTransportAccept(m2, transport(10.0 - 5e-10, 120.0, 1000));
    return modClockAt(m2, f, kRate);
  });
  CHECK(fires == std::vector<int>{0, 1000, 3000});   // 0.5 is a point; beat 10; 10 + 1/12 (2000 frames on)
  // Eight bars: a start 5e-9 beat before beat 32 is not on the point (it fires a frame later); 5e-10 before is.
  e.division = NoteDivision{DivisionBase::Bars8, DivisionKind::Straight};
  ModTransport m3;
  fires = gridFires(e, 10, [&](int f) {
    if (f == 0) modTransportAccept(m3, transport(32.0 - 5e-9, 120.0, 0));
    return modClockAt(m3, f, kRate);
  });
  CHECK(fires == std::vector<int>{1});
  ModTransport m4;
  fires = gridFires(e, 10, [&](int f) {
    if (f == 0) modTransportAccept(m4, transport(32.0 - 5e-10, 120.0, 0));
    return modClockAt(m4, f, kRate);
  });
  CHECK(fires == std::vector<int>{0});
}

TEST_CASE("envelope: Grid fires exactly on its points near the largest accepted song position") {
  // |ppq| up to 1e12 is accepted (modTransportAccept); there a frame (1/24000 beat at 120 BPM) is below the position's
  // resolution (2^-13 beat). A start on a point, a locate onto one and a loop back onto one each fire once, on the
  // frame itself; a frame later the position has not moved (rounding) and nothing fires again.
  EnvSettings e = adsr(EnvTrigger::Grid, 1.f, 1.f, 50.f, 300.f);
  ModTransport m;
  bool accepted = true;
  const std::vector<int> fires = gridFires(e, 60000, [&](int f) {
    if (f == 0) accepted &= modTransportAccept(m, transport(1e12, 120.0, 0));
    if (f == 30000) accepted &= modTransportAccept(m, transport(1e12 - 1000.0, 120.0, 30000));   // a locate back onto a point
    if (f == 40000) accepted &= modTransportAccept(m, transport(1e12 - 1000.0, 120.0, 40000));   // a loop back to it
    if (f == 50000) accepted &= modTransportAccept(m, transport(1e12 - 992.0, 120.0, 50000));    // a locate forward onto one
    return modClockAt(m, f, kRate);
  });
  CHECK(accepted);
  // 1e12 + 1 is due at frame 24000; frame 23999's position, 1e12 + 1 - 1/24000, rounds onto it.
  CHECK(fires == std::vector<int>{0, 23999, 30000, 40000, 50000});
}

namespace {
// Runs `from` for n0 frames on `in0`, then `to` (a trigger change) for n frames on `in(f)`; the volts after the change.
std::vector<double> takeover(const EnvSettings& from, int n0, const EnvInputs& in0, const EnvSettings& to, int n,
                             const std::function<EnvInputs(int)>& in, EnvState* out = nullptr) {
  EnvState s;
  ModClock c;
  c.sampleRate = kRate;
  for (int f = 0; f < n0; ++f) stepEnv(s, from, c, in0);
  std::vector<double> v;
  for (int f = 0; f < n; ++f) v.push_back(stepEnv(s, to, c, in(f)));
  if (out) *out = s;
  return v;
}
double maxStep(const std::vector<double>& v, double before) {
  double m = std::fabs(v[0] - before);
  for (size_t f = 1; f < v.size(); ++f) m = std::max(m, std::fabs(v[f] - v[f - 1]));
  return m;
}
}  // namespace

TEST_CASE("envelope: a takeover by a high trigger moves to the sustain level over the decay time, from either side") {
  // A Loop (10 ms attack and decay: 480 frames each), then Gate held: decay 10 ms (480 frames), release 20 ms.
  const EnvSettings loop = adsr(EnvTrigger::Loop, 10.f, 10.f, 50.f, 20.f);
  // Above the sustain level: 700 frames in (220 into the decay), sustain 30 %.
  const EnvSettings gate30 = adsr(EnvTrigger::Gate, 10.f, 10.f, 30.f, 20.f);
  const double uA = 1.0 - 220.0 / 480;
  std::vector<double> v = takeover(loop, 700, gate(false), gate30, 2000, [](int) { return gate(true); });
  CHECK(v[0] == doctest::Approx(10.0 * (uA - (uA - 0.3) / 480)));
  CHECK(v[478] > 3.0);
  CHECK(v[479] == doctest::Approx(3.0));   // decayMs from where it stood
  CHECK(v[1999] == doctest::Approx(3.0));
  CHECK(maxStep(v, 10.0 * uA) <= 10.0 * (uA - 0.3) / 480 + 1e-9);
  // Below the sustain level: 900 frames in (420 into the decay, u = 0.125), sustain 50 %: it rises, never jumps.
  const EnvSettings gate50 = adsr(EnvTrigger::Gate, 10.f, 10.f, 50.f, 20.f);
  EnvState s;
  v = takeover(loop, 900, gate(false), gate50, 2000, [](int) { return gate(true); }, &s);
  CHECK(v[0] == doctest::Approx(10.0 * (0.125 + 0.375 / 480)));
  CHECK(v[478] < 5.0);
  CHECK(v[479] == doctest::Approx(5.0));
  CHECK(*std::max_element(v.begin(), v.end()) <= 5.0 + 1e-9);   // no overshoot
  CHECK(maxStep(v, 1.25) <= 10.0 * 0.375 / 480 + 1e-9);
  CHECK(s.stage == EnvStage::Sustain);
  // Input above its threshold takes over the same way.
  EnvSettings in50 = gate50;
  in50.trigger = EnvTrigger::Input;
  v = takeover(loop, 900, gate(false), in50, 600, [](int) { return input(2.0); });
  CHECK(v[0] == doctest::Approx(10.0 * (0.125 + 0.375 / 480)));
  CHECK(v[599] == doctest::Approx(5.0));
  // In the attack: the attack runs on to 10 V, then the decay to the sustain level.
  v = takeover(loop, 100, gate(false), gate50, 2000, [](int) { return gate(true); });
  CHECK(v[0] == doctest::Approx(10.0 * 101 / 480));
  CHECK(v[379] == doctest::Approx(10.0));
  CHECK(v[379 + 480] == doctest::Approx(5.0));
}

TEST_CASE("envelope: a takeover by a high trigger during a release or from idle reaches the sustain level; edges still work") {
  // Gate (10 ms attack and decay, sustain 50 %, release 40 ms: 1920 frames) released 500 frames ago, then changed to
  // Input with the input high: from the release's level up to 5 V over the decay time, held; then the input falls
  // (a release from 5 V) and rises again (a real edge: a new attack).
  const EnvSettings g = adsr(EnvTrigger::Gate, 10.f, 10.f, 50.f, 40.f);
  EnvSettings in = g;
  in.trigger = EnvTrigger::Input;
  EnvState s;
  ModClock c;
  c.sampleRate = kRate;
  for (int f = 0; f < 2000; ++f) stepEnv(s, g, c, gate(true));
  for (int f = 0; f < 500; ++f) stepEnv(s, g, c, gate(false));
  REQUIRE(s.stage == EnvStage::Release);
  const double uR = 0.5 * (1.0 - 500.0 / 1920);
  std::vector<double> v;
  for (int f = 0; f < 6000; ++f) v.push_back(stepEnv(s, in, c, input(f < 3000 || f >= 4000 ? 2.0 : 0.0)));
  CHECK(v[0] == doctest::Approx(10.0 * (uR + (0.5 - uR) / 480)));
  CHECK(v[479] == doctest::Approx(5.0));
  CHECK(v[2999] == doctest::Approx(5.0));
  CHECK(maxStep(std::vector<double>(v.begin(), v.begin() + 3000), 10.0 * uR) <= 10.0 * (0.5 - uR) / 480 + 1e-9);
  CHECK(v[3022] == doctest::Approx(5.0));                // M6: the fall counts after 24 frames
  CHECK(v[3023] == doctest::Approx(5.0 - 5.0 / 1920));   // the fall: released from 5 V
  CHECK(v[4023] > v[4022]);                              // the rise (after 24 frames): attacking
  CHECK(*std::max_element(v.begin() + 4000, v.end()) == doctest::Approx(10.0));
  CHECK(v[5999] == doctest::Approx(5.0));
  // Idle (the gate low for long), then Input with the input high: from 0 V up to 5 V over the decay time.
  s = EnvState{};
  for (int f = 0; f < 100; ++f) stepEnv(s, g, c, gate(false));
  REQUIRE(s.stage == EnvStage::Idle);
  v.clear();
  for (int f = 0; f < 3500; ++f) v.push_back(stepEnv(s, in, c, input(f < 1000 || f >= 3000 ? 2.0 : 0.0)));
  CHECK(v[0] == doctest::Approx(10.0 * 0.5 / 480));
  CHECK(v[479] == doctest::Approx(5.0));
  CHECK(v[999] == doctest::Approx(5.0));
  CHECK(v[1023] < 5.0);                                   // released (M6: after 24 frames)
  CHECK(v[2999] == 0.0);
  CHECK(v[3023] == doctest::Approx(10.0 / 480));          // a real rise attacks
  // A sustain edit above the decaying level: it rises to the new level, never jumps.
  s = EnvState{};
  EnvSettings e = adsr(EnvTrigger::Gate, 10.f, 10.f, 20.f, 40.f);
  for (int f = 0; f < 480 + 400; ++f) stepEnv(s, e, c, gate(true));   // 400 into the decay: u = 1 - 0.8 x 400 / 480
  REQUIRE(s.stage == EnvStage::Decay);
  const double before = 10.0 * s.u;
  e.sustainPct = 60.f;
  v.clear();
  for (int f = 0; f < 1000; ++f) v.push_back(stepEnv(s, e, c, gate(true)));
  CHECK(maxStep(v, before) < 0.05);
  CHECK(v[999] == doctest::Approx(6.0));
  // Part way up from idle (100 frames of the 480), changed to Loop: the loop's own decay rate from there, to 0 V.
  s = EnvState{};
  for (int f = 0; f < 100; ++f) stepEnv(s, g, c, gate(false));
  for (int f = 0; f < 100; ++f) stepEnv(s, in, c, input(2.0));
  const double u100 = 100 * 0.5 / 480;
  REQUIRE(s.u == doctest::Approx(u100));
  EnvSettings l = g;
  l.trigger = EnvTrigger::Loop;
  CHECK(stepEnv(s, l, c, input(2.0)) == doctest::Approx(10.0 * (u100 - 1.0 / 480)));
}

TEST_CASE("envelope: a sustain edit while sustaining moves to the new level over the decay time, without a retrigger") {
  // Gate held, 10 ms attack, 20 ms decay (960 frames), sustain 50 %: down to 30 % and up to 80 %.
  for (float to : {30.f, 80.f}) {
    CAPTURE(to);
    EnvSettings e = adsr(EnvTrigger::Gate, 10.f, 20.f, 50.f, 40.f);
    EnvState s;
    ModClock c;
    c.sampleRate = kRate;
    for (int f = 0; f < 3000; ++f) stepEnv(s, e, c, gate(true));
    REQUIRE(s.stage == EnvStage::Sustain);
    e.sustainPct = to;
    const double step = (5.0 - 0.1 * double(to)) / 960;
    std::vector<double> v;
    bool attacked = false;
    for (int f = 0; f < 2000; ++f) {
      v.push_back(stepEnv(s, e, c, gate(true)));
      attacked = attacked || s.stage == EnvStage::Attack;
    }
    CHECK_FALSE(attacked);
    CHECK(v[0] == doctest::Approx(5.0 - step));
    CHECK(maxStep(v, 5.0) <= std::fabs(step) + 1e-9);
    CHECK(v[958] != doctest::Approx(0.1 * double(to)));
    CHECK(v[959] == doctest::Approx(0.1 * double(to)));
    CHECK(v[1999] == doctest::Approx(0.1 * double(to)));
    CHECK(s.stage == EnvStage::Sustain);
  }
}
