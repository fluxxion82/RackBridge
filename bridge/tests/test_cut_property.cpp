// Phase D fixes D: a property test of "cut on anomaly" (io_core.h, kRenderDrainPerCycle's comment) against an independent
// oracle of the rule, compared on every rendered frame.
//
// The world: four instances on the eight ES-8 outputs of the rig, each owning ports under a lease of its own and pushing
// DueHost gate and CV commands (host times on the device's true line; due samples per port strictly increasing). Random
// cycles: stretches without timestamps, sample-time breaks (the filtered line restarts), restarts (a new epoch), lease
// changes with commands outstanding (a role swap under a new revision) and ports moving between instances with commands
// outstanding. The oracle models the rule, not the code: each cycle it applies the lease changes (pending commands of
// another revision dropped, a port leaving its owner at 0), decides the cuts (a cycle without timestamps cuts every
// instance with commands drained or pending; a line restart every instance with commands pending), applies each cut
// (every unapplied command of the instance discarded; its gate-kind ports and the ports its discarded gate commands of
// the current lease name go low), converts the rest on the line of that cycle, and renders: each port's value at each
// frame. Phase D fixes E: every command carries the cut generation read when it was stamped; some are pushed after the
// render call that follows their stamp (a producer paused between stamp and push, on both sides of a cut): the oracle
// drops those a cut overtook (their gate's port low). Grants publish their gate identity (SetGatePorts), and a cut's
// cleanup lowers every port the current role makes a gate: the oracle uses the role, not the port's last kind; grants
// change roles with commands outstanding, sometimes without the producer's lows, sometimes dropping them by a further
// grant. Invariants, checked against the rendered buffers of every cycle (no write ever repairs the output):
//  (I1) no DueHost command is applied after an anomaly it predates;
//  (I2) after a cut every gate port of the instance is low until a command stamped after the cut raises it;
//  (I3) with no anomaly, output equals the oracle (every frame, edges within 2 frames: the line's rounding);
//  (I4) nothing is applied out of per-instance order (due samples per port strictly increase: an inversion shows).
// Non-vacuity per run: cuts by a cycle without timestamps, cuts by a line restart, lease changes and transfers with
// commands outstanding, restarts, stale in-flight pushes dropped by the cut generation and fresh ones accepted, cuts
// that lower a gate by role alone (no gate command, a CV level held).
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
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
constexpr int kTolerance = 2;   // frames: the filtered line's rounding at an edge

struct Cmd {
  int inst{0};
  int port{0};
  bool gate{false};
  float value{0.f};
  uint32_t revision{0};
  uint32_t generation{0};
  uint64_t host{0};
  int64_t due{0};   // set at its conversion (the line of that cycle)
  uint16_t cutGen{0};
};

struct PortState {
  float value{0.f};
  bool gateKind{false};   // the last command applied to it was a gate command
};

struct World {
  Rig r;
  std::mt19937 rng;
  // The device's true line (host of a sample), moved by a sample-time break.
  int64_t refSample{0};
  uint64_t refHost{0};
  uint32_t generation{kGen};
  std::array<uint32_t, kVoices> ids{}, revision{};
  std::array<int, kPorts + 1> owner{};
  std::array<bool, kPorts + 1> roleGate{}, open{};
  std::array<int64_t, kPorts + 1> lastDue{};
  // The oracle.
  std::array<PortState, kPorts + 1> port{};
  std::vector<Cmd> pushed;    // since the last cycle (the drain takes them all)
  std::vector<Cmd> pending;   // converted, not yet applied
  std::array<bool, kVoices> leaseChanged{};
  std::array<unsigned, kVoices> leaseMask{}, leaseGates{};
  std::array<unsigned, kVoices> pendingGates{};   // the roles a lease publishes, from its push to its drain
  std::array<uint32_t, kVoices> cutsSeen{};       // the oracle's cut generation per instance
  struct InFlight { Command x; Cmd c; };
  std::vector<InFlight> inFlight;                 // stamped before the render call, pushed after it
  // Counts.
  int invalidCuts{0}, restartCuts{0}, leaseOutstanding{0}, transferOutstanding{0}, restarts{0}, framesCompared{0};
  int staleFenced{0}, freshInFlight{0}, roleOnlyLowered{0};
  int cyclesSinceStart{0};

