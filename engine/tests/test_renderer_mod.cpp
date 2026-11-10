// M5 generators through the Renderer: golden timelines with synthetic transport, inputs and gates (design §6, §7, §10).
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "rackbridge/renderer.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>
using namespace rackbridge;

namespace {
constexpr int kChans = 8;      // ES-8 out N on device channel N - 1, identity trims
constexpr int kFrames = 256;
constexpr double kRate = 48000.0;
constexpr int kFade = 480;     // 10 ms at 48 kHz
constexpr uint32_t kId = 5;

PortId out(int n) { return PortId{V01Port::Es8Out, uint8_t(n)}; }
Route route(uint16_t id, RouteDest d, uint8_t index, RouteSource source, float amount = 1.f) {
  Route r;
  r.id = id;
  r.dest = d;
  r.index = index;
  r.source = uint8_t(source);
  r.amount = amount;
  return r;
}
// A Mixer bank on ES-8 out 1 with one route from `source`.
RouteBank mixer(RouteSource source) {
  RouteBank b;
  mixWith(b, 0b1);
  b.routes[0] = route(1, RouteDest::Mixer, 1, source);
  b.count = 1;
  return b;
}
Command transport(double ppq, double tempo, bool running, int64_t due) {
  Command c;
  c.type = CommandType::Transport;
  c.instanceId = kId;
  c.ppq = ppq;
  c.tempo = tempo;
  c.running = running ? 1 : 0;
  c.dueSample = due;
  return c;
}

// A renderer rendering kFrames cycles; `onCycle` runs before each cycle (queue commands there), `in[i]` gives ES-8 input
// i+1's volts per absolute frame. Every output channel is recorded.
struct Timeline {
  std::unique_ptr<Renderer> r{std::make_unique<Renderer>()};
  std::array<std::function<double(int64_t)>, 4> in{};
  std::function<void(int64_t)> onCycle;
  uint8_t valid{0x0f}, held{0};
  int64_t sample{0};
  std::vector<std::vector<float>> rec = std::vector<std::vector<float>>(kChans);
  Timeline() {
    r->setSampleRate(kRate);
    HardwareMap m;
    for (int i = 0; i < 8; ++i) m.es8OutChannel[size_t(i)] = i;
    m.es5Enabled = false;
    r->setHardwareMap(m);
    for (auto& f : in) f = [](int64_t) { return 0.0; };
  }
  void cycles(int n) {
    std::vector<std::vector<float>> buf(kChans, std::vector<float>(kFrames, 0.f));
    std::vector<float*> ptrs;
    for (auto& b : buf) ptrs.push_back(b.data());
    std::array<std::vector<float>, 4> volts;
    for (int c = 0; c < n; ++c) {
      if (onCycle) onCycle(sample);
      RouteInputs ri;
      for (int i = 0; i < 4; ++i) {
        volts[size_t(i)].resize(kFrames);
        for (int f = 0; f < kFrames; ++f) volts[size_t(i)][size_t(f)] = float(in[size_t(i)](sample + f));
        ri.volts[size_t(i)] = volts[size_t(i)].data();
      }
      ri.valid = valid;
      ri.held = held;
      r->render(sample, kFrames, ptrs.data(), kChans, ri);
      for (int ch = 0; ch < kChans; ++ch) rec[size_t(ch)].insert(rec[size_t(ch)].end(), buf[size_t(ch)].begin(), buf[size_t(ch)].end());
      sample += kFrames;
    }
  }
  float at(int port, int64_t frame) const { return rec[size_t(port - 1)][size_t(frame)]; }
  float last(int port) const { return rec[size_t(port - 1)].back(); }
};
// The producer's Transport for a cycle starting at `start`: Live's song position there, at a fixed tempo from beat 0 at
// frame `from` (running) or held at `ppq` (stopped).
double beatAt(int64_t s, int64_t from, double tempo) { return double(s - from) * tempo / (60.0 * kRate); }
// A voice's gate as the voice producer sends it: on an ES-8 output or an ES-5 gate, due at a sample.
Command gate(PortId port, bool on, int64_t due, bool retrigger = false, uint32_t id = kId) {
  Command c;
  c.type = CommandType::SetGate;
  c.instanceId = id;
  c.port = port;
  c.value = on ? 1.f : 0.f;
  c.flags = retrigger ? kSetGateRetrigger : 0;
  c.dueSample = due;
  return c;
}
const PortId kEs5Gate1{V01Port::Es5Gate, 1};
// A Voice bank, two voices: voice 1's gate on ES-8 out 3 (ordinal 2) and its Aux on out 5; voice 2's gate on ES-5 gate 1
// (ordinal 8) and its Aux on out 6. Env 1 is a Gate envelope: 1 ms attack, decay and release, sustain 50 %.
RouteBank voices() {
  RouteBank b;
  b.voices = 2;
  b.voice[0].gate = 2;
  b.voice[0].aux = 4;
  b.voice[1].gate = 8;
  b.voice[1].aux = 5;
  EnvSettings& e = b.mod.env[0];
  e.trigger = EnvTrigger::Gate;
  e.attackMs = 1.f;
  e.decayMs = 1.f;
  e.sustainPct = 50.f;
  e.releaseMs = 1.f;
  return b;
}
}  // namespace

TEST_CASE("generators: a free LFO onto a Mixer output writes its volts / 10, after the fades") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Lfo1);
  b.mod.lfo[0].rateHz = 93.75f;   // a 512-frame cycle
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.cycles(12);
  // The pure generator, frame by frame: the renderer steps it once per frame from the first.
  LfoState s;
  resetLfo(s, lfoSeed(kId, 0));
  ModClock c;
  c.sampleRate = kRate;
  double worst = 0.0;
  for (int64_t f = 0; f < 12 * kFrames; ++f) {
    const double v = stepLfo(s, b.mod.lfo[0], c, false) / 10.0;
    if (f >= kFade) worst = std::max(worst, std::fabs(double(t.at(1, f)) - v));
  }
  CHECK(worst < 1e-6);
  CHECK(t.at(1, 512 + 128) == doctest::Approx(0.5));
  CHECK(t.at(1, 512 + 384) == doctest::Approx(-0.5));
  CHECK(t.r->clockCount() == 0);
}

TEST_CASE("generators: a synced LFO follows the instance's own Transports (no clock entry), a locate and a tempo change") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Lfo2);
  b.mod.lfo[1].shape = LfoShape::SawUp;
  b.mod.lfo[1].rateMode = LfoRateMode::Sync;   // a quarter: 24000 frames at 120 BPM
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  // 120 BPM from beat 0 at frame 0; at frame 36096 a locate to beat 8.25 and 60 BPM from there.
  t.onCycle = [&](int64_t s) {
    if (s < 36096) t.r->queueCommand(transport(beatAt(s, 0, 120.0), 120.0, true, s));
    else t.r->queueCommand(transport(8.25 + beatAt(s, 36096, 60.0), 60.0, true, s));
  };
  t.cycles(320);   // 81920 frames
  CHECK(t.at(1, 12000) == doctest::Approx(0.0).epsilon(1e-6));   // half a beat: the saw's middle
  CHECK(t.at(1, 23999) == doctest::Approx(0.5).epsilon(1e-4));
  CHECK(t.at(1, 24001) == doctest::Approx(-0.5 + 1.0 / 24000));  // just past the beat: the cycle's start
  CHECK(t.at(1, 36096) == doctest::Approx(-0.25));               // the locate: a quarter into the cycle
  CHECK(t.at(1, 36096 + 12000) == doctest::Approx(0.0).epsilon(1e-6));   // a quarter beat on at 60 BPM: the middle
  CHECK(t.at(1, 36096 + 24000) == doctest::Approx(0.25));        // half a beat on: three quarters into the cycle
  CHECK(t.r->clockCount() == 0);   // lateAnchors: "a route entry's late Transports are not lateAnchors" below
}

