// M4: the io core's input edge (trims, meters, counters, the trim run's stream) and the route banks' publication.
#include "doctest/doctest.h"
#include "io_core_fixture.h"
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>
using namespace iocorefix;

namespace {
constexpr float kLost = std::numeric_limits<float>::quiet_NaN();
InputsSnapshot read(const Rig& r) {
  InputsSnapshot s;
  REQUIRE(r.io->readInputs(s));
  return s;
}
// A Mixer bank on ES-8 out `o`, one route per entry of `sources` (input, amount 1, offset `offset` volts).
RouteBank mixer(int o, std::vector<int> sources, float offset = 0.f, uint32_t generation = kGen) {
  RouteBank b;
  b.generation = generation;
  b.mixerOutputs = uint8_t(1u << (o - 1));
  for (int s : sources) {
    Route r;
    r.id = uint16_t(b.count + 1);
    r.source = uint8_t(s);
    r.dest = RouteDest::Mixer;
    r.index = uint8_t(o);
    r.offset = offset;
    b.routes[size_t(b.count++)] = r;
  }
  return b;
}
}  // namespace

TEST_CASE("io core inputs: the trim applies at the edge; meters, delivery and the counters") {
  Rig r;
  r.io->setInputTrim(2, 10.1, -0.05, true);
  r.io->setInputTrim(3, std::numeric_limits<double>::quiet_NaN(), 0.0, true);   // reads as untrimmed
  r.runInputs({{0.25f, 0.5f, -0.2f, kLost}});
  CHECK(r.in[0][0] == doctest::Approx(2.5));                // untrimmed: 10 V per full scale
  CHECK(r.in[1][7] == doctest::Approx(10.1 * 0.5 - 0.05));  // in place, in the client's scratch
  CHECK(r.in[2][0] == doctest::Approx(-2.0));
  InputsSnapshot s = read(r);
  CHECK(s.generation == kGen);
  CHECK(s.cycle == 1);
  CHECK(s.in[0].delivered);
  CHECK(s.in[0].volts == doctest::Approx(2.5));
  CHECK(s.in[0].peakVolts == doctest::Approx(2.5));
  CHECK_FALSE(s.in[0].trimmed);
  CHECK(s.in[1].trimmed);
  CHECK_FALSE(s.in[2].trimmed);
  CHECK(s.in[2].peakVolts == doctest::Approx(2.0));
  CHECK_FALSE(s.in[3].delivered);
  CHECK(s.in[0].clips == 0);
  CHECK(r.io->counters().inputLost == 1);                   // input 4 is mapped and was not delivered
  const InputsSnapshot again = read(r);                     // a read consumes nothing: a second reader sees the same
  CHECK(again.cycle == s.cycle);
  CHECK(again.in[0].peakVolts == s.in[0].peakVolts);
  r.runInputs({{0.1f, 0.f, 0.f, 0.f}});                     // 1 V: the 2.5 V peak stands for kMeterHoldSeconds
  s = read(r);
  CHECK(s.in[0].peakVolts == doctest::Approx(2.5));
  CHECK(s.in[0].volts == doctest::Approx(1.0));
  for (int i = 0; i < 30; ++i) r.runInputs({{0.1f, 0.f, 0.f, 0.f}});   // 320 ms later: the hold has run out
  CHECK(read(r).in[0].peakVolts == doctest::Approx(1.0));
  r.runInputs({{0.9995f, 0.f, 0.f, 0.f}});
  r.runInputs({{0.9995f, 0.f, 0.f, 0.f}});
  s = read(r);
  CHECK(s.in[0].clips == 2);                                // cycles with a clipped sample: a reader compares counts
  CHECK(s.in[0].peakVolts == doctest::Approx(9.995));
  r.runInputs({{0.f, 0.f, 0.f, 0.f}});
  CHECK(read(r).in[0].clips == 2);                          // counts never fall within a generation
  CHECK(r.io->counters().inputLost == 1);
  r.runInputs({{0.f, 0.f, 0.f, 0.f}}, false);               // inputs off: nothing is lost, nothing is delivered
  CHECK(r.io->counters().inputLost == 1);
  CHECK_FALSE(read(r).in[0].delivered);
  r.run();                                                  // the old entry point: no inputs at all
  CHECK(r.io->counters().inputLost == 1);
  InputBlock nf;
  nf.on = true;
  nf.mapped = 0x0f;
  nf.nonFinite = 3;
  r.io->render(r.next(), nf, r.ptrs.data(), kChans);
  CHECK(r.io->counters().nonFinite == 3);
  CHECK(r.io->counters().inputLost == 2);
  r.io->prepare(IoCore::StartParams{kRate, identityMap(), 0});
  CHECK(r.io->counters().inputLost == 0);                   // since the last start
  CHECK(r.io->counters().nonFinite == 0);
  s = read(r);
  CHECK(s.cycle == 0);                                      // a start publishes a blank snapshot: counts restart
  CHECK(s.generation == 0);
  CHECK(s.in[0].clips == 0);
  CHECK(s.in[1].trimmed);                                   // the trims stay
}

