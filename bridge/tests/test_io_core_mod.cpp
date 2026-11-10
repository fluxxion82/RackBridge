// M5: the io core hands every instance's Transports to its route generators, not only a clock's (design §6).
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "io_cycle_fixture.h"
using namespace iocorefix;

namespace {
// A Mixer bank on ES-8 out 1: Env 1, a Grid envelope on the quarters (1 ms attack, 1 ms decay), onto it at amount 1.
RouteBank gridMixer() {
  RouteBank b;
  b.generation = kGen;
  mixWith(b, 0b1);
  Route x;
  x.id = 1;
  x.source = uint8_t(RouteSource::Env1);
  x.dest = RouteDest::Mixer;
  x.index = 1;
  b.routes[0] = x;
  b.count = 1;
  b.mod.env[0].trigger = EnvTrigger::Grid;
  b.mod.env[0].attackMs = 1.f;
  b.mod.env[0].decayMs = 1.f;
  return b;
}
}  // namespace

TEST_CASE("io core (M5): an instance without a clock entry keeps its transport for its generators") {
  Rig r;
  const uint32_t a = r.io->allocate();
  REQUIRE(r.io->publishRoutes(a, gridMixer()) == RoutePublish::Pushed);
  r.run();   // the bank lands at this cycle's drain
  // The producer's Transport every cycle, due at the cycle's first sample: 120 BPM from beat 0 at `from`. A quarter is
  // 24000 frames: the second grid point lands in cycle 46 (23552 frames on) at frame 448.
  const int64_t from = r.sample;
  float second = 0.f;
  int firedCycle = -1, firedFrame = -1;
  for (int i = 0; i < 60; ++i) {
    Command t = transport(a, true, r.sample);
    t.ppq = double(r.sample - from) * 120.0 / (60.0 * kRate);
    REQUIRE(r.io->renderRing(a).push(t));
    r.run();
    if (i < 2) continue;   // the first point (beat 0) fires inside the 10 ms fade-in
    for (int f = 0; f < kFrames; ++f)
      if (firedCycle < 0 && r.at(0, f) > 0.f) { firedCycle = i; firedFrame = f; }
    if (i == 46) second = r.at(0, 448 + 47);
  }
  CHECK(firedCycle == 46);
  CHECK(firedFrame == 448);
  CHECK(second == doctest::Approx(1.0));   // 10 V at the attack's end
  CHECK(r.io->clockCount() == 0);
  CHECK(r.io->counters().lateAnchors == 0);
}

TEST_CASE("io core (M5): the generators' volts after each cycle, for the editor; none without a bank or after a start") {
  Rig r;
  const uint32_t a = r.io->allocate();
  std::array<float, kLfos + kEnvelopes> v{};
  r.run();
  CHECK_FALSE(r.io->modulatorVolts(a, v));   // no bank yet
  RouteBank b = gridMixer();
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateHz = 93.75f;               // a 512-frame cycle: the cycle's last frame is the saw's top
  REQUIRE(r.io->publishRoutes(a, b) == RoutePublish::Pushed);
  r.run();
  REQUIRE(r.io->modulatorVolts(a, v));
  CHECK(v[0] == doctest::Approx(5.0 - 10.0 / 512));
  CHECK(v[2] == 0.f);                         // Env 1: Grid, no transport: idle
  CHECK_FALSE(r.io->modulatorVolts(0, v));
  CHECK_FALSE(r.io->modulatorVolts(a + IoCore::kMaxInstances, v));   // a stale id on the same slot
  r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});   // a start forgets every bank
  CHECK_FALSE(r.io->modulatorVolts(a, v));
}

