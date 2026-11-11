// Phase D fixes B, C: a property test of "DueHost commands wait through an unanchored cycle" (io_core.h,
// kUnanchoredWaitSeconds; the invariants I1-I5 in the batch notes), checked against an independent oracle.
//
// The world: four instances on the eight ES-8 outputs of the rig, each owning ports (gate or CV) under a lease of its
// own; every command is a DueHost gate value or a uniquely valued CV level, due samples never going backwards within an
// instance. Each period of a run is an activity phase (random cycles with and without timestamps, stretches past the
// wait bound included; pushes between cycles and at the drain's race point; role swaps, during stretches too; bursts of
// far-future levels that fill the shared pending list; restarts), then a checkpoint: every instance states a final value
// for each port it owns (a stale producer then pushes old-generation values), the rig runs valid cycles until everything
// is due, and every port must read the oracle's value: the last command its owner pushed in the current epoch and lease
// (0 after a restart or a transfer). Then sometimes a port moves from one instance to another. Asserted throughout:
//  - I3: the pending list never drops (dropped stays 0);
//  - I2: nothing is dropped within the wait bound (unanchored moves only in cycles past it);
//  - I4: in a cutting cycle, every gate port is low at the cycle's end (a CV port turned gate included);
//  - I1, I2, I5 at each checkpoint: every port reads the oracle (a lost, reordered or stale command shows).
// Non-vacuity, per run: racing pushes, backpressure, refused pushes, cuts, swaps, transfers and restarts each occurred.
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "io_core_test_access.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {

constexpr int kPorts = 8;
constexpr int kVoices = 4;

struct Inst {
  uint32_t id{0};
  uint32_t revision{1};
  int64_t lastDue{0};       // due samples never go backwards within an instance (Live's time)
};

struct World {
  Rig r;
  CycleInfo ref{};
  std::mt19937 rng;
  std::array<Inst, kVoices> inst{};
  std::array<int, kPorts + 1> owner{};      // port (1-based) -> instance index
  std::array<bool, kPorts + 1> gate{};      // the port's role for its owner: a gate (else a CV level)
  std::array<bool, kPorts + 1> open{};      // a gate port's last pushed value was high
  std::array<float, kPorts + 1> expect{};   // the oracle: what the port reads once everything is due
  std::array<bool, kPorts + 1> known{};     // false: its last push was refused (no value to expect until the next)
  uint32_t generation{kGen};
  uint32_t cvSerial{0};
  bool probing{false};
  int racedThisCycle{0};      // the probe pushes at most 3 times a cycle (a render thread pushes once per block)
  std::array<bool, kPorts + 1> racedPort{};   // pushed by the probe during the cycle being run: maybe after its drain
  // Non-vacuity counts.
  int raced{0}, refused{0}, swaps{0}, transfers{0}, restarts{0}, cuts{0}, waits{0}, bursts{0};
  uint32_t backpressure{0};   // the io core's count, summed over restarts (prepare() zeroes it)