TEST_CASE("io core inputs: a published Mixer bank renders the trimmed inputs; held inputs and a suspension fade") {
  Rig r;
  const uint32_t a = r.io->allocate();
  r.io->setInputTrim(1, 10.0, 0.1, true);                   // +0.1 V on input 1
  REQUIRE(r.io->publishRoutes(a, mixer(2, {1, 2})) == RoutePublish::Pushed);
  for (int i = 0; i < 2; ++i) r.runInputs({{0.1f, 0.2f, 0.f, 0.f}});
  CHECK(r.at(1, kFrames - 1) == doctest::Approx(0.31));     // (1.1 V + 2 V) / 10
  r.io->setInputHeld(2, true);
  CHECK(r.io->inputHeld() == 0b10);
  r.runInputs({{0.1f, 0.2f, 0.f, 0.f}});
  CHECK(r.at(1, kFrames - 1) == doctest::Approx(0.11));
  r.io->setInputHeld(2, false);
  r.io->setSuspended(a, true);                              // an export: every route of the instance fades
  r.runInputs({{0.1f, 0.2f, 0.f, 0.f}});
  CHECK(r.at(1, kFrames - 1) == 0.f);
  r.io->setSuspended(a, false);
  r.runInputs({{0.1f, 0.2f, 0.f, 0.f}});
  CHECK(r.at(1, kFrames - 1) == doctest::Approx(0.31));
  r.runInputs({{kLost, 0.2f, 0.f, 0.f}});                   // input 1 lost: its route fades, input 2's stays
  CHECK(r.at(1, kFrames - 1) == doctest::Approx(0.2));
}

