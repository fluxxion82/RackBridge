// IoCore, the bridge's io-thread core, driven with fake cycles and scratch buffers; a second thread plays the io
// (or the producer) role where a handshake is under test, so these run under TSan too.
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "rackbridge/live_timeline.h"
#include "rackbridge/timeline_filter.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;
using namespace std::chrono_literals;

TEST_CASE("io core: an invalid cycle resets the anchor, so a hostNanos command after it is dropped and counted") {
  Rig r;
  const uint32_t id = r.io->allocate();
  REQUIRE(id != 0);
  const CycleInfo c1 = r.run();
  Command a = setCv(id, 1, 0.25f);
  a.hostNanos = c1.cycleStartNanos + 10;   // rendered by the host during cycle 1
  REQUIRE(r.io->renderRing(id).push(a));
  const CycleInfo c2 = r.run();
  CHECK(r.io->counters().unanchored == 0);
  CHECK(r.at(0, 0) == 0.25f);   // mapped onto cycle 1: already rendered, applied at the next buffer start

  Command b = setCv(id, 1, 0.5f);
  b.hostNanos = c2.cycleStartNanos + 10;
  REQUIRE(r.io->renderRing(id).push(b));
  r.run(false);                                 // synthesised timestamps: the anchor forgets every cycle first
  CHECK(r.io->counters().unanchored == 1);
  CHECK(r.at(0, kFrames - 1) == 0.25f);

  Command c = setCv(id, 1, 0.75f);
  c.hostNanos = c1.cycleStartNanos + 10;        // still inside the 8-cycle history, had it not been reset
  REQUIRE(r.io->renderRing(id).push(c));
  r.run();
  CHECK(r.io->counters().unanchored == 2);
  CHECK(r.at(0, kFrames - 1) == 0.25f);
}

TEST_CASE("io core: commands of another generation, and any while the epoch is 0, are dropped") {
  Rig r;
  r.io->publishEpoch(0, 0);
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->renderRing(id).push(setCv(id, 1, 0.5f)));
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  r.run();
  CHECK(r.allZero(0));
  CHECK(r.io->clockCount() == 0);
  CHECK(r.io->counters().drained == 2);   // popped, not applied

  r.io->publishEpoch(kGen, kFrames);
  Command stale = setCv(id, 1, 0.5f);
  stale.generation = kGen - 1;
  Command staleControl = clockPorts(id);
  staleControl.generation = kGen + 1;
  REQUIRE(r.io->renderRing(id).push(stale));
  REQUIRE(r.io->controlRing(id).push(staleControl));
  r.run();
  CHECK(r.allZero(0));
  CHECK(r.io->clockCount() == 0);

  REQUIRE(r.io->renderRing(id).push(setCv(id, 1, 0.5f)));
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  r.run();
  CHECK(r.at(0, 0) == 0.5f);
  CHECK(r.io->clockCount() == 1);
  const IoCore::Counters n = r.io->counters();
  CHECK(n.unanchored == 0);
  CHECK(n.rejected == 0);
  CHECK(n.mismatched == 0);
}

TEST_CASE("io core: aliased or invalid ClockPorts are rejected on either ring") {
  Rig r;
  const uint32_t id = r.io->allocate();
  Command alias = clockPorts(id);
  alias.port2 = alias.port;
  REQUIRE(r.io->controlRing(id).push(alias));
  Command bad = clockPorts(id);
  bad.port3 = PortId{V01Port::Es8Out, 9};
  REQUIRE(r.io->renderRing(id).push(bad));
  r.run();
  r.run();
  CHECK(r.io->counters().rejected == 2);
  CHECK(r.io->clockCount() == 0);
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  r.run();
  CHECK(r.io->clockCount() == 1);
  CHECK(r.io->counters().rejected == 2);
}

TEST_CASE("io core: prepare() restarts the per-start counters; rewinds stay") {
  Rig r;
  const uint32_t id = r.io->allocate();
  const CycleInfo c1 = r.run();
  Command bad = clockPorts(id);
  bad.port3 = PortId{V01Port::Es8Out, 9};
  REQUIRE(r.io->controlRing(id).push(bad));                              // rejected
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  REQUIRE(r.io->renderRing(id).push(setCv(id, 1, 0.5f)));
  r.run();
  REQUIRE(r.io->clockCount() == 1);
  Command late = setCv(id, 2, 0.5f);
  late.dueSample = r.sample - 100;                                       // already rendered
  REQUIRE(r.io->renderRing(id).push(late));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample - 10)));   // its clock entry's transport after its anchor
  REQUIRE(r.io->renderRing(id).push(setCv(id, 3, 0.5f)));
  Command far = setCv(id, 3, 0.5f);
  far.dueSample = int64_t(1) << 60;                                      // out of range: dropped
  REQUIRE(r.io->renderRing(id).push(far));
  Command un = setCv(id, 4, 0.5f);
  un.hostNanos = c1.cycleStartNanos + 10;
  REQUIRE(r.io->renderRing(id).push(un));
  r.run();
  r.run(false);                                                          // invalid cycle forgets the anchor
  REQUIRE(r.io->renderRing(id).push(un));
  r.run();
  r.sample = 0;
  r.run();                                                               // rewind
  const IoCore::Counters before = r.io->counters();
  REQUIRE(before.rewinds == 1);
  CHECK(before.late > 0);
  CHECK(before.lateAnchors > 0);
  CHECK(before.dropped > 0);
  CHECK(before.unanchored > 0);
  CHECK(before.rejected > 0);
  CHECK(before.drained > 0);

  r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
  const IoCore::Counters after = r.io->counters();
  CHECK(after.late == 0);
  CHECK(after.lateAnchors == 0);
  CHECK(after.dropped == 0);
  CHECK(after.unanchored == 0);
  CHECK(after.rejected == 0);
  CHECK(after.mismatched == 0);
  CHECK(after.rewindDropped == 0);
  CHECK(after.drained == 0);
  CHECK(after.rewinds == 1);
}

TEST_CASE("io core: a command stamped with another instance's id is dropped and counted (mismatched)") {
  Rig r;
  const uint32_t a = r.io->allocate();
  const uint32_t b = r.io->allocate();
  REQUIRE((a & 15u) != (b & 15u));
  REQUIRE(r.io->renderRing(a).push(setCv(b, 1, 0.5f)));          // b's command in a's ring
  REQUIRE(r.io->controlRing(a).push(clockPorts(a + 16)));        // a stale id that used a's slot
  REQUIRE(r.io->renderRing(a).push(setCv(0, 2, 0.5f)));          // never stamped
  r.run();
  CHECK(r.io->counters().mismatched == 3);
  CHECK(r.allZero(0));
  CHECK(r.allZero(1));
  CHECK(r.io->clockCount() == 0);
  REQUIRE(r.io->renderRing(a).push(setCv(a, 1, 0.5f)));
  r.run();
  CHECK(r.at(0, 0) == 0.5f);
  CHECK(r.io->counters().mismatched == 3);
}

TEST_CASE("io core: the control ring takes effect before the render ring's commands of the same cycle") {
  Rig r;
  const uint32_t a = r.io->allocate();
  const uint32_t b = r.io->allocate();
  r.run();
  // One cycle: a claims the clock on the control ring; b's claim (other ports) and a's running Transport come on
  // the render rings, due at the cycle's first sample. Both entries are live, and a's Transport, applied after its
  // claim, runs a's clock from frame 0 of this very cycle; b never gets a Transport, so its run line stays low.
  Command claimB = clockPorts(b);
  claimB.port = out(4);
  claimB.port2 = out(5);
  claimB.port3 = out(6);
  claimB.dueSample = r.sample;
  REQUIRE(r.io->renderRing(b).push(claimB));
  REQUIRE(r.io->renderRing(a).push(transport(a, true, r.sample)));
  REQUIRE(r.io->controlRing(a).push(clockPorts(a)));
  r.run();
  CHECK(r.io->clockCount() == 2);
  CHECK(r.at(1, 0) == 0.5f);    // run high from the first frame
  CHECK(r.at(0, 0) == 0.5f);    // tick 0 fires at once
  CHECK(r.allZero(4));          // b's run port never rose
  CHECK(r.io->counters().lateAnchors == 0);
}

TEST_CASE("io core: each ring drains at most its capacity per cycle, and a refilling producer cannot starve a cycle") {
  Rig r;
  const uint32_t id = r.io->allocate();
  size_t pushed = 0;
  while (r.io->renderRing(id).push(setCv(id, 1, 0.1f))) ++pushed;
  CHECK(pushed == IoCore::kRenderDrainPerCycle);
  size_t pushedControl = 0;
  while (r.io->controlRing(id).push(setCv(id, 2, 0.1f))) ++pushedControl;
  CHECK(pushedControl == IoCore::kControlDrainPerCycle);
  r.run();
  CHECK(r.io->counters().drained == IoCore::kRenderDrainPerCycle + IoCore::kControlDrainPerCycle);
  CHECK(r.io->renderRing(id).empty());
  CHECK(r.io->controlRing(id).empty());

  // Concurrent: a producer keeps the render ring as full as it can while this thread plays the io role.
  constexpr size_t kTotal = 20000;
  std::atomic<bool> done{false};
  std::thread producer([&] {
    RenderRing& ring = r.io->renderRing(id);
    for (size_t i = 0; i < kTotal;) {
      if (ring.push(setCv(id, 1, float(i % 7) / 8.f))) ++i;
      else std::this_thread::yield();
    }
    done.store(true, std::memory_order_release);
  });
  const uint64_t base = r.io->counters().drained;
  uint64_t last = base, maxPerCycle = 0;
  int cycles = 0;
  for (;;) {
    const bool finished = done.load(std::memory_order_acquire);
    r.run();
    ++cycles;
    const uint64_t now = r.io->counters().drained;
    maxPerCycle = std::max(maxPerCycle, now - last);
    last = now;
    if (finished && r.io->renderRing(id).empty()) break;
    REQUIRE(cycles < 1'000'000);
  }
  producer.join();
  CHECK(maxPerCycle <= IoCore::kRenderDrainPerCycle);
  CHECK(last - base == kTotal);   // nothing lost, nothing left: every command was consumed
}

TEST_CASE("io core: hostNanos converts to anchor + cycleOffset + trim exactly once; dueSample gets the trim") {
  for (const int trim : {100, -50}) {
    CAPTURE(trim);
    Rig r(trim);
    const uint32_t id = r.io->allocate();
    const CycleInfo c1 = r.run();
    Command a = setCv(id, 1, 0.5f);
    a.hostNanos = c1.cycleStartNanos + 10;   // host rendered during cycle 1: anchor = c1.outputSample
    a.cycleOffset = 600;
    REQUIRE(r.io->renderRing(id).push(a));
    const CycleInfo c2 = r.run();
    const int64_t due = c1.outputSample + 600 + trim;
    const int frame = int(due - c2.outputSample);
    REQUIRE(frame > 0);
    REQUIRE(frame < kFrames);
    CHECK(r.at(0, frame - 1) == 0.f);
    CHECK(r.at(0, frame) == 0.5f);
    CHECK(r.io->counters().late == 0);

    Command d = setCv(id, 2, 0.5f);           // device-sample stamp: only the trim is added
    d.dueSample = r.sample + 300;
    REQUIRE(r.io->renderRing(id).push(d));
    r.run();
    CHECK(r.firstFrameNot(1, 0.f) == 300 + trim);
  }
}

TEST_CASE("io core: a due sample that overflows with the trim saturates and is dropped, never wrapped") {
  for (const int trim : {100, -100}) {
    CAPTURE(trim);
    Rig r(trim);
    const uint32_t id = r.io->allocate();
    Command c = setCv(id, 1, 0.5f);
    c.dueSample = trim > 0 ? std::numeric_limits<int64_t>::max() - 10 : std::numeric_limits<int64_t>::min() + 10;
    REQUIRE(r.io->renderRing(id).push(c));
    r.run();
    CHECK(r.io->counters().dropped == 1);
    CHECK(r.allZero(0));
  }
}

TEST_CASE("io core: a Transport stamped with hostNanos publishes the render order") {
  Rig r;
  const uint32_t id = r.io->allocate();
  const CycleInfo c1 = r.run();
  CHECK(r.io->renderOrder() == RenderOrder::Unknown);
  Command cv = setCv(id, 1, 0.5f);
  cv.hostNanos = c1.cycleStartNanos + 10;    // not a Transport: says nothing about the order
  REQUIRE(r.io->renderRing(id).push(cv));
  r.run();
  CHECK(r.io->renderOrder() == RenderOrder::Unknown);

  Command t = transport(id, true, 0);
  t.hostNanos = c1.cycleStartNanos + 10;     // before our entry in cycle 1: the host rendered first
  REQUIRE(r.io->renderRing(id).push(t));
  r.run();
  CHECK(r.io->renderOrder() == RenderOrder::AfterHost);

  t.hostNanos = c1.entryNanos + 10;          // after our entry: we rendered first
  REQUIRE(r.io->renderRing(id).push(t));
  r.run();
  CHECK(r.io->renderOrder() == RenderOrder::BeforeHost);
  CHECK(std::string(renderOrderName(r.io->renderOrder())) == "before-host");
}

