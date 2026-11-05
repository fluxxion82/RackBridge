// M5 generators through the Renderer: golden timelines with synthetic transport, inputs and gates (design §6, §7, §10).
#include "doctest/doctest.h"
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

PortId out(int n) { return PortId{PortKind::Es8Out, uint8_t(n)}; }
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
  b.mixerOutputs = 0b1;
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
};
// The producer's Transport for a cycle starting at `start`: Live's song position there, at a fixed tempo from beat 0 at
// frame `from` (running) or held at `ppq` (stopped).
double beatAt(int64_t s, int64_t from, double tempo) { return double(s - from) * tempo / (60.0 * kRate); }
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
  CHECK(t.r->clockCount() == 0);
  CHECK(t.r->stats().lateAnchors == 0);   // a route entry's anchors are not a clock's
}

TEST_CASE("generators: Grid fires on the song's quarters; a transport that goes quiet stops it, a synced LFO runs on") {
  Timeline t;
  RouteBank b = mixer(RouteSource::Env1);
  b.routes[1] = route(2, RouteDest::Mixer, 2, RouteSource::Lfo1);
  b.mixerOutputs = 0b11;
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
  CHECK(t.at(1, 1024 + 47) == doctest::Approx(1.0));    // 10 V at the attack's end
  CHECK(t.at(1, 2047) == doctest::Approx(0.5));         // the sustain level
  CHECK(t.at(1, 3071) == doctest::Approx(0.5));         // 1.85 V: still above 2.0 - 0.2
  CHECK(t.at(1, 3072 + 47) == 0.f);                     // 1.7 V: released over 1 ms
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
  CHECK(t.r->outputClips() == 0);
}