TEST_CASE("io core (M6): the editor's frame: phases and stages with the volts; the outputs' volts with the meters") {
  Rig r;
  InputsSnapshot in;
  REQUIRE(r.io->readInputs(in));
  for (float v : in.outputVolts) CHECK(std::isnan(v));   // nothing rendered since the start: no volts
  const uint32_t a = r.io->allocate();
  RouteBank b = gridMixer();
  b.routes[0].source = uint8_t(RouteSource::Lfo1);
  b.routes[0].amount = 0.f;
  b.routes[0].offset = 3.f;                   // out 1: 3 V
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateHz = 93.75f;               // a 512-frame cycle
  b.mod.env[1].attackMs = 1.f;                // Env 2: a Loop
  REQUIRE(r.io->publishRoutes(a, b) == RoutePublish::Pushed);
  r.run();
  r.run();
  ModFrame f;
  REQUIRE(r.io->modulatorFrame(a, f));
  CHECK(f.phase[0] == doctest::Approx(std::fmod(double(2 * kFrames - 1) / 512, 1.0)));
  CHECK(f.rate[0] == doctest::Approx(93.75));     // cycles per second (Codex plan round 1 #6)
  CHECK(f.rate[1] == doctest::Approx(1.0));       // LFO 2: the default 1 Hz
  CHECK(f.stage[0] == uint8_t(EnvStage::Idle));   // Env 1: Grid, no transport
  CHECK(f.stage[1] != uint8_t(EnvStage::Idle));   // Env 2: looping
  std::array<float, kLfos + kEnvelopes> v{};
  REQUIRE(r.io->modulatorVolts(a, v));
  CHECK(v == f.volts);
  CHECK_FALSE(r.io->modulatorFrame(0, f));
  REQUIRE(r.io->readInputs(in));
  CHECK(in.outputVolts[0] == doctest::Approx(3.0).epsilon(1e-5));
  CHECK(in.outputVolts[1] == 0.f);
  // Codex gate 2 #3: a silenced cycle publishes the zeros it wrote, not the last driven volts.
  r.io->setSilenced(true);
  r.run();
  REQUIRE(r.io->readInputs(in));
  CHECK(in.outputVolts[0] == 0.f);
  CHECK(in.outputVolts[1] == 0.f);
  r.io->setSilenced(false);
}

TEST_CASE("io core (M6): a bank's fade settles once the io thread rendered a whole fade with it, not when it was pushed") {
  // Codex gate 2 #2: the fading removal retires a route only once the bank that switched it off has been rendered for
  // kRouteFadeMs (481 frames at 48 kHz) since the io thread took it, however late the io thread takes it, and however
  // soon the next bank follows.
  Rig r;
  const uint32_t a = r.io->allocate();
  RouteBank b = gridMixer();
  uint32_t s1 = 0, s2 = 0, s3 = 0;
  REQUIRE(r.io->publishRoutes(a, b, &s1) == RoutePublish::Pushed);
  CHECK(s1 != 0);
  CHECK_FALSE(r.io->routeFadeSettled(a, s1));   // the io thread stalls: nothing taken, nothing settles
  r.run(true, 0);                               // taken and acknowledged at the drain; nothing rendered yet
  REQUIRE(r.io->routesAcknowledged(a));
  CHECK_FALSE(r.io->routeFadeSettled(a, s1));
  b.routes[0].offset = 1.f;
  REQUIRE(r.io->publishRoutes(a, b, &s2) == RoutePublish::Pushed);   // the next bank before the next render
  CHECK(s2 == s1 + 1);
  r.run(true, 0);                               // both banks taken, still nothing rendered
  CHECK_FALSE(r.io->routeFadeSettled(a, s1));
  r.run(true, 256);
  CHECK_FALSE(r.io->routeFadeSettled(a, s1));   // 256 of 481 frames
  r.run(true, 256);
  CHECK(r.io->routeFadeSettled(a, s1));
  CHECK(r.io->routeFadeSettled(a, s2));         // taken in the same cycle: its fade is as old
  CHECK(r.io->routeFadeSettled(a, s1 - 1));     // an earlier sequence settles with a later one
  // A stream of banks, one per 64-frame cycle, never starves the first: its deadline is fixed.
  b.routes[0].offset = 2.f;
  REQUIRE(r.io->publishRoutes(a, b, &s3) == RoutePublish::Pushed);
  for (int i = 0; i < 7; ++i) {
    r.run(true, 64);
    CHECK_FALSE(r.io->routeFadeSettled(a, s3));
    b.routes[0].offset = float(3 + i);
    REQUIRE(r.io->publishRoutes(a, b) == RoutePublish::Pushed);
  }
  r.run(true, 64);                              // 512 frames since s3 was taken
  CHECK(r.io->routeFadeSettled(a, s3));
  // A start drops every bank: nothing is left to fade. Id 0 and a stale id have nothing rendering them.
  REQUIRE(r.io->publishRoutes(a, b, &s3) == RoutePublish::Pushed);
  CHECK_FALSE(r.io->routeFadeSettled(a, s3));
  r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
  CHECK(r.io->routeFadeSettled(a, s3));
  CHECK(r.io->routeFadeSettled(0, s3 + 5));
  CHECK(r.io->routeFadeSettled(a + IoCore::kMaxInstances, s3 + 5));
}