// The clock's instance pushes a running Transport that a positive trim keeps pending for two cycles.
static void startPendingClock(Rig& r, uint32_t id) {
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  r.run();
  REQUIRE(r.io->clockCount() == 1);
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));   // + 1024 trim: due two cycles later
  r.run();
  CHECK(r.allZero(1));
}

TEST_CASE("io core: without suspension, the pending running Transport starts the clock (control for the next case)") {
  Rig r(1024);
  const uint32_t id = r.io->allocate();
  startPendingClock(r, id);
  r.run();
  CHECK(r.allZero(1));
  r.run();
  CHECK(r.at(1, 0) == 0.5f);   // due exactly at this cycle's first sample
}

TEST_CASE("io core: a suspended instance's pending running Transport becomes a stop; unsuspending and a new Transport restart") {
  Rig r(1024);
  const uint32_t id = r.io->allocate();
  startPendingClock(r, id);
  r.io->setSuspended(id, true);
  for (int i = 0; i < 4; ++i) {
    r.run();
    CHECK(r.allZero(0));   // clock low
    CHECK(r.allZero(1));   // run low
  }
  CHECK(r.io->clockCount() == 1);   // the entry and its ports stay
  r.io->setSuspended(id, false);
  r.run();
  CHECK(r.allZero(1));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample - 1024)));   // due at the next cycle's start
  r.run();
  CHECK(r.at(1, 0) == 0.5f);
  CHECK(r.at(0, 0) == 0.5f);
}

TEST_CASE("io core: the silence timestamp comes only from a silenced cycle with valid timestamps, once") {
  Rig r;
  r.io->setOutputTiming(74, 100);
  r.io->allocate();
  r.run();
  CHECK(r.io->silencePresentedNanos() == 0);   // not silenced
  r.io->setSilenced(true);
  r.run(false);
  CHECK(r.io->silencePresentedNanos() == 0);   // silenced, but its host time was synthesised
  const CycleInfo c = r.run();
  const uint64_t expected = c.outputHostNanos + uint64_t(double(kFrames + 74 + 100) / kRate * 1e9);
  CHECK(r.io->silencePresentedNanos() == expected);
  for (int ch = 0; ch < kChans; ++ch) CHECK(r.allZero(ch));
  r.run();
  CHECK(r.io->silencePresentedNanos() == expected);   // set once
  r.io->reclaim();
  CHECK(r.io->silencePresentedNanos() == 0);
}

TEST_CASE("io core: retire handshake with a running io thread: Retiring, acknowledged, Retired, freed") {
  Rig r;
  const uint32_t id = r.io->allocate();
  const uint32_t other = r.io->allocate();
  std::atomic<bool> stop{false};
  std::thread io([&] {
    while (!stop.load(std::memory_order_acquire)) {
      r.run();
      std::this_thread::sleep_for(200us);
    }
  });
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));   // main is the control producer
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (r.io->clockCount() != 1 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
  REQUIRE(r.io->clockCount() == 1);
  REQUIRE(r.io->controlRing(id).push(setCv(id, 4, 0.5f)));   // still queued, or applied: either way dropped with the instance

  CHECK(r.io->retire(id, IoCore::retireTimeout(kFrames, kRate)));
  CHECK_FALSE(r.io->isLive(id));
  CHECK(r.io->isLive(other));
  CHECK(r.io->clockCount() == 0);   // dropInstance freed the clock entry on the io thread
  CHECK(r.io->liveInstances() == 1);
  CHECK(r.io->counters().zombies == 0);
  CHECK(r.io->retire(id, 0ns));     // not live any more: nothing to do
  const uint32_t again = r.io->allocate();   // the freed slot is reusable at once, under a new id
  CHECK(again != 0);
  CHECK(again != id);
  stop.store(true, std::memory_order_release);
  io.join();
}

TEST_CASE("io core: no acknowledgement leaves a zombie that is never reused until the stop-side reclaim") {
  Rig r;
  std::vector<uint32_t> ids;
  for (int i = 0; i < IoCore::kMaxInstances; ++i) ids.push_back(r.io->allocate());
  REQUIRE(ids.back() != 0);
  CHECK(r.io->allocate() == 0);
  const uint32_t victim = ids[3];
  REQUIRE(r.io->renderRing(victim).push(setCv(victim, 1, 0.5f)));
  CHECK_FALSE(r.io->retire(victim, 5ms));   // the io thread never runs: no acknowledgement
  CHECK(r.io->counters().zombies == 1);
  CHECK(r.io->liveInstances() == IoCore::kMaxInstances - 1);
  CHECK_FALSE(r.io->isLive(victim));
  CHECK(r.io->allocate() == 0);             // a zombie is never reused while the device runs
  r.run();                                  // a late io cycle acknowledges (Retired) and drops the queued command
  CHECK(r.allZero(0));
  CHECK(r.io->allocate() == 0);             // still main's to free: only reclaim() does it
  r.io->reclaim();
  CHECK(r.io->counters().zombies == 0);
  const uint32_t fresh = r.io->allocate();
  CHECK(fresh != 0);
  CHECK((fresh & 15u) == (victim & 15u));
  CHECK(fresh != victim);
  CHECK(r.io->renderRing(fresh).empty());
}

TEST_CASE("io core: release while stopped drops the instance on the main thread and frees the slot") {
  Rig r;
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  r.run();
  REQUIRE(r.io->clockCount() == 1);
  REQUIRE(r.io->renderRing(id).push(setCv(id, 1, 0.5f)));
  r.io->release(id);
  CHECK(r.io->clockCount() == 0);
  CHECK_FALSE(r.io->isLive(id));
  CHECK(r.io->liveInstances() == 0);
  r.io->release(id);   // a second release is ignored
  const uint32_t next = r.io->allocate();
  CHECK(r.io->renderRing(next).empty());
}

TEST_CASE("io core: the instance sequence wraps past 2^28 - 1 to 1, never 0") {
  CHECK(nextInstanceSequence(1) == 2);
  CHECK(nextInstanceSequence(kInstanceSequenceMask - 1) == kInstanceSequenceMask);
  CHECK(nextInstanceSequence(kInstanceSequenceMask) == 1);
  CHECK(nextInstanceSequence(0) == 1);
  CHECK(((kInstanceSequenceMask << 4) | 15u) == 0xFFFFFFFFu);   // the largest sequence still fits with any slot
}

TEST_CASE("io core: the retire wait is three cycles, at least 100 ms") {
  CHECK(IoCore::retireTimeout(512, 48000.0) == std::chrono::nanoseconds(100ms));
  CHECK(IoCore::retireTimeout(4096, 44100.0) > std::chrono::nanoseconds(278ms));
  CHECK(IoCore::retireTimeout(4096, 44100.0) < std::chrono::nanoseconds(279ms));
  CHECK(IoCore::retireTimeout(0, 0.0) == std::chrono::nanoseconds(100ms));
  CHECK(IoCore::retireTimeout(1u << 31, 1.0) == std::chrono::nanoseconds(60s));
}

// ---- Unexpected sample-time rewind (an IO restart we did not trigger) ----

static bool allChannelsZero(const Rig& r) {
  for (int ch = 0; ch < kChans; ++ch) if (!r.allZero(ch)) return false;
  return true;
}

TEST_CASE("io core: a rewind drops the whole old timeline: zeros, clock low, epoch closed, restart requested") {
  Rig r;
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample + 400)));   // tick 0 at 10 400: high across the buffer end
  Command gateOn = cmd(id, CommandType::SetGate);
  gateOn.port = out(5);
  gateOn.value = 1.f;
  gateOn.dueSample = r.sample;
  Command gateOff = gateOn;                                                  // pending in the renderer across the rewind
  gateOff.value = 0.f;
  gateOff.dueSample = r.sample + 2 * kFrames + 100;
  Command later = gateOn;                                                    // pending; due inside the new timeline's first 25 buffers
  later.port = out(6);
  later.dueSample = r.sample + 2000;
  REQUIRE(r.io->renderRing(id).push(gateOn));
  REQUIRE(r.io->renderRing(id).push(gateOff));
  REQUIRE(r.io->renderRing(id).push(later));
  r.run();   // [10 000, 10 512)
  REQUIRE(r.io->clockCount() == 1);
  REQUIRE(r.at(0, kFrames - 1) == 0.5f);   // the clock pulse is high at the buffer end
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);   // run
  REQUIRE(r.at(4, kFrames - 1) == 0.5f);   // gate on, its gate-off still pending
  REQUIRE(r.io->counters().rewinds == 0);
  REQUIRE_FALSE(r.io->restartRequested());

  REQUIRE(r.io->renderRing(id).push(setCv(id, 8, 0.5f)));      // queued for the rewind cycle: discarded and counted
  REQUIRE(r.io->controlRing(id).push(setCv(id, 7, 0.5f)));
  r.sample = 0;                                                 // the device's sample time restarted
  r.run();
  CHECK(allChannelsZero(r));                                    // this very cycle renders zeros
  CHECK(r.io->epoch().generation == 0);
  CHECK(r.io->epoch().bufferFrames == 0);
  CHECK(r.io->restartRequested());
  CHECK(r.io->clockCount() == 0);
  IoCore::Counters n = r.io->counters();
  CHECK(n.rewinds == 1);
  CHECK(n.rewindDropped == 2);
  for (int i = 0; i < 25; ++i) {                                // passes 2000 on the new timeline: nothing old fires
    r.run();
    CHECK(allChannelsZero(r));
  }
  CHECK(r.io->counters().rewinds == 1);                         // a forward timeline again: counted once
  CHECK(r.io->epoch().generation == 0);                         // the io thread never reopens it

  // Main restarts (here: a new epoch, as Bridge::serviceRestart's start publishes) and the instance re-sends its
  // configuration for the new generation: the clock runs on the new timeline.
  constexpr uint32_t kNewGen = kGen + 1;
  r.io->publishEpoch(kNewGen, kFrames);
  Command stale = setCv(id, 8, 0.5f);                           // still stamped with the old generation: dropped
  REQUIRE(r.io->renderRing(id).push(stale));
  Command ports = clockPorts(id);
  ports.generation = kNewGen;
  Command t = transport(id, true, r.sample);
  t.generation = kNewGen;
  REQUIRE(r.io->controlRing(id).push(ports));
  REQUIRE(r.io->renderRing(id).push(t));
  r.run();
  CHECK(r.io->clockCount() == 1);
  CHECK(r.at(0, 0) == 0.5f);   // tick 0 at once
  CHECK(r.at(1, 0) == 0.5f);   // run
  CHECK(r.allZero(7));
  n = r.io->counters();
  CHECK(n.rewinds == 1);
  CHECK(n.rewindDropped == 2);   // only the rewind cycle's drain counts there
  r.io->reclaim();               // the stop side clears the request
  CHECK_FALSE(r.io->restartRequested());
}

TEST_CASE("io core: forward cycles, a forward jump and a repeated sample are not rewinds") {
  Rig r;
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->renderRing(id).push(setCv(id, 1, 0.5f)));
  r.run();
  r.run();
  r.sample += 1'000'000;   // a forward discontinuity: the anchor and renderer cope (late deadlines), no restart
  r.run();
  r.sample -= kFrames;     // the same outputSample again: not below the last one
  r.run();
  CHECK(r.at(0, kFrames - 1) == 0.5f);
  CHECK(r.io->counters().rewinds == 0);
  CHECK_FALSE(r.io->restartRequested());
  CHECK(r.io->epoch().generation == kGen);
}

TEST_CASE("io core: a backward cycle with invalid timestamps only resets the anchor") {
  Rig r;
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->renderRing(id).push(setCv(id, 1, 0.5f)));
  const CycleInfo c1 = r.run();
  r.run();
  const int64_t resume = r.sample;
  Command a = setCv(id, 2, 0.5f);
  a.hostNanos = c1.cycleStartNanos + 10;   // inside the history, had the anchor not been reset
  REQUIRE(r.io->renderRing(id).push(a));
  r.sample = 0;
  r.run(false);                            // synthesised and backwards: neither triggers nor moves the rewind check
  CHECK(r.io->counters().unanchored == 1);
  CHECK(r.io->counters().rewinds == 0);
  CHECK_FALSE(r.io->restartRequested());
  CHECK(r.io->epoch().generation == kGen);
  CHECK(r.at(0, 0) == 0.5f);               // the levels stay
  r.sample = resume;                       // the valid timeline continues where it was
  r.run();
  CHECK(r.io->counters().rewinds == 0);
  CHECK(r.at(0, 0) == 0.5f);
}

TEST_CASE("io core: after a rewind the stop path still gets its silence acknowledgement") {
  Rig r;
  r.io->setOutputTiming(74, 100);
  r.io->allocate();
  r.run();                                    // a valid cycle
  REQUIRE_FALSE(r.io->restartRequested());
  r.sample = 0;
  r.run();                                    // the rewound cycle
  CHECK(r.io->restartRequested());            // raised in the very cycle that closes the epoch
  CHECK(r.io->epoch().generation == 0);
  r.io->setSilenced(true);                    // what Bridge::stopLocked() does while the device still runs
  r.run();
  CHECK(r.io->silencePresentedNanos() != 0);  // the reset did not lose the silence request
  for (int ch = 0; ch < kChans; ++ch) CHECK(r.allZero(ch));
}