TEST_CASE("generators: Grid fires on the song's quarters; a transport that goes quiet stops it, a synced LFO runs on") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Env1);
  b.routes[1] = route(2, RouteDest::Mixer, 2, RouteSource::Lfo1);
  mixWith(b, 0b11);
  b.count = 2;
  b.mod.env[0].trigger = EnvTrigger::Grid;
  b.mod.env[0].attackMs = 1.f;    // 48 frames
  b.mod.env[0].decayMs = 10.f;    // 480 frames
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateMode = LfoRateMode::Sync;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.r->setLivenessFrames(12000);
  // Transports until frame 30000, then none: the transport is stopped once 12000 frames pass without one.
  t.onCycle = [&](int64_t s) { if (s < 30000) t.r->queueCommand(transport(beatAt(s, 0, 120.0), 120.0, true, s)); };
  t.cycles(260);   // 66560 frames
  CHECK(t.at(1, 24000 + 47) == doctest::Approx(1.0));   // the second quarter fires (10 V)
  CHECK(t.at(1, 23999) == 0.f);
  CHECK(t.at(1, 48000 + 47) == 0.f);                     // quiet since ~30000: no third quarter
  // The synced LFO runs on at the last tempo through the timeout: the saw keeps its slope across it.
  const double slope = 10.0 / 24000 / 10.0;   // 10 V per beat, / 10 at the output
  CHECK(double(t.at(2, 48101) - t.at(2, 48100)) == doctest::Approx(slope).epsilon(1e-3));
  CHECK(t.at(2, 48100) == doctest::Approx(-0.5 + 100.0 / 24000).epsilon(1e-4));   // still on the song's beat
}

TEST_CASE("generators: a bank swap keeps the phase (an edit carries on); a recall restarts it") {
  Timeline t;
  RouteBank a = mixer(RouteSource::Lfo1);
  a.mod.lfo[0].shape = LfoShape::SawUp;
  a.mod.lfo[0].rateHz = 93.75f;
  REQUIRE(normaliseBank(a) == 0);
  RouteBank edited = a;
  edited.mod.lfo[0].rateHz = 46.875f;   // half the rate
  RouteBank recall = edited;
  recall.resetState = true;
  t.onCycle = [&](int64_t s) {
    if (s == 0) t.r->setRoutes(kId, &a);
    if (s == 3 * kFrames) t.r->setRoutes(kId, &edited);
    if (s == 6 * kFrames) t.r->setRoutes(kId, &recall);
  };
  t.cycles(12);
  // The edit at 768, half way through the second 512-frame cycle: the saw runs on from its middle at half the slope (a
  // swap that restarted the generators would drop to -0.5 here; one that restarted the route would fade in from 0).
  CHECK(t.at(1, 767) == doctest::Approx(-1.0 / 512));
  CHECK(t.at(1, 768) == doctest::Approx(0.0));
  CHECK(t.at(1, 769) == doctest::Approx(1.0 / 1024));
  // The recall at 1536, a quarter into the slower cycle: the phase restarts at 0 and the route fades in again from 0.
  CHECK(t.at(1, 1535) == doctest::Approx(-257.0 / 1024));
  CHECK(t.at(1, 1536) == doctest::Approx(-0.5 / kFade));
  CHECK(t.at(1, 1536 + kFade - 1) == doctest::Approx(-0.5 + double(kFade - 1) / 1024));
}

TEST_CASE("generators: an Input envelope follows its trimmed input with the hysteresis; a held input reads low") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Env2);
  b.mod.env[1].trigger = EnvTrigger::Input;
  b.mod.env[1].input = 3;
  b.mod.env[1].thresholdV = 2.f;
  b.mod.env[1].attackMs = 1.f;
  b.mod.env[1].decayMs = 1.f;
  b.mod.env[1].sustainPct = 50.f;
  b.mod.env[1].releaseMs = 1.f;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  // ES-8 in 3: 0 V, 2.5 V from 1024, 1.85 V from 2048 (inside the hysteresis), 1.7 V from 3072, 3 V from 4096.
  t.in[2] = [](int64_t s) { return s < 1024 ? 0.0 : s < 2048 ? 2.5 : s < 3072 ? 1.85 : s < 4096 ? 1.7 : 3.0; };
  t.onCycle = [&](int64_t s) { t.held = s >= 5120 ? 0b100 : 0; };   // a trim run takes in 3 from 5120
  t.cycles(28);
  CHECK(t.at(1, 1023) == 0.f);
  CHECK(t.at(1, 1024 + 23 + 47) == doctest::Approx(1.0));   // 10 V at the attack's end (M6: counted after 24 frames)
  CHECK(t.at(1, 2047) == doctest::Approx(0.5));         // the sustain level
  CHECK(t.at(1, 3071) == doctest::Approx(0.5));         // 1.85 V: still above 2.0 - 0.2
  CHECK(t.at(1, 3072 + 23 + 47) == 0.f);                // 1.7 V for 24 frames: released over 1 ms
  CHECK(t.at(1, 5119) == doctest::Approx(0.5));         // high again
  CHECK(t.at(1, 5120 + 47) == 0.f);                     // held by the trim run: low, released
}

TEST_CASE("generators: a Loop envelope onto a CV slot sweeps it 0-100 % at amount 1 (design §3)") {
  Timeline t;
  RouteBank b;
  b.cv[0].out = 1;   // ES-8 out 2
  b.cv[0].range = CvRangeMode::Zero10;
  b.routes[0] = route(1, RouteDest::CvLevel, 1, RouteSource::Env1);
  b.count = 1;
  b.mod.env[0].attackMs = 10.f;
  b.mod.env[0].decayMs = 10.f;
  REQUIRE(normaliseBank(b) == 0);
  Command level;
  level.type = CommandType::SetCv;
  level.instanceId = kId;
  level.port = out(2);
  level.value = 0.f;
  t.r->applyNow(level);
  t.r->setRoutes(kId, &b);
  t.cycles(12);
  // A 960-frame cycle: 100 % (1.0 of full scale on the 0-10 V range) at each attack's end, 0 % at each decay's.
  CHECK(t.at(2, 960 + 479) == doctest::Approx(1.0));
  CHECK(t.at(2, 1919) == doctest::Approx(0.0));
  CHECK(t.at(2, 1920 + 479) == doctest::Approx(1.0));
  CHECK(t.r->outputClips() == maskPorts(0));
}

TEST_CASE("generators: a Gate envelope runs per voice on that voice's gate, onto that voice's Aux output") {
  Timeline t;
  RouteBank b = voices();
  b.routes[0] = route(1, RouteDest::VoiceAux, 0, RouteSource::Env1);   // all voices: each its own copy and output
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.onCycle = [&](int64_t s) {
    if (s == 768) {
      t.r->queueCommand(gate(out(3), true, 1000));      // voice 1 on at 1000 (an ES-8 gate)
      t.r->queueCommand(gate(kEs5Gate1, true, 2000));   // voice 2 on at 2000 (an ES-5 gate)
      t.r->queueCommand(gate(out(3), false, 3000));     // voice 1 off at 3000
    }
  };
  t.cycles(16);
  CHECK(t.at(5, 999) == 0.f);
  CHECK(t.at(5, 1000) == doctest::Approx(1.0 / 48));    // the edge at the sample the gate command lands
  CHECK(t.at(5, 1047) == doctest::Approx(1.0));
  CHECK(t.at(5, 2999) == doctest::Approx(0.5));
  CHECK(t.at(5, 3047) == 0.f);                          // released over 1 ms
  CHECK(t.at(6, 1999) == 0.f);                          // voice 2's copy waits for its own gate
  CHECK(t.at(6, 2047) == doctest::Approx(1.0));
  CHECK(t.at(6, 4095) == doctest::Approx(0.5));         // still held
}

