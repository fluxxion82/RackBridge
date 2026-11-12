// Phase D fixes D-F: a property test of "cut on anomaly" (io_core.h, kRenderDrainPerCycle's comment) against an
// independent oracle of the rules, compared on every rendered frame.
//
// The world: four instances on the eight ES-8 outputs of the rig, each holding ports under a lease of its own (with its
// gate identity, SetGatePorts) and pushing DueHost gate and CV commands (host times on the device's true line; due samples
// per port strictly increasing) stamped with the cut generation read when they were made; some are pushed only after the
// render call that follows (a producer paused between stamp and push, on both sides of a cut). Random cycles: stretches
// without timestamps, sample-time breaks (the line restarts), restarts (a new epoch), role swaps under new grants with
// commands outstanding (sometimes without the producer's lows, sometimes followed by a grant that drops them), ports
// moving between instances serialized (shrink, then grant) and not (the new holder's grant drained before the old
// holder's shrink: overlapping leases), and Mixer route banks on CV ports that go stale under a role swap followed at
// once by a cut.
//
// The oracle models the rules, not the code. Per cycle, slot by slot as the io thread drains them: the instance's lease
// changes (pending commands of another revision dropped, leaving ports it owns cleared, every instance's owed low
// settled once its fence opens), its cut decision (a cycle without timestamps: commands drained or pending; a line
// restart: commands pending), its commands in push order (an older cut generation dropped and its gate's port lowered
// through the fence; in an anomaly discarded and lowered likewise; else converted on the cycle's line and queued unless
// fenced), its cut (pending discarded with their gates lowered, every gate of its grant's identity lowered as an
// ordinary gate-low of its grant revision, owed while another holder's overlapping lease fences it, its owned gate-kind
// ports low). Then the frames: commands applied at their due frame through the fence, route banks bound fresh (the
// sum), stale (fading out unless a level of a newer grant yields it) or not at all (the level). Invariants:
//  (I1) no DueHost command is applied after an anomaly it predates (nor one stamped before a cut);
//  (I2) after a cut every gate port of the instance's grant is low until a command stamped after the cut raises it,
//       unless an earlier holder's overlapping lease still holds it (then that holder's value, the low owed);
//  (I3) with no anomaly, output equals the oracle (every frame; edges within 2 frames; route fades excepted);
//  (I4) nothing is applied out of per-instance order (due samples per port strictly increase: an inversion shows).
//  (I5, Task 15c) every cut's classification and the cut record equal the oracle's after every cycle: a cut at a sample
//       break is eligible (one event per break with an eligible cut, one cut per instance), a cut at a start a failing
//       ContinuousReanchor, a cut without timestamps undecided (the gauges) until the next valid cycle decides it
//       (InvalidThenBreak, its instance's later cuts OverBound; else InvalidContinuous); its discards are the commands it
//       discarded as they were drained; and the record's identities with the io core's counters hold.
// Non-vacuity per run: each kind of cut, lease changes and transfers with commands outstanding, overlapping transfers
// with an owed low, stale banks cut, stale in-flight pushes dropped, restarts.
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "test_scale.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <vector>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {

constexpr int kPorts = 8;
constexpr int kVoices = 4;
constexpr int kTolerance = 2;      // frames: the filtered line's rounding at an edge
constexpr int kFadeWindow = 1024;  // frames: a route fade (480 at 48 kHz) and its settling, not compared

struct Cmd {
  int inst{0};
  int port{0};
  bool gate{false};
  float value{0.f};
  uint32_t revision{0};
  uint32_t generation{0};
  uint64_t host{0};
  int64_t due{0};
  uint16_t cutGen{0};
};

struct LeaseAct {   // a SetGatePorts and its SetLease, as the instance's control ring carries them
  unsigned mask{0}, gates{0};
  uint32_t revision{0};
};

struct PortState {
  float value{0.f};
  bool gateKind{false};
  uint32_t owner{0};      // instance index + 1 (0: none)
  uint32_t revision{0};   // of the command that last set the level (0: cleared)
};

struct OLease {   // the renderer's lease, as the oracle tracks it
  unsigned mask{0}, gates{0}, nextGates{0}, owed{0};
  uint32_t revision{0}, nextRevision{0};
};

struct Bank {   // a Mixer bank of one instance on one port: offset volts, published under `revision`
  bool on{false};
  int inst{0};
  int port{0};
  float level{0.f};
  uint32_t revision{0};
  int64_t freshSince{-1}, staleSince{-1};   // the sample a fade began (-1: none)
};