TEST_CASE("io core: a buffer-size republish never reopens an epoch the io thread closed") {
  Rig r;
  CHECK(r.io->republishBufferFrames(kGen, 256));
  CHECK(r.io->epoch().generation == kGen);
  CHECK(r.io->epoch().bufferFrames == 256);
  CHECK_FALSE(r.io->republishBufferFrames(kGen + 1, 128));   // another generation: unchanged
  CHECK(r.io->epoch().bufferFrames == 256);
  r.run();
  r.sample = 0;
  r.run();                                                   // rewind: closed
  REQUIRE(r.io->epoch().generation == 0);
  CHECK_FALSE(r.io->republishBufferFrames(kGen, 512));
  CHECK(r.io->epoch().generation == 0);
  CHECK(r.io->epoch().bufferFrames == 0);
  CHECK_FALSE(r.io->republishBufferFrames(0, 512));
  r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});   // a new start clears the request
  CHECK_FALSE(r.io->restartRequested());
}

// ---- The render ring's ClockConfig is authoritative; ClockPorts only bootstraps (io_core.h) ----

static Command clockConfig(uint32_t id, double widthMs, int64_t dueSample) {
  Command c = cmd(id, CommandType::ClockConfig);
  c.rate = ClockRate::Sixteenth;
  c.pulseWidthMs = widthMs;
  c.dueSample = dueSample;
  return c;
}

static Command clockPorts16(uint32_t id, double widthMs) {
  Command c = clockPorts(id);
  c.rate = ClockRate::Sixteenth;
  c.pulseWidthMs = widthMs;
  return c;
}

// Runs `cycles` cycles and returns the lengths of `ch`'s high runs across them, in order (channel 0 = ES-8 out 1,
// the clock port). At 120 BPM a sixteenth is 6000 frames (the width cap is 2999), so 14 cycles (7168 frames) hold
// two whole pulses of up to 20 ms (960 frames), well inside the renderer's 12000-frame liveness window.
static std::vector<int> clockPulses(Rig& r, int cycles, int ch = 0) {
  std::vector<float> all;
  for (int i = 0; i < cycles; ++i) {
    r.run();
    all.insert(all.end(), r.buf[size_t(ch)].begin(), r.buf[size_t(ch)].end());
  }
  std::vector<int> runs;
  int len = 0;
  for (float v : all) {
    if (v != 0.f) { ++len; continue; }
    if (len > 0) runs.push_back(len);
    len = 0;
  }
  if (len > 0) runs.push_back(len);
  return runs;
}

TEST_CASE("io core: a claim drained a cycle after a newer ClockConfig keeps the ClockConfig's width (delayed claim)") {
  Rig r;
  const uint32_t id = r.io->allocate();
  r.run();
  // The render thread sends 20 ms (the user changed the width) and records it as sent; the io thread drains it
  // while the instance has no clock entry yet, so the renderer ignores it.
  REQUIRE(r.io->renderRing(id).push(clockConfig(id, 20.0, r.sample)));
  r.run();
  CHECK(r.io->clockCount() == 0);
  // Main's claim, built from the parameters before the change, arrives one cycle later.
  REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  const std::vector<int> pulses = clockPulses(r, 14);
  CHECK(r.io->clockCount() == 1);
  REQUIRE(pulses.size() >= 2);
  CHECK(pulses[0] == 960);   // 20 ms at 48 kHz, not 5 ms (240)
  CHECK(pulses[1] == 960);
}

TEST_CASE("io core: a claim several cycles after the ClockConfig still takes the cached width and rate") {
  Rig r;
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->renderRing(id).push(clockConfig(id, 20.0, r.sample)));
  for (int i = 0; i < 5; ++i) r.run();
  Command claim = clockPorts16(id, 5.0);
  claim.rate = ClockRate::Quarter;   // stale rate too: the cached Sixteenth wins
  REQUIRE(r.io->controlRing(id).push(claim));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  const std::vector<int> pulses = clockPulses(r, 14);
  REQUIRE(pulses.size() >= 2);   // a quarter-note clock would give one pulse in 7168 frames
  CHECK(pulses[0] == 960);
}

TEST_CASE("io core: a ClockConfig and a claim in the same cycle: the ClockConfig wins either way") {
  Rig r;
  const uint32_t id = r.io->allocate();
  r.run();
  REQUIRE(r.io->renderRing(id).push(clockConfig(id, 20.0, r.sample)));
  REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  const std::vector<int> pulses = clockPulses(r, 14);
  REQUIRE(pulses.size() >= 2);
  CHECK(pulses[0] == 960);
}

TEST_CASE("io core: a claim with no ClockConfig drained before keeps its own width (bootstrap)") {
  Rig r;
  const uint32_t id = r.io->allocate();
  r.run();
  REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  const std::vector<int> pulses = clockPulses(r, 14);
  REQUIRE(pulses.size() >= 2);
  CHECK(pulses[0] == 240);
}

TEST_CASE("io core: a ClockConfig after the claim applies as before") {
  Rig r;
  const uint32_t id = r.io->allocate();
  r.run();
  REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  std::vector<int> pulses = clockPulses(r, 2);
  REQUIRE(pulses.size() == 1);
  CHECK(pulses[0] == 240);
  REQUIRE(r.io->renderRing(id).push(clockConfig(id, 10.0, r.sample)));
  pulses = clockPulses(r, 12);   // the tick at 6000 frames
  REQUIRE(pulses.size() == 1);
  CHECK(pulses[0] == 480);
}

TEST_CASE("io core: a port change after a ClockConfig keeps the ClockConfig's width") {
  Rig r;
  const uint32_t id = r.io->allocate();
  r.run();
  REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
  r.run();
  REQUIRE(r.io->renderRing(id).push(clockConfig(id, 10.0, r.sample)));
  r.run();
  Command move = clockPorts16(id, 5.0);   // built from the parameters before the 10 ms change
  move.port = out(4);
  REQUIRE(r.io->controlRing(id).push(move));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  const std::vector<int> pulses = clockPulses(r, 14, 3);
  REQUIRE(pulses.size() >= 2);
  CHECK(pulses[0] == 480);
  CHECK(pulses[1] == 480);
}

// Each path that clears the cache is tested alone, so removing its clear fails exactly its own subcase: prepare()
// (no reclaim before it), reclaim() on a live slot, the io thread's retirement acknowledgement (observed before
// main frees the slot) and freeSlot() (through release(), which no io cycle and no prepare touch). The retirement
// acknowledged while running goes through both the acknowledgement and freeSlot(): end to end, either clear covers it.
TEST_CASE("io core: the cached ClockConfig is cleared by a retirement, a release, prepare and reclaim") {
  auto claimAfterCachedConfig = [](Rig& r, uint32_t id) {
    REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
    REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
    return clockPulses(r, 14);
  };
  SUBCASE("the io thread's retirement acknowledgement (zombie, before main frees the slot)") {
    Rig r;
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->renderRing(id).push(clockConfig(id, 20.0, r.sample)));
    r.run();
    REQUIRE(r.io->configCached(id));
    CHECK_FALSE(r.io->retire(id, 1ms));   // no io cycle within the timeout: a zombie, still Retiring
    REQUIRE(r.io->configCached(id));
    r.run();                               // a late io cycle acknowledges; main has not freed the slot
    CHECK_FALSE(r.io->isLive(id));
    CHECK_FALSE(r.io->configCached(id));
  }
  SUBCASE("retire acknowledged while running (acknowledgement and freeSlot, end to end)") {
    Rig r;
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->renderRing(id).push(clockConfig(id, 20.0, r.sample)));
    r.run();
    std::atomic<bool> stop{false};
    std::thread io([&] {
      while (!stop.load(std::memory_order_acquire)) {
        r.run();
        std::this_thread::sleep_for(200us);
      }
    });
    CHECK(r.io->retire(id, IoCore::retireTimeout(kFrames, kRate)));
    stop.store(true, std::memory_order_release);
    io.join();
    const uint32_t fresh = r.io->allocate();
    REQUIRE((fresh & 15u) == (id & 15u));
    const std::vector<int> pulses = claimAfterCachedConfig(r, fresh);
    REQUIRE(!pulses.empty());
    CHECK(pulses[0] == 240);
  }
  SUBCASE("reclaim keeps the slot live but forgets the cache") {
    Rig r;
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->renderRing(id).push(clockConfig(id, 20.0, r.sample)));
    r.run();
    r.io->reclaim();
    r.io->publishEpoch(kGen, kFrames);
    const std::vector<int> pulses = claimAfterCachedConfig(r, id);
    REQUIRE(!pulses.empty());
    CHECK(pulses[0] == 240);
  }
  SUBCASE("prepare alone") {
    Rig r;
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->renderRing(id).push(clockConfig(id, 20.0, r.sample)));
    r.run();
    REQUIRE(r.io->configCached(id));
    r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});   // no reclaim first: only prepare's clear
    r.io->publishEpoch(kGen, kFrames);
    const std::vector<int> pulses = claimAfterCachedConfig(r, id);
    REQUIRE(!pulses.empty());
    CHECK(pulses[0] == 240);
  }
  SUBCASE("freeSlot, through release") {
    Rig r;
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->renderRing(id).push(clockConfig(id, 20.0, r.sample)));
    r.run();
    r.io->release(id);
    const uint32_t fresh = r.io->allocate();
    REQUIRE((fresh & 15u) == (id & 15u));
    const std::vector<int> pulses = claimAfterCachedConfig(r, fresh);
    REQUIRE(!pulses.empty());
    CHECK(pulses[0] == 240);
  }
}

TEST_CASE("io core: a ClockConfig the anchor cannot map is applied at once, not dropped (host time too old)") {
  Rig r;
  const uint32_t id = r.io->allocate();
  const CycleInfo c0 = r.run();
  REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  std::vector<int> pulses = clockPulses(r, 10);   // the tick at 0, 5 ms
  REQUIRE(pulses.size() == 1);
  CHECK(pulses[0] == 240);
  REQUIRE(r.io->clockCount() == 1);
  // The producer recorded this 10 ms config as sent; its host time is older than the anchor's 8-cycle history.
  Command cfg = clockConfig(id, 10.0, 0);
  cfg.hostNanos = c0.cycleStartNanos + 10;
  REQUIRE(r.io->renderRing(id).push(cfg));
  pulses = clockPulses(r, 4);   // the tick at 6000 frames
  REQUIRE(pulses.size() == 1);
  CHECK(pulses[0] == 480);
  CHECK(r.io->counters().unanchored == 0);
}

TEST_CASE("io core: a stale claim and a newer ClockConfig in one cycle with invalid timestamps: the ClockConfig wins") {
  Rig r;
  const uint32_t id = r.io->allocate();
  r.run();
  // Same cycle: main's claim built from the old 5 ms, the render thread's 20 ms config (recorded as sent). The
  // cycle's timestamps are synthesised, so the anchor forgets every cycle and cannot map the config's hostNanos.
  REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
  Command cfg = clockConfig(id, 20.0, 0);
  cfg.hostNanos = r.nanos;
  REQUIRE(r.io->renderRing(id).push(cfg));
  r.run(false);
  REQUIRE(r.io->clockCount() == 1);
  // Later cycles are valid and carry only Transports.
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  const std::vector<int> pulses = clockPulses(r, 14);
  REQUIRE(pulses.size() >= 2);
  CHECK(pulses[0] == 960);   // 20 ms at 48 kHz, not the claim's bootstrap 5 ms (240)
  CHECK(pulses[1] == 960);
  CHECK(r.io->counters().unanchored == 0);
}

// An older ClockConfig anchored into the next cycle (split offset 500 plus the trim) must not land after a newer
// one that a cycle with invalid timestamps applied at once: every ClockConfig applies at drain time, never queued.
TEST_CASE("io core: an older ClockConfig anchored into the next cycle never overrides a newer one applied at once") {
  for (const int trim : {37, 0}) {
    CAPTURE(trim);
    Rig r(trim);
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->controlRing(id).push(clockPorts16(id, 5.0)));
    r.run();
    REQUIRE(r.io->clockCount() == 1);
    // Cycle S (valid): the older 5 ms config, rendered by the host in S at split offset 500. Anchored it would be
    // due at S + 500 + trim: with trim +37 that is 25 frames into the next cycle.
    Command older = clockConfig(id, 5.0, 0);
    older.hostNanos = r.nanos + 10;
    older.cycleOffset = 500;
    REQUIRE(r.io->renderRing(id).push(older));
    r.run();
    // Cycle S + 512 (synthesised timestamps): the newer 20 ms config, which the producer records as sent.
    Command newer = clockConfig(id, 20.0, 0);
    newer.hostNanos = r.nanos + 10;
    REQUIRE(r.io->renderRing(id).push(newer));
    r.run(false);
    // Later cycles are valid and carry only Transports.
    REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
    const std::vector<int> pulses = clockPulses(r, 14);
    REQUIRE(pulses.size() >= 2);
    CHECK(pulses[0] == 960);   // 20 ms at 48 kHz, not the older 5 ms (240)
    CHECK(pulses[1] == 960);
  }
}

// ---- M2: several clock entries, leases, suspension silencing (Task 7) ----