TEST_CASE("generators: a retrigger's 1 ms gap restarts the attack from where it was; legato keeps it running") {
  Timeline t;
  RouteBank b = voices();
  b.mod.env[0].attackMs = 10.f;    // 480 frames: slow enough to see the restart
  b.mod.env[0].releaseMs = 100.f;
  b.routes[0] = route(1, RouteDest::VoiceAux, 1, RouteSource::Env1);
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.onCycle = [&](int64_t s) {
    if (s == 0) t.r->queueCommand(gate(out(3), true, 512));
    if (s == 1792) t.r->queueCommand(gate(out(3), true, 2000, true));   // a new note on the same voice: retrigger
  };
  t.cycles(16);
  CHECK(t.at(5, 1999) == doctest::Approx(0.5));         // sustaining
  CHECK(t.at(5, 2047) < t.at(5, 2000));                 // the gap: the gate is low, the release runs
  CHECK(t.at(5, 2047) > 0.4f);                          // ... from 5 V, not from 0
  CHECK(t.at(5, 2048) > t.at(5, 2047));                 // the rise 48 frames on (1 ms): the attack from that level
  float peak = 0.f;
  for (int f = 2048; f < 2048 + 480; ++f) peak = std::max(peak, t.at(5, f));
  CHECK(peak == doctest::Approx(1.0));                  // a full peak within one attack
  CHECK(t.at(5, 4095) == doctest::Approx(0.5));
}

TEST_CASE("generators: a single-voice route takes that voice's copy; a Gate envelope outside a voice reads 0 V") {
  Timeline t;
  RouteBank b = voices();
  b.routes[0] = route(1, RouteDest::VoiceAux, 2, RouteSource::Env1);   // voice 2 only
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  RouteBank m = mixer(RouteSource::Env1);   // a Mixer (no voices) whose Env 1 is a Gate envelope (hand-edited state)
  mixWith(m, 0b100);
  m.routes[0].index = 3;
  m.mod.env[0].trigger = EnvTrigger::Gate;
  REQUIRE(normaliseBank(m) == 0);
  t.r->setRoutes(kId, &b);
  t.r->setRoutes(7, &m);
  t.onCycle = [&](int64_t s) {
    if (s == 0) {
      t.r->queueCommand(gate(out(3), true, 300));      // voice 1
      t.r->queueCommand(gate(kEs5Gate1, true, 600));   // voice 2
      t.r->queueCommand(gate(out(4), true, 300, false, 7));   // a gate the Mixer instance happens to drive
    }
  };
  t.cycles(8);
  CHECK(t.at(6, 599) == 0.f);
  CHECK(t.at(6, 647) == doctest::Approx(1.0));          // voice 2's own copy
  CHECK(t.at(5, 2047) == 0.f);                          // voice 1's Aux: no route reaches it (0 V through its trim)
  CHECK(t.at(3, 2047) == 0.f);                          // the Mixer's Gate envelope: 0 V
}

TEST_CASE("generators: a voice's gate rising restarts an LFO with resetOnNote; another instance's gate does not") {
  Timeline t;
  RouteBank b = voices();
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateHz = 93.75f;
  b.mod.lfo[0].resetOnNote = true;
  b.mod.lfo[1] = b.mod.lfo[0];
  b.mod.lfo[1].resetOnNote = false;
  b.routes[0] = route(1, RouteDest::VoiceAux, 1, RouteSource::Lfo1);
  b.routes[1] = route(2, RouteDest::VoiceAux, 2, RouteSource::Lfo2);
  b.count = 2;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.onCycle = [&](int64_t s) {
    if (s == 512) {
      t.r->queueCommand(gate(kEs5Gate1, true, 700, false, 9));   // instance 9 on voice 2's gate port: not this voice's
      t.r->queueCommand(gate(kEs5Gate1, false, 800, false, 9));
      t.r->queueCommand(gate(out(3), true, 1000));               // voice 1's gate rises at 1000
    }
  };
  t.cycles(8);
  CHECK(t.at(5, 800) == doctest::Approx(-0.5 + (800 % 512) / 512.0));   // instance 9's gate changed nothing
  CHECK(t.at(5, 1000) == doctest::Approx(-0.5));                         // restarted at phase 0
  CHECK(t.at(5, 1001) == doctest::Approx(-0.5 + 1.0 / 512));
  CHECK(t.at(6, 1000) == doctest::Approx(-0.5 + (1000 % 512) / 512.0)); // LFO 2 without the option runs on
}

TEST_CASE("generators: a voice's Aux port binds like a Mixer output: 0 V through its trim, its level unused, leases kept") {
  Timeline t;
  HardwareMap m;
  for (int i = 0; i < 8; ++i) m.es8OutChannel[size_t(i)] = i;
  m.es5Enabled = false;
  m.es8OutScale[4] = 1.02f;
  m.es8OutOffset[4] = 0.01f;
  t.r->setHardwareMap(m);
  Command level;
  level.type = CommandType::SetCv;
  level.instanceId = kId;
  level.port = out(5);
  level.value = 0.3f;
  t.r->applyNow(level);
  t.cycles(1);
  CHECK(t.at(5, 255) == doctest::Approx(0.3f * 1.02f + 0.01f));   // before the bank: the level
  RouteBank b = voices();
  b.routes[0] = route(1, RouteDest::VoiceAux, 1, RouteSource::Lfo1, 0.f);   // amount 0: adds nothing
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.cycles(4);
  CHECK(t.last(5) == doctest::Approx(0.01f));   // the Aux output: scale x 0 + offset, the level unused
  // A lease that leaves out 5 to another instance: the bank's revision no longer leases it, nothing binds.
  Command lease;
  lease.type = CommandType::SetLease;
  lease.instanceId = 8;
  lease.ports = maskPorts(1u << 4);
  lease.revision = 3;
  t.r->applyNow(lease);
  Command theirs = level;
  theirs.instanceId = 8;
  theirs.revision = 3;
  theirs.value = 0.2f;
  t.r->applyNow(theirs);
  t.cycles(1);
  CHECK(t.last(5) == doctest::Approx(0.2f * 1.02f + 0.01f));   // the grant's holder writes its level: the Aux yields
  CHECK(t.r->outputClips() == maskPorts(0));
}