struct World {
  Rig r;
  std::mt19937 rng;
  int64_t refSample{0};
  uint64_t refHost{0};
  uint32_t generation{kGen};
  // The producers' view.
  std::array<uint32_t, kVoices> ids{}, revision{};
  std::array<int, kPorts + 1> owner{};
  std::array<bool, kPorts + 1> roleGate{}, open{}, bankPort{};
  std::array<int64_t, kPorts + 1> lastDue{};
  // The oracle.
  std::array<OLease, kVoices> lease{};
  std::array<std::vector<LeaseAct>, kVoices> control{};
  std::array<std::vector<Cmd>, kVoices> pushed{};
  std::vector<Cmd> pending;
  std::array<PortState, kPorts + 1> port{};
  std::array<uint32_t, kVoices> cutsSeen{};
  std::array<Bank, kVoices> bank{};
  std::array<int64_t, kPorts + 1> releasedSince{};
  struct InFlight { Command x; Cmd c; };
  std::vector<InFlight> inFlight;
  int cyclesSinceStart{0};
  // Counts.
  int invalidCuts{0}, restartCuts{0}, leaseOutstanding{0}, transferOutstanding{0}, overlapOwed{0}, staleBankCuts{0};
  int staleFenced{0}, restarts{0}, framesCompared{0};
  int retires{0}, retireSettled{0};
  // Task 15c (I5): the oracle's cut record and its undecided cuts per slot (voice i is slot i throughout).
  CutRecord expectRec{};
  struct Und { uint32_t cuts{0}, first{0}, rest{0}; };
  std::map<uint32_t, Und> und;   // by instance id (Codex review of 43aee1c #3: a retired voice's successor is another instance)
  int undecidedOfRetired{0};     // non-vacuity: stretches decided with a retired instance's undecided cuts
  // Codex confirmation of 4870de7 #1: the io core's undecided table holds 2 x IoCore::kMaxInstances instances; a cut of a
  // further distinct instance in the same stretch is untracked (never merged into another's entry).
  static constexpr size_t kUndecidedEntries = 2 * size_t(IoCore::kMaxInstances);
  int churns{0};
  std::array<int, 8> byCause{};   // every classification the oracle made, over all starts (non-vacuity)
  int undecidedDecided{0};
  void classify(CutCause why, uint32_t discards) {
    ++byCause[size_t(why)];
    if (why == CutCause::DestinationBreak || why == CutCause::InvalidThenBreak) {
      ++expectRec.eligibleCuts;
      expectRec.eligibleDiscards += discards;
      return;
    }
    ++expectRec.failingCuts;
    expectRec.failingDiscards += discards;
    if (why == CutCause::InvalidContinuous) ++expectRec.failingBy.invalidContinuous;
    if (why == CutCause::ContinuousReanchor) ++expectRec.failingBy.continuousReanchor;
    if (why == CutCause::OverBound) { ++expectRec.failingBy.overBound; ++expectRec.overBound; }
  }
  std::array<int, kVoices> grantIn{};   // a retired instance's successor: its grant comes this many cycles later
  bool waiting(int i) const { return grantIn[size_t(i)] > 0; }