TEST_CASE("io core (M5): a suspension stops a synced LFO at the last tempo, not at the stop's 120 BPM; the lift brings the song back") {
  Rig r;
  const uint32_t a = r.io->allocate();
  RouteBank b = gridMixer();
  b.mod.lfo[0].shape = LfoShape::SawUp;
  b.mod.lfo[0].rateMode = LfoRateMode::Sync;   // a quarter
  REQUIRE(r.io->publishRoutes(a, b) == RoutePublish::Pushed);
  r.run();
  // Live plays at 90 BPM from beat 0 at `from`: the producer's Transport every cycle.
  const int64_t from = r.sample;
  auto play = [&] {
    Command t = transport(a, true, r.sample);
    t.tempo = 90.0;
    t.ppq = double(r.sample - from) * 90.0 / (60.0 * kRate);
    REQUIRE(r.io->renderRing(a).push(t));
    r.run();
  };
  for (int i = 0; i < 4; ++i) play();
  // Bypassed: no Transport, the io core stops the instance every cycle. The LFO runs on at 90 BPM: 512 frames move the
  // saw by 10 V x 512 x 1.5 / 48000 = 0.16 V (0.2133 V at 120 BPM).
  r.io->setSuspended(a, true);
  std::array<float, kLfos + kEnvelopes> v{};
  std::vector<float> held;
  for (int i = 0; i < 6; ++i) {
    r.run();
    REQUIRE(r.io->modulatorVolts(a, v));
    held.push_back(v[0]);
  }
  for (size_t i = 1; i < held.size(); ++i) CHECK(double(held[i] - held[i - 1]) == doctest::Approx(0.16).epsilon(1e-4));
  // Lifted: the next Transport puts the phase back on the song's position (the cycle's last frame).
  r.io->setSuspended(a, false);
  play();
  REQUIRE(r.io->modulatorVolts(a, v));
  const double beat = double(r.sample - 1 - from) * 90.0 / (60.0 * kRate);
  CHECK(v[0] == doctest::Approx(5.0 * (2.0 * (beat - std::floor(beat)) - 1.0)));
}

TEST_CASE("io core (M5): a non-finite input sample reads low for an Input envelope (threshold -1 V), end to end from the HAL") {
  // runIoCycle -> IoCore::render -> the renderer. ES-8 in 1..4 on device inputs 13..16 of one 20-channel stream.
  auto io = std::make_unique<IoCore>();
  io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
  io->publishEpoch(kGen, kFrames);
  iofix::Client c(kChans, kFrames);
  c.st.plan = planInputs({20}, {true}, {{12, 13, 14, 15}});
  REQUIRE(c.st.plan.on);
  c.render = [&](const CycleInfo& cy, const InputBlock& in, float* const* chans, int n) { io->render(cy, in, chans, n); };
  const uint32_t a = io->allocate();
  RouteBank b = gridMixer();
  EnvSettings& e = b.mod.env[0];
  e.trigger = EnvTrigger::Input;
  e.input = 1;
  e.thresholdV = -1.f;   // 0 V is high: a NaN substituted by 0 V would trigger it
  e.sustainPct = 50.f;
  e.releaseMs = 1.f;
  REQUIRE(io->publishRoutes(a, b) == RoutePublish::Pushed);
  // Cycles 0-5: every sample of in 1 is NaN (the HAL's invalid samples); cycles 6-9: 0 V.
  float peakInvalid = 0.f, last = 0.f;
  for (int k = 0; k < 10; ++k) {
    iofix::HalBuffers out({{UInt32(kChans), UInt32(kFrames)}});
    iofix::HalBuffers in({{20, UInt32(kFrames)}});
    for (UInt32 f = 0; f < UInt32(kFrames); ++f)
      for (UInt32 ch = 0; ch < 20; ++ch) in.set(0, f, ch, ch == 12 && k < 6 ? std::numeric_limits<float>::quiet_NaN() : 0.f);
    const double sample = 1000.0 + double(k) * kFrames;
    const AudioTimeStamp now = iofix::nowTs(kAudioTimeStampHostTimeValid, 1'000'000 + UInt64(k) * 1'000'000);
    const AudioTimeStamp outT = iofix::outTs(sample, iofix::kOutFlags, 1.0, 2'000'000 + UInt64(k) * 1'000'000);
    const AudioTimeStamp inT = iofix::inTs(sample - 600.0);
    const IoCycleResult r = c.runDuplex(&now, in.abl, &inT, &outT, out.abl);
    REQUIRE(r.rendered);
    REQUIRE((r.input.valid & 1) != 0);   // delivered: the input is there, its samples are not finite
    for (UInt32 f = 0; f < UInt32(kFrames); ++f) {
      if (k < 6) peakInvalid = std::max(peakInvalid, std::fabs(out.at(0, f, 0)));
      last = out.at(0, f, 0);
    }
  }
  CHECK(peakInvalid == 0.f);                   // not finite: low, the envelope never starts
  CHECK(last == doctest::Approx(0.5));         // 0 V, finite: high, sustaining at 5 V
  CHECK(io->counters().nonFinite == 6u * kFrames);   // the routes' zero substitution and its count stay (M4)
}