TEST_CASE("generators: a trigger change through a bank swap takes over from the running level: low gates and inputs release") {
  Timeline t;
  // A Voice (voice 1's gate on out 3, Aux on out 5; voice 2's gate on ES-5 gate 1, Aux on out 6) whose Env 1 loops
  // (10 ms attack, decay and release: 480 frames each; sustain 30 %), one route per voice's Aux; and a Mixer (instance
  // 7, out 1) with the same Loop as its Env 1.
  RouteBank loop = voices();
  EnvSettings& e = loop.mod.env[0];
  e.trigger = EnvTrigger::Loop;
  e.attackMs = e.decayMs = e.releaseMs = 10.f;
  e.sustainPct = 30.f;
  loop.routes[0] = route(1, RouteDest::VoiceAux, 1, RouteSource::Env1);
  loop.routes[1] = route(2, RouteDest::VoiceAux, 2, RouteSource::Env1);
  loop.count = 2;
  REQUIRE(normaliseBank(loop) == 0);
  RouteBank gated = loop;
  gated.mod.env[0].trigger = EnvTrigger::Gate;
  RouteBank mixLoop = mixer(RouteSource::Env1);
  mixLoop.mod.env[0] = loop.mod.env[0];
  REQUIRE(normaliseBank(mixLoop) == 0);
  RouteBank mixInput = mixLoop;
  mixInput.mod.env[0].trigger = EnvTrigger::Input;   // ES-8 in 1 at 0 V: below its 1 V threshold
  t.onCycle = [&](int64_t s) {
    if (s == 0) {
      t.r->setRoutes(kId, &loop);
      t.r->setRoutes(7, &mixLoop);
      t.r->queueCommand(gate(kEs5Gate1, true, 100));   // voice 2's gate, held throughout
    }
    if (s == 3 * kFrames) {   // 288 frames into the loop's decay: 4 V
      t.r->setRoutes(kId, &gated);
      t.r->setRoutes(7, &mixInput);
      t.r->queueCommand(gate(out(3), true, 1300));   // voice 1's gate from 1300
    }
    if (s == 9 * kFrames) t.r->setRoutes(kId, &loop);   // voice 1 sustaining: back to Loop
  };
  t.cycles(10);
  // Loop -> Gate: voice 1 (no gate) releases from 4 V over 10 ms and stays at 0 V; voice 2 (held) runs on down to the
  // sustain level and holds it, without a new attack.
  CHECK(t.at(5, 767) == doctest::Approx(0.4));
  CHECK(t.at(5, 768) == doctest::Approx(0.4 * (1.0 - 1.0 / 480)));
  CHECK(t.at(5, 1247) == 0.f);
  CHECK(t.at(5, 1299) == 0.f);
  CHECK(t.at(6, 767) == doctest::Approx(0.4));
  CHECK(t.at(6, 768) == doctest::Approx(0.4 - 0.1 / 480));   // to the sustain level in decayMs from where it stood
  CHECK(t.at(6, 1299) == doctest::Approx(0.3));
  // Loop -> Input with the input low: released the same way.
  CHECK(t.at(1, 768) == doctest::Approx(0.4 * (1.0 - 1.0 / 480)));
  CHECK(t.at(1, 1247) == 0.f);
  CHECK(t.at(1, 2559) == 0.f);
  // Gate (held, sustaining) -> Loop: the held level decays to 0 V and the loop restarts there.
  CHECK(t.at(5, 2303) == doctest::Approx(0.3));
  CHECK(t.at(5, 2304) == doctest::Approx(0.3 - 1.0 / 480));
  CHECK(t.at(5, 2447) == 0.f);
  CHECK(t.at(5, 2448) == doctest::Approx(1.0 / 480));
  CHECK(t.at(6, 2448) == doctest::Approx(1.0 / 480));   // voice 2 reads the shared copy again
}

TEST_CASE("generators: a trigger change to or from Gate carries each voice's own slew: no step onto another voice's") {
  Timeline t;
  // One all-voices route onto the Aux (voice 1 on out 5, voice 2 on out 6) with a 100 ms slew: 1/480 V a frame, 1/4800
  // at the output. Voice 1's gate is high from 100, voice 2's stays low; Gate -> Loop at 3072, Loop -> Gate at 5120.
  RouteBank gated = voices();
  gated.routes[0] = route(1, RouteDest::VoiceAux, 0, RouteSource::Env1);
  gated.routes[0].slewMs = 100.f;
  gated.count = 1;
  REQUIRE(normaliseBank(gated) == 0);
  RouteBank loop = gated;
  loop.mod.env[0].trigger = EnvTrigger::Loop;
  t.onCycle = [&](int64_t s) {
    if (s == 0) {
      t.r->setRoutes(kId, &gated);
      t.r->queueCommand(gate(out(3), true, 100));
    }
    if (s == 12 * kFrames) t.r->setRoutes(kId, &loop);
    if (s == 20 * kFrames) t.r->setRoutes(kId, &gated);
  };
  t.cycles(24);
  constexpr double kStep = 1.0 / 4800;
  CHECK(t.at(5, 3071) == doctest::Approx(0.5));   // voice 1 sustaining at 5 V
  CHECK(t.at(6, 3071) == 0.f);                    // voice 2 idle
  // Gate -> Loop: both voices read the shared copy (voice 1's, decaying), each from its own slewed level.
  CHECK(t.at(5, 3072) == doctest::Approx(0.5 - kStep));
  CHECK(t.at(6, 3072) == doctest::Approx(kStep));   // not voice 1's 0.5
  // Loop -> Gate: voice 2's chain carries on from where the Loop left it.
  CHECK(std::fabs(double(t.at(6, 5120)) - double(t.at(6, 5119))) <= kStep * 1.001);
  CHECK(std::fabs(double(t.at(5, 5120)) - double(t.at(5, 5119))) <= kStep * 1.001);
}

TEST_CASE("generators: a voice the bank drops keeps its chain stepping: 2 -> 1 -> 2 brings it back on its present level") {
  Timeline t;
  // One all-voices route onto the Aux (voice 1 on out 5, voice 2 on out 6) from Env 1, an Input envelope on ES-8 in 1
  // (1 ms attack, sustain 100 %, 1 ms release), at amount 0.5 with a 1000 ms slew: 1/4800 V a frame. In 1 is high until
  // 30720. The bank drops voice 2 at 25600 (both at 5 V) and brings it back at 61440, after voice 1's chain has slewed
  // down to 0 V (24000 frames).
  RouteBank two = voices();
  two.mod.env[0].trigger = EnvTrigger::Input;
  two.mod.env[0].sustainPct = 100.f;
  two.routes[0] = route(1, RouteDest::VoiceAux, 0, RouteSource::Env1, 0.5f);
  two.routes[0].slewMs = 1000.f;
  two.count = 1;
  REQUIRE(normaliseBank(two) == 0);
  RouteBank one = two;
  one.voices = 1;
  one.voice[1].gate = -1;   // as buildBank leaves a dropped voice: unbound (its Aux port included)
  one.voice[1].aux = -1;
  t.in[0] = [](int64_t s) { return s < 30720 ? 3.0 : 0.0; };
  t.onCycle = [&](int64_t s) {
    if (s == 0) t.r->setRoutes(kId, &two);
    if (s == 100 * kFrames) t.r->setRoutes(kId, &one);
    if (s == 240 * kFrames) t.r->setRoutes(kId, &two);
  };
  t.cycles(250);
  CHECK(t.at(5, 25599) == doctest::Approx(0.5));   // both voices at 5 V
  CHECK(t.at(6, 25599) == doctest::Approx(0.5));
  CHECK(t.at(6, 25600) == 0.f);                    // voice 2 dropped: nothing reaches its Aux
  CHECK(t.at(5, 61439) == 0.f);                    // voice 1 slewed down to 0 V
  float worst = 0.f;
  for (int64_t f = 61440; f < 250 * kFrames; ++f) worst = std::max(worst, std::fabs(t.at(6, f)));
  CHECK(worst == 0.f);   // voice 2 back on its chain's 0 V, not on the 5 V it had when the bank dropped it
}

TEST_CASE("generators: two voices on one Aux port: the first voice's chain alone writes it, at 0 V or not") {
  Timeline t;
  // Both voices' Aux on out 5 (the claims never allow it; a bank can name it): one all-voices route from the Gate
  // envelope. Voice 2's gate is high from 100, voice 1's from 2048.
  RouteBank b = voices();
  b.voice[1].aux = 4;
  b.routes[0] = route(1, RouteDest::VoiceAux, 0, RouteSource::Env1);
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.onCycle = [&](int64_t s) {
    if (s == 0) {
      t.r->queueCommand(gate(kEs5Gate1, true, 100));   // voice 2
      t.r->queueCommand(gate(out(3), true, 2048));     // voice 1
    }
  };
  t.cycles(16);
  float worst = 0.f;
  for (int64_t f = 0; f < 2048; ++f) worst = std::max(worst, std::fabs(t.at(5, f)));
  CHECK(worst == 0.f);                                  // voice 1 at 0 V: voice 2's 5 V never reaches voice 1's port
  CHECK(t.at(5, 2048) == doctest::Approx(1.0 / 48));    // voice 1's attack alone
  CHECK(t.at(5, 4095) == doctest::Approx(0.5));         // both sustaining at 5 V: 5 V, not 10
}

