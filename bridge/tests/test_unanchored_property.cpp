// Phase D fixes B: a property test of "DueHost commands wait through an unanchored cycle" (io_core.h,
// kUnanchoredWaitSeconds; the invariants I1-I5 in the batch notes). Random sequences of cycles with and without timestamps
// (stretches past the wait bound included), four instances pushing gate and CV commands between cycles and at the
// drain's race point (IoCoreTestAccess), role swaps that turn a CV port into a gate under a new lease revision, epoch
// changes as a restart makes them, and stale-generation pushes. Asserted after every cycle and at the end:
//  - I3: the shared pending list never drops (dropped stays 0);
//  - I2: nothing is dropped within the wait bound (unanchored moves only in cycles past it);
//  - I4: in a cycle that cuts, every instance's gate port is low at the cycle's end;
//  - I1, I2, I5: once everything is due, every instance's gate port is low, its last pushed gate command being a
//    gate-off (an out-of-order rise, an unchecked or silent drop, or a stale generation applied would leave one high).
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "io_core_test_access.h"
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {

struct Voice {
  uint32_t id{0};
  int gate{0}, cv{0};       // ES-8 outs (1-based): the gate port and the CV port, swapped by a role change
  uint32_t revision{1};
  bool open{false};         // the last gate command pushed was an on
  int64_t lastDue{0};       // due samples never go backwards within an instance (Live's time)
};

struct World {
  Rig r;
  CycleInfo ref{};
  std::mt19937 rng;
  std::vector<Voice> voices;
  uint32_t generation{kGen};
  bool probing{false};

  explicit World(uint32_t seed) : rng(seed) {
    for (int i = 0; i < 4; ++i) {
      Voice v;
      v.id = r.io->allocate();
      v.gate = 2 * i + 1;
      v.cv = 2 * i + 2;
      voices.push_back(v);
    }
    for (int k = 0; k < 40; ++k) r.run();
    ref = r.run();
    for (Voice& v : voices) { lease(v); v.lastDue = r.sample; }
  }
  int rnd(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }
  uint64_t hostOf(int64_t s) const {
    return ref.outputHostNanos + uint64_t(std::llround(double(s - ref.outputSample) * double(kCycleNanos) / kFrames));
  }
  void lease(Voice& v) {
    Command l = cmd(v.id, CommandType::SetLease);
    l.generation = generation;
    l.revision = v.revision;
    l.ports = maskPorts((1u << (v.gate - 1)) | (1u << (v.cv - 1)));
    REQUIRE(r.io->controlRing(v.id).push(l));
  }
  Command due(const Voice& v, CommandType t, int port, float value) {
    Command c = cmd(v.id, t);
    c.generation = generation;
    c.revision = v.revision;
    c.port = out(port);
    c.value = value;
    c.timeBase = TimeBase::DueHost;
    return c;
  }
  bool pushAt(Voice& v, Command c) {
    v.lastDue = std::max(v.lastDue, r.sample - 300) + rnd(0, 700);
    c.hostNanos = hostOf(v.lastDue);
    return r.io->renderRing(v.id).push(c);
  }
  // The instance's next command: a gate on or off (alternating), sometimes a CV level.
  void pushNext(Voice& v) {
    if (rnd(0, 3) == 0) { pushAt(v, due(v, CommandType::SetCv, v.cv, 0.1f * float(rnd(0, 9)))); return; }
    if (pushAt(v, due(v, CommandType::SetGate, v.gate, v.open ? 0.f : 1.f))) v.open = !v.open;
  }
  // A role change: the CV port becomes the gate (the producer's resync: the old gate low, the new one low, under the new
  // lease revision; the lease drops the instance's pending commands of the old one).
  void swap(Voice& v) {
    std::swap(v.gate, v.cv);
    ++v.revision;
    lease(v);
    pushAt(v, due(v, CommandType::SetGate, v.cv, 0.f));
    pushAt(v, due(v, CommandType::SetGate, v.gate, 0.f));
    v.open = false;
  }
  // A restart: stop (reclaim), start (prepare), a new epoch; the producers lease again under the new generation.
  void restart() {
    const uint32_t old = generation;
    r.io->reclaim();
    r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
    generation += 1;
    r.io->publishEpoch(generation, kFrames);
    for (Voice& v : voices) {
      ++v.revision;
      v.open = false;
      lease(v);
      if (rnd(0, 1)) {   // a stale producer's gate-on of the old generation: must never apply
        Command stale = due(v, CommandType::SetGate, v.gate, 1.f);
        stale.generation = old;
        pushAt(v, stale);
      }
    }
  }
  bool gatesLow() const {
    for (const Voice& v : voices)
      if (r.at(v.gate - 1, kFrames - 1) != 0.f) return false;
    return true;
  }
};

}  // namespace