TEST_CASE("io core (M5): modulatorVolts is false for a retiring (zombie) slot, which keeps its id and last values") {
  Rig r;
  const uint32_t a = r.io->allocate();
  RouteBank b = gridMixer();
  b.mod.lfo[0].shape = LfoShape::Square;
  REQUIRE(r.io->publishRoutes(a, b) == RoutePublish::Pushed);
  r.run();
  std::array<float, kLfos + kEnvelopes> v{};
  REQUIRE(r.io->modulatorVolts(a, v));
  CHECK_FALSE(r.io->retire(a, std::chrono::nanoseconds(0)));   // no io cycle acknowledges: a zombie
  v.fill(7.f);
  CHECK_FALSE(r.io->modulatorVolts(a, v));
  CHECK(v[0] == 7.f);   // untouched
}

TEST_CASE("io core (M5): modulatorVolts never returns another instance's or a cleared publication across release and reuse") {
  // An io thread renders without pause; main retires instances and reuses their slot; a reader reads the retired ids.
  // Even instances run two square LFOs (exactly +-5 V); odd ones, on the same slot, two saws. Any true read of an even id
  // must hold +-5 V in both: a cleared publication (0 V) or the next instance's (a saw) is a stale read.
  Rig r;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> target{0};
  std::atomic<uint64_t> reads{0}, stale{0};
  std::thread ioThread([&] { while (!stop.load(std::memory_order_relaxed)) r.run(); });
  std::thread reader([&] {
    std::array<float, kLfos + kEnvelopes> v{};
    while (!stop.load(std::memory_order_relaxed)) {
      const uint32_t id = target.load(std::memory_order_relaxed);
      if (id == 0 || !r.io->modulatorVolts(id, v)) continue;
      reads.fetch_add(1, std::memory_order_relaxed);
      if (std::fabs(v[0]) != 5.f || std::fabs(v[1]) != 5.f) stale.fetch_add(1, std::memory_order_relaxed);
    }
  });
  RouteBank square = gridMixer();
  square.mod.lfo[0].shape = square.mod.lfo[1].shape = LfoShape::Square;
  square.mod.lfo[0].rateHz = square.mod.lfo[1].rateHz = 93.75f;
  RouteBank sawBank = square;
  sawBank.mod.lfo[0].shape = sawBank.mod.lfo[1].shape = LfoShape::SawUp;
  bool ok = true;
  for (int i = 0; i < 60 && ok; ++i) {
    const uint32_t id = r.io->allocate();
    ok = id != 0 && r.io->publishRoutes(id, i % 2 == 0 ? square : sawBank) == RoutePublish::Pushed;
    std::array<float, kLfos + kEnvelopes> v{};
    for (int spin = 0; ok && spin < 100000 && !r.io->modulatorVolts(id, v); ++spin) std::this_thread::yield();
    if (i % 2 == 0) target.store(id, std::memory_order_relaxed);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
    ok = ok && r.io->retire(id, std::chrono::seconds(2));
  }
  stop.store(true);
  ioThread.join();
  reader.join();
  REQUIRE(ok);
  MESSAGE("true reads: " << reads.load());
  CHECK(stale.load() == 0);
}