TEST_CASE("generators: modValues reads the last rendered frame; a Gate envelope reads its highest voice") {
  Timeline t;
  CHECK_FALSE(t.r->modValues(kId).live);   // no bank: nothing to show
  RouteBank b = voices();
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateHz = 93.75f;
  b.mod.env[1].attackMs = 10.f;   // Env 2: a Loop
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.onCycle = [&](int64_t s) { if (s == 0) t.r->queueCommand(gate(kEs5Gate1, true, 100)); };   // voice 2 only
  t.cycles(1);
  const Renderer::ModValues v = t.r->modValues(kId);
  CHECK(v.live);
  CHECK(v.lfo[0] == doctest::Approx(5.0 * (2.0 * 255.0 / 512 - 1.0)));   // frame 255's saw
  CHECK(v.lfo[1] == doctest::Approx(5.0 * std::sin(2.0 * 3.14159265358979 * 255.0 / 48000)));   // LFO 2: 1 Hz sine
  CHECK(v.env[0] == doctest::Approx(5.0));   // voice 2's copy, sustaining; voice 1's is at 0 V
  CHECK(v.env[1] == doctest::Approx(10.0 * 256.0 / 480));
  CHECK_FALSE(t.r->modValues(kId + 1).live);
  t.r->setRoutes(kId, nullptr);
  CHECK_FALSE(t.r->modValues(kId).live);
}

TEST_CASE("generators: modValues carries each LFO's output phase and each envelope's stage and position (M6)") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Lfo1);
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateHz = 93.75f;   // a 512-frame cycle
  b.mod.lfo[0].phaseDeg = 90.f;
  b.mod.env[0].attackMs = 1.f;    // Env 1: a Loop of 48 + 48 frames
  b.mod.env[0].decayMs = 1.f;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.cycles(4);   // frames 0..1023
  const Renderer::ModValues v = t.r->modValues(kId);
  CHECK(v.lfoPhase[0] == doctest::Approx(1023.0 / 512 + 0.25 - 2.0));
  CHECK(v.lfoPhase[1] == doctest::Approx(1023.0 / 48000));   // LFO 2: 1 Hz from phase 0
  CHECK(v.lfoRate[0] == doctest::Approx(93.75));               // cycles per second (Codex plan round 1 #6)
  CHECK(v.lfoRate[1] == doctest::Approx(1.0));
  // Env 1 as a pure run of the same settings: the stage and the linear position at frame 1023.
  EnvState e;
  ModClock c;
  c.sampleRate = kRate;
  for (int f = 0; f < 1024; ++f) stepEnv(e, b.mod.env[0], c, EnvInputs{});
  CHECK(v.envStage[0] == e.stage);
  CHECK(v.envPhase[0] == doctest::Approx(e.u));
  CHECK(v.env[0] == doctest::Approx(10.0 * e.u));
}

TEST_CASE("renderer: outputVolts gives each ES-8 output's last frame in volts, its trim undone (M6: output readouts)") {
  Timeline t;
  HardwareMap m;
  for (int i = 0; i < 7; ++i) m.es8OutChannel[size_t(i)] = i;
  m.es8OutChannel[7] = -1;                // out 8 not mapped
  m.es8OutScale[1] = 1.02f;               // out 2 trimmed
  m.es8OutOffset[1] = 0.003f;
  m.es5Enabled = true;                    // out 7 carries the ES-5 word
  t.r->setHardwareMap(m);
  RouteBank b = mixer(RouteSource::Lfo1);   // a Mixer on out 1: LFO 1 at amount 0 plus 3 V offset
  b.routes[0].amount = 0.f;
  b.routes[0].offset = 3.f;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.onCycle = [&](int64_t s) {
    if (s != 0) return;
    Command cv;
    cv.type = CommandType::SetCv;
    cv.instanceId = kId + 1;
    cv.port = out(2);
    cv.value = 0.25f;   // +2.5 V
    t.r->queueCommand(cv);
  };
  t.cycles(4);
  const std::array<float, kMaxPorts> v = t.r->outputVolts();
  CHECK(v[0] == doctest::Approx(3.0).epsilon(1e-5));
  CHECK(v[1] == doctest::Approx(2.5).epsilon(1e-5));   // the trim undone: the volts the output is meant to carry
  CHECK(v[2] == 0.f);
  CHECK(std::isnan(v[6]));                            // the ES-5 word: no volts
  CHECK(std::isnan(v[7]));                            // not mapped
  // Codex gate 2 #3: a silenced render writes zeros, and the volts say so (the trim undone, as for any sample); the ES-5
  // word's output and an unmapped one still read none. A reset forgets them: nothing rendered since.
  t.r->setSilenced(true);
  t.cycles(1);
  const std::array<float, kMaxPorts> s = t.r->outputVolts();
  CHECK(s[0] == 0.f);
  CHECK(s[1] == doctest::Approx(-0.003 / 1.02 * 10.0).epsilon(1e-5));   // sample 0 on a trimmed output
  CHECK(std::isnan(s[6]));
  CHECK(std::isnan(s[7]));
  t.r->setSilenced(false);
  t.r->reset();
  for (float x : t.r->outputVolts()) CHECK(std::isnan(x));
}

TEST_CASE("renderer: a level port's own volts at full scale (Decision 56): gained after the trim, clamped and clipped there") {
  // Out 3 is a 5 V generic output (gain 2), out 4 an 8.5 V one with a trim; outs 1 and 2 are 10 V (gain exactly 1).
  HardwareMap m;
  for (int i = 0; i < 8; ++i) m.es8OutChannel[size_t(i)] = i;
  m.es5Enabled = false;
  DeviceOutputTable d = v01OutputTable(m);
  d.port[2].gain = float(10.0 / 5.0);
  d.port[3].gain = float(10.0 / 8.5);
  d.port[3].scale = 1.02f;
  d.port[3].offset = 0.003f;
  const auto run = [](Timeline& t) {
    RouteBank b = mixer(RouteSource::Lfo1);   // a Mixer on out 1: LFO 1 at amount 0 plus 3 V
    b.routes[0].amount = 0.f;
    b.routes[0].offset = 3.f;
    REQUIRE(normaliseBank(b) == 0);
    t.r->setRoutes(kId, &b);
    t.onCycle = [&t](int64_t s) {
      if (s != 0) return;
      for (int n : {2, 3, 4}) {
        Command cv;
        cv.type = CommandType::SetCv;
        cv.instanceId = kId + 1;
        cv.port = out(n);
        cv.value = n == 3 ? 0.6f : 0.25f;   // 6 V on out 3, 2.5 V on outs 2 and 4
        t.r->queueCommand(cv);
      }
    };
    t.cycles(4);
  };
  Timeline ref;   // the migrated table: every port 10 V
  run(ref);
  Timeline t;
  t.r->setOutputTable(d);
  run(t);
  CHECK(t.rec[0] == ref.rec[0]);   // a 10 V port, routed or not, is bit for bit what it was
  CHECK(t.rec[1] == ref.rec[1]);
  CHECK(t.last(3) == 1.f);         // 6 V on a 5 V output: clamped at its full scale
  CHECK(t.r->outputClips().test(2));
  CHECK_FALSE(t.r->outputClips().test(1));
  CHECK(t.last(4) == doctest::Approx((0.25 * 1.02 + 0.003) * 10.0 / 8.5).epsilon(1e-6));   // the trim, then the gain
  const std::array<float, kMaxPorts> v = t.r->outputVolts();
  CHECK(v[1] == doctest::Approx(2.5).epsilon(1e-5));
  CHECK(v[2] == doctest::Approx(5.0).epsilon(1e-5));   // what the jack carries: the port's full scale
  CHECK(v[3] == doctest::Approx(2.5).epsilon(1e-5));   // the gain and the trim undone
  CHECK(v[0] == doctest::Approx(3.0).epsilon(1e-5));
}