TEST_CASE("io core inputs: a hold settles once the io thread rendered the fade; a fence adds its frames; a start clears holds") {
  // Codex round 1 #7, #10: hold entry and exit are io-acknowledged; the ticket settles only after the 10 ms fade (480
  // frames at 48 kHz, plus one) has been rendered in cycles that read the change.
  Rig r;
  const uint32_t a = r.io->allocate();
  REQUIRE(r.io->publishRoutes(a, mixer(1, {1})) == RoutePublish::Pushed);
  for (int i = 0; i < 3; ++i) r.runInputs({{0.1f, 0.f, 0.f, 0.f}});
  CHECK(r.at(0, kFrames - 1) == doctest::Approx(0.1));
  auto framesToSettle = [&](uint32_t ticket) {
    int frames = 0;
    while (!r.io->holdSettled(ticket) && frames < 48000) {
      r.runInputs({{0.1f, 0.f, 0.f, 0.f}});
      frames += kFrames;
    }
    return frames;
  };
  const uint32_t held = r.io->setInputHeld(1, true);
  CHECK(r.io->inputHeld() == 0b1);
  CHECK_FALSE(r.io->holdSettled(held));                     // nothing rendered since the change
  const int in = framesToSettle(held);
  CHECK(in >= 481);
  CHECK(in < 481 + kFrames);                                // the first cycle that completes the fade acknowledges it
  CHECK(r.at(0, kFrames - 1) == 0.f);                       // and the route is at zero
  const uint32_t lifted = r.io->setInputHeld(1, false);
  framesToSettle(lifted);
  CHECK(r.at(0, kFrames - 1) == doctest::Approx(0.1));      // back in
  const uint32_t out = r.io->setOutputHeld(1, true);        // the output this time: every route reaching it
  CHECK(r.io->outputHeld() == 0b1);
  CHECK(framesToSettle(out) >= 481);
  CHECK(r.at(0, kFrames - 1) == 0.f);
  const uint32_t fence = r.io->holdFence(2000);             // no change: settles 2000 frames after the fade's
  CHECK(r.io->outputHeld() == 0b1);
  CHECK(framesToSettle(fence) >= 2481);
  CHECK(r.io->holdSettled(out));                            // an earlier ticket stays settled
  r.io->setInputHeld(3, true);
  r.io->prepare(IoCore::StartParams{kRate, identityMap(), 0});   // a start: every hold goes (its run ended)
  CHECK(r.io->inputHeld() == 0);
  CHECK(r.io->outputHeld() == 0);
  CHECK(r.io->setInputHeld(9, true) != 0);                  // out of range: no change, a ticket all the same
  CHECK(r.io->inputHeld() == 0);
}

TEST_CASE("io core inputs: a later hold change never shortens an outstanding fence") {
  // Codex round 3 #2: a fence posted, then another caller's change with no fence (an output hold lifted): the fence's
  // ticket, and the later one, settle only after the fence's whole duration from its own first cycle.
  Rig r;
  r.io->setOutputHeld(1, true);
  const uint32_t fence = r.io->holdFence(5000);
  r.runInputs({{0.f, 0.f, 0.f, 0.f}});                     // the fence's first cycle: 512 frames
  const uint32_t later = r.io->setOutputHeld(1, false);    // its own need is only the fade (481 frames)
  int frames = kFrames;
  while (!r.io->holdSettled(fence) && frames < 48000) {
    r.runInputs({{0.f, 0.f, 0.f, 0.f}});
    frames += kFrames;
  }
  CHECK(frames >= 5000 + 481);                              // the fence's deadline, not the later change's
  CHECK(r.io->holdSettled(later));
  // Codex round 4: both writes before the io thread's next cycle: the fence is carried into the later word.
  r.io->setOutputHeld(2, true);
  const uint32_t fence2 = r.io->holdFence(5000);
  const uint32_t later2 = r.io->setOutputHeld(2, false);
  frames = 0;
  while (!r.io->holdSettled(fence2) && frames < 48000) {
    r.runInputs({{0.f, 0.f, 0.f, 0.f}});
    frames += kFrames;
    if (frames < 5000 + 481) CHECK_FALSE(r.io->holdSettled(later2));
  }
  CHECK(frames >= 5000 + 481);
  // A fence the io thread already saw is not carried again: a later fenceless change settles after the fade alone.
  const uint32_t fade = r.io->setOutputHeld(2, true);
  frames = 0;
  while (!r.io->holdSettled(fade) && frames < 48000) {
    r.runInputs({{0.f, 0.f, 0.f, 0.f}});
    frames += kFrames;
  }
  CHECK(frames == kFrames);
}