TEST_CASE("io core: a suspended slot is silenced every cycle: its gates go low, its CVs hold, its deadlines drop; a gate pushed after the lift lands") {
  Rig r;
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->renderRing(id).push(setCv(id, 1, 0.4f)));
  Command g = cmd(id, CommandType::SetGate); g.port = out(2); g.value = 1.f;
  REQUIRE(r.io->renderRing(id).push(g));
  r.run();
  CHECK(r.at(0, kFrames - 1) == 0.4f);
  CHECK(r.at(1, kFrames - 1) == 0.5f);
  r.io->setSuspended(id, true);
  Command later = setCv(id, 1, 0.9f);
  later.dueSample = r.sample + 2 * kFrames;   // a deadline two cycles out: dropped by the silencing
  REQUIRE(r.io->renderRing(id).push(later));
  r.run();
  CHECK(r.at(0, kFrames - 1) == 0.4f);   // the CV holds
  CHECK(r.at(1, 0) == 0.f);              // the gate is low from the first silenced cycle
  r.run();
  r.run();
  CHECK(r.at(0, kFrames - 1) == 0.4f);   // the 0.9 never landed
  Command again = setCv(id, 1, 0.8f);
  again.dueSample = r.sample + kFrames;   // a second deadline pushed during a later suspended cycle: silenced as well
  REQUIRE(r.io->renderRing(id).push(again));
  r.run(); r.run(); r.run();
  CHECK(r.at(0, kFrames - 1) == 0.4f);   // the 0.8 never landed: silenceInstance runs every cycle
  r.io->setSuspended(id, false);
  Command g2 = cmd(id, CommandType::SetGate); g2.port = out(2); g2.value = 1.f;
  REQUIRE(r.io->renderRing(id).push(g2));
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);
}

TEST_CASE("io core: a calibration level popped while the slot is suspended is discarded; other control commands drain as before") {
  // M3: the calibrator's levels ride the control ring flagged kSetCvCalibration. A suspension holds CV levels, so a
  // level queued before an export or a deactivation must not land behind it; the M2 test level still does.
  Rig r;
  const uint32_t id = r.io->allocate();
  Command level = setCv(id, 1, 0.3f);
  level.flags = kSetCvRaw | kSetCvCalibration;
  level.portMask = uint16_t(r.io->suspensions(id));   // main's stamp: never suspended yet
  REQUIRE(r.io->controlRing(id).push(level));
  r.run();
  CHECK(r.at(0, 0) == 0.3f);   // applied at the cycle's first sample, as any control SetCv
  Command queued = level;
  queued.value = 0.6f;
  REQUIRE(r.io->controlRing(id).push(queued));   // pushed before the suspension, popped after it
  CHECK_FALSE(r.io->suspended(id));
  r.io->setSuspended(id, true);
  CHECK(r.io->suspended(id));                     // what the plug-in reads before it starts or continues a run
  CHECK(r.io->suspensions(id) == 1);
  CHECK_FALSE(r.io->suspended(0));
  CHECK(r.io->suspensions(0) == 0);
  Command test = setCv(id, 2, 0.2f);
  test.flags = kSetCvRaw;                        // the Calibrate page's test level: unflagged, drained as before
  REQUIRE(r.io->controlRing(id).push(test));
  r.run();
  CHECK(r.at(0, 0) == 0.3f);                     // the 0.6 never lands; the suspension holds the 0.3
  CHECK(r.at(0, kFrames - 1) == 0.3f);
  CHECK(r.at(1, 0) == 0.2f);                     // the unflagged level applied, then held
  r.run();
  CHECK(r.at(0, kFrames - 1) == 0.3f);
  r.io->setSuspended(id, false);                 // lifted: a level pushed now lands
  CHECK_FALSE(r.io->suspended(id));
  Command after = level;
  after.value = 0.5f;
  after.portMask = uint16_t(r.io->suspensions(id));   // stamped after the lift
  REQUIRE(r.io->controlRing(id).push(after));
  r.run();
  CHECK(r.at(0, 0) == 0.5f);
}

TEST_CASE("io core: a calibration level stamped before a suspension lifted before the drain is discarded") {
  // M3 (Codex round 3): a suspension shorter than an io cycle (an export's or a deactivation's, lifted by the next
  // real-time block before this thread drains) leaves no flag to see, but the count moved since main stamped the level.
  Rig r;
  const uint32_t id = r.io->allocate();
  Command level = setCv(id, 1, 0.3f);
  level.flags = kSetCvRaw | kSetCvCalibration;
  level.portMask = uint16_t(r.io->suspensions(id));
  REQUIRE(r.io->controlRing(id).push(level));
  r.run();
  CHECK(r.at(0, 0) == 0.3f);
  Command queued = level;
  queued.value = 0.6f;
  queued.portMask = uint16_t(r.io->suspensions(id));   // stamped and queued ...
  REQUIRE(r.io->controlRing(id).push(queued));
  r.io->setSuspended(id, true);                        // ... then suspended ...
  r.io->setSuspended(id, false);                       // ... and lifted before the next drain
  CHECK_FALSE(r.io->suspended(id));
  CHECK(r.io->suspensions(id) == 1);
  r.run();
  CHECK(r.at(0, 0) == 0.3f);                           // the 0.6 never lands
  CHECK(r.at(0, kFrames - 1) == 0.3f);
  Command fresh = level;
  fresh.value = 0.5f;
  fresh.portMask = uint16_t(r.io->suspensions(id));    // a level stamped after the lift lands
  REQUIRE(r.io->controlRing(id).push(fresh));
  r.run();
  CHECK(r.at(0, 0) == 0.5f);
}

TEST_CASE("io core: a calibration level stamped after the suspension counted and popped while suspended is discarded") {
  // The flag's half of the discard (task 8 review M1): the stamp matches the count, so only the suspension flag
  // keeps the level off the port; once lifted, a level stamped again lands.
  Rig r;
  const uint32_t id = r.io->allocate();
  Command level = setCv(id, 1, 0.3f);
  level.flags = kSetCvRaw | kSetCvCalibration;
  level.portMask = uint16_t(r.io->suspensions(id));
  REQUIRE(r.io->controlRing(id).push(level));
  r.run();
  CHECK(r.at(0, 0) == 0.3f);
  r.io->setSuspended(id, true);
  REQUIRE(r.io->suspensions(id) == 1);
  Command during = level;
  during.value = 0.6f;
  during.portMask = uint16_t(r.io->suspensions(id));   // stamped after the count moved: the stamp alone passes it
  REQUIRE(r.io->controlRing(id).push(during));
  r.run();
  CHECK(r.at(0, 0) == 0.3f);                           // the 0.6 never lands
  CHECK(r.at(0, kFrames - 1) == 0.3f);
  r.io->setSuspended(id, false);
  Command after = level;
  after.value = 0.5f;
  after.portMask = uint16_t(r.io->suspensions(id));    // re-stamped after the lift (still 1)
  REQUIRE(r.io->controlRing(id).push(after));
  r.run();
  CHECK(r.at(0, 0) == 0.5f);
}

TEST_CASE("io core: a calibration level queued, then invalidated, then drained is discarded; one stamped after the invalidation lands") {
  // M3 (Codex Phase B interleave, item 1): Cancel joins the worker and stops the capture but leaves the generation,
  // the revision and the suspension count as they were, so a level already on the control ring would still land.
  // The abort first invalidates the slot's calibration levels; the io thread drops one whose stamp is stale.
  Rig r;
  const uint32_t id = r.io->allocate();
  CHECK(r.io->calibrationInvalidations(id) == 0);
  Command level = setCv(id, 1, 0.3f);
  level.flags = kSetCvRaw | kSetCvCalibration;
  level.portMask = uint16_t(r.io->suspensions(id));
  level.invalidationStamp = r.io->calibrationInvalidations(id);
  REQUIRE(r.io->controlRing(id).push(level));
  r.run();
  CHECK(r.at(0, 0) == 0.3f);
  Command queued = level;
  queued.value = 0.6f;   // stamped and queued under the run ...
  REQUIRE(r.io->controlRing(id).push(queued));
  r.io->invalidateCalibrationLevels(id);   // ... then the abort, before the next drain
  CHECK(r.io->calibrationInvalidations(id) == 1);
  CHECK(r.io->suspensions(id) == 0);       // nothing else moved: the generation, the revision and the suspension stamp still match
  Command test = setCv(id, 2, 0.2f);
  test.flags = kSetCvRaw;                  // an unflagged level (stamp 0, the default) is not a calibration level: it drains
  REQUIRE(r.io->controlRing(id).push(test));
  r.run();
  CHECK(r.at(0, 0) == 0.3f);               // the 0.6 never lands
  CHECK(r.at(0, kFrames - 1) == 0.3f);
  CHECK(r.at(1, 0) == 0.2f);
  Command fresh = level;
  fresh.value = 0.5f;
  fresh.invalidationStamp = r.io->calibrationInvalidations(id);   // a new run's level, stamped after the invalidation
  REQUIRE(r.io->controlRing(id).push(fresh));
  r.run();
  CHECK(r.at(0, 0) == 0.5f);
  r.io->invalidateCalibrationLevels(id);   // twice before a drain: still stale
  r.io->invalidateCalibrationLevels(id);
  Command twice = fresh;
  twice.value = 0.7f;
  REQUIRE(r.io->controlRing(id).push(twice));   // stamped 1, the count is 3
  r.run();
  CHECK(r.at(0, kFrames - 1) == 0.5f);
  // Id 0 is inert; a stale id reads 0.
  r.io->invalidateCalibrationLevels(0);
  CHECK(r.io->calibrationInvalidations(0) == 0);
  const uint32_t other = r.io->allocate();
  CHECK(r.io->calibrationInvalidations(other) == 0);   // per slot
  r.io->release(id);
  CHECK(r.io->calibrationInvalidations(id) == 0);
}

TEST_CASE("io core: the calibration invalidation count survives a stop and a start; a level stamped before them stays stale") {
  // The count is never reset (prepare, reclaim): a reset could bring it back to an old stamp's value.
  Rig r;
  const uint32_t id = r.io->allocate();
  r.io->invalidateCalibrationLevels(id);
  REQUIRE(r.io->calibrationInvalidations(id) == 1);
  r.io->reclaim();
  r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
  r.io->publishEpoch(kGen, kFrames);
  CHECK(r.io->calibrationInvalidations(id) == 1);
  Command stale = setCv(id, 1, 0.6f);
  stale.flags = kSetCvRaw | kSetCvCalibration;
  stale.portMask = uint16_t(r.io->suspensions(id));
  stale.invalidationStamp = 0;   // stamped before the invalidation
  REQUIRE(r.io->controlRing(id).push(stale));
  r.run();
  CHECK(r.allZero(0));
  Command fresh = stale;
  fresh.value = 0.4f;
  fresh.invalidationStamp = r.io->calibrationInvalidations(id);
  REQUIRE(r.io->controlRing(id).push(fresh));
  r.run();
  CHECK(r.at(0, 0) == 0.4f);
}

TEST_CASE("io core: with a running io thread, no calibration level stamped before an invalidation lands in a cycle that began after it") {
  // Main pushes stamped levels and invalidates every few pushes; the io thread reads the count before each cycle. A
  // level applied in that cycle (the channel's last frame changed) must carry at least that count: everything popped
  // after the read was stamped after the invalidations it saw, or is dropped. Without the discard, a level queued
  // before an invalidation lands after it. Also a TSan case for the counter.
  Rig r;
  const uint32_t id = r.io->allocate();
  constexpr int kLevels = 20000;
  std::vector<uint32_t> stamps(kLevels, 0);   // written before the push, read by the io thread after the level applied
  std::atomic<bool> done{false};
  std::atomic<int> violations{0}, applied{0};
  std::thread io([&] {
    float last = 0.f;
    for (;;) {
      const bool finished = done.load(std::memory_order_acquire);
      const uint32_t seen = r.io->calibrationInvalidations(id);
      r.run();
      const float v = r.at(0, kFrames - 1);
      if (v != last) {
        const int idx = int(v * 65536.f + 0.5f) - 1;
        if (idx < 0 || idx >= kLevels || stamps[size_t(idx)] < seen) violations.fetch_add(1, std::memory_order_relaxed);
        applied.fetch_add(1, std::memory_order_relaxed);
        last = v;
      }
      if (finished) break;   // one full cycle after the producer finished: its last push is drained
      std::this_thread::sleep_for(50us);
    }
  });
  for (int i = 0; i < kLevels; ++i) {
    Command c = setCv(id, 1, float(i + 1) / 65536.f);   // exact in a float: the level names its push
    c.flags = kSetCvRaw | kSetCvCalibration;
    c.portMask = uint16_t(r.io->suspensions(id));
    c.invalidationStamp = r.io->calibrationInvalidations(id);
    stamps[size_t(i)] = c.invalidationStamp;
    while (!r.io->controlRing(id).push(c)) std::this_thread::yield();
    if (i % 7 == 6) r.io->invalidateCalibrationLevels(id);   // the level just pushed may still be queued
  }
  done.store(true, std::memory_order_release);
  io.join();
  CHECK(violations.load() == 0);
  CHECK(applied.load() > 0);
}