TEST_CASE("generators: the Trigger command holds a Gate envelope's every voice copy high; a Silence or a recall drops it (M6)") {
  Timeline t;
  RouteBank b = voices();
  b.routes[0] = route(1, RouteDest::VoiceAux, 0, RouteSource::Env1);   // all voices onto their Aux (outs 5 and 6)
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  RouteBank recall = b;
  recall.resetState = true;
  t.r->setRoutes(kId, &b);
  const auto trigger = [&](uint8_t held) {
    Command c;
    c.type = CommandType::ModTrigger;
    c.instanceId = kId;
    c.flags = held;   // bit n: envelope n + 1's button held
    return c;
  };
  t.onCycle = [&](int64_t s) {   // the route's own fade-in (10 ms) is over by cycle 4
    if (s == 4 * kFrames) t.r->applyNow(trigger(0b01));
    if (s == 8 * kFrames) t.r->applyNow(trigger(0b00));
    if (s == 10 * kFrames) t.r->applyNow(trigger(0b01));
    if (s == 12 * kFrames) t.r->silenceInstance(kId);    // a suspension: the button's hold goes with the gates
    if (s == 14 * kFrames) t.r->applyNow(trigger(0b01));
    if (s == 16 * kFrames) t.r->setRoutes(kId, &recall);   // a state load: the editor's button state is stale
  };
  t.cycles(19);
  CHECK(t.at(5, 4 * kFrames - 1) == 0.f);
  CHECK(t.at(5, 4 * kFrames + 47) == doctest::Approx(1.0));   // voice 1's copy: 10 V at the attack's end
  CHECK(t.at(6, 4 * kFrames + 47) == doctest::Approx(1.0));   // voice 2's copy too
  CHECK(t.at(5, 8 * kFrames - 1) == doctest::Approx(0.5));    // sustaining
  CHECK(t.at(5, 8 * kFrames + 47) == 0.f);                    // released over 1 ms
  CHECK(t.at(5, 12 * kFrames - 1) == doctest::Approx(0.5));
  CHECK(t.at(5, 12 * kFrames + 47) == 0.f);                   // the Silence released it
  CHECK(t.at(5, 16 * kFrames - 1) == doctest::Approx(0.5));
  CHECK(t.at(5, 19 * kFrames - 1) == 0.f);                    // the recall let go (held, it would be back at 0.5)
  CHECK_FALSE(t.r->queueCommand(trigger(0b01)));             // a control command: never queued
  CHECK(t.r->stats().dropped == 1u);
}

TEST_CASE("generators: modValues shows 0 V for a Gate envelope once the bank has no voices, as routes read it") {
  Timeline t;
  RouteBank b = voices();
  b.mod.env[0].releaseMs = 1000.f;
  b.mod.env[0].sustainPct = 100.f;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.onCycle = [&](int64_t s) { if (s == 0) t.r->queueCommand(gate(out(3), true, 100)); };
  t.cycles(4);
  CHECK(t.r->modValues(kId).env[0] == doctest::Approx(10.0));   // sustain 100 %
  RouteBank m = mixer(RouteSource::Env1);   // the role switched: Env 1 is still a Gate envelope, no voices
  m.mod.env[0] = b.mod.env[0];
  REQUIRE(normaliseBank(m) == 0);
  t.r->setRoutes(kId, &m);
  t.onCycle = nullptr;
  t.cycles(4);   // the retained voice copy is still releasing
  CHECK(t.r->modValues(kId).env[0] == 0.f);
}

TEST_CASE("generators: the io core's stop (kTransportHold) keeps the last tempo; a host's stop brings its own") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Lfo1);
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateMode = LfoRateMode::Sync;   // a quarter
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  // 60 BPM from beat 0 until 4096; then the io core's stop for a suspended slot every cycle (no host numbers: ppq 0,
  // 120 BPM, the flag) until 8192; then a host's stop at 90 BPM.
  t.onCycle = [&](int64_t s) {
    if (s < 16 * kFrames) {
      t.r->queueCommand(transport(beatAt(s, 0, 60.0), 60.0, true, s));
    } else if (s < 32 * kFrames) {
      Command hold = transport(0.0, 120.0, false, s);
      hold.flags = kTransportHold;
      t.r->applyNow(hold);
    } else {
      t.r->queueCommand(transport(7.0, 90.0, false, s));
    }
  };
  t.cycles(40);
  // The saw moves 10 V per cycle (1.0 at the output): a quarter is 48000 frames at 60 BPM, 32000 at 90.
  CHECK(double(t.at(1, 4000) - t.at(1, 500)) == doctest::Approx(3500.0 / 48000).epsilon(1e-4));    // running
  CHECK(double(t.at(1, 8000) - t.at(1, 4200)) == doctest::Approx(3800.0 / 48000).epsilon(1e-4));   // held: 60 BPM, not 120
  CHECK(double(t.at(1, 10000) - t.at(1, 8300)) == doctest::Approx(1700.0 / 32000).epsilon(1e-4));  // the host's stop: 90
}

TEST_CASE("generators: resetOnTransport ticked while Live is stopped resets at the very first start (M6 Phase 0, L6)") {
  // L6 step 1 recorded one Play out of five without a reset. The snapshots log of that run shows the engine's LFO phase
  // restarting at every Play with Start ticked (the one in doubt fell 24 ms after a natural wrap), and the scope's start
  // marker (CH1's first rising beat edge) came about a second after Live's start on that Play. This pins the engine side:
  // the setting arrives in a bank swap while Live is stopped (the editor's tick), and the first start after it resets.
  for (const int startCycle : {11, 40}) {   // the start one cycle after the tick, or long after it
    CAPTURE(startCycle);
    Timeline t;
    RouteBank b = mixer(RouteSource::Lfo1);
    b.mod.lfo[0].shape = LfoShape::SawUp;
    b.mod.lfo[0].rateHz = 93.75f;   // free: a 512-frame cycle
    REQUIRE(normaliseBank(b) == 0);
    RouteBank ticked = b;
    ticked.mod.lfo[0].resetOnTransport = true;
    t.r->setRoutes(kId, &b);
    const int64_t start = int64_t(startCycle) * kFrames + 100;   // Live starts 100 frames into a cycle
    t.onCycle = [&](int64_t s) {
      if (s == 10 * kFrames) t.r->setRoutes(kId, &ticked);       // the tick: a bank swap while stopped
      if (s <= start) t.r->queueCommand(transport(0.0, 120.0, false, s));   // Live's stopped Transport every block
      if (s + kFrames > start) t.r->queueCommand(transport(beatAt(std::max(s, start), start, 120.0), 120.0, true, std::max(s, start)));
    };
    t.cycles(startCycle + 4);
    CHECK(t.at(1, start - 1) != doctest::Approx(-0.5));
    CHECK(t.at(1, start) == doctest::Approx(-0.5));                    // phase 0 at the start's sample
    CHECK(t.at(1, start + 256) == doctest::Approx(0.0));               // half a cycle later
  }
}

TEST_CASE("generators: the end of a suspension is not a transport start; a host's stop and start is") {
  for (const bool host : {false, true}) {
    CAPTURE(host);
    Timeline t;
    RouteBank b = mixer(RouteSource::Lfo1);
    b.mod.lfo[0].shape = LfoShape::SawUp;
    b.mod.lfo[0].rateHz = 93.75f;   // free: a 512-frame cycle
    b.mod.lfo[0].resetOnTransport = true;
    REQUIRE(normaliseBank(b) == 0);
    t.r->setRoutes(kId, &b);
    // Live plays at 120 BPM from frame 0. Cycles 16-24: the io core's stop for a suspended slot every cycle (Live plays
    // on underneath) or, the variant, Live's own stop; from cycle 25 (frame 6400) Live's running Transport again.
    t.onCycle = [&](int64_t s) {
      if (s < 16 * kFrames || s >= 25 * kFrames) {
        t.r->queueCommand(transport(beatAt(s, 0, 120.0), 120.0, true, s));
      } else if (host) {
        t.r->queueCommand(transport(beatAt(16 * kFrames, 0, 120.0), 120.0, false, s));
      } else {
        Command hold = transport(0.0, 120.0, false, s);
        hold.flags = kTransportHold;
        t.r->applyNow(hold);
      }
    };
    t.cycles(28);
    // The saw at the output is p - 0.5; 6400 frames is 12.5 cycles.
    CHECK(t.at(1, 6399) == doctest::Approx(-1.0 / 512));
    CHECK(t.at(1, 6400) == doctest::Approx(host ? -0.5 : 0.0));   // a start resets the phase; the hold's end does not
    CHECK(t.at(1, 6401) == doctest::Approx(host ? -0.5 + 1.0 / 512 : 1.0 / 512));
  }
}