  explicit World(uint32_t seed) : rng(seed) {
    for (int i = 0; i < kVoices; ++i) inst[size_t(i)].id = r.io->allocate();
    for (int p = 1; p <= kPorts; ++p) {
      owner[size_t(p)] = (p - 1) / 2;
      gate[size_t(p)] = p % 2 == 1;
      known[size_t(p)] = true;
    }
    for (int k = 0; k < 40; ++k) r.run();
    ref = r.run();
    for (int i = 0; i < kVoices; ++i) { lease(i); inst[size_t(i)].lastDue = r.sample; }
    r.run();
  }
  int rnd(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }
  uint64_t hostOf(int64_t s) const {
    return ref.outputHostNanos + uint64_t(std::llround(double(s - ref.outputSample) * double(kCycleNanos) / kFrames));
  }
  unsigned maskOf(int i) const {
    unsigned m = 0;
    for (int p = 1; p <= kPorts; ++p) if (owner[size_t(p)] == i) m |= 1u << (p - 1);
    return m;
  }
  void lease(int i, unsigned mask) {
    Command l = cmd(inst[size_t(i)].id, CommandType::SetLease);
    l.generation = generation;
    l.revision = inst[size_t(i)].revision;
    l.ports = maskPorts(mask);
    REQUIRE(r.io->controlRing(inst[size_t(i)].id).push(l));
  }
  void lease(int i) { lease(i, maskOf(i)); }
  // One DueHost command for port p by its owner, due `ahead` frames past the instance's last due at the least.
  bool push(int p, float value, int64_t ahead = 0, int spread = 700) {
    Inst& in = inst[size_t(owner[size_t(p)])];
    Command c = cmd(in.id, gate[size_t(p)] ? CommandType::SetGate : CommandType::SetCv);
    c.generation = generation;
    c.revision = in.revision;
    c.port = out(p);
    c.value = value;
    c.timeBase = TimeBase::DueHost;
    in.lastDue = std::max(in.lastDue, r.sample - 300 + ahead) + rnd(0, spread);   // ahead of now, never accumulating
    c.hostNanos = hostOf(in.lastDue);
    const bool ok = r.io->renderRing(in.id).push(c);
    if (!ok) {
      ++refused;
      known[size_t(p)] = false;
      return false;
    }
    expect[size_t(p)] = gate[size_t(p)] ? (value >= 0.5f ? 0.5f : 0.f) : value;
    known[size_t(p)] = true;
    if (gate[size_t(p)]) open[size_t(p)] = value >= 0.5f;
    return true;
  }
  float nextCv() { return 0.001f * float(1 + (cvSerial++ % 900)); }
  void pushNext(int p) { push(p, gate[size_t(p)] ? (open[size_t(p)] ? 0.f : 1.f) : nextCv()); }
  int portOf(int i) {   // a random port instance i owns (-1: none)
    int n = 0, pick = -1;
    for (int p = 1; p <= kPorts; ++p)
      if (owner[size_t(p)] == i && rnd(0, n++) == 0) pick = p;
    return pick;
  }
  // A role change of instance i: its gates become CV ports and its CV ports gates, under a new lease revision; the
  // producer's resync states every one of its gates low (a CV port turned gate included).
  void swap(int i) {
    ++inst[size_t(i)].revision;
    lease(i);
    for (int p = 1; p <= kPorts; ++p) {
      if (owner[size_t(p)] != i) continue;
      gate[size_t(p)] = !gate[size_t(p)];
      known[size_t(p)] = false;   // until its next push: the lease dropped the pending ones of the old revision
      if (gate[size_t(p)]) push(p, 0.f);
    }
    ++swaps;
  }
  // A restart: stop (reclaim), start (prepare), a new epoch: every output 0, the leases again under the new generation.
  void restart() {
    backpressure += r.io->counters().backpressure;
    r.io->reclaim();
    r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
    ++generation;
    r.io->publishEpoch(generation, kFrames);
    for (int i = 0; i < kVoices; ++i) { ++inst[size_t(i)].revision; lease(i); }
    for (int p = 1; p <= kPorts; ++p) { expect[size_t(p)] = 0.f; known[size_t(p)] = true; open[size_t(p)] = false; }
    ++restarts;
  }
  // A stale producer of the previous generation pushes a non-zero value: must never apply.
  void stalePush(int p) {
    Inst& in = inst[size_t(owner[size_t(p)])];
    Command c = cmd(in.id, gate[size_t(p)] ? CommandType::SetGate : CommandType::SetCv);
    c.generation = generation - 1;
    c.revision = in.revision;
    c.port = out(p);
    c.value = 0.9f;
    c.timeBase = TimeBase::DueHost;
    c.hostNanos = hostOf(in.lastDue + 64);
    r.io->renderRing(in.id).push(c);
  }
  // Port p moves to instance `to`: the owner's lease shrinks first (the renderer zeroes it), then `to`'s grows.
  void transfer(int p, int to) {
    const int from = owner[size_t(p)];
    owner[size_t(p)] = to;
    ++inst[size_t(from)].revision;
    lease(from);
    r.run();
    ++inst[size_t(to)].revision;
    lease(to);
    r.run();
    gate[size_t(p)] = rnd(0, 1) == 0;
    open[size_t(p)] = false;
    expect[size_t(p)] = 0.f;
    known[size_t(p)] = true;
    for (int q = 1; q <= kPorts; ++q)   // both instances' other pending commands of the old revisions are void
      if ((owner[size_t(q)] == from || owner[size_t(q)] == to) && q != p) known[size_t(q)] = false;
    ++transfers;
  }
  // I4: every gate port low. A port whose last push the full ring refused is owed by its producer (the assembler's
  // Silence and restating resync, block_assembler.cpp), not by the io core: not judged until its next push; nor one the
  // probe pushed during this very cycle (it may have entered the ring after its instance's drain: the next cycle's).
  bool gatesLow() const {
    for (int p = 1; p <= kPorts; ++p)
      if (gate[size_t(p)] && known[size_t(p)] && !racedPort[size_t(p)] && r.at(p - 1, kFrames - 1) != 0.f) return false;
    return true;
  }
  int cvPortOf(int i) const {   // a CV port instance i owns (-1: none)
    for (int p = 1; p <= kPorts; ++p) if (owner[size_t(p)] == i && !gate[size_t(p)]) return p;
    return -1;
  }
  bool ringsEmpty() const {
    for (const Inst& in : inst) if (!r.io->renderRing(in.id).empty()) return false;
    return true;
  }
};