TEST_CASE("io core: a SetLease on the control ring zeroes the levels the instance still owns on the ports that leave it, before the next render") {
  Rig r;
  const uint32_t a = r.io->allocate();
  const uint32_t b = r.io->allocate();
  Command lease = cmd(a, CommandType::SetLease); lease.ports = maskPorts(0x0003); lease.revision = 1;   // outs 1, 2
  REQUIRE(r.io->controlRing(a).push(lease));
  Command c1 = setCv(a, 1, 0.4f); c1.revision = 1;
  Command c2 = setCv(a, 2, 0.4f); c2.revision = 1;
  REQUIRE(r.io->renderRing(a).push(c1));
  REQUIRE(r.io->renderRing(a).push(c2));
  REQUIRE(r.io->renderRing(b).push(setCv(b, 2, 0.7f)));   // b's ring drains after a's, but out 2 is leased to a: fenced
  r.run();
  CHECK(r.at(0, 0) == 0.4f);
  CHECK(r.at(1, 0) == 0.4f);
  CHECK(r.io->counters().fenced == 1);
  CHECK(r.io->counters().refused == 0);
  CHECK(r.io->leaseRevision(a) == 1);
  CHECK(r.io->leaseRevision(b) == 0);
  lease.ports = maskPorts(0); lease.revision = 2;                   // a gives both up
  REQUIRE(r.io->controlRing(a).push(lease));
  REQUIRE(r.io->renderRing(b).push(setCv(b, 2, 0.7f)));   // same cycle: the control ring drains first, b's level lands
  r.run();
  CHECK(r.at(0, 0) == 0.f);
  CHECK(r.at(1, 0) == 0.7f);
  CHECK(r.io->leaseRevision(a) == 2);
}

TEST_CASE("io core: a Silence on the render ring lowers what the commands before it set and drops a gate due later") {
  Rig r;
  const uint32_t id = r.io->allocate();
  Command g = cmd(id, CommandType::SetGate); g.port = out(2); g.value = 1.f;
  REQUIRE(r.io->renderRing(id).push(g));
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);
  Command later = cmd(id, CommandType::SetGate); later.port = out(3); later.value = 1.f;
  later.dueSample = r.sample + 2 * kFrames;                // a gate pushed before the suspension, due two cycles out
  REQUIRE(r.io->renderRing(id).push(later));
  REQUIRE(r.io->renderRing(id).push(cmd(id, CommandType::Silence)));   // the lift's first block, in ring order after it
  r.run(); r.run(); r.run();
  CHECK(r.at(1, kFrames - 1) == 0.f);                     // out 2 went low with the Silence
  CHECK(r.at(2, kFrames - 1) == 0.f);                     // out 3 never rose: the Silence dropped it
  CHECK(r.io->counters().dropped == 0);                   // applied at the drain, never queued (the renderer refuses a queued Silence)
}

TEST_CASE("io core: a Silence is applied in ring order within one drain: a gate before it is dropped, a gate after it lands") {
  Rig r;
  const uint32_t id = r.io->allocate();
  Command a = cmd(id, CommandType::SetGate); a.port = out(2); a.value = 1.f;
  a.dueSample = r.sample + 2 * kFrames;                    // port A, due two cycles out: still pending at the Silence
  Command b = cmd(id, CommandType::SetGate); b.port = out(3); b.value = 1.f;   // port B, due now
  REQUIRE(r.io->renderRing(id).push(a));
  REQUIRE(r.io->renderRing(id).push(cmd(id, CommandType::Silence)));
  REQUIRE(r.io->renderRing(id).push(b));
  for (int i = 0; i < 4; ++i) {
    r.run();
    CHECK(r.allZero(1));                                   // A never rises
    CHECK(r.at(2, kFrames - 1) == 0.5f);                   // B is high: the Silence did not drop what followed it
  }
  CHECK(r.io->counters().dropped == 0);
}

TEST_CASE("io core: leaseRevision and clockRevision read 0 for id 0 and for a stale id whose slot was reused") {
  Rig r;
  const uint32_t old = r.io->allocate();
  Command lease = cmd(old, CommandType::SetLease); lease.revision = 3; lease.ports = maskPorts(0x0007);
  REQUIRE(r.io->controlRing(old).push(lease));
  Command cp = clockPorts(old); cp.revision = 3;
  REQUIRE(r.io->controlRing(old).push(cp));
  r.run();
  REQUIRE(r.io->leaseRevision(old) == 3);
  REQUIRE(r.io->clockRevision(old) == 3);
  CHECK(r.io->leaseRevision(0) == 0);
  CHECK(r.io->clockRevision(0) == 0);
  r.io->release(old);
  const uint32_t fresh = r.io->allocate();
  REQUIRE(fresh != 0);
  REQUIRE(fresh != old);
  REQUIRE((fresh & 15u) == (old & 15u));                   // the same slot under a new id
  CHECK(r.io->leaseRevision(old) == 0);
  CHECK(r.io->clockRevision(old) == 0);
  CHECK(r.io->leaseRevision(0) == 0);
  CHECK(r.io->clockRevision(0) == 0);
  CHECK(r.io->leaseRevision(fresh) == 0);                  // its own values: none until granted
  CHECK(r.io->clockRevision(fresh) == 0);
  Command lease2 = cmd(fresh, CommandType::SetLease); lease2.revision = 5; lease2.ports = maskPorts(0x0007);
  REQUIRE(r.io->controlRing(fresh).push(lease2));
  Command cp2 = clockPorts(fresh); cp2.revision = 5;
  REQUIRE(r.io->controlRing(fresh).push(cp2));
  r.run();
  CHECK(r.io->leaseRevision(fresh) == 5);
  CHECK(r.io->clockRevision(fresh) == 5);
  CHECK(r.io->leaseRevision(old) == 0);
  CHECK(r.io->clockRevision(old) == 0);
}

TEST_CASE("io core: two instances run clocks; a claim that collides with another's ports is refused and counted") {
  Rig r;
  const uint32_t a = r.io->allocate();
  const uint32_t b = r.io->allocate();
  REQUIRE(r.io->controlRing(a).push(clockPorts(a)));   // outs 1, 2, 3
  Command cb = clockPorts(b);
  cb.port = out(4); cb.port2 = out(5); cb.port3 = out(6);
  REQUIRE(r.io->controlRing(b).push(cb));
  r.run();
  CHECK(r.io->clockCount() == 2);
  REQUIRE(r.io->controlRing(b).push(clockPorts(b)));   // outs 1..3 again: a's ports
  r.run();
  CHECK(r.io->clockCount() == 2);
  CHECK(r.io->counters().refused == 1);
  REQUIRE(r.io->renderRing(a).push(transport(a, true, r.sample)));
  REQUIRE(r.io->renderRing(b).push(transport(b, true, r.sample)));
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);   // a's run line
  CHECK(r.at(4, kFrames - 1) == 0.5f);   // b's run line
}

TEST_CASE("io core: clockRevision reports the revision of the entry's last accepted ClockPorts; freeing the entry resets it") {
  Rig r;
  const uint32_t a = r.io->allocate();
  Command ca = clockPorts(a); ca.revision = 7;
  REQUIRE(r.io->controlRing(a).push(ca));
  r.run();
  CHECK(r.io->clockRevision(a) == 7);
  Command cb = clockPorts(r.io->allocate()); cb.port = out(1);   // another instance wants a's out 1: refused, a's revision stands
  REQUIRE(r.io->controlRing(cb.instanceId).push(cb));
  r.run();
  CHECK(r.io->clockRevision(a) == 7);
  CHECK(r.io->clockRevision(cb.instanceId) == 0);
  REQUIRE(r.io->controlRing(a).push(cmd(a, CommandType::ClockPorts)));   // flags 0: frees the entry
  r.run();
  CHECK(r.io->clockRevision(a) == 0);
  CHECK(r.io->clockCount() == 0);
}

TEST_CASE("io core: reclaim clears the published lease and clock revisions of a live slot") {
  Rig r;
  const uint32_t a = r.io->allocate();
  Command lease = cmd(a, CommandType::SetLease); lease.revision = 4; lease.ports = maskPorts(0x0007);   // outs 1, 2, 3
  REQUIRE(r.io->controlRing(a).push(lease));
  Command cp = clockPorts(a); cp.revision = 4;   // the fixture's clock ports are outs 1, 2, 3: inside the lease, the grant's revision
  REQUIRE(r.io->controlRing(a).push(cp));
  r.run();
  CHECK(r.io->leaseRevision(a) == 4);
  CHECK(r.io->clockRevision(a) == 4);
  r.io->reclaim();                               // the stop side: the renderer is reset, the live slot stays
  CHECK(r.io->leaseRevision(a) == 0);
  CHECK(r.io->clockRevision(a) == 0);
}

TEST_CASE("io core (v9): a DueHost command converts with the filtered device timeline; Cycle stamps keep the raw cycle") {
  // The rig's device: 512-frame cycles at 48 kHz, its output host time on a straight line. After 2 s the HAL stamps a late
  // anchor period: 16 cycles (8192 frames) whose outputHostNanos are 2 ms late. Raw stamps would put a command due on the
  // line 96 frames early; the filtered timeline keeps it within 3 frames.
  Rig r;
  const uint32_t id = r.io->allocate();
  for (int k = 0; k < 190; ++k) r.run();   // about 2 s: the filter is on the line
  for (int k = 0; k < 8; ++k) {
    CycleInfo c = r.next();
    c.outputHostNanos += 2'000'000;
    r.io->render(c, r.ptrs.data(), kChans);
  }
  CycleInfo n = r.next();
  const uint64_t lineHost = n.outputHostNanos;   // where n's first frame really plays
  n.outputHostNanos += 2'000'000;                // the ninth late cycle
  Command due = setCv(id, 1, 0.5f);
  due.timeBase = TimeBase::DueHost;
  due.hostNanos = lineHost + 6'250'000;          // 300 frames after n's first frame, on the line
  REQUIRE(r.io->renderRing(id).push(due));
  Command cyc = setCv(id, 2, 0.5f);              // the same-device path: host time of the block, cycle offset
  cyc.hostNanos = n.cycleStartNanos + 10;        // rendered during n: anchor = n.outputSample (raw)
  cyc.cycleOffset = 100;
  REQUIRE(r.io->renderRing(id).push(cyc));
  r.io->render(n, r.ptrs.data(), kChans);
  const int frame = r.firstFrameNot(0, 0.f);
  CHECK(frame >= 297);   // raw stamps: frame 204
  CHECK(frame <= 303);
  CHECK(r.firstFrameNot(1, 0.f) == 100);         // exactly as before v9
  const IoCore::Counters c = r.io->counters();
  CHECK(c.timelineOutliers == 9);
  CHECK(c.timelineReanchors == 0);
  CHECK(c.unanchored == 0);
}

TEST_CASE("io core (v9.2): the timeline filter's ready flag: false from prepare(), true after 1 s of valid cycles") {
  Rig r;   // 512-frame cycles at 48 kHz: 1 s is 94 cycles (93.75)
  CHECK_FALSE(r.io->timelineReadyFlag().load());
  for (int k = 0; k < 50; ++k) r.run();
  r.run(false);   // a cycle with synthesised stamps feeds nothing
  for (int k = 0; k < 43; ++k) r.run();
  CHECK_FALSE(r.io->timelineReadyFlag().load());
  r.run();        // the 94th valid cycle (the synthesised one advanced the line; ready counts valid cycles only)
  CHECK(r.io->timelineReadyFlag().load());
  r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
  CHECK_FALSE(r.io->timelineReadyFlag().load());
  // Phase D fixes B (Codex fixD #6): a synthesised cycle that closes the start's fast-down window before ready restarts
  // the warm-up: 93 valid cycles, then one without stamps (the window's 1 s is past): 94 valid cycles more to ready.
  for (int k = 0; k < 93; ++k) r.run();
  r.run(false);
  for (int k = 0; k < 93; ++k) r.run();
  CHECK_FALSE(r.io->timelineReadyFlag().load());
  r.run();
  CHECK(r.io->timelineReadyFlag().load());
}