TEST_CASE("generators: a running Transport still pending at a suspension keeps the hold; a host's stop during it ends it") {
  for (const bool hostStop : {false, true}) {
    CAPTURE(hostStop);
    Timeline t;
    RouteBank b = mixer(RouteSource::Lfo1);
    b.mod.lfo[0].shape = LfoShape::SawUp;
    b.mod.lfo[0].rateHz = 93.75f;   // free: a 512-frame cycle
    b.mod.lfo[0].resetOnTransport = true;
    REQUIRE(normaliseBank(b) == 0);
    t.r->setRoutes(kId, &b);
    // Live plays at 120 BPM, every Transport due 128 frames into its cycle (a positive trim). Cycles 16-24 the slot is
    // suspended, each cycle as the io core does it: the drained Transport queued, holdTransports(), its own stop now.
    // Cycle 16's running Transport is still pending when the suspension stops it; the variant drains Live's own stop at
    // cycle 20. From cycle 25 Live's running Transport again (the first lands at 6528).
    t.onCycle = [&](int64_t s) {
      const int64_t due = s + 128;
      const bool suspended = s >= 16 * kFrames && s < 25 * kFrames;
      if (!suspended || s == 16 * kFrames) t.r->queueCommand(transport(beatAt(due, 0, 120.0), 120.0, true, due));
      if (hostStop && s == 20 * kFrames) t.r->queueCommand(transport(beatAt(due, 0, 120.0), 120.0, false, due));
      if (!suspended) return;
      t.r->holdTransports(kId);
      Command hold = transport(0.0, 120.0, false, s);
      hold.flags = kTransportHold;
      t.r->applyNow(hold);
    };
    t.cycles(28);
    // The saw at the output is p - 0.5, from the start at 128; 6400 frames on is 12.5 cycles.
    CHECK(t.at(1, 6527) == doctest::Approx(-1.0 / 512));
    CHECK(t.at(1, 6528) == doctest::Approx(hostStop ? -0.5 : 0.0));   // Live's stop and start resets; the hold's end does not
  }
}

// ---- Phase B fixes (batch B) ----
namespace {
// A free saw LFO 1 (a 512-frame cycle, the output is the phase - 0.5) that restarts on a transport start, onto out 1.
RouteBank resettingSaw() {
  RouteBank b = mixer(RouteSource::Lfo1);
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateHz = 93.75f;
  b.mod.lfo[0].resetOnTransport = true;
  return b;
}
Command holdStop(int64_t due) {   // the io core's stop for a suspended slot: no host numbers, kTransportHold
  Command c = transport(0.0, 120.0, false, due);
  c.flags = kTransportHold;
  return c;
}
Command lease(uint32_t id, uint16_t mask, uint32_t revision) {
  Command c;
  c.type = CommandType::SetLease;
  c.instanceId = id;
  c.ports = maskPorts(mask);
  c.revision = revision;
  return c;
}
Command cv(uint32_t id, int port, float value, uint32_t revision) {
  Command c;
  c.type = CommandType::SetCv;
  c.instanceId = id;
  c.port = out(port);
  c.value = value;
  c.revision = revision;
  return c;
}
double saw(int64_t frames) { return double(frames % 512) / 512.0 - 0.5; }   // resettingSaw()'s output `frames` after a reset
}  // namespace

TEST_CASE("generators: a liveness expiry keeps Live's running state: expiry, holds, then the lift is not a start") {
  // docs/plans/2026-11-03-m4-fixes.md, "Notes for M5" 1-2: the process watchdog suspends a slot Live stopped calling only
  // after the liveness window has expired, so the expiry must not clear Live's running state.
  for (const bool hostStop : {false, true}) {
    CAPTURE(hostStop);
    Timeline t;
    RouteBank b = resettingSaw();
    REQUIRE(normaliseBank(b) == 0);
    t.r->setRoutes(kId, &b);
    t.r->setLivenessFrames(12000);
    // Live plays at 120 BPM from frame 0. Live stops calling the device at 4096 (no more Transports): the window expires
    // at 16097. The watchdog suspends the slot at 17920 (the io core's stop every cycle) and Live calls the device again
    // at 23296, still playing. The variant: Live's own stop reaches the ring at 20480, before the lift.
    t.onCycle = [&](int64_t s) {
      if (s < 4096 || s >= 23296) t.r->queueCommand(transport(beatAt(s, 0, 120.0), 120.0, true, s));
      if (hostStop && s == 20480) t.r->queueCommand(transport(beatAt(s, 0, 120.0), 120.0, false, s));
      if (s >= 17920 && s < 23296) t.r->applyNow(holdStop(s));
    };
    t.cycles(100);
    CHECK(t.at(1, 23295) == doctest::Approx(saw(23295)));
    CHECK(t.at(1, 23296) == doctest::Approx(hostStop ? -0.5 : saw(23296)));   // a start resets the phase; the lift does not
    CHECK(t.at(1, 23552) == doctest::Approx(hostStop ? saw(256) : saw(23552)));   // ... once: the next Transport is no start
  }
}

TEST_CASE("generators: a stop and a start in one frame: Live's stop then a start is a start; a hold's stop then a running one is not") {
  for (const bool host : {true, false}) {
    CAPTURE(host);
    Timeline t;
    RouteBank b = resettingSaw();
    REQUIRE(normaliseBank(b) == 0);
    t.r->setRoutes(kId, &b);
    // Live plays at 120 BPM from frame 0, a Transport per cycle. Cycle 25 (6400) gets two late Transports (an io stall), so
    // both apply at its first frame: a stop (Live's own, or one holdTransports() marked) and then a running one.
    t.onCycle = [&](int64_t s) {
      if (s != 25 * kFrames) {
        t.r->queueCommand(transport(beatAt(s, 0, 120.0), 120.0, true, s));
        return;
      }
      t.r->queueCommand(host ? transport(beatAt(s - 100, 0, 120.0), 120.0, false, s - 100) : holdStop(s - 100));
      t.r->queueCommand(transport(beatAt(s - 50, 0, 120.0), 120.0, true, s - 50));
    };
    t.cycles(28);
    CHECK(t.at(1, 6399) == doctest::Approx(saw(6399)));
    CHECK(t.at(1, 6400) == doctest::Approx(host ? -0.5 : saw(6400)));
    CHECK(t.at(1, 6401) == doctest::Approx(host ? saw(1) : saw(6401)));
  }
}

TEST_CASE("generators: a recall (resetState) keeps the transport anchor: a synced LFO stays on the beat, the recall is no start") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Lfo1);
  b.routes[1] = route(2, RouteDest::Mixer, 2, RouteSource::Lfo2);
  mixWith(b, 0b11);
  b.count = 2;
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateMode = LfoRateMode::Sync;   // a quarter: 24000 frames at 120 BPM
  b.mod.lfo[1] = resettingSaw().mod.lfo[0];
  REQUIRE(normaliseBank(b) == 0);
  RouteBank recall = b;
  recall.resetState = true;
  t.r->setLivenessFrames(1'000'000);   // the gap without Transports below never times out
  // Live plays at 120 BPM from frame 0; Transports in cycles 0-9, none in 10-21, again from cycle 22 (5632). The recall
  // lands at 2816 (cycle 11), with no Transport near it.
  t.onCycle = [&](int64_t s) {
    if (s == 0) t.r->setRoutes(kId, &b);
    if (s == 11 * kFrames) t.r->setRoutes(kId, &recall);
    if (s < 10 * kFrames || s >= 22 * kFrames) t.r->queueCommand(transport(beatAt(s, 0, 120.0), 120.0, true, s));
  };
  t.cycles(26);
  CHECK(t.at(1, 4000) == doctest::Approx(4000.0 / 24000 - 0.5));   // the synced LFO on the song's beat, from the kept anchor
  CHECK(t.at(2, 3456) == doctest::Approx(saw(3456 - 2816)));       // the free LFO restarted at the recall
  CHECK(t.at(2, 5632) == doctest::Approx(saw(5632 - 2816)));       // the next Transport is not a start
}