  explicit World(uint32_t seed) : rng(seed) {
    for (int i = 0; i < kVoices; ++i) { ids[size_t(i)] = r.io->allocate(); revision[size_t(i)] = 1; }
    for (int p = 1; p <= kPorts; ++p) { owner[size_t(p)] = (p - 1) / 2; roleGate[size_t(p)] = p % 2 == 1; }
    for (int i = 0; i < kVoices; ++i) lease(i);
    for (int k = 0; k < 150; ++k) cycle(true, false);   // the filter on the line, the leases in
  }
  int rnd(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }
  uint64_t hostOf(int64_t s) const {
    return refHost + uint64_t(std::llround(double(s - refSample) * double(kCycleNanos) / kFrames));
  }
  int64_t sampleOf(uint64_t h) const {
    return refSample + int64_t(std::llround(double(int64_t(h - refHost)) * kFrames / double(kCycleNanos)));
  }
  unsigned maskOf(int i) const {
    unsigned m = 0;
    for (int p = 1; p <= kPorts; ++p) if (owner[size_t(p)] == i) m |= 1u << (p - 1);
    return m;
  }
  unsigned gatesOf(int i) const {
    unsigned m = 0;
    for (int p = 1; p <= kPorts; ++p) if (owner[size_t(p)] == i && roleGate[size_t(p)]) m |= 1u << (p - 1);
    return m;
  }
  void lease(int i) {
    Command g = cmd(ids[size_t(i)], CommandType::SetGatePorts);   // the grant's gate identity, same revision, first
    g.generation = generation;
    g.revision = revision[size_t(i)];
    g.ports = maskPorts(gatesOf(i));
    REQUIRE(r.io->controlRing(ids[size_t(i)]).push(g));
    pendingGates[size_t(i)] = gatesOf(i);
    Command l = cmd(ids[size_t(i)], CommandType::SetLease);
    l.generation = generation;
    l.revision = revision[size_t(i)];
    l.ports = maskPorts(maskOf(i));
    REQUIRE(r.io->controlRing(ids[size_t(i)]).push(l));
    leaseChanged[size_t(i)] = true;
  }
  bool outstanding(int i) const {
    for (const Cmd& c : pushed) if (c.inst == i) return true;
    for (const Cmd& c : pending) if (c.inst == i) return true;
    return false;
  }
  void push(int p, float value, bool later = false) {
    const int i = owner[size_t(p)];
    Cmd c;
    c.inst = i;
    c.port = p;
    c.gate = roleGate[size_t(p)];
    c.value = value;
    c.revision = revision[size_t(i)];
    c.generation = generation;
    const int64_t due = std::max(lastDue[size_t(p)] + 8, r.sample + 32 + rnd(0, 3 * kFrames));
    lastDue[size_t(p)] = due;
    c.host = hostOf(due);
    c.cutGen = uint16_t(cutsSeen[size_t(i)]);   // the generation read at the block's start (the oracle's: = IoCore::cuts)
    REQUIRE(uint32_t(c.cutGen) == (r.io->cuts(ids[size_t(i)]) & 0xffff));
    Command x = cmd(ids[size_t(i)], c.gate ? CommandType::SetGate : CommandType::SetCv);
    x.generation = c.generation;
    x.revision = c.revision;
    x.port = out(p);
    x.value = value;
    x.timeBase = TimeBase::DueHost;
    x.hostNanos = c.host;
    x.cutGeneration = c.cutGen;
    if (c.gate) open[size_t(p)] = value >= 0.5f;
    if (later) { inFlight.push_back(InFlight{x, c}); return; }
    REQUIRE(r.io->renderRing(ids[size_t(i)]).push(x));
    pushed.push_back(c);
  }
  void pushNext(int p, bool later = false) {
    push(p, roleGate[size_t(p)] ? (open[size_t(p)] ? 0.f : 1.f) : 0.001f * float(rnd(1, 900)), later);
  }
  // A role change of instance i under a new lease revision, its commands outstanding: the producer's resync states each of
  // its gates low.
  // Half the time without the lows (a producer that has not resynced yet), and sometimes a further grant drops the lows
  // it pushed (Codex fixD4 #2: then neither a gate command nor the port's last kind names the gate; the role does).
  void swap(int i) {
    if (outstanding(i)) ++leaseOutstanding;
    for (int p = 1; p <= kPorts; ++p)
      if (owner[size_t(p)] == i) roleGate[size_t(p)] = !roleGate[size_t(p)];
    ++revision[size_t(i)];
    lease(i);
    const bool lows = rnd(0, 1) == 0;
    for (int p = 1; p <= kPorts; ++p)
      if (owner[size_t(p)] == i && roleGate[size_t(p)]) { open[size_t(p)] = lows; if (lows) push(p, 0.f); }
    if (rnd(0, 2) == 0) { ++revision[size_t(i)]; lease(i); }   // a further grant, same roles: the pending lows go
  }
  // Port p moves from its owner to `to` (shrink, a cycle, grant, a cycle), both with commands outstanding.
  void transfer(int p, int to) {
    const int from = owner[size_t(p)];
    if (outstanding(from) && outstanding(to)) ++transferOutstanding;
    owner[size_t(p)] = to;
    roleGate[size_t(p)] = rnd(0, 1) == 0;   // its role for the new owner
    ++revision[size_t(from)];
    lease(from);
    cycle(true, false);
    ++revision[size_t(to)];
    lease(to);
    cycle(true, false);
    open[size_t(p)] = false;
  }
  // The in-flight commands: pushed after the render call that followed their stamp.
  void pushInFlight() {
    for (const InFlight& f : inFlight) {
      REQUIRE(r.io->renderRing(f.x.instanceId).push(f.x));
      pushed.push_back(f.c);
    }
    inFlight.clear();
  }
  void restart() {
    r.io->reclaim();
    r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
    ++generation;
    r.io->publishEpoch(generation, kFrames);
    pushed.clear();
    pending.clear();
    inFlight.clear();
    for (PortState& s : port) s = PortState{};
    for (int i = 0; i < kVoices; ++i) { ++revision[size_t(i)]; lease(i); }
    for (bool& o : open) o = false;
    cyclesSinceStart = 0;
    ++restarts;
  }