TEST_CASE("io core inputs: a restart drops an unseen fence; a fresh hold settles after the fade alone") {
  // Codex round 5: a fence posted, then a stop (reclaim) or a start (prepare) before any cycle saw it.
  for (int path = 0; path < 2; ++path) {
    CAPTURE(path);
    Rig r;
    r.io->setInputHeld(1, true);
    r.io->holdFence(5000);
    if (path == 0) r.io->reclaim();
    r.io->prepare(IoCore::StartParams{kRate, identityMap(), 0});
    r.io->publishEpoch(kGen, kFrames);
    CHECK(r.io->inputHeld() == 0);
    const uint32_t fresh = r.io->setOutputHeld(1, true);
    int frames = 0;
    while (!r.io->holdSettled(fresh) && frames < 48000) {
      r.runInputs({{0.f, 0.f, 0.f, 0.f}});
      frames += kFrames;
    }
    CHECK(frames == kFrames);                               // the fade (481 frames) alone, in the first cycle
  }
}

TEST_CASE("io core inputs: holds changed from another thread while the io thread renders settle in order") {
  Rig r;
  const uint32_t a = r.io->allocate();
  REQUIRE(r.io->publishRoutes(a, mixer(1, {1})) == RoutePublish::Pushed);
  std::atomic<bool> done{false};
  std::atomic<int> settled{0};
  std::thread mainThread([&] {   // a trim run's entry and exit, then a calibration's output hold, over and over
    for (int k = 0; !done.load(std::memory_order_acquire); ++k) {
      const uint32_t t = (k % 3 == 2) ? r.io->setOutputHeld(1, (k & 1) != 0) : r.io->setInputHeld(1, (k & 1) == 0);
      while (!r.io->holdSettled(t) && !done.load(std::memory_order_acquire)) std::this_thread::yield();
      if (r.io->holdSettled(t)) settled.fetch_add(1);
    }
  });
  for (int c = 0; c < 20000 && settled.load() < 40; ++c) r.runInputs({{0.1f, 0.f, 0.f, 0.f}}, true, 64);
  done.store(true, std::memory_order_release);
  mainThread.join();
  CHECK(settled.load() >= 40);
}

TEST_CASE("io core inputs: one publication in flight; the buffers alternate; stale, full and dead ids push nothing") {
  Rig r;
  const uint32_t a = r.io->allocate();
  CHECK(r.io->activeRoutes(a) == -1);
  CHECK(r.io->publishRoutes(0, mixer(1, {1})) == RoutePublish::NotLive);
  CHECK(r.io->publishRoutes(a, mixer(1, {1}, 0.f, 0)) == RoutePublish::Stale);
  CHECK(r.io->publishRoutes(a, mixer(1, {1}, 0.f, kGen + 1)) == RoutePublish::Stale);
  REQUIRE(r.io->publishRoutes(a, mixer(1, {1}, 1.f)) == RoutePublish::Pushed);
  CHECK_FALSE(r.io->routesAcknowledged(a));
  CHECK(r.io->publishRoutes(a, mixer(1, {1}, 2.f)) == RoutePublish::Busy);   // not until the io thread took the first
  r.runInputs({{0.f, 0.f, 0.f, 0.f}});
  CHECK(r.io->routesAcknowledged(a));
  CHECK(r.io->activeRoutes(a) == 0);
  REQUIRE(r.io->publishRoutes(a, mixer(1, {1}, 2.f)) == RoutePublish::Pushed);
  r.runInputs({{0.f, 0.f, 0.f, 0.f}});
  CHECK(r.io->activeRoutes(a) == 1);
  CHECK(r.at(0, kFrames - 1) == doctest::Approx(0.2));      // the same route (its key kept): no new fade
  REQUIRE(r.io->publishRoutes(a, mixer(1, {1}, 3.f)) == RoutePublish::Pushed);
  r.io->publishEpoch(kGen + 1, kFrames);                    // a restart between the push and the drain
  r.runInputs({{0.f, 0.f, 0.f, 0.f}});
  CHECK(r.io->routesAcknowledged(a));                       // dropped, still acknowledged: main is not stuck
  CHECK(r.io->activeRoutes(a) == 1);
  r.io->publishEpoch(kGen, kFrames);
  for (size_t i = 0; i < ControlRing::kCapacity; ++i) REQUIRE(r.io->controlRing(a).push(cmd(a, CommandType::ClockConfig)));
  CHECK(r.io->publishRoutes(a, mixer(1, {1})) == RoutePublish::Full);
  CHECK(r.io->routesAcknowledged(a));                       // nothing in flight after a refused push
}