TEST_CASE("generators: a Transport before the instance's first bank is not kept; the next one is a start") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Lfo1);
  b.routes[1] = route(2, RouteDest::Mixer, 2, RouteSource::Lfo2);
  mixWith(b, 0b11);
  b.count = 2;
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateMode = LfoRateMode::Sync;
  b.mod.lfo[1] = resettingSaw().mod.lfo[0];
  REQUIRE(normaliseBank(b) == 0);
  t.r->setLivenessFrames(1'000'000);
  t.r->queueCommand(transport(0.0, 120.0, true, 0));   // Live plays from frame 0; no bank yet
  t.cycles(1);
  t.r->setRoutes(kId, &b);   // at 256
  t.onCycle = [&](int64_t s) { if (s >= 10 * kFrames) t.r->queueCommand(transport(beatAt(s, 0, 120.0), 120.0, true, s)); };
  t.cycles(13);
  // Stopped until 2560: the synced saw runs from phase 0 at the default 120 BPM from the bank, not on the song's beat.
  CHECK(t.at(1, 2000) == doctest::Approx((2000.0 - 256) / 24000 - 0.5));
  CHECK(t.at(2, 2559) == doctest::Approx(saw(2559 - 256)));
  CHECK(t.at(2, 2560) == doctest::Approx(-0.5));   // the first Transport kept is a start
  CHECK(t.at(1, 3000) == doctest::Approx(3000.0 / 24000 - 0.5));   // and on the song's beat from there
}

TEST_CASE("generators: a route entry's late Transports are not lateAnchors; a clock entry's are") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Lfo1);
  b.mod.lfo[0].rateMode = LfoRateMode::Sync;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.onCycle = [&](int64_t s) { if (s > 0) t.r->queueCommand(transport(beatAt(s - 100, 0, 120.0), 120.0, true, s - 100)); };
  t.cycles(4);   // three late Transports for the route-only instance
  CHECK(t.r->stats().lateAnchors == 0);
  CHECK(t.r->stats().late == 0);
  Command cp;   // instance 9: a clock entry on ES-8 out 8
  cp.type = CommandType::ClockPorts;
  cp.instanceId = 9;
  cp.flags = 1;
  cp.port = out(8);
  cp.pulseWidthMs = 5.0;
  t.r->applyNow(cp);
  REQUIRE(t.r->clockCount() == 1);
  Command late = transport(0.0, 120.0, true, t.sample - 100);
  late.instanceId = 9;
  t.r->queueCommand(late);
  t.onCycle = nullptr;
  t.cycles(1);
  CHECK(t.r->stats().lateAnchors == 1);   // the counter works: only the clock's late anchor counts
}

TEST_CASE("generators: an input's trim hold does not fade a generator route; generators step while the instance is held") {
  Timeline t;
  RouteBank b = resettingSaw();
  b.mod.lfo[0].resetOnTransport = false;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.held = 0b1111;   // a trim run on every input: not a generator's input
  // The instance held (suspended) in cycles 4-12 (1024-3327): 2304 frames, four and a half LFO cycles.
  t.onCycle = [&](int64_t s) { t.r->holdRoutes(kId, s >= 4 * kFrames && s < 13 * kFrames); };
  t.cycles(20);
  CHECK(t.at(1, 600) == doctest::Approx(saw(600)));    // faded in, whatever the inputs' holds
  CHECK(t.at(1, 1024 + kFade + 10) == 0.f);            // held: faded out
  CHECK(t.at(1, 3328 + kFade + 100) == doctest::Approx(saw(3328 + kFade + 100)));   // lifted: back on the running phase
}

TEST_CASE("generators: a stale Aux binding fades to 0 V and holds there, yields to the newer grant's level, fences the old") {
  Timeline t;
  const uint16_t mask = uint16_t((1u << 2) | (1u << 4) | (1u << 5) | (1u << 8));   // the voices' gates and Aux ports
  t.r->applyNow(lease(kId, mask, 2));
  RouteBank b = voices();
  b.revision = 2;
  b.routes[0] = route(1, RouteDest::VoiceAux, 1, RouteSource::Lfo1, 0.f);
  b.routes[0].offset = 3.f;   // a constant 3 V
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.cycles(4);
  CHECK(t.last(5) == doctest::Approx(0.3));
  t.r->applyNow(lease(kId, mask, 3));   // a re-grant that keeps out 5: the bank (revision 2) is stale
  t.cycles(4);
  CHECK(t.last(5) == 0.f);              // faded out and held at 0 V
  t.r->applyNow(cv(kId, 5, 0.2f, 3));   // a level of the newer grant: the Aux yields, the level is written
  t.cycles(1);
  CHECK(t.last(5) == doctest::Approx(0.2));
  t.r->applyNow(cv(kId, 5, 0.1f, 2));   // one of the old grant: fenced
  t.cycles(1);
  CHECK(t.last(5) == doctest::Approx(0.2));
}

TEST_CASE("generators: a calibrating voice holds its pitch output only, not its Aux") {
  Timeline t;
  RouteBank b = voices();
  b.voice[0].out = 0;
  b.voice[0].calibrating = true;
  b.routes[0] = route(1, RouteDest::VoiceAux, 1, RouteSource::Lfo1, 0.f);
  b.routes[0].offset = 3.f;
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.cycles(4);
  CHECK(t.last(5) == doctest::Approx(0.3));
}

TEST_CASE("generators: a Silence and a lease shrink that drops the gate port lower the gate: the Gate envelope releases") {
  for (const bool silence : {true, false}) {
    CAPTURE(silence);
    Timeline t;
    const uint16_t mask = uint16_t((1u << 2) | (1u << 4) | (1u << 5) | (1u << 8));
    t.r->applyNow(lease(kId, mask, 2));
    RouteBank b = voices();
    b.revision = 2;
    b.routes[0] = route(1, RouteDest::VoiceAux, 1, RouteSource::Env1);
    b.count = 1;
    REQUIRE(normaliseBank(b) == 0);
    RouteBank shrunk = b;
    shrunk.revision = 3;
    t.onCycle = [&](int64_t s) {
      if (s == 0) {
        Command g = gate(out(3), true, 100);
        g.revision = 2;
        t.r->queueCommand(g);
      }
      if (s != 8 * kFrames) return;
      if (silence) {
        t.r->silenceInstance(kId);
      } else {
        t.r->applyNow(lease(kId, uint16_t(mask & ~(1u << 2)), 3));   // the gate port (out 3) leaves the lease
        t.r->setRoutes(kId, &shrunk);
      }
    };
    t.r->setRoutes(kId, &b);
    t.cycles(12);
    CHECK(t.at(5, 2047) == doctest::Approx(0.5));   // sustaining
    CHECK(t.at(5, 2048 + 48) == 0.f);               // released over 1 ms
  }
}

TEST_CASE("generators: an all-voices route onto the Aux reaches only the bank's voices") {
  Timeline t;
  RouteBank b = voices();
  b.voices = 1;   // voice 2's Aux (out 6) still named
  b.routes[0] = route(1, RouteDest::VoiceAux, 0, RouteSource::Lfo1, 0.f);
  b.routes[0].offset = 3.f;
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(kId, &b);
  t.cycles(4);
  CHECK(t.last(5) == doctest::Approx(0.3));
  CHECK(t.last(6) == 0.f);
}