  // The oracle's lease change for instance i (the control ring drains first): its pending commands of another revision
  // go; a port leaving it is 0.
  void oracleLease(int i) {
    std::vector<Cmd> keep;
    for (const Cmd& c : pending) if (!(c.inst == i && c.revision != revision[size_t(i)])) keep.push_back(c);
    pending = keep;
    const unsigned now = maskOf(i);
    for (int p = 1; p <= kPorts; ++p)
      if ((leaseMask[size_t(i)] & (1u << (p - 1))) && !(now & (1u << (p - 1)))) port[size_t(p)] = PortState{};
    leaseMask[size_t(i)] = now;
    leaseGates[size_t(i)] = pendingGates[size_t(i)];
  }
  bool accepted(const Cmd& c) const {   // a command the lease takes (its revision, its port)
    return c.generation == generation && c.revision == revision[size_t(c.inst)] && owner[size_t(c.port)] == c.inst;
  }

  // One cycle: valid or not, with a sample-time break first or not. The oracle's expected frames, the io core's render,
  // the comparison.
  void cycle(bool valid, bool brk) {
    if (brk) r.sample += 48;   // 48 frames skipped; the host clock did not jump
    const CycleInfo c = r.next(valid);
    if (valid && (brk || cyclesSinceStart == 0)) { refSample = c.outputSample; refHost = c.outputHostNanos; }
    if (refHost == 0) { refSample = c.outputSample; refHost = c.outputHostNanos; }
    const int64_t start = c.outputSample;
    for (int i = 0; i < kVoices; ++i) if (leaseChanged[size_t(i)]) { oracleLease(i); leaseChanged[size_t(i)] = false; }
    // The cut generation's fence (the drain, before any conversion): a command stamped before a cut of its instance.
    {
      std::vector<Cmd> keep;
      for (const Cmd& x : pushed) {
        if (x.generation == generation && x.cutGen != uint16_t(cutsSeen[size_t(x.inst)])) {
          ++staleFenced;
          if (x.gate && accepted(x)) port[size_t(x.port)] = PortState{0.f, true};
          continue;
        }
        keep.push_back(x);
      }
      pushed = keep;
    }
    // The cuts.
    const bool lineRestart = valid && (brk || cyclesSinceStart == 0);
    std::array<bool, kVoices> cut{};
    for (int i = 0; i < kVoices; ++i) {
      bool drained = false, isPending = false;
      for (const Cmd& x : pushed) drained = drained || (x.inst == i && x.generation == generation);
      for (const Cmd& x : pending) isPending = isPending || x.inst == i;
      cut[size_t(i)] = (!valid && (drained || isPending)) || (lineRestart && isPending);
      if (cut[size_t(i)]) ++(valid ? restartCuts : invalidCuts);
    }
    for (int i = 0; i < kVoices; ++i) {
      if (!cut[size_t(i)]) continue;
      const auto discard = [&](const Cmd& x) {   // a discarded gate command of the current lease lowers its port
        if (x.gate && accepted(x)) port[size_t(x.port)] = PortState{0.f, true};
      };
      std::vector<Cmd> keep;
      for (const Cmd& x : pending) (x.inst == i ? discard(x) : keep.push_back(x));
      pending = keep;
      for (const Cmd& x : pushed) if (x.inst == i && x.generation == generation) discard(x);
      for (int p = 1; p <= kPorts; ++p) {
        if (owner[size_t(p)] != i) continue;
        const bool byRole = (leaseMask[size_t(i)] & leaseGates[size_t(i)] & (1u << (p - 1))) != 0;
        if (byRole && !port[size_t(p)].gateKind && port[size_t(p)].value != 0.f) ++roleOnlyLowered;
        if (byRole) port[size_t(p)] = PortState{0.f, true};   // the current role: low as a gate (Codex fixD4 #2)
        else if (port[size_t(p)].gateKind) port[size_t(p)].value = 0.f;
      }
      ++cutsSeen[size_t(i)];
    }
    // The conversions (the line of this cycle), in push order.
    if (valid)
      for (const Cmd& x : pushed) {
        if (cut[size_t(x.inst)] || !accepted(x)) continue;
        Cmd y = x;
        y.due = std::max(sampleOf(x.host), start);
        pending.push_back(y);
      }
    pushed.clear();
    // The render, the expected frames.
    std::array<std::array<float, kFrames>, kPorts + 1> expect{};
    std::array<std::array<bool, kFrames>, kPorts + 1> edge{};
    std::vector<Cmd> keep;
    for (int f = 0; f < c.frames; ++f) {
      for (const Cmd& x : pending) {
        if (x.due != start + f) continue;
        port[size_t(x.port)] = PortState{x.gate ? (x.value >= 0.5f ? 0.5f : 0.f) : x.value, x.gate};
        for (int d = -kTolerance; d <= kTolerance; ++d)
          if (f + d >= 0 && f + d < kFrames) edge[size_t(x.port)][size_t(f + d)] = true;
      }
      for (int p = 1; p <= kPorts; ++p) expect[size_t(p)][size_t(f)] = port[size_t(p)].value;
    }
    for (const Cmd& x : pending) if (x.due >= start + c.frames) keep.push_back(x);
    pending = keep;
    r.io->render(c, r.ptrs.data(), kChans);
    ++cyclesSinceStart;
    pushInFlight();   // the paused producers resume
    for (int p = 1; p <= kPorts; ++p)
      for (int f = 0; f < c.frames; ++f) {
        if (edge[size_t(p)][size_t(f)]) continue;
        ++framesCompared;
        if (r.at(p - 1, f) != expect[size_t(p)][size_t(f)]) {
          CAPTURE(p);
          CAPTURE(f);
          CAPTURE(valid);
          CAPTURE(brk);
          CHECK(r.at(p - 1, f) == expect[size_t(p)][size_t(f)]);   // I1-I4
          throw std::runtime_error("the output left the oracle");
        }
      }
  }
};

}  // namespace