  explicit World(uint32_t seed) : rng(seed) {
    for (int i = 0; i < kVoices; ++i) { ids[size_t(i)] = r.io->allocate(); revision[size_t(i)] = 1; }
    for (int p = 1; p <= kPorts; ++p) { owner[size_t(p)] = (p - 1) / 2; roleGate[size_t(p)] = p % 2 == 1; }
    for (int i = 0; i < kVoices; ++i) grant(i);
    for (int k = 0; k < 150; ++k) cycle(true, false);
  }
  int rnd(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }
  uint64_t hostOf(int64_t s) const { return refHost + uint64_t(std::llround(double(s - refSample) * double(kCycleNanos) / kFrames)); }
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
  // A grant of instance i over `mask` (its current ports by default): SetGatePorts then SetLease, same revision.
  void grant(int i, int maskOverride = -1) {
    const unsigned mask = maskOverride < 0 ? maskOf(i) : unsigned(maskOverride);
    const unsigned gates = gatesOf(i) & mask;
    Command g = cmd(ids[size_t(i)], CommandType::SetGatePorts);
    g.generation = generation;
    g.revision = revision[size_t(i)];
    g.ports = maskPorts(gates);
    REQUIRE(r.io->controlRing(ids[size_t(i)]).push(g));
    Command l = cmd(ids[size_t(i)], CommandType::SetLease);
    l.generation = generation;
    l.revision = revision[size_t(i)];
    l.ports = maskPorts(mask);
    REQUIRE(r.io->controlRing(ids[size_t(i)]).push(l));
    control[size_t(i)].push_back(LeaseAct{mask, gates, revision[size_t(i)]});
  }
  bool outstanding(int i) const {
    if (!pushed[size_t(i)].empty()) return true;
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
    c.cutGen = uint16_t(cutsSeen[size_t(i)]);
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
    pushed[size_t(i)].push_back(c);
  }
  void pushNext(int p, bool later = false) {
    if (bankPort[size_t(p)] || waiting(owner[size_t(p)])) return;   // a bank's port; a successor not granted yet
    push(p, roleGate[size_t(p)] ? (open[size_t(p)] ? 0.f : 1.f) : 0.001f * float(rnd(1, 900)), later);
  }
  // A role change of instance i under a new grant, commands outstanding; half the time without the producer's lows, and
  // sometimes a further grant drops them. A Mixer bank of i goes stale (its port is a gate now).
  void swap(int i) {
    if (waiting(i)) return;
    if (outstanding(i)) ++leaseOutstanding;
    for (int p = 1; p <= kPorts; ++p)
      if (owner[size_t(p)] == i) { roleGate[size_t(p)] = !roleGate[size_t(p)]; bankPort[size_t(p)] = false; }
    ++revision[size_t(i)];
    grant(i);
    const bool lows = rnd(0, 1) == 0;
    for (int p = 1; p <= kPorts; ++p)
      if (owner[size_t(p)] == i && roleGate[size_t(p)]) { open[size_t(p)] = lows; if (lows) push(p, 0.f); }
    if (rnd(0, 2) == 0) { ++revision[size_t(i)]; grant(i); }
  }
  // Port p moves to `to`. Serialized: the shrink, a cycle, the grant, a cycle. Overlapping: the new holder's grant drains
  // before the old holder's shrink (in an earlier cycle, or in the same one when its slot comes first).
  void transfer(int p, int to, bool overlap) {
    const int from = owner[size_t(p)];
    if (outstanding(from) && outstanding(to)) ++transferOutstanding;
    owner[size_t(p)] = to;
    roleGate[size_t(p)] = overlap || rnd(0, 1) == 0;   // an overlapping one becomes a gate: its cleanup low is owed
    open[size_t(p)] = false;
    bankPort[size_t(p)] = false;
    if (!overlap) {
      ++revision[size_t(from)];
      grant(from);
      cycle(true, false);
      ++revision[size_t(to)];
      grant(to);
      cycle(true, false);
      return;
    }
    ++revision[size_t(to)];
    grant(to);   // the new holder first
    const int variant = rnd(0, 3);
    if (variant == 3) {   // the old holder is cut during the overlap (its own gate on p owed), then the newcomer retires
      cycle(true, false);
      cycleWithCut(from);
      owner[size_t(p)] = from;   // the transfer is abandoned: p stays the old holder's
      retire(to);
      roleGate[size_t(p)] = true;
      open[size_t(p)] = false;
      push(p, 1.f);              // the old holder's fresh note, before any grant: a stale debt must not cut it later
      cycle(true, false);
      return;
    }
    const bool sameCycle = to < from && variant == 0;
    if (!sameCycle) {
      for (int q = 1; q <= kPorts; ++q) if (owner[size_t(q)] == to && q != p) pushNext(q);
      cycleWithCut(to);   // while the leases overlap, the new holder is cut (a cycle without timestamps)
    }
    if (variant == 2) {   // the old holder retires instead of shrinking: its lease goes; the newcomer plays at once
      retire(from);
      roleGate[size_t(p)] = true;
      open[size_t(p)] = false;
      push(p, 1.f);
    }
    else {
      ++revision[size_t(from)];
      grant(from);   // the old holder's shrink
    }
    cycle(true, false);
  }
  // A cycle without timestamps in which instance i has a command drained: i is cut.
  void cycleWithCut(int i) {
    if (waiting(i)) { cycle(true, false); return; }
    int q = -1;
    for (int p = 1; p <= kPorts; ++p) if (owner[size_t(p)] == i && !bankPort[size_t(p)]) q = p;
    if (q < 0) { cycle(true, false); return; }
    push(q, roleGate[size_t(q)] ? 0.f : 0.001f * float(rnd(1, 900)));
    cycle(false, false);
  }
  // Codex confirmation of 4870de7 #1: inside one stretch without timestamps every voice is cut and handed to a new instance,
  // `rounds` times (4 x rounds distinct instances in well under 0.25 s): more than the undecided table holds.
  void churn(int rounds) {
    for (int k = 0; k < rounds; ++k) {
      for (int i = 0; i < kVoices; ++i) {
        int q = -1;
        for (int p = 1; p <= kPorts; ++p) if (owner[size_t(p)] == i && !bankPort[size_t(p)]) q = p;
        if (q >= 0) push(q, roleGate[size_t(q)] ? 0.f : 0.001f * float(rnd(1, 900)));
      }
      cycle(false, false);
      for (int i = 0; i < kVoices; ++i) retire(i);
    }
    ++churns;
  }
  // A Mixer bank of instance i on a CV port of its own, published under its current grant.
  void publishBank(int i) {
    if (waiting(i) || bankPublishedPending != 0 || (bank[size_t(i)].on && binding(bank[size_t(i)]) == 1)) return;   // one in flight; a fresh one stays
    int p = -1;
    for (int q = 1; q <= kPorts; ++q) if (owner[size_t(q)] == i && !roleGate[size_t(q)]) p = q;
    if (p < 0) return;
    RouteBank b;
    b.generation = generation;
    b.revision = revision[size_t(i)];
    mixWith(b, 1u << (p - 1));
    Route rt;
    rt.id = 1;
    rt.source = uint8_t(RouteSource::Lfo1);
    rt.amount = 0.f;
    rt.offset = float(rnd(1, 9));   // volts: the output is offset / 10
    rt.dest = RouteDest::Mixer;
    rt.index = uint8_t(p);
    b.routes[0] = rt;
    b.count = 1;
    if (r.io->publishRoutes(ids[size_t(i)], b) != RoutePublish::Pushed) return;
    nextBank = Bank{true, i, p, rt.offset / 10.f, b.revision, -1, -1};   // replaces the instance's bank when it drains
    bankPublishedPending = i + 1;
    bankPort[size_t(p)] = true;
  }
  Bank nextBank{};
  int bankPublishedPending{0};   // the SetRoutes on the control ring drains with the next cycle
  void restart() {
    r.io->reclaim();
    r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
    ++generation;
    r.io->publishEpoch(generation, kFrames);
    for (auto& v : pushed) v.clear();
    for (auto& v : control) v.clear();
    pending.clear();
    inFlight.clear();
    expectRec = CutRecord{};   // Task 15c: a start zeroes the record, its gauges included
    und.clear();
    for (PortState& s : port) s = PortState{};
    for (OLease& L : lease) L = OLease{};
    for (Bank& b : bank) b = Bank{};
    releasedSince.fill(0);
    for (bool& b : bankPort) b = false;
    bankPublishedPending = 0;
    grantIn.fill(0);
    for (int i = 0; i < kVoices; ++i) { ++revision[size_t(i)]; grant(i); }
    for (bool& o : open) o = false;
    cyclesSinceStart = 0;
    ++restarts;
  }
  // Instance i retires (released between cycles, as main does when no render runs) and a new instance takes its slot and
  // its ports under a fresh grant. Its lease goes: every debt its lease fenced settles now.
  void retire(int i) {
    const uint32_t old = ids[size_t(i)];
    r.io->release(old);
    std::vector<Cmd> keep;
    for (const Cmd& c : pending) if (c.inst != i) keep.push_back(c);
    pending = keep;
    for (int p = 1; p <= kPorts; ++p) if (port[size_t(p)].owner == uint32_t(i + 1)) port[size_t(p)] = PortState{};
    lease[size_t(i)] = OLease{};
    if (bank[size_t(i)].on) { releasedSince[size_t(bank[size_t(i)].port)] = r.sample; bankPort[size_t(bank[size_t(i)].port)] = false; }
    bank[size_t(i)] = Bank{};
    if (bankPublishedPending == i + 1) { bankPort[size_t(nextBank.port)] = false; bankPublishedPending = 0; }
    pushed[size_t(i)].clear();
    control[size_t(i)].clear();
    std::vector<InFlight> stay;
    for (const InFlight& f : inFlight) if (f.c.inst != i) stay.push_back(f);
    inFlight = stay;
    if (settleOwed() > 0) ++retireSettled;
    ids[size_t(i)] = r.io->allocate();
    REQUIRE((ids[size_t(i)] & 15u) == (old & 15u));   // the same slot: drained in the same order
    for (int p = 1; p <= kPorts; ++p) if (owner[size_t(p)] == i) { open[size_t(p)] = false; bankPort[size_t(p)] = false; }
    grantIn[size_t(i)] = rnd(2, 6);   // no grant meanwhile: no SetLease settles anything by chance (Codex fixD6)
    ++retires;
  }
  void tickGrants() {
    for (int i = 0; i < kVoices; ++i)
      if (grantIn[size_t(i)] > 0 && --grantIn[size_t(i)] == 0) { ++revision[size_t(i)]; grant(i); }
  }
  void pushInFlight() {
    for (const InFlight& f : inFlight) {
      REQUIRE(r.io->renderRing(f.x.instanceId).push(f.x));
      pushed[size_t(f.c.inst)].push_back(f.c);
    }
    inFlight.clear();
  }