TEST_CASE("phase D fixes (Codex gate D1 #1): a cycle without timestamps inside a late period keeps the line: no re-anchor, conversions on it") {
  // Codex's sequence: 48 kHz / 256-frame cycles, after warm-up a +2 ms late anchor period of 32 cycles whose 11th cycle
  // has no valid timestamps. Before the fix the filter re-anchored on the late stamp after the gap: a gate-on due at N + 80
  // converted after it and its gate-off due at N + 128 landed 96 frames early. Now the line runs on through the gap:
  // conversions after it are on the line (within 3 frames), the filter never re-anchors, and nothing is cut (nothing of
  // the instance was pending at the gap; phase D fixes D: a command pending across it would be cut).
  Rig r;
  const uint32_t id = r.io->allocate();
  constexpr int kF = 256;
  const uint64_t cycleNanos = kCycleNanos * kF / kFrames;
  for (int k = 0; k < 400; ++k) r.run(true, kF);   // about 2.1 s: ready, on the line
  const CycleInfo ref = r.next(true, kF);          // the line (true stamps) through this cycle
  r.io->render(ref, r.ptrs.data(), kChans);
  const auto hostOf = [&](int64_t sample) {
    return ref.outputHostNanos + uint64_t(std::llround(double(sample - ref.outputSample) * double(cycleNanos) / kF));
  };
  const int64_t n = ref.outputSample + 14 * kF;
  for (int k = 1; k <= 31; ++k) {
    CycleInfo c = r.next(k != 10, kF);
    c.outputHostNanos += 2'000'000;                // late (synthesised for the gap)
    const auto gate = [&](float v, int64_t at) {
      Command g = cmd(id, CommandType::SetGate);
      g.port = out(2);
      g.value = v;
      g.timeBase = TimeBase::DueHost;
      g.hostNanos = hostOf(at);
      REQUIRE(r.io->renderRing(id).push(g));
    };
    if (k == 11) gate(1.f, n + 80);
    if (k == 12) gate(0.f, n + 128);
    r.io->render(c, r.ptrs.data(), kChans);
    if (c.outputSample == n) {
      CHECK(r.at(1, 76) == 0.f);
      CHECK(r.at(1, 84) == 0.5f);    // on at N + 80 (the line within 3 frames)
      CHECK(r.at(1, 124) == 0.5f);
      CHECK(r.at(1, 132) == 0.f);    // off at N + 128
    }
  }
  CHECK(r.at(1, kF - 1) == 0.f);
  CHECK(r.io->counters().timelineReanchors == 0);
  CHECK(r.io->counters().cuts == 0);
  CHECK(r.io->counters().unanchored == 0);
}

namespace {
// Phase D fixes (G2): a DueHost gate command for out 2 at the host time of device sample `sample` on the rig's line.
struct DueRig : Rig {
  CycleInfo ref{};
  uint32_t id{0};
  DueRig() {
    id = io->allocate();
    for (int k = 0; k < 100; ++k) run();
    ref = run();   // the line through this cycle (the rig's stamps are on it)
  }
  uint64_t hostOf(int64_t s) const {
    return ref.outputHostNanos + uint64_t(std::llround(double(s - ref.outputSample) * double(kCycleNanos) / kFrames));
  }
  Command gate(bool on, int64_t s) const {   // stamped now: the instance's current cut generation (phase D fixes E)
    Command c = cmd(id, CommandType::SetGate);
    c.port = out(2);
    c.value = on ? 1.f : 0.f;
    c.timeBase = TimeBase::DueHost;
    c.hostNanos = hostOf(s);
    c.cutGeneration = uint16_t(io->cuts(id));
    return c;
  }
};
}  // namespace


TEST_CASE("phase D fixes D: a cycle without timestamps cuts an instance with DueHost commands drained or pending: nothing of it survives") {
  // T12-2 and Codex's v9.7 counter-example: an on pending for two buffers on, its off drained in a cycle without a valid
  // anchor. The cut discards both: the gate (high from an earlier note) goes low and never rises again; counted.
  for (const bool drained : {true, false}) {
    CAPTURE(drained);
    DueRig r;
    REQUIRE(r.io->renderRing(r.id).push(r.gate(true, r.sample + 10)));
    r.run();
    REQUIRE(r.at(1, kFrames - 1) == 0.5f);
    const int64_t onAt = r.sample + 2 * kFrames + 48;
    REQUIRE(r.io->renderRing(r.id).push(r.gate(false, r.sample + 3 * kFrames)));
    REQUIRE(r.io->renderRing(r.id).push(r.gate(true, onAt)));   // pending, a later rise
    r.run();
    if (drained) REQUIRE(r.io->renderRing(r.id).push(r.gate(false, onAt + 100)));
    r.run(false);                                                // the anomaly: the instance is cut
    CHECK(r.at(1, kFrames - 1) == 0.f);
    CHECK(r.io->cuts(r.id) == 1);
    CHECK(r.io->counters().cuts == 1);
    CHECK(r.io->counters().unanchored == (drained ? 1u : 0u));
    for (int k = 0; k < 6; ++k) { r.run(); CHECK(r.allZero(1)); }   // nothing converted before the cut rises later
    REQUIRE(r.io->renderRing(r.id).push(r.gate(true, r.sample + 10)));   // stamped after the cut: plays
    r.run();
    CHECK(r.at(1, kFrames - 1) == 0.5f);
  }
}