void runSeed(uint32_t seed, World& w) {
  const int bound = int(IoCore::kUnanchoredWaitSeconds * kRate / kFrames);   // 23 cycles of 512 frames
  IoCoreTestAccess::setDrainProbe(*w.r.io, [](void* ctx) {
    auto* world = static_cast<World*>(ctx);
    if (!world->probing || world->racedThisCycle >= 3 || world->rnd(0, 5) != 0) return;
    ++world->racedThisCycle;
    const int p = world->rnd(1, kPorts);
    world->pushNext(p);
    world->racedPort[size_t(p)] = true;
    ++world->raced;
  }, &w);
  for (int period = 0; period < 24; ++period) {
    CAPTURE(seed);
    CAPTURE(period);
    // Activity.
    int invalidRun = 0, stretch = 0, burst = 0;
    bool restarted = false;
    for (int step = 0; step < 70; ++step) {
      if (stretch == 0 && step < 60 && w.rnd(0, 12) == 0) stretch = w.rnd(1, 2 * bound);
      const bool valid = stretch == 0;
      if (!valid) --stretch;
      invalidRun = valid ? 0 : invalidRun + 1;
      const bool pastBound = invalidRun > bound;
      if (valid && burst == 0 && w.rnd(0, 40) == 0) burst = 3;
      for (int i = 0; i < kVoices; ++i) {
        if (w.rnd(0, pastBound ? 20 : 200) == 0) w.swap(i);
        const int p = w.portOf(i);
        if (p < 0) continue;
        if (pastBound || w.rnd(0, 2) == 0) w.pushNext(p);   // past the bound every instance has one waiting: all cut
      }
      if (burst > 0 && valid) {   // far-future levels from every instance: the shared pending list fills
        for (int i = 0; i < kVoices; ++i) {
          const int p = w.cvPortOf(i);
          if (p < 0) continue;
          for (int k = 0; k < 2100; ++k) w.push(p, w.nextCv(), k == 0 ? 15 * kFrames : 0, 1);   // more than the ring holds
        }
        if (--burst == 0) ++w.bursts;
      }
      if (valid && !restarted && (w.rnd(0, 150) == 0 || (period % 8 == 5 && step >= 30))) { w.restart(); restarted = true; }
      const IoCore::Counters before = w.r.io->counters();
      w.probing = true;
      w.racedThisCycle = 0;
      w.racedPort.fill(false);
      w.r.run(valid);
      w.probing = false;
      const IoCore::Counters after = w.r.io->counters();
      REQUIRE(after.dropped == 0);                                      // I3
      if (!valid && !pastBound) {
        REQUIRE(after.unanchored == before.unanchored);                 // I2: nothing dropped within the bound
        ++w.waits;
      }
      if (pastBound) {
        REQUIRE(after.unanchored > before.unanchored);
        REQUIRE(w.gatesLow());                                          // I4
        ++w.cuts;
      }
    }
    // Checkpoint: a final value for every port, a stale producer's push, then everything due.
    for (int p = 1; p <= kPorts; ++p)
      while (!w.push(p, w.gate[size_t(p)] ? float(w.rnd(0, 1)) : w.nextCv())) w.r.run();
    if (restarted) w.stalePush(w.rnd(1, kPorts));
    for (int k = 0; k < 200 && !w.ringsEmpty(); ++k) w.r.run();
    REQUIRE(w.ringsEmpty());
    int64_t last = 0;   // then until the furthest due has played
    for (const Inst& in : w.inst) last = std::max(last, in.lastDue);
    for (int k = 0; k < 400 && w.r.sample < last + 2 * kFrames; ++k) w.r.run();
    REQUIRE(w.r.sample >= last + 2 * kFrames);
    for (int p = 1; p <= kPorts; ++p) {
      CAPTURE(p);
      REQUIRE(w.known[size_t(p)]);
      CHECK(w.r.at(p - 1, kFrames - 1) == w.expect[size_t(p)]);    // I1, I2, I5
    }
    REQUIRE(w.r.io->counters().dropped == 0);
    if (w.rnd(0, 2) == 0) {   // a port changes hands
      const int p = w.rnd(1, kPorts);
      int to = w.rnd(0, kVoices - 1);
      if (to == w.owner[size_t(p)]) to = (to + 1) % kVoices;
      w.transfer(p, to);
      for (int q = 1; q <= kPorts; ++q)
        if (!w.known[size_t(q)]) while (!w.push(q, w.gate[size_t(q)] ? 0.f : w.nextCv())) w.r.run();
    }
  }
  IoCoreTestAccess::setDrainProbe(*w.r.io, nullptr, nullptr);
}

}  // namespace