  // ---- the oracle ----
  bool leasedToOther(int i, int p) const {
    for (int j = 0; j < kVoices; ++j) if (j != i && (lease[size_t(j)].mask & (1u << (p - 1)))) return true;
    return false;
  }
  bool fenced(int i, uint32_t rev, int p) const {   // portFenced
    if (leasedToOther(i, p)) return true;
    const OLease& L = lease[size_t(i)];
    if (L.mask == 0 && L.revision == 0) return false;
    return rev != L.revision || !(L.mask & (1u << (p - 1)));
  }
  void setLevel(int i, int p, bool gate, float value, uint32_t rev) {
    port[size_t(p)] = PortState{gate ? (value >= 0.5f ? 0.5f : 0.f) : value, gate, uint32_t(i + 1), rev};
    lease[size_t(i)].owed &= ~(1u << (p - 1));   // an accepted command of the debtor: its debt there is obsolete
  }
  void applyCmd(const Cmd& x) { if (!fenced(x.inst, x.revision, x.port)) setLevel(x.inst, x.port, x.gate, x.value, x.revision); }
  void lowerDiscarded(const Cmd& x) { if (x.gate) applyCmd(Cmd{x.inst, x.port, true, 0.f, x.revision, x.generation, 0, 0, 0}); }
  void lowerGate(int i, int p) {   // the cleanup's ordinary gate-low of the current grant
    OLease& L = lease[size_t(i)];
    if (!(L.mask & (1u << (p - 1)))) return;
    if (fenced(i, L.revision, p)) { L.owed |= 1u << (p - 1); return; }
    L.owed &= ~(1u << (p - 1));
    setLevel(i, p, true, 0.f, L.revision);
  }
  int settleOwed() {
    int n = 0;
    for (int i = 0; i < kVoices; ++i)
      for (int p = 1; p <= kPorts; ++p)
        if ((lease[size_t(i)].owed & (1u << (p - 1))) && !fenced(i, lease[size_t(i)].revision, p)) {
          ++overlapOwed;
          ++n;
          lowerGate(i, p);
        }
    return n;
  }
  void leaseAct(int i, const LeaseAct& a) {
    OLease& L = lease[size_t(i)];
    L.nextGates = a.gates;
    L.nextRevision = a.revision;
    std::vector<Cmd> keep;   // pending deadlines of another revision go
    for (const Cmd& c : pending) if (!(c.inst == i && c.revision != a.revision)) keep.push_back(c);
    pending = keep;
    for (int p = 1; p <= kPorts; ++p)
      if ((L.mask & (1u << (p - 1))) && !(a.mask & (1u << (p - 1))) && port[size_t(p)].owner == uint32_t(i + 1)) port[size_t(p)] = PortState{};
    if (L.revision != a.revision) L.owed = 0;
    L.mask = a.mask;
    L.revision = a.revision;
    L.gates = a.gates;
    settleOwed();
  }
  void cutCleanup(int i) {
    std::vector<Cmd> keep;
    for (const Cmd& x : pending) (x.inst == i ? lowerDiscarded(x) : keep.push_back(x));
    pending = keep;
    const OLease& L = lease[size_t(i)];
    for (int p = 1; p <= kPorts; ++p)
      if (L.mask & L.gates & (1u << (p - 1))) lowerGate(i, p);
    for (int p = 1; p <= kPorts; ++p)   // its own gate-kind ports: the same ordinary gate-low (fenced, owed)
      if (port[size_t(p)].owner == uint32_t(i + 1) && port[size_t(p)].gateKind) lowerGate(i, p);
    ++cutsSeen[size_t(i)];
  }
  // A bank's binding on its port now: 0 none, 1 fresh, 2 stale.
  int binding(const Bank& b) const {
    if (!b.on) return 0;
    if (!fenced(b.inst, b.revision, b.port)) return 1;
    if (fenced(b.inst, lease[size_t(b.inst)].revision, b.port)) return 0;
    return 2;
  }