TEST_CASE("phase D fixes D, E (Codex fixD3 #2, fixD4 #3): a filter re-anchor would invert a gate pair; it cuts the instance instead") {
  // 48 kHz / 256: a persistent +2 ms host step at cycle 400 (the loop's first); about 1 s later the filter's step rule
  // re-anchors (cycle K). An on converted on the old line two cycles before (its deadline H = that cycle's output host
  // time + 16 ms) and its off drained in cycle K on the new line, due at H + 208333 ns. A model of the two conversions
  // (the io core's filter and hostToDeviceSample, fed the same cycles) shows the inversion without the cut: the off lands
  // before the on (gate high for good). With the cut neither applies: the gate stays low.
  constexpr int kF = 256;
  const auto cycleAt = [&](Rig& r, int k) {   // the rig's cycle k of the loop, stepped
    CycleInfo c = r.next(true, kF);
    (void)k;
    c.outputHostNanos += 2'000'000;
    return c;
  };
  int K = -1;   // the re-anchor cycle, from a dry run of the same rig
  {
    Rig dry;
    for (int k = 0; k < 400; ++k) dry.run(true, kF);
    const uint32_t before = dry.io->counters().timelineReanchors;
    for (int k = 0; k < 400 && K < 0; ++k) {
      dry.io->render(cycleAt(dry, k), dry.ptrs.data(), kChans);
      if (dry.io->counters().timelineReanchors > before) K = k;
    }
  }
  REQUIRE(K > 2);
  Rig r;
  const uint32_t id = r.io->allocate();
  TimelineFilter model;   // the io core's filter, fed the same cycles (prepare() reset it: a fresh one here)
  const auto feed = [&](const CycleInfo& c) {
    return model.update(TimelineInput{c.outputSample, c.outputHostNanos, uint32_t(c.frames), kRate, c.rateScalar});
  };
  for (int k = 0; k < 400; ++k) feed(r.run(true, kF));
  const auto gate = [&](float v, uint64_t host) {
    Command g = cmd(id, CommandType::SetGate);
    g.port = out(2);
    g.value = v;
    g.timeBase = TimeBase::DueHost;
    g.hostNanos = host;
    g.cutGeneration = uint16_t(r.io->cuts(id));
    REQUIRE(r.io->renderRing(id).push(g));
  };
  uint64_t H = 0;
  int64_t onDue = 0, offDue = 0;
  for (int k = 0; k <= K + 12; ++k) {
    const CycleInfo c = cycleAt(r, k);
    const TimelineOutput tl = feed(c);
    if (k == K - 2) {
      H = c.outputHostNanos + 16'000'000;
      gate(1.f, H);
      REQUIRE(hostToDeviceSample(c.outputSample, tl.hostNanos, kRate, tl.rateScalar, H, onDue));
    }
    if (k == K) {
      gate(0.f, H + 208'333);
      REQUIRE(hostToDeviceSample(c.outputSample, tl.hostNanos, kRate, tl.rateScalar, H + 208'333, offDue));
    }
    r.io->render(c, r.ptrs.data(), kChans);
    CHECK(r.allZero(1));
  }
  CHECK(offDue < onDue);   // the model: mixed lines invert the pair (Codex: 154971 then 154890)
  MESSAGE("on converted at " << onDue << " (old line), off at " << offDue << " (new line): " << (onDue - offDue) << " frames earlier");
  CHECK(r.io->cuts(id) == 1);
  CHECK(r.io->counters().unanchored == 1);   // the off, drained in the anomaly
}

TEST_CASE("phase D fixes D: a sample-time break restarts the line: an instance with commands pending from the old line is cut") {
  Rig r;
  const uint32_t id = r.io->allocate();
  constexpr int kF = 256;
  for (int k = 0; k < 400; ++k) r.run(true, kF);
  const CycleInfo c0 = r.run(true, kF);
  Command on = cmd(id, CommandType::SetGate);
  on.port = out(2);
  on.value = 1.f;
  on.timeBase = TimeBase::DueHost;
  on.hostNanos = c0.outputHostNanos + 16'000'000;
  REQUIRE(r.io->renderRing(id).push(on));
  r.run(true, kF);
  r.sample += 48;   // 48 frames skipped: the filter re-anchors at the next cycle
  for (int k = 0; k < 12; ++k) { r.run(true, kF); CHECK(r.allZero(1)); }
  CHECK(r.io->cuts(id) == 1);
}

TEST_CASE("phase D fixes D: a line restart with nothing pending cuts nothing; a cycle without timestamps and nothing pending neither") {
  DueRig r;
  r.run(false);
  r.run();
  CHECK(r.io->cuts(r.id) == 0);
  REQUIRE(r.io->renderRing(r.id).push(r.gate(true, r.sample + 10)));
  r.run();
  r.run();   // applied: nothing pending
  r.run(false);
  CHECK(r.io->cuts(r.id) == 0);
  CHECK(r.at(1, kFrames - 1) == 0.5f);   // a sounding gate is not an outstanding command: kept (the producer owns it)
}

TEST_CASE("phase D fixes D (the discard invariant; Codex fixD3 #1): a CV port turned gate is low after its queued low is discarded, whatever discards it") {
  // The instance drove out 2 as a CV at 5 V; its settings made out 2 a gate and its low is queued (due two buffers on).
  // Before it renders, the instance's commands are discarded: a Silence (a short bypass's lift), a cut, a timeline hold,
  // a freeze (a render-offline suspension). Each leaves out 2 low, not at 5 V.
  for (int how = 0; how < 4; ++how) {
    CAPTURE(how);
    DueRig r;
    REQUIRE(r.io->renderRing(r.id).push(setCv(r.id, 2, 0.5f)));
    r.run();
    REQUIRE(r.at(1, kFrames - 1) == 0.5f);
    REQUIRE(r.io->renderRing(r.id).push(r.gate(false, r.sample + 3 * kFrames)));
    r.run();   // converted: pending
    switch (how) {
      case 0: REQUIRE(r.io->renderRing(r.id).push(cmd(r.id, CommandType::Silence))); r.run(); break;
      case 1: r.run(false); CHECK(r.io->cuts(r.id) == 1); break;
      case 2: r.io->suspendTimeline(r.id, 1); r.run(); break;
      case 3: r.io->setSuspended(r.id, true); r.run(); break;
    }
    CHECK(r.at(1, kFrames - 1) == 0.f);
    if (how >= 2) r.io->setSuspended(r.id, false);
    r.run();
    r.run();
    CHECK(r.allZero(1));
  }
}

TEST_CASE("phase D fixes D: at a cut the instance's clock runs on from its last anchor until the liveness window, as through a timeline hold") {
  // The clock (outs 1-3) runs from Transports applied each cycle; a cut (a cycle without timestamps with a DueHost command
  // drained) drops nothing of the clock but its pending Transports: the pulses go on, the run line stays high; with no
  // Transport for 0.25 s (the renderer's liveness window) the clock stops, as it does through a long hold; the next
  // Transport after the producers' resync re-anchors it (the jump rule).
  DueRig r;
  Command cp = clockPorts(r.id);
  cp.rate = ClockRate::Ppqn24;   // a pulse every 1000 frames at 120 BPM
  REQUIRE(r.io->controlRing(r.id).push(cp));
  for (int k = 0; k < 10; ++k) {
    Command t = transport(r.id, true, r.sample);
    t.ppq = double(k) * kFrames * 120.0 / (60.0 * kRate);
    REQUIRE(r.io->renderRing(r.id).push(t));
    r.run();
  }
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);   // run
  Command g = r.gate(true, r.sample + 100);
  g.port = out(4);                          // a voice gate of its own, not a clock line
  REQUIRE(r.io->renderRing(r.id).push(g));
  r.run(false);
  REQUIRE(r.io->cuts(r.id) == 1);
  int pulses = 0;
  for (int k = 0; k < 20; ++k) {   // 213 ms: inside the liveness window
    r.run();
    CHECK(r.at(1, kFrames - 1) == 0.5f);   // the run line held: the clock was not stopped by the cut
    for (int f = 1; f < kFrames; ++f) pulses += r.at(0, f) > 0.f && r.at(0, f - 1) == 0.f;
  }
  CHECK(pulses >= 9);   // 24 ppqn at 120 BPM: 48 a second, ~10 in these 213 ms: the clock ran on after the cut
  for (int k = 0; k < 10; ++k) r.run();   // past 0.25 s without a Transport
  CHECK(r.at(1, kFrames - 1) == 0.f);     // stopped by the liveness window
}

TEST_CASE("phase D fixes E (Codex fixD4 #2): every discard lowers the ports the instance's current role makes gates, by the lease's identity") {
  // Codex's sequence: out 2 holds 5 V as a CV; a revision-2 grant makes it a voice gate and its low is pending; a
  // revision-3 grant keeps it a gate but drops that pending low (another revision); the instance is then cut (a DueHost
  // command pending across a cycle without timestamps). Neither a gate command nor the port's remembered kind names out 2
  // as a gate: only the grant's identity (SetGatePorts) does. Likewise a Silence, a timeline hold and a freeze.
  for (int how = 0; how < 4; ++how) {
    CAPTURE(how);
    DueRig r;
    const auto grant = [&](uint32_t rev, unsigned gates) {
      Command g = cmd(r.id, CommandType::SetGatePorts);
      g.revision = rev;
      g.ports = maskPorts(gates);
      REQUIRE(r.io->controlRing(r.id).push(g));
      Command l = cmd(r.id, CommandType::SetLease);
      l.revision = rev;
      l.ports = maskPorts(0x0f);   // outs 1-4
      REQUIRE(r.io->controlRing(r.id).push(l));
    };
    grant(1, 0);
    Command cv = setCv(r.id, 2, 0.5f);
    cv.revision = 1;
    REQUIRE(r.io->renderRing(r.id).push(cv));
    r.run();
    REQUIRE(r.at(1, kFrames - 1) == 0.5f);
    grant(2, 0x2);                                   // out 2 is a gate now
    Command low = r.gate(false, r.sample + 6 * kFrames);
    low.revision = 2;
    REQUIRE(r.io->renderRing(r.id).push(low));
    r.run();
    grant(3, 0x2);                                   // still a gate; the revision-2 low is dropped
    Command other = r.gate(true, r.sample + 8 * kFrames);
    other.port = out(4);                             // a DueHost command of revision 3, pending
    other.revision = 3;
    REQUIRE(r.io->renderRing(r.id).push(other));
    r.run();
    REQUIRE(r.at(1, kFrames - 1) == 0.5f);           // 5 V still: nothing has lowered it
    switch (how) {
      case 0: r.run(false); CHECK(r.io->cuts(r.id) == 1); break;
      case 1: { Command s = cmd(r.id, CommandType::Silence); REQUIRE(r.io->renderRing(r.id).push(s)); r.run(); break; }
      case 2: r.io->suspendTimeline(r.id, 1); r.run(); break;
      case 3: r.io->setSuspended(r.id, true); r.run(); break;
    }
    CHECK(r.at(1, kFrames - 1) == 0.f);
  }
}

TEST_CASE("phase D fixes E (Codex fixD4 #1): a command stamped before a cut and pushed after it is dropped by the cut generation") {
  // The interleaving, deterministically: the render thread reads the cut generation at its block's start and stamps a
  // gate-on, then pauses before pushing it; the io thread drains the block's earlier command in a cycle without
  // timestamps and cuts the instance (cuts moves); the render thread resumes and pushes the old gate-on; the next valid
  // cycle must not apply it (counted). A command stamped after the cut plays.
  DueRig r;
  Command pitch = setCv(r.id, 1, 0.3f);
  pitch.timeBase = TimeBase::DueHost;
  pitch.hostNanos = r.hostOf(r.sample + 3 * kFrames);
  pitch.cutGeneration = uint16_t(r.io->cuts(r.id));
  const Command stale = r.gate(true, r.sample + 3 * kFrames + 10);   // stamped now, pushed later
  REQUIRE(r.io->renderRing(r.id).push(pitch));
  r.run(false);                                                       // the cut
  REQUIRE(r.io->cuts(r.id) == 1);
  REQUIRE(r.io->renderRing(r.id).push(stale));                        // the paused producer resumes
  for (int k = 0; k < 6; ++k) { r.run(); CHECK(r.allZero(1)); }
  CHECK(r.io->counters().cutFenced == 1);
  REQUIRE(r.io->renderRing(r.id).push(r.gate(true, r.sample + 10)));  // stamped after the cut
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);
}

TEST_CASE("phase D fixes F (Codex fixD5 #2): through the io core, a cut, Silence or suspension of B leaves A's port while their leases overlap") {
  // A holds out 2 at 5 V (revision 3). B's grant making out 2 its gate drains first (B's slot comes first), A's shrink only
  // in a later cycle: the leases overlap. B is cut (a cycle without timestamps with a DueHost command drained), silenced
  // or suspended: out 2 keeps A's 5 V; after A's shrink drains out 2 is 0 (B's owed low).
  for (int how = 0; how < 3; ++how) {
    CAPTURE(how);
    Rig r;
    const uint32_t b = r.io->allocate();   // slot 0: drained first
    const uint32_t a = r.io->allocate();
    const auto grant = [&](uint32_t id, uint32_t rev, unsigned mask, unsigned gates) {
      Command g = cmd(id, CommandType::SetGatePorts);
      g.revision = rev;
      g.ports = maskPorts(gates);
      REQUIRE(r.io->controlRing(id).push(g));
      Command l = cmd(id, CommandType::SetLease);
      l.revision = rev;
      l.ports = maskPorts(mask);
      REQUIRE(r.io->controlRing(id).push(l));
    };
    grant(a, 3, 0b10, 0);
    Command cv = setCv(a, 2, 0.5f);
    cv.revision = 3;
    REQUIRE(r.io->renderRing(a).push(cv));
    grant(b, 1, 0b1000, 0b1000);           // B: out 4 to begin with
    for (int k = 0; k < 40; ++k) r.run();
    REQUIRE(r.at(1, kFrames - 1) == 0.5f);
    grant(b, 2, 0b1010, 0b1010);           // B takes out 2 as a gate: overlaps A's lease
    r.run();
    switch (how) {
      case 0: {
        Command g = cmd(b, CommandType::SetGate);
        g.port = out(4);
        g.value = 1.f;
        g.revision = 2;
        g.timeBase = TimeBase::DueHost;
        g.hostNanos = r.nanos + 30'000'000;
        REQUIRE(r.io->renderRing(b).push(g));
        r.run(false);
        CHECK(r.io->cuts(b) == 1);
        break;
      }
      case 1: REQUIRE(r.io->renderRing(b).push(cmd(b, CommandType::Silence))); r.run(); break;
      case 2: r.io->setSuspended(b, true); r.run(); break;
    }
    CHECK(r.at(1, kFrames - 1) == 0.5f);   // A's level untouched
    r.run();
    CHECK(r.at(1, kFrames - 1) == 0.5f);
    grant(a, 4, 0, 0);                     // A's shrink drains
    r.run();
    CHECK(r.at(1, kFrames - 1) == 0.f);
    if (how == 2) r.io->setSuspended(b, false);
  }
}

// ---- M7 Task 15c (S12-B; Codex rounds 1 and 2 on v9.14): every cut classified on the io thread, at the cut ----

namespace {

// The record's identities against the io core's own counters (one thread here: both as of the last render()).
void checkIdentity(const IoCore& io) {
  CutRecord rec;
  REQUIRE(io.cutRecord(rec));
  const IoCore::Counters c = io.counters();
  CHECK(rec.dropped() == c.dropped + c.unanchored + c.mismatched + c.rewindDropped);   // BridgeStatus::dropped
  CHECK(rec.cuts() == c.cuts);                                                         // BridgeStatus::cuts
  CHECK(rec.unanchored() == c.unanchored);
  CHECK(rec.cutFenced == c.cutFenced);
  CHECK(rec.rendererDropped == c.dropped);
  CHECK(rec.mismatched == c.mismatched);
  CHECK(rec.rewindDropped == c.rewindDropped);
  const CutRecord::FailingBy& by = rec.failingBy;
  CHECK(by.invalidContinuous + by.invalidTimeout + by.continuousReanchor + by.pendingFull + by.unplaceable + by.overBound ==
        rec.failingCuts);
  CHECK(by.overBound == rec.overBound);
}

CutRecord recordOf(const IoCore& io) {
  CutRecord rec;
  REQUIRE(io.cutRecord(rec));
  return rec;
}

// Instances with DueHost commands on the rig's line (512-frame cycles at 48 kHz); every run() checks the identities.
struct CutRig : Rig {
  CycleInfo ref{};
  explicit CutRig(int warm = 100) {
    for (int k = 0; k < warm; ++k) Rig::run();   // past the filter's warm-up (ready, no fast-down window)
    ref = Rig::run();
  }
  uint64_t hostOf(int64_t s) const {
    return ref.outputHostNanos + uint64_t(std::llround(double(s - ref.outputSample) * double(kCycleNanos) / kFrames));
  }
  Command due(uint32_t id, int port, int64_t s) const {   // stamped now: the instance's current cut generation
    Command c = cmd(id, CommandType::SetGate);
    c.port = out(port);
    c.value = 1.f;
    c.timeBase = TimeBase::DueHost;
    c.hostNanos = hostOf(s);
    c.cutGeneration = uint16_t(io->cuts(id));
    return c;
  }
  void push(uint32_t id, int port, int n, int64_t s) {
    for (int i = 0; i < n; ++i) REQUIRE(io->renderRing(id).push(due(id, port, s + i)));
  }
  CycleInfo run(bool valid = true) {
    const CycleInfo c = Rig::run(valid);
    checkIdentity(*io);
    return c;
  }
};

}  // namespace

TEST_CASE("io core (Task 15c): a sample-time break with commands pending on two instances: one event, two eligible cuts, 6 + 6 discards") {
  // Step 12s's 10:59:47 shape: the ES-8 broke (its samples left the line), Live untouched; both instances had commands
  // pending from the old line and six more drained in the break's cycle.
  CutRig r;
  const uint32_t a = r.io->allocate(), b = r.io->allocate();
  r.push(a, 2, 1, r.sample + 8 * kFrames);   // pending across the break
  r.push(b, 4, 1, r.sample + 8 * kFrames);
  r.run();
  r.push(a, 2, 6, r.sample + 9 * kFrames);   // drained in the break's cycle
  r.push(b, 4, 6, r.sample + 9 * kFrames);
  r.sample += 48;                            // 48 samples skipped: the filter's break rule
  r.run();
  const CutRecord rec = recordOf(*r.io);
  CHECK(rec.events == 1);
  CHECK(rec.eligibleCuts == 2);
  CHECK(rec.eligibleDiscards == 12);
  CHECK(rec.failingCuts == 0);
  CHECK(rec.failingDiscards == 0);
  CHECK(rec.undecidedCuts == 0);
  CHECK(r.io->counters().cuts == 2);
  CHECK(r.io->counters().unanchored == 12);
}

TEST_CASE("io core (Task 15c): a stretch without timestamps is undecided (a gauge), then decided by the next valid cycle") {
  for (const bool breaks : {true, false}) {
    CAPTURE(breaks);
    CutRig r;
    const uint32_t a = r.io->allocate();
    r.push(a, 2, 3, r.sample + 8 * kFrames);   // drained in the cycle without timestamps: cut, 3 discards
    r.run(false);
    CutRecord rec = recordOf(*r.io);
    CHECK(rec.undecidedCuts == 1);
    CHECK(rec.undecidedDiscards == 3);
    CHECK(rec.eligibleCuts + rec.failingCuts == 0);
    r.run(false);                              // nothing outstanding: the stretch goes on, nothing new
    CHECK(recordOf(*r.io) == rec);
    if (breaks) r.sample += 48;                // the stretch ends in a discontinuity, or with the samples on the line
    r.run();
    rec = recordOf(*r.io);
    CHECK(rec.undecidedCuts == 0);             // the gauges go down by exactly what the counters go up
    CHECK(rec.undecidedDiscards == 0);
    if (breaks) {
      CHECK(rec.eligibleCuts == 1);            // InvalidThenBreak, in the deciding cycle's event
      CHECK(rec.eligibleDiscards == 3);
      CHECK(rec.events == 1);
      CHECK(rec.failingCuts == 0);
    } else {
      CHECK(rec.failingCuts == 1);             // InvalidContinuous
      CHECK(rec.failingDiscards == 3);
      CHECK(rec.failingBy.invalidContinuous == 1);
      CHECK(rec.events == 0);
      CHECK(rec.eligibleCuts == 0);
    }
  }
}

TEST_CASE("io core (Task 15c): a stretch without timestamps longer than 0.25 s times out: InvalidTimeout, the gauges 0 when it fires") {
  CutRig r;
  const uint32_t a = r.io->allocate();
  r.push(a, 2, 2, r.sample + 8 * kFrames);
  r.run(false);
  REQUIRE(recordOf(*r.io).undecidedCuts == 1);
  int fired = -1;
  for (int k = 1; k < 30 && fired < 0; ++k) {   // 0.25 s is 12000 frames: 23.4 cycles of 512
    r.run(false);
    if (recordOf(*r.io).undecidedCuts == 0) fired = k;
  }
  CHECK(fired == 24);                           // the first cycle that starts more than 12000 frames after the cut
  CutRecord rec = recordOf(*r.io);
  CHECK(rec.failingBy.invalidTimeout == 1);
  CHECK(rec.failingCuts == 1);
  CHECK(rec.failingDiscards == 2);
  CHECK(rec.undecidedDiscards == 0);
  r.sample += 48;                               // a later break decides nothing: there is nothing left to decide
  r.run();
  rec = recordOf(*r.io);
  CHECK(rec.events == 0);
  CHECK(rec.eligibleCuts == 0);
}

TEST_CASE("io core (Task 15c): a fast-down and a step re-anchor on continuous samples are ContinuousReanchor (failing)") {
  // A command due 40 ms ahead is pushed every cycle, so the instance always has one pending from the line before.
  const auto pushAhead = [](Rig& r, uint32_t id) {
    Command c = cmd(id, CommandType::SetGate);
    c.port = out(2);
    c.value = 1.f;
    c.timeBase = TimeBase::DueHost;
    c.hostNanos = r.nanos + 2 * kCycleNanos + 40'000'000;
    c.cutGeneration = uint16_t(r.io->cuts(id));
    REQUIRE(r.io->renderRing(id).push(c));
  };
  SUBCASE("fast-down: the start anchored on a late stamp; the step back inside the window re-anchors") {
    Rig r;
    const uint32_t id = r.io->allocate();
    for (int k = 0; k < 40; ++k) {
      CycleInfo c = r.next();
      if (k < 16) c.outputHostNanos += 1'000'000;   // a late anchor period at the start
      if (k >= 4) pushAhead(r, id);
      r.io->render(c, r.ptrs.data(), kChans);
      checkIdentity(*r.io);
    }
    CHECK(r.io->counters().timelineReanchors == 1);
    const CutRecord rec = recordOf(*r.io);
    CHECK(rec.failingBy.continuousReanchor == 1);
    CHECK(rec.failingCuts == 1);
    CHECK(rec.failingDiscards == 1);   // the command drained in the re-anchor's cycle
    CHECK(rec.eligibleCuts == 0);
    CHECK(rec.events == 0);
  }
  SUBCASE("step: a persistent +2 ms host step re-anchors after 1 s") {
    Rig r;
    const uint32_t id = r.io->allocate();
    for (int k = 0; k < 100; ++k) r.run();
    for (int k = 0; k < 140; ++k) {
      CycleInfo c = r.next();
      c.outputHostNanos += 2'000'000;
      pushAhead(r, id);
      r.io->render(c, r.ptrs.data(), kChans);
      checkIdentity(*r.io);
    }
    CHECK(r.io->counters().timelineReanchors == 1);
    const CutRecord rec = recordOf(*r.io);
    CHECK(rec.failingBy.continuousReanchor == 1);
    CHECK(rec.failingCuts == 1);
    CHECK(rec.eligibleCuts == 0);
    CHECK(rec.events == 0);
  }
}

TEST_CASE("io core (Task 15c): a full pending list is PendingFull; a command the line cannot place is Unplaceable (both failing)") {
  SUBCASE("pending full") {
    CutRig r;
    const uint32_t a = r.io->allocate();
    int k = 0;
    while (recordOf(*r.io).failingCuts == 0 && k++ < 12) {   // 2047 far-future commands a cycle: 16384 fill in 9 cycles
      for (size_t i = 0; i < RenderRing::kCapacity; ++i)
        REQUIRE(r.io->renderRing(a).push(r.due(a, 2, r.sample + 400 * kFrames + int64_t(i))));
      r.run();
    }
    const CutRecord rec = recordOf(*r.io);
    CHECK(rec.failingBy.pendingFull == 1);
    CHECK(rec.failingCuts == 1);
    CHECK(rec.failingDiscards == r.io->counters().unanchored);
    CHECK(rec.failingDiscards > 0);
    CHECK(rec.rendererDropped == 0);   // the full list cut the instance instead of dropping silently
  }
  SUBCASE("unplaceable") {
    // The device's samples near the renderer's range (2^53): a command due 50 ms on converts past it (sampleAtHost fails)
    // in a valid cycle without an anomaly.
    Rig r;
    r.sample = (int64_t(1) << 53) - 4 * kFrames;
    const uint32_t a = r.io->allocate();
    const CycleInfo c0 = r.run();
    Command c = cmd(a, CommandType::SetGate);
    c.port = out(2);
    c.value = 1.f;
    c.timeBase = TimeBase::DueHost;
    c.hostNanos = c0.outputHostNanos + 50'000'000;
    c.cutGeneration = uint16_t(r.io->cuts(a));
    REQUIRE(r.io->renderRing(a).push(c));
    r.run();
    checkIdentity(*r.io);
    const CutRecord rec = recordOf(*r.io);
    CHECK(rec.failingBy.unplaceable == 1);
    CHECK(rec.failingCuts == 1);
    CHECK(rec.failingDiscards == 1);
  }
}

TEST_CASE("io core (Task 15c, Codex round 2 on v9.14): the three-plus-one: four cuts for one event, the instance's second is OverBound") {
  // Three instances with commands pending; a cycle without timestamps cuts all three (undecided); A's producers push
  // again and a second cycle without timestamps cuts A again; the stretch ends in a break: one event, at most one
  // eligible cut per instance: A's second cut is OverBound (failing) and fails the run.
  CutRig r;
  const uint32_t a = r.io->allocate(), b = r.io->allocate(), c = r.io->allocate();
  r.push(a, 2, 1, r.sample + 8 * kFrames);
  r.push(b, 3, 1, r.sample + 8 * kFrames);
  r.push(c, 4, 1, r.sample + 8 * kFrames);
  r.run();
  r.run(false);
  CutRecord rec = recordOf(*r.io);
  CHECK(rec.undecidedCuts == 3);
  CHECK(rec.undecidedDiscards == 0);   // pending, not drained: cutInstance removes them uncounted (as before)
  r.push(a, 2, 2, r.sample + 8 * kFrames);   // stamped after A's cut: its new generation
  r.run(false);
  rec = recordOf(*r.io);
  CHECK(rec.undecidedCuts == 4);
  CHECK(rec.undecidedDiscards == 2);
  r.sample += 48;
  r.run();
  rec = recordOf(*r.io);
  CHECK(rec.events == 1);
  CHECK(rec.eligibleCuts == 3);
  CHECK(rec.eligibleDiscards == 0);
  CHECK(rec.overBound == 1);
  CHECK(rec.failingBy.overBound == 1);
  CHECK(rec.failingCuts == 1);
  CHECK(rec.failingDiscards == 2);     // A's second cut's discards
  CHECK(rec.undecidedCuts == 0);
}

TEST_CASE("io core (Task 15c): a Cycle-timebase command with no cycle to map onto is unanchoredOther: dropped, no cut") {
  CutRig r;
  const uint32_t a = r.io->allocate();
  Command old = setCv(a, 2, 0.5f);
  old.hostNanos = 1;   // older than every remembered cycle
  REQUIRE(r.io->renderRing(a).push(old));
  r.run();
  const CutRecord rec = recordOf(*r.io);
  CHECK(rec.unanchoredOther == 1);
  CHECK(rec.dropped() == 1);
  CHECK(rec.cuts() == 0);
  CHECK(r.io->cuts(a) == 0);
}

TEST_CASE("io core (Task 15c): prepare() zeroes the record, its gauges included") {
  CutRig r;
  const uint32_t a = r.io->allocate();
  r.push(a, 2, 3, r.sample + 8 * kFrames);
  r.run(false);
  REQUIRE(recordOf(*r.io).undecidedCuts == 1);
  r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
  CHECK(recordOf(*r.io) == CutRecord{});
}

TEST_CASE("cut record (Task 15c): an interrupted publication is never read half-done; a cut and its discards share an interval") {
  // The two records the io core publishes around Step 12s's break (from the io core itself), then the same pair through a
  // publication paused between its halves while main reads twice: main keeps the last whole record both times, so across
  // its two snapshots the two cuts and their twelve discards arrive in the same interval.
  CutRig r;
  const uint32_t a = r.io->allocate(), b = r.io->allocate();
  r.push(a, 2, 1, r.sample + 8 * kFrames);
  r.push(b, 4, 1, r.sample + 8 * kFrames);
  r.run();
  const CutRecord before = recordOf(*r.io);
  r.push(a, 2, 6, r.sample + 9 * kFrames);
  r.push(b, 4, 6, r.sample + 9 * kFrames);
  r.sample += 48;
  r.run();
  const CutRecord after = recordOf(*r.io);
  REQUIRE(after.eligibleCuts == before.eligibleCuts + 2);
  REQUIRE(after.eligibleDiscards == before.eligibleDiscards + 12);

  CutRecordLock lock;
  CutRecord seen;                            // main's last good record
  REQUIRE(lock.read(seen));
  CHECK(seen == CutRecord{});                // nothing published: the zero record
  lock.publish(before);
  REQUIRE(lock.read(seen));
  const CutRecord snapshot1 = seen;
  lock.publishSteps(after, [&] {
    for (int i = 0; i < 2; ++i) {
      CutRecord t;
      t.events = 99;
      if (lock.read(t, 8)) seen = t;        // a publication in flight: no read, main keeps its last record
      CHECK(t.events == 99);
    }
    CHECK(seen == before);
  });
  if (CutRecord t; lock.read(t)) seen = t;
  const CutRecord snapshot2 = seen;
  CHECK(snapshot2 == after);
  CHECK(snapshot2.eligibleCuts - snapshot1.eligibleCuts == 2);         // the cuts ...
  CHECK(snapshot2.eligibleDiscards - snapshot1.eligibleDiscards == 12); // ... and their discards, in the same interval
  CHECK(snapshot2.events - snapshot1.events == 1);
}

TEST_CASE("io core (Task 15c fixes, Codex review of 43aee1c #3): undecided cuts belong to instances, not slots") {
  // A and B cut without timestamps (undecided); A detaches before the stretch ends (its slot retired, a zombie): both were
  // live during the event's span, so both cuts are eligible, one per instance.
  {
    CutRig r;
    const uint32_t a = r.io->allocate(), b = r.io->allocate();
    r.push(a, 2, 1, r.sample + 8 * kFrames);
    r.push(b, 4, 1, r.sample + 8 * kFrames);
    r.run();
    r.run(false);
    REQUIRE(recordOf(*r.io).undecidedCuts == 2);
    CHECK_FALSE(r.io->retire(a, std::chrono::nanoseconds(0)));   // no wait: the next cycle acknowledges it
    r.run(false);
    REQUIRE(r.io->liveInstances() == 1);
    r.sample += 48;
    r.run();
    const CutRecord rec = recordOf(*r.io);
    CHECK(rec.events == 1);
    CHECK(rec.eligibleCuts == 2);
    CHECK(rec.overBound == 0);
    CHECK(rec.undecidedCuts == 0);
  }
  // A cut undecided, A released and its slot reused by B, B cut before the stretch ends: two distinct instances, two
  // eligible cuts (per-slot bookkeeping made B's OverBound).
  {
    CutRig r;
    const uint32_t a = r.io->allocate();
    r.push(a, 2, 2, r.sample + 8 * kFrames);
    r.run(false);
    REQUIRE(recordOf(*r.io).undecidedCuts == 1);
    r.io->release(a);                  // between cycles: main is the consumer
    const uint32_t b = r.io->allocate();
    REQUIRE((b & 15u) == (a & 15u));   // the same slot
    REQUIRE(b != a);
    r.push(b, 2, 3, r.sample + 8 * kFrames);
    r.run(false);
    CutRecord rec = recordOf(*r.io);
    CHECK(rec.undecidedCuts == 2);
    CHECK(rec.undecidedDiscards == 5);
    r.sample += 48;
    r.run();
    rec = recordOf(*r.io);
    CHECK(rec.events == 1);
    CHECK(rec.eligibleCuts == 2);
    CHECK(rec.eligibleDiscards == 5);
    CHECK(rec.overBound == 0);
    CHECK(rec.failingCuts == 0);
    // B's own second cut in one event is still OverBound: the rule is one per instance.
    r.push(b, 2, 1, r.sample + 8 * kFrames);
    r.run(false);
    r.push(b, 2, 1, r.sample + 8 * kFrames);
    r.run(false);
    r.sample += 48;
    r.run();
    rec = recordOf(*r.io);
    CHECK(rec.events == 2);
    CHECK(rec.eligibleCuts == 3);
    CHECK(rec.overBound == 1);
  }
}

TEST_CASE("io core (Task 15c fixes, Codex confirmation of 4870de7 #1): a bookkeeping overflow is reported, never merged into another instance") {
  // A keeper instance stays; one slot is cut and handed to a new instance every 64-frame cycle without timestamps, 34
  // distinct instances inside 0.25 s: the table tracks 32, the rest are counted untracked (never folded into an older
  // instance's entry, never a false OverBound); at the break every tracked instance's one cut is eligible.
  CutRig r;
  const uint32_t keeper = r.io->allocate();
  (void)keeper;
  uint32_t cur = r.io->allocate();
  int tracked = 0;
  for (int k = 0; k < 34; ++k) {
    r.push(cur, 2, 1, r.sample + 8 * kFrames);
    r.Rig::run(false, 64);
    checkIdentity(*r.io);
    r.io->release(cur);   // between cycles: main is the consumer
    const uint32_t next = r.io->allocate();
    REQUIRE((next & 15u) == (cur & 15u));
    cur = next;
    tracked = k + 1 < 32 ? k + 1 : 32;
  }
  CutRecord rec = recordOf(*r.io);
  CHECK(rec.undecidedCuts == uint32_t(tracked));
  CHECK(rec.untrackedCuts == 2);
  CHECK(rec.untrackedDiscards == 2);
  r.sample += 48;
  r.run();
  rec = recordOf(*r.io);
  CHECK(rec.events == 1);
  CHECK(rec.eligibleCuts == 32);
  CHECK(rec.eligibleDiscards == 32);
  CHECK(rec.overBound == 0);
  CHECK(rec.failingCuts == 0);
  CHECK(rec.undecidedCuts == 0);
  CHECK(rec.untrackedCuts == 2);   // monotonic: it stays reported
  CHECK(r.io->counters().cuts == 34);
}