TEST_CASE("io core inputs: prepare, reclaim and a retirement forget the banks; the clip flags are sticky until taken") {
  Rig r;
  const uint32_t a = r.io->allocate();
  REQUIRE(r.io->publishRoutes(a, mixer(3, {1, 2})) == RoutePublish::Pushed);
  for (int i = 0; i < 2; ++i) r.runInputs({{0.6f, 0.6f, 0.f, 0.f}});   // 12 V: the clamp
  CHECK(r.at(2, kFrames - 1) == 1.f);
  r.runInputs({{0.f, 0.f, 0.f, 0.f}});
  InputsSnapshot s = read(r);
  CHECK(s.outputClips[2] == 2);                             // two clamped cycles on out 3, counted, never taken
  CHECK(s.outputClips[1] == 0);
  CHECK(read(r).outputClips[2] == 2);                       // a second reader sees the same count
  CHECK(r.io->takeRouteClips(a) == 0b11);
  CHECK(r.io->takeRouteClips(a) == 0);
  CHECK(r.io->takeRouteClips(0) == 0);
  REQUIRE(r.io->publishRoutes(a, mixer(3, {1})) == RoutePublish::Pushed);
  r.io->reclaim();                                          // the stop: nothing in flight, nothing in use
  CHECK(read(r).outputClips[2] == 0);                       // and the counts restart
  CHECK(r.io->routesAcknowledged(a));
  CHECK(r.io->activeRoutes(a) == -1);
  r.io->prepare(IoCore::StartParams{kRate, identityMap(), 0});
  r.io->publishEpoch(kGen, kFrames);
  r.runInputs({{0.6f, 0.f, 0.f, 0.f}});
  CHECK(r.allZero(2));                                      // the fresh renderer has no bank
  REQUIRE(r.io->publishRoutes(a, mixer(3, {1})) == RoutePublish::Pushed);
  r.runInputs({{0.1f, 0.f, 0.f, 0.f}});
  CHECK(r.io->activeRoutes(a) == 0);
  CHECK(r.io->retire(a, std::chrono::milliseconds(0)) == false);   // no io thread here: a zombie until reclaim
  r.runInputs({{0.1f, 0.f, 0.f, 0.f}});                     // the io thread acknowledges the retirement
  CHECK(r.allZero(2));                                      // and dropped the instance's routes
}

TEST_CASE("io core inputs: the trim run's stream records the armed input's raw cycles, delivered or not") {
  Rig r;
  r.io->setInputTrim(2, 9.0, 1.0, true);                    // the stream is raw: the trim does not show
  r.runInputs({{0.f, 0.3f, 0.f, 0.f}});                     // not armed: nothing recorded
  InputCycleStats s;
  CHECK_FALSE(r.io->trimStats().pop(s));
  const uint32_t arm = r.io->armTrimStats(2);
  CHECK(arm != 0);
  r.runInputs({{0.f, 0.3f, 0.f, 0.f}});
  r.runInputs({{0.f, 0.9995f, 0.f, 0.f}});
  r.runInputs({{0.f, kLost, 0.f, 0.f}});
  REQUIRE(r.io->trimStats().pop(s));
  CHECK(s.arm == arm);
  CHECK(s.delivered);
  CHECK(s.raw.frames == uint32_t(kFrames));
  CHECK(s.raw.mean() == doctest::Approx(0.3));
  CHECK(s.raw.min == 0.3f);
  CHECK(s.raw.clipped == 0);
  REQUIRE(r.io->trimStats().pop(s));
  CHECK(s.raw.clipped == uint32_t(kFrames));
  REQUIRE(r.io->trimStats().pop(s));
  CHECK_FALSE(s.delivered);
  CHECK(s.raw.frames == uint32_t(kFrames));
  CHECK_FALSE(r.io->trimStats().pop(s));
  CHECK(r.io->armTrimStats(0) == arm + 1);                 // disarmed: a new sequence, nothing recorded
  r.runInputs({{0.f, 0.3f, 0.f, 0.f}});
  CHECK_FALSE(r.io->trimStats().pop(s));
  const uint32_t again = r.io->armTrimStats(2);
  r.runInputs({{0.f, 0.3f, 0.f, 0.f}});
  REQUIRE(r.io->trimStats().pop(s));
  CHECK(s.arm == again);
  for (size_t i = 0; i <= TrimStatsRing::kCapacity; ++i) r.runInputs({{0.f, 0.3f, 0.f, 0.f}}, true, 8);
  CHECK(r.io->counters().trimStatsOverruns == 1);           // nobody popped: the last one did not fit
}