TEST_CASE("phase D fixes B: property: random unanchored stretches, racing pushes, role swaps and restarts keep I1-I5") {
  const int bound = int(IoCore::kUnanchoredWaitSeconds * kRate / kFrames);   // 23 cycles of 512 frames
  int cuts = 0, waits = 0, restarts = 0, swaps = 0, raced = 0;
  for (uint32_t seed = 1; seed <= 12; ++seed) {
    CAPTURE(seed);
    World w(seed);
    IoCoreTestAccess::setDrainProbe(*w.r.io, [](void* ctx) {
      auto* world = static_cast<World*>(ctx);
      if (world->probing && world->rnd(0, 7) == 0) world->pushNext(world->voices[size_t(world->rnd(0, 3))]);
    }, &w);
    int invalidRun = 0, stretch = 0;
    for (int step = 0; step < 1500; ++step) {
      if (stretch == 0 && w.rnd(0, 40) == 0) stretch = w.rnd(1, 2 * bound);   // some stretches pass the bound
      const bool valid = stretch == 0;
      if (!valid) --stretch;
      invalidRun = valid ? 0 : invalidRun + 1;
      const bool pastBound = invalidRun > bound;
      for (Voice& v : w.voices) {
        if (w.rnd(0, 300) == 0) { w.swap(v); ++swaps; }
        if (pastBound || w.rnd(0, 2) == 0) w.pushNext(v);   // past the bound every instance has one waiting: all cut
      }
      if (valid && w.rnd(0, 500) == 0) { w.restart(); ++restarts; }
      const IoCore::Counters before = w.r.io->counters();
      w.probing = true;
      w.r.run(valid);
      w.probing = false;
      const IoCore::Counters after = w.r.io->counters();
      REQUIRE(after.dropped == 0);                                      // I3
      if (!valid && !pastBound) {
        REQUIRE(after.unanchored == before.unanchored);                 // I2: nothing dropped within the bound
        ++waits;
      }
      if (pastBound) {
        REQUIRE(after.unanchored > before.unanchored);
        REQUIRE(w.gatesLow());                                          // I4
        ++cuts;
      }
    }
    // The end: every instance's last gate command an off, everything due, nothing left waiting.
    w.probing = false;
    for (Voice& v : w.voices)
      if (v.open && w.pushAt(v, w.due(v, CommandType::SetGate, v.gate, 0.f))) v.open = false;
    for (Voice& v : w.voices) REQUIRE_FALSE(v.open);
    for (int k = 0; k < 60; ++k) w.r.run();
    CHECK(w.gatesLow());                                                // I1, I2, I5
    CHECK(w.r.io->counters().dropped == 0);
    for (const Voice& v : w.voices) CHECK(w.r.io->renderRing(v.id).empty());
    IoCoreTestAccess::setDrainProbe(*w.r.io, nullptr, nullptr);
    raced += 1;
  }
  MESSAGE("12 seeds x 1500 cycles: " << waits << " unanchored cycles within the bound, " << cuts << " cutting cycles, "
                                     << swaps << " role swaps, " << restarts << " restarts");
  CHECK(cuts > 0);
  CHECK(waits > 0);
  CHECK(swaps > 0);
  CHECK(restarts > 0);
  CHECK(raced == 12);
}