TEST_CASE("phase D fixes D: property: cut on anomaly against its oracle, every frame: I1-I4") {
  for (uint32_t seed = 1; seed <= 6; ++seed) {
    CAPTURE(seed);
    World w(seed);
    int invalidLeft = 0;
    bool failed = false;
    try {
      for (int step = 0; step < 1500; ++step) {
        for (int i = 0; i < kVoices; ++i) {
          if (w.rnd(0, 50) == 0) w.swap(i);
          for (int p = 1; p <= kPorts; ++p)
            if (w.owner[size_t(p)] == i && w.rnd(0, 3) == 0) {
              const bool later = w.rnd(0, 3) == 0;   // pushed after the coming render call
              if (later) ++w.freshInFlight;
              w.pushNext(p, later);
            }
        }
        if (invalidLeft == 0 && w.cyclesSinceStart > 120 && w.rnd(0, 25) == 0) invalidLeft = w.rnd(1, 4);
        const bool valid = invalidLeft == 0;
        if (!valid) --invalidLeft;
        const bool brk = valid && w.cyclesSinceStart > 2 && w.rnd(0, 60) == 0;
        w.cycle(valid, brk);
        if (valid && w.rnd(0, 90) == 0) {
          const int p = w.rnd(1, kPorts);
          int to = w.rnd(0, kVoices - 1);
          if (to == w.owner[size_t(p)]) to = (to + 1) % kVoices;
          for (int q = 1; q <= kPorts; ++q) if (w.owner[size_t(q)] == w.owner[size_t(p)] || w.owner[size_t(q)] == to) w.pushNext(q);
          w.transfer(p, to);
        }
        if (valid && (w.rnd(0, 700) == 0 || (step >= 700 && w.restarts == 0))) w.restart();
      }
    } catch (const std::runtime_error&) {
      failed = true;
    }
    CHECK_FALSE(failed);
    MESSAGE("seed " << seed << ": " << w.framesCompared << " frames compared, " << w.invalidCuts << " cuts by a cycle without timestamps, "
                    << w.restartCuts << " by a line restart, " << w.leaseOutstanding << " lease changes and " << w.transferOutstanding
                    << " transfers with commands outstanding, " << w.restarts << " restarts, " << w.freshInFlight << " in-flight pushes, "
                    << w.staleFenced << " dropped by the cut generation, " << w.roleOnlyLowered << " gates lowered by role alone");
    if (failed) break;
    CHECK(w.invalidCuts >= 20);
    CHECK(w.restartCuts >= 5);
    CHECK(w.leaseOutstanding >= 10);
    CHECK(w.transferOutstanding >= 3);
    CHECK(w.restarts >= 1);
    CHECK(w.staleFenced >= 5);
    CHECK(w.freshInFlight >= 100);
    CHECK(w.roleOnlyLowered >= 3);
    CHECK(w.r.io->counters().dropped == 0);
  }
}