TEST_CASE("io core inputs: banks published from another thread while the io thread renders are never torn") {
  Rig r;
  const uint32_t a = r.io->allocate();
  REQUIRE(r.io->publishRoutes(a, mixer(1, {1, 2, 3, 4}, 1.f)) == RoutePublish::Pushed);
  std::atomic<bool> done{false};
  std::atomic<int> pushed{0};
  // Main: four routes whose offsets are always equal, 1 V or 2 V, republished as fast as the protocol allows.
  std::thread mainThread([&] {
    int k = 0;
    while (!done.load(std::memory_order_acquire)) {
      if (r.io->publishRoutes(a, mixer(1, {1, 2, 3, 4}, (k & 1) ? 2.f : 1.f)) == RoutePublish::Pushed) { ++k; pushed.fetch_add(1); }
      std::this_thread::yield();
    }
  });
  int torn = 0, cycles = 0;
  for (; cycles < 4000 && (cycles < 200 || pushed.load() < 50); ++cycles) {
    r.runInputs({{0.f, 0.f, 0.f, 0.f}});
    if (cycles < 2) continue;                               // the first fade in
    const float v = r.at(0, kFrames - 1);
    if (std::fabs(v - 0.4f) > 1e-6f && std::fabs(v - 0.8f) > 1e-6f) ++torn;
  }
  done.store(true, std::memory_order_release);
  mainThread.join();
  CHECK(torn == 0);
  CHECK(pushed.load() >= 50);
}

TEST_CASE("io core inputs: readers on other threads see whole snapshots while the io thread publishes") {
  Rig r;
  std::atomic<bool> done{false};
  std::atomic<int> reads{0}, torn{0};
  // Every cycle feeds the same raw value to all four inputs, a new one per cycle: a torn read would mix two cycles.
  auto reader = [&] {
    InputsSnapshot s;
    while (!done.load(std::memory_order_acquire)) {
      if (!r.io->readInputs(s)) continue;
      reads.fetch_add(1);
      if (s.cycle == 0) continue;
      for (int i = 1; i < 4; ++i)
        if (s.in[size_t(i)].volts != s.in[0].volts || s.in[size_t(i)].clips != s.in[0].clips) torn.fetch_add(1);
    }
  };
  std::thread a(reader), b(reader);   // two instances' editors
  for (int c = 0; c < 3000; ++c) {
    const float x = (c % 50 == 7) ? 0.9995f : float(c % 97) / 200.f;
    r.runInputs({{x, x, x, x}}, true, 64);
  }
  done.store(true, std::memory_order_release);
  a.join();
  b.join();
  CHECK(torn.load() == 0);
  CHECK(reads.load() > 0);
  InputsSnapshot s;
  REQUIRE(r.io->readInputs(s));
  CHECK(s.cycle == 3000);
  CHECK(s.in[3].clips == 60);
}