TEST_CASE("phase D fixes B, C: property: unanchored stretches, racing pushes, bursts, swaps, transfers and restarts keep I1-I5") {
  int seeds = 0;
  for (uint32_t seed = 1; seed <= 8; ++seed) {
    World w(seed);
    runSeed(seed, w);
    const uint32_t backpressure = w.backpressure + w.r.io->counters().backpressure;
    MESSAGE("seed " << seed << ": " << w.raced << " racing pushes, " << backpressure << " backpressure stops, " << w.refused
                    << " refused pushes, " << w.cuts << " cutting cycles, " << w.waits << " waiting cycles, " << w.swaps
                    << " swaps, " << w.transfers << " transfers, " << w.restarts << " restarts, " << w.bursts << " bursts");
    // Non-vacuity: each mechanism the invariants are about happened in this run.
    CHECK(w.raced >= 50);
    CHECK(backpressure >= 1);
    CHECK(w.refused >= 1);
    CHECK(w.cuts >= 10);
    CHECK(w.waits >= 50);
    CHECK(w.swaps >= 3);
    CHECK(w.transfers >= 3);
    CHECK(w.restarts >= 1);
    CHECK(w.bursts >= 2);
    ++seeds;
  }
  CHECK(seeds == 8);
}

TEST_CASE("phase D fixes C: property: the bursts do engage the backpressure (counted)") {
  // The run above restarts, which zeroes the io core's counters; here one run without restarts proves the drain stops
  // for a full pending list and the commands still arrive in order.
  World w(99);
  int bursts = 0;
  for (int round = 0; round < 3; ++round) {
    for (int b = 0; b < 3; ++b) {
      for (int i = 0; i < kVoices; ++i) {
        const int p = 2 * i + 2;   // the CV ports
        for (int k = 0; k < 1500; ++k) w.push(p, w.nextCv(), k == 0 ? 15 * kFrames : 0, 1);
      }
      w.r.run();
    }
    ++bursts;
    for (int k = 0; k < 200 && !w.ringsEmpty(); ++k) w.r.run();
    for (int k = 0; k < 40; ++k) w.r.run();
    for (int p = 2; p <= kPorts; p += 2) {
      CAPTURE(p);
      if (w.known[size_t(p)]) CHECK(w.r.at(p - 1, kFrames - 1) == w.expect[size_t(p)]);
    }
  }
  CHECK(bursts == 3);
  CHECK(w.r.io->counters().backpressure > 0);
  CHECK(w.r.io->counters().dropped == 0);
}