  void cycle(bool valid, bool brk) {
    if (brk) r.sample += 48;
    const CycleInfo c = r.next(valid);
    if (valid && (brk || cyclesSinceStart == 0)) { refSample = c.outputSample; refHost = c.outputHostNanos; }
    if (refHost == 0) { refSample = c.outputSample; refHost = c.outputHostNanos; }
    const int64_t start = c.outputSample;
    const bool lineRestart = valid && (brk || cyclesSinceStart == 0);
    std::array<int, kPorts + 1> before{};
    for (const Bank& b : bank) if (b.on) before[size_t(b.port)] = binding(b);
    // Task 15c (I5): a valid cycle decides every undecided cut first, slot by slot; a break's cycle is the event.
    // The event's members, by instance; its bound: the instances live during its span (every voice's current instance,
    // and every retired instance whose undecided cuts join it).
    std::set<uint32_t> inEvent;
    uint32_t bound = uint32_t(kVoices);
    for (const auto& [id, u] : und)
      if (std::find(ids.begin(), ids.end(), id) == ids.end()) ++bound;
    const auto admit = [&](uint32_t id) {
      if (inEvent.count(id) || inEvent.size() >= bound) return false;
      inEvent.insert(id);
      return true;
    };
    if (valid) {
      for (const auto& [id, u] : und) {
        expectRec.undecidedCuts -= u.cuts;
        expectRec.undecidedDiscards -= u.first + u.rest;
        ++undecidedDecided;
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) ++undecidedOfRetired;
        if (brk) {
          const bool first = admit(id);
          classify(first ? CutCause::InvalidThenBreak : CutCause::OverBound, u.first);
          for (uint32_t k = 1; k < u.cuts; ++k) classify(CutCause::OverBound, k == 1 ? u.rest : 0);
        } else {
          for (uint32_t k = 0; k < u.cuts; ++k) classify(CutCause::InvalidContinuous, k == 0 ? u.first : k == 1 ? u.rest : 0);
        }
      }
      und.clear();
    }
    for (int i = 0; i < kVoices; ++i) {   // slot by slot, as the io thread drains them
      if (bankPublishedPending == i + 1) {   // the SetRoutes drains (before this slot's lease changes: pushed earlier)
        const Bank& old = bank[size_t(i)];
        if (old.on && old.port != nextBank.port) {
          bankPort[size_t(old.port)] = false;
          releasedSince[size_t(old.port)] = start;   // its fade state is the renderer's: not compared for a while
        }
        bank[size_t(i)] = nextBank;
        bank[size_t(i)].freshSince = start;
        bankPublishedPending = 0;
      }
      for (const LeaseAct& a : control[size_t(i)]) leaseAct(i, a);
      control[size_t(i)].clear();
      bool isPending = false;
      for (const Cmd& x : pending) isPending = isPending || x.inst == i;
      const bool anomaly = !valid || (lineRestart && isPending);
      bool cut = false;
      uint32_t discards = 0;
      for (const Cmd& x : pushed[size_t(i)]) {
        if (x.generation != generation) continue;
        if (x.cutGen != uint16_t(cutsSeen[size_t(i)])) { ++staleFenced; ++expectRec.cutFenced; lowerDiscarded(x); continue; }
        if (anomaly) { lowerDiscarded(x); cut = true; ++discards; continue; }
        if (fenced(x.inst, x.revision, x.port)) continue;   // queueCommand refuses it
        Cmd y = x;
        y.due = std::max(sampleOf(x.host), start);
        pending.push_back(y);
      }
      pushed[size_t(i)].clear();
      if (cut || (lineRestart && anomaly) || (!valid && isPending)) {
        const Bank& b = bank[size_t(i)];   // a cut while its stale bank still fades: the low must yield it at once
        if (b.on && binding(b) == 2 && (before[size_t(b.port)] != 2 || start < b.staleSince + 480)) ++staleBankCuts;
        ++(valid ? restartCuts : invalidCuts);
        cutCleanup(i);
        if (!valid) {   // Task 15c (I5): undecided until the next valid cycle
          if (!und.count(ids[size_t(i)]) && und.size() >= kUndecidedEntries) {
            ++expectRec.untrackedCuts;
            expectRec.untrackedDiscards += discards;
          } else {
            Und& u = und[ids[size_t(i)]];
            (u.cuts++ == 0 ? u.first : u.rest) += discards;
            ++expectRec.undecidedCuts;
            expectRec.undecidedDiscards += discards;
          }
        } else {
          CutCause why = brk ? CutCause::DestinationBreak : CutCause::ContinuousReanchor;
          if (why == CutCause::DestinationBreak) {
            if (!admit(ids[size_t(i)])) why = CutCause::OverBound;
          }
          classify(why, discards);
        }
      }
    }
    for (Bank& b : bank) {   // a binding that changed this cycle starts a fade
      if (!b.on) continue;
      const int now = binding(b);
      if (now == 2 && before[size_t(b.port)] != 2) b.staleSince = start;
      if (now == 1 && b.freshSince < 0) b.freshSince = start;
    }
    // The frames.
    std::array<std::array<float, kFrames>, kPorts + 1> expect{};
    std::array<std::array<bool, kFrames>, kPorts + 1> skip{};
    for (int f = 0; f < c.frames; ++f) {
      for (const Cmd& x : pending) {
        if (x.due != start + f) continue;
        applyCmd(x);
        for (int d = -kTolerance; d <= kTolerance; ++d)
          if (f + d >= 0 && f + d < kFrames) skip[size_t(x.port)][size_t(f + d)] = true;
      }
      for (int p = 1; p <= kPorts; ++p) {
        expect[size_t(p)][size_t(f)] = port[size_t(p)].value;
        if (releasedSince[size_t(p)] != 0 && start + f < releasedSince[size_t(p)] + kFadeWindow) skip[size_t(p)][size_t(f)] = true;
      }
      for (const Bank& b : bank) {
        if (!b.on) continue;
        const int bd = binding(b);
        const PortState& s = port[size_t(b.port)];
        if (bd == 1) {
          if (start + f < b.freshSince + kFadeWindow) skip[size_t(b.port)][size_t(f)] = true;
          expect[size_t(b.port)][size_t(f)] = b.level;
        } else if (bd == 2) {
          const bool yielded = s.owner == uint32_t(b.inst + 1) && s.revision > b.revision;
          if (yielded) continue;   // the level, as above
          if (start + f < b.staleSince + kFadeWindow) skip[size_t(b.port)][size_t(f)] = true;
          expect[size_t(b.port)][size_t(f)] = 0.f;
        }
      }
    }
    std::vector<Cmd> keep;
    for (const Cmd& x : pending) if (x.due >= start + c.frames) keep.push_back(x);
    pending = keep;
    if (!inEvent.empty()) ++expectRec.events;
    r.io->render(c, r.ptrs.data(), kChans);
    ++cyclesSinceStart;
    {   // Task 15c (I5): the io core's record against the oracle's, and the record's identities against its counters
      CutRecord got;
      REQUIRE(r.io->cutRecord(got));
      const IoCore::Counters n = r.io->counters();
      const bool same = got.eligibleCuts == expectRec.eligibleCuts && got.eligibleDiscards == expectRec.eligibleDiscards &&
                        got.events == expectRec.events && got.failingCuts == expectRec.failingCuts &&
                        got.failingDiscards == expectRec.failingDiscards && got.failingBy == expectRec.failingBy &&
                        got.overBound == expectRec.overBound && got.undecidedCuts == expectRec.undecidedCuts &&
                        got.undecidedDiscards == expectRec.undecidedDiscards && got.cutFenced == expectRec.cutFenced &&
                        got.untrackedCuts == expectRec.untrackedCuts &&
                        got.untrackedDiscards == expectRec.untrackedDiscards &&
                        got.dropped() == n.dropped + n.unanchored + n.mismatched + n.rewindDropped && got.cuts() == n.cuts;
      if (!same) {
        CAPTURE(valid);
        CAPTURE(brk);
        CAPTURE(got.eligibleCuts);
        CAPTURE(expectRec.eligibleCuts);
        CAPTURE(got.failingCuts);
        CAPTURE(expectRec.failingCuts);
        CAPTURE(got.undecidedCuts);
        CAPTURE(expectRec.undecidedCuts);
        CAPTURE(got.eligibleDiscards);
        CAPTURE(expectRec.eligibleDiscards);
        CHECK(same);   // I5
        throw std::runtime_error("the cut record left the oracle");
      }
    }
    pushInFlight();
    for (int p = 1; p <= kPorts; ++p)
      for (int f = 0; f < c.frames; ++f) {
        if (skip[size_t(p)][size_t(f)]) continue;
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

TEST_CASE("phase D fixes D-F: property: cut on anomaly against its oracle, every frame: I1-I4") {
  int owedTotal = 0, settledTotal = 0, restartCutTotal = 0;
  int destinationTotal = 0, thenBreakTotal = 0, overTotal = 0, retiredTotal = 0, untrackedTotal = 0;   // Task 15c (I5): the eligible causes, over all seeds   // the rare mechanisms: per seed at full size, over all seeds when scaled
  for (uint32_t seed = 1; seed <= 6; ++seed) {
    CAPTURE(seed);
    World w(seed);
    int invalidLeft = 0;
    bool failed = false;
    constexpr int kSteps = rbtest::scaled(1500, 4);   // under a sanitizer a quarter of the cycles per seed; every seed stays
    try {
      for (int step = 0; step < kSteps; ++step) {
        w.tickGrants();
        for (int i = 0; i < kVoices; ++i) {
          if (w.rnd(0, 50) == 0) w.swap(i);
          for (int p = 1; p <= kPorts; ++p)
            if (w.owner[size_t(p)] == i && w.rnd(0, 3) == 0) w.pushNext(p, w.rnd(0, 3) == 0);
          if (w.rnd(0, 30) == 0) w.publishBank(i);
        }
        if (w.churns == 0 && invalidLeft == 0 && step >= kSteps / 2 && w.cyclesSinceStart > 120) w.churn(9);
        if (invalidLeft == 0 && w.cyclesSinceStart > 120 && w.rnd(0, 25) == 0) invalidLeft = w.rnd(1, 4);
        const bool valid = invalidLeft == 0;
        if (!valid) --invalidLeft;
        const bool brk = valid && w.cyclesSinceStart > 2 && w.rnd(0, 60) == 0;
        w.cycle(valid, brk);
        if (valid && w.cyclesSinceStart > 120 && w.rnd(0, 12) == 0) {   // a bank gone stale under a swap, cut at once
          for (int i = 0; i < kVoices; ++i)
            if (!w.waiting(i) && w.bank[size_t(i)].on && w.binding(w.bank[size_t(i)]) == 1) { w.swap(i); w.cycleWithCut(i); break; }
        }
        if (valid && w.rnd(0, 40) == 0) {
          int p = w.rnd(1, kPorts);
          if (w.bankPort[size_t(p)]) continue;
          int to = w.rnd(0, kVoices - 1);
          if (to == w.owner[size_t(p)]) to = (to + 1) % kVoices;
          if (w.waiting(to) || w.waiting(w.owner[size_t(p)])) continue;
          for (int q = 1; q <= kPorts; ++q) if (w.owner[size_t(q)] == w.owner[size_t(p)] || w.owner[size_t(q)] == to) w.pushNext(q);
          w.transfer(p, to, w.cyclesSinceStart > 120 && w.rnd(0, 1) == 0);
        }
        if (valid && (w.rnd(0, 700) == 0 || (step >= kSteps * 7 / 15 && w.restarts == 0))) w.restart();
        if (valid && w.rnd(0, 120) == 0) { const int i = w.rnd(0, kVoices - 1); if (!w.waiting(i)) w.retire(i); }
      }
    } catch (const std::runtime_error&) {
      failed = true;
    }
    CHECK_FALSE(failed);
    MESSAGE("seed " << seed << ": " << w.framesCompared << " frames compared; cuts " << w.invalidCuts << " (no timestamps), "
                    << w.restartCuts << " (line restart), " << w.staleBankCuts << " with a stale bank; " << w.leaseOutstanding
                    << " lease changes and " << w.transferOutstanding << " transfers with commands outstanding; " << w.overlapOwed
                    << " owed lows applied; " << w.staleFenced << " stale in-flight dropped; " << w.restarts << " restarts; "
                    << w.retires << " retirements, " << w.retireSettled << " settling a debt");
    if (failed) break;
    CHECK(w.invalidCuts >= rbtest::atLeast(20, 4));
    CHECK(w.staleBankCuts >= rbtest::atLeast(2, 4));
    CHECK(w.leaseOutstanding >= rbtest::atLeast(10, 4));
    CHECK(w.transferOutstanding >= rbtest::atLeast(3, 4));
    owedTotal += w.overlapOwed;
    settledTotal += w.retireSettled;
    restartCutTotal += w.restartCuts;
    if (!rbtest::kSanitized) { CHECK(w.overlapOwed >= 2); CHECK(w.retireSettled >= 1); CHECK(w.restartCuts >= 5); }
    CHECK(w.staleFenced >= rbtest::atLeast(5, 4));
    CHECK(w.restarts >= rbtest::atLeast(1, 4));
    CHECK(w.retires >= rbtest::atLeast(5, 4));
    CHECK(w.r.io->counters().dropped == 0);
    const auto& by = w.byCause;
    MESSAGE("seed " << seed << " (I5): destination break " << by[0] << ", invalid then break " << by[1] << ", invalid continuous "
                    << by[2] << ", continuous re-anchor " << by[4] << ", over the bound " << by[7] << "; "
                    << w.undecidedDecided << " undecided stretches decided");
    CHECK(w.undecidedDecided >= rbtest::atLeast(20, 4));
    CHECK(by[size_t(CutCause::InvalidContinuous)] >= rbtest::atLeast(20, 4));
    destinationTotal += by[size_t(CutCause::DestinationBreak)];
    thenBreakTotal += by[size_t(CutCause::InvalidThenBreak)];
    overTotal += by[size_t(CutCause::OverBound)];
    retiredTotal += w.undecidedOfRetired;
    CHECK(w.churns == 1);
    untrackedTotal += int(w.expectRec.untrackedCuts);
  }
  CHECK(destinationTotal >= rbtest::atLeast(10, 4));
  CHECK(thenBreakTotal >= 1);
  if (!rbtest::kSanitized) CHECK(overTotal >= 1);
  MESSAGE("(I5) undecided cuts of a retired instance decided: " << retiredTotal << "; untracked cuts: " << untrackedTotal);
  CHECK(untrackedTotal >= 1);
  if (rbtest::kSanitized) {   // 6 seeds x (2, 1) at full size: about a quarter of that in total at a quarter of the cycles
    CHECK(restartCutTotal >= 15);
    CHECK(owedTotal >= 3);
    CHECK(settledTotal >= 1);
  }
}
