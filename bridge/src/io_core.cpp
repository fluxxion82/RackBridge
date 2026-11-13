// The bridge's io-thread core (io_core.h). render() and everything it calls neither allocates, locks, logs nor
// touches Objective-C; -Werror=function-effects verifies it (bridge/CMakeLists.txt).
#include "rackbridge/bridge/io_core.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

namespace rackbridge::bridge {

namespace {

uint64_t doubleBits(double d) noexcept { uint64_t u; std::memcpy(&u, &d, sizeof u); return u; }
double bitsDouble(uint64_t u) noexcept RB_NONBLOCKING { double d; std::memcpy(&d, &u, sizeof d); return d; }
// M4: an input trim in one word, gain in the high 32 bits, offset in the low, as float bits.
uint64_t packTrim(float gain, float offset) noexcept {
  uint32_t g, o;
  std::memcpy(&g, &gain, sizeof g);
  std::memcpy(&o, &offset, sizeof o);
  return (uint64_t(g) << 32) | o;
}
void unpackTrim(uint64_t w, float& gain, float& offset) noexcept RB_NONBLOCKING {
  const uint32_t g = uint32_t(w >> 32), o = uint32_t(w);
  std::memcpy(&gain, &g, sizeof gain);
  std::memcpy(&offset, &o, sizeof offset);
}


// Saturating add: an overflow lands beyond 2^53, which the renderer drops (and counts) instead of wrapping.
int64_t addClamped(int64_t a, int64_t b) noexcept RB_NONBLOCKING {
  int64_t r = 0;
  if (__builtin_add_overflow(a, b, &r)) return a > 0 ? std::numeric_limits<int64_t>::max() : std::numeric_limits<int64_t>::min();
  return r;
}

}  // namespace

const char* renderOrderName(RenderOrder o) {
  switch (o) {
    case RenderOrder::Unknown: return "unknown";
    case RenderOrder::AfterHost: return "after-host";
    case RenderOrder::BeforeHost: return "before-host";
  }
  return "unknown";
}

bool clockPortsValid(const Command& c) noexcept RB_NONBLOCKING {
  if (c.flags & ~7u) return false;
  const PortId ports[3] = {c.port, c.port2, c.port3};
  for (int i = 0; i < 3; ++i) {
    if (!(c.flags & (1u << i))) continue;
    if (portOrdinal(ports[i]) < 0) return false;
    for (int j = 0; j < i; ++j)
      if ((c.flags & (1u << j)) && ports[j] == ports[i]) return false;
  }
  return true;
}

std::chrono::nanoseconds IoCore::retireTimeout(uint32_t bufferFrames, double sampleRate) {
  const std::chrono::nanoseconds floor = std::chrono::milliseconds(100);
  if (!(sampleRate > 0.0) || !std::isfinite(sampleRate)) return floor;
  const double ns = 3.0 * double(bufferFrames) / sampleRate * 1e9;
  if (!(ns < 60e9)) return std::chrono::seconds(60);   // a nonsense buffer size must not hang main for ever
  return std::max(floor, std::chrono::nanoseconds(int64_t(std::ceil(ns))));
}

const char* cutCauseName(CutCause c) {
  switch (c) {
    case CutCause::DestinationBreak: return "destinationBreak";
    case CutCause::InvalidThenBreak: return "invalidThenBreak";
    case CutCause::InvalidContinuous: return "invalidContinuous";
    case CutCause::InvalidTimeout: return "invalidTimeout";
    case CutCause::ContinuousReanchor: return "continuousReanchor";
    case CutCause::PendingFull: return "pendingFull";
    case CutCause::Unplaceable: return "unplaceable";
    case CutCause::OverBound: return "overBound";
  }
  return "?";
}

void IoCore::classifyCut(CutCause why, uint32_t discards) noexcept RB_NONBLOCKING {
  if (why == CutCause::DestinationBreak || why == CutCause::InvalidThenBreak) {
    ++cutRec_.eligibleCuts;
    cutRec_.eligibleDiscards += discards;
    return;
  }
  ++cutRec_.failingCuts;
  cutRec_.failingDiscards += discards;
  CutRecord::FailingBy& by = cutRec_.failingBy;
  switch (why) {
    case CutCause::InvalidContinuous: ++by.invalidContinuous; break;
    case CutCause::InvalidTimeout: ++by.invalidTimeout; break;
    case CutCause::ContinuousReanchor: ++by.continuousReanchor; break;
    case CutCause::PendingFull: ++by.pendingFull; break;
    case CutCause::Unplaceable: ++by.unplaceable; break;
    case CutCause::OverBound: ++by.overBound; ++cutRec_.overBound; break;
    case CutCause::DestinationBreak:
    case CutCause::InvalidThenBreak: break;
  }
}

// Task 15c: entry i's undecided cuts (one instance's) leave the gauges and are classified, in the same publication. `cause`
// is InvalidThenBreak (the stretch ended in the break rule: the oldest cut joins this cycle's event while its members
// admit the instance, every later one of the same instance is OverBound), InvalidContinuous or InvalidTimeout (every one).
void IoCore::decideUndecided(size_t i, CutCause cause, EventMembers& event) noexcept RB_NONBLOCKING {
  Undecided& u = undecided_[i];
  if (u.cuts == 0) return;
  cutRec_.undecidedCuts -= u.cuts;
  cutRec_.undecidedDiscards -= u.firstDiscards + u.restDiscards;
  CutCause first = cause, rest = cause;
  if (cause == CutCause::InvalidThenBreak) {
    rest = CutCause::OverBound;
    if (!event.admit(u.id)) first = CutCause::OverBound;
  }
  classifyCut(first, u.firstDiscards);
  for (uint32_t k = 1; k < u.cuts; ++k) classifyCut(rest, k == 1 ? u.restDiscards : 0);
  u = Undecided{};
}

// Task 15c: a cut in a cycle without timestamps joins its instance's undecided entry (by id; Codex review of 43aee1c #3).
// A full table never merges identities (Codex confirmation of 4870de7 #1): the cut is counted untracked instead.
void IoCore::addUndecided(uint32_t id, uint32_t discards) noexcept RB_NONBLOCKING {
  Undecided* u = nullptr;
  for (Undecided& e : undecided_)
    if (e.cuts != 0 && e.id == id) u = &e;
  for (size_t i = 0; !u && i < undecided_.size(); ++i)
    if (undecided_[i].cuts == 0) u = &undecided_[i];
  if (!u) {
    ++cutRec_.untrackedCuts;
    cutRec_.untrackedDiscards += discards;
    return;
  }
  if (u->cuts++ == 0) {
    u->id = id;
    u->firstFrame = holdRendered_;
    u->firstDiscards = discards;
  } else {
    u->restDiscards += discards;
  }
  ++cutRec_.undecidedCuts;
  cutRec_.undecidedDiscards += discards;
}

const char* routePublishName(RoutePublish r) {
  switch (r) {
    case RoutePublish::Pushed: return "pushed";
    case RoutePublish::Busy: return "busy";
    case RoutePublish::Stale: return "stale";
    case RoutePublish::Full: return "full";
    case RoutePublish::NotLive: return "notLive";
  }
  return "notLive";
}

IoCore::IoCore() {
  // The inert rings are full from the start and never popped: a push into them always fails.
  for (size_t i = 0; i < RenderRing::kCapacity; ++i) inertRender_.push(Command{});
  for (size_t i = 0; i < ControlRing::kCapacity; ++i) inertControl_.push(Command{});
  for (InputCell& c : inputs_) c.trim.store(packTrim(float(kUntrimmedGain), 0.f), std::memory_order_relaxed);
}

void IoCore::setInputTrim(int input, double gain, double offset, bool trimmed) noexcept {
  if (input < 1 || input > InputBlock::kInputs) return;
  const bool ok = std::isfinite(gain) && std::isfinite(offset);
  InputCell& c = inputs_[size_t(input - 1)];
  c.trim.store(ok ? packTrim(float(gain), float(offset)) : packTrim(float(kUntrimmedGain), 0.f), std::memory_order_release);
  c.trimmed.store(ok && trimmed, std::memory_order_relaxed);
}

void IoCore::publishHolds(const HoldState& h) noexcept {
  const uint32_t v = holdsVer_.load(std::memory_order_relaxed);
  holdsVer_.store(v + 1, std::memory_order_relaxed);   // odd: write in progress
  std::atomic_thread_fence(std::memory_order_release);
  holdsSeq_.store(h.seq, std::memory_order_relaxed);
  holdsFence_.store(h.fence, std::memory_order_relaxed);
  holdsInputs_.store(h.inputs, std::memory_order_relaxed);
  holdsOutputs_[0].store(h.outputs.w[0], std::memory_order_relaxed);
  holdsOutputs_[1].store(h.outputs.w[1], std::memory_order_relaxed);
  holdsVer_.store(v + 2, std::memory_order_release);
}

bool IoCore::readHolds(HoldState& out) const noexcept RB_NONBLOCKING {
  for (int k = 0; k < 8; ++k) {   // a writer holds the words for a few stores: a retry or two at most
    const uint32_t v1 = holdsVer_.load(std::memory_order_acquire);
    if (v1 & 1u) continue;
    HoldState h;
    h.seq = holdsSeq_.load(std::memory_order_relaxed);
    h.fence = holdsFence_.load(std::memory_order_relaxed);
    h.inputs = holdsInputs_.load(std::memory_order_relaxed);
    h.outputs.w[0] = holdsOutputs_[0].load(std::memory_order_relaxed);
    h.outputs.w[1] = holdsOutputs_[1].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (holdsVer_.load(std::memory_order_relaxed) == v1) {
      out = h;
      return true;
    }
  }
  return false;
}

uint32_t IoCore::changeHolds(uint32_t inSet, uint32_t inClear, const PortSet& outSet, const PortSet& outClear, uint32_t frames) noexcept {
  std::lock_guard<std::mutex> g(holdsMutex_);
  HoldState h = holdsMain_;
  uint32_t seq = (h.seq + 1) & 0xFFFFFFu;
  if (seq == 0) seq = 1;
  // A fence the io thread has not seen yet survives this publication (Codex round 4): its frames carry over as a max.
  // Neither sequence was seen, so both start at the same cycle and the max is exact; a seen one already holds its
  // deadline there. A sequence seen meanwhile is carried needlessly: a delay, never a shortening.
  const uint32_t pending = holdSeenPub_.load(std::memory_order_acquire) != h.seq ? h.fence : 0u;
  h.fence = std::max(std::min<uint32_t>(frames, kMaxFenceFrames), pending);
  h.inputs = (h.inputs | inSet) & ~inClear;
  h.outputs = (h.outputs | outSet) & ~outClear;
  h.seq = seq;
  holdsMain_ = h;
  publishHolds(h);
  return seq;
}

void IoCore::resetHolds() noexcept {
  // Codex round 5: a start or a stop ends every run that held or fenced anything, so nothing carries forward: the
  // masks and the fence frames go, and the sequence still advances. Batch B: the reset's sequence becomes the base;
  // every ticket at or before it never settles (holdSettled()).
  std::lock_guard<std::mutex> g(holdsMutex_);
  uint32_t seq = (holdsMain_.seq + 1) & 0xFFFFFFu;
  if (seq == 0) seq = 1;
  holdsMain_ = HoldState{};
  holdsMain_.seq = seq;
  publishHolds(holdsMain_);
  holdBase_.store(seq, std::memory_order_release);
}

void IoCore::clearHoldTrack() noexcept {
  holdSeen_ = 0;
  holdSeenPub_.store(0, std::memory_order_relaxed);
  holdRendered_ = holdDeadline_ = 0;
  holdQueueHead_ = holdQueueCount_ = 0;
  holdsRead_ = HoldState{};
}

uint32_t IoCore::setInputHeld(int input, bool held) noexcept {
  const uint32_t bit = input >= 1 && input <= kRouteInputs ? 1u << (input - 1) : 0u;
  return held ? changeHolds(bit, 0, PortSet{}, PortSet{}, 0) : changeHolds(0, bit, PortSet{}, PortSet{}, 0);
}

uint32_t IoCore::setOutputHeld(PortId out, bool held) noexcept {
  const PortSet bit = PortSet::of(portOrdinal(out));
  return held ? changeHolds(0, 0, bit, PortSet{}, 0) : changeHolds(0, 0, PortSet{}, bit, 0);
}

uint32_t IoCore::inputHeld() const noexcept {
  std::lock_guard<std::mutex> g(holdsMutex_);
  return holdsMain_.inputs;
}

PortSet IoCore::outputHeld() const noexcept {
  std::lock_guard<std::mutex> g(holdsMutex_);
  return holdsMain_.outputs;
}

uint32_t IoCore::holdFence(uint32_t frames) noexcept { return changeHolds(0, 0, PortSet{}, PortSet{}, frames); }

void InputsSeqLock::write(const InputsSnapshot& s) noexcept RB_NONBLOCKING {
  const uint32_t v = seq_.load(std::memory_order_relaxed);
  seq_.store(v + 1, std::memory_order_relaxed);   // odd: write in progress
  std::atomic_thread_fence(std::memory_order_release);
  generation_.store(s.generation, std::memory_order_relaxed);
  cycle_.store(s.cycle, std::memory_order_relaxed);
  for (size_t i = 0; i < in_.size(); ++i) {
    in_[i].peak.store(s.in[i].peakVolts, std::memory_order_relaxed);
    in_[i].volts.store(s.in[i].volts, std::memory_order_relaxed);
    in_[i].clips.store(s.in[i].clips, std::memory_order_relaxed);
    in_[i].flags.store(uint8_t((s.in[i].delivered ? 1u : 0u) | (s.in[i].trimmed ? 2u : 0u)), std::memory_order_relaxed);
  }
  for (size_t o = 0; o < outClips_.size(); ++o) outClips_[o].store(s.outputClips[o], std::memory_order_relaxed);
  for (size_t o = 0; o < outVolts_.size(); ++o) outVolts_[o].store(s.outputVolts[o], std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  seq_.store(v + 2, std::memory_order_relaxed);   // even: stable
}

bool InputsSeqLock::tryRead(InputsSnapshot& out, int maxSpins) const noexcept RB_NONBLOCKING {
  for (int spin = 0; spin < maxSpins; ++spin) {
    const uint32_t a = seq_.load(std::memory_order_acquire);
    if (a & 1u) continue;
    InputsSnapshot s;
    s.generation = generation_.load(std::memory_order_relaxed);
    s.cycle = cycle_.load(std::memory_order_relaxed);
    for (size_t i = 0; i < in_.size(); ++i) {
      s.in[i].peakVolts = in_[i].peak.load(std::memory_order_relaxed);
      s.in[i].volts = in_[i].volts.load(std::memory_order_relaxed);
      s.in[i].clips = in_[i].clips.load(std::memory_order_relaxed);
      const uint8_t f = in_[i].flags.load(std::memory_order_relaxed);
      s.in[i].delivered = (f & 1u) != 0;
      s.in[i].trimmed = (f & 2u) != 0;
    }
    for (size_t o = 0; o < outClips_.size(); ++o) s.outputClips[o] = outClips_[o].load(std::memory_order_relaxed);
    for (size_t o = 0; o < outVolts_.size(); ++o) s.outputVolts[o] = outVolts_[o].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (seq_.load(std::memory_order_relaxed) == a) { out = s; return true; }
  }
  return false;
}

void IoCore::resetMeters() noexcept {
  meterState_.fill(MeterState{});
  meters_ = InputsSnapshot{};
  for (size_t i = 0; i < meters_.in.size(); ++i) meters_.in[i].trimmed = inputs_[i].trimmed.load(std::memory_order_relaxed);
  inputsLock_.write(meters_);
}

uint32_t IoCore::takeRouteClips(uint32_t id) noexcept {
  Slot& s = slots_[slotIndex(id)];
  if (id == 0 || idOf(s.state.load(std::memory_order_acquire)) != id) return 0;
  return s.routeClips.exchange(0, std::memory_order_acq_rel);
}

uint32_t IoCore::armTrimStats(int input) noexcept {
  const uint64_t in = input >= 1 && input <= InputBlock::kInputs ? uint64_t(input) : 0;
  uint64_t cur = trimArm_.load(std::memory_order_acquire);
  for (;;) {
    uint32_t seq = uint32_t(cur >> 8) + 1;
    if (seq == 0) seq = 1;
    if (trimArm_.compare_exchange_weak(cur, (uint64_t(seq) << 8) | in, std::memory_order_acq_rel, std::memory_order_acquire))
      return seq;
  }
}

bool IoCore::disarmTrimStats(uint32_t arm) noexcept {
  uint64_t cur = trimArm_.load(std::memory_order_acquire);
  for (;;) {
    if (arm == 0 || uint32_t(cur >> 8) != arm) return false;   // another arm since: not ours to end
    uint32_t seq = uint32_t(cur >> 8) + 1;
    if (seq == 0) seq = 1;
    if (trimArm_.compare_exchange_weak(cur, uint64_t(seq) << 8, std::memory_order_acq_rel, std::memory_order_acquire)) return true;
  }
}

RoutePublish IoCore::publishRoutes(uint32_t id, const RouteBank& bank, uint32_t* seq) noexcept {
  if (!isLive(id)) return RoutePublish::NotLive;
  if (bank.generation == 0 || bank.generation != epoch().generation) return RoutePublish::Stale;
  Slot& s = slots_[slotIndex(id)];
  if (s.routeAck.load(std::memory_order_acquire) != s.routePushed) return RoutePublish::Busy;
  // The io thread uses routeActive (or none); with nothing in flight it reads no other buffer, so this one is ours.
  const int next = s.routeActive.load(std::memory_order_acquire) == 0 ? 1 : 0;
  s.banks[size_t(next)] = bank;
  Command c;
  c.type = CommandType::SetRoutes;
  c.instanceId = id;
  c.generation = bank.generation;
  c.revision = bank.revision;
  c.portMask = uint16_t(next);
  c.invalidationStamp = s.routePushed + 1;
  if (!s.control.push(c)) return RoutePublish::Full;   // the ring's release publishes the bank's bytes with it
  ++s.routePushed;
  if (seq) *seq = s.routePushed;
  return RoutePublish::Pushed;
}

void IoCore::forgetRoutes(Slot& s) noexcept {
  s.routeAck.store(s.routePushed, std::memory_order_release);
  s.fadeCount = 0;   // M6: the renderer holds none of the slot's banks: every fade is over
  s.routeFaded.store(s.routePushed, std::memory_order_release);
  s.routeActive.store(-1, std::memory_order_release);
  s.routeClips.store(0, std::memory_order_relaxed);
  modClear(s.mod);   // a seqlock write under id 0: a read that overlaps it fails, one after it finds no id
}

bool IoCore::modulatorVolts(uint32_t id, std::array<float, kLfos + kEnvelopes>& out) const noexcept {
  ModFrame f;
  if (!modulatorFrame(id, f)) return false;
  out = f.volts;
  return true;
}

bool IoCore::modulatorFrame(uint32_t id, ModFrame& out) const noexcept {
  // The slot Live under this id (a zombie keeps its id and its last publication: refused here), then the publication
  // read whole under this id (mod_publication.h): the id in its tag, validated across the read, keeps out a release's
  // clear, a reused slot's new instance and a cycle written meanwhile.
  if (id == 0) return false;
  const Slot& s = slots_[slotIndex(id)];
  const uint64_t st = s.state.load(std::memory_order_acquire);
  if (idOf(st) != id || phaseOf(st) != Phase::Live) return false;
  // Bounded: a read that met a cycle's write tries again (a write is a few stores); one that keeps meeting them is false.
  for (int attempt = 0; attempt < 4; ++attempt)
    if (modRead(s.mod, id, out, [](size_t) {})) return true;
  return false;
}

RenderRing& IoCore::renderRing(uint32_t id) noexcept {
  assert(id != 0 && "id 0 is a failed attach: it has no ring");
  return id != 0 ? slots_[slotIndex(id)].render : inertRender_;
}

ControlRing& IoCore::controlRing(uint32_t id) noexcept {
  assert(id != 0 && "id 0 is a failed attach: it has no ring");
  return id != 0 ? slots_[slotIndex(id)].control : inertControl_;
}

void IoCore::setSuspended(uint32_t id, bool on) noexcept {
  // seq_cst: the plug-in's lift-then-recheck against a concurrent deactivation relies on it (suspension_gate.h).
  // The io thread's load is an acquire (M7 Task 12c: render(), 2.).
  setSuspendedSteps(id, on, [] {});   // M7 Task 12c: io_core.h (M3: counted first, then the flag)
}

void IoCore::invalidateCalibrationLevels(uint32_t id) noexcept {
  // seq_cst RMW: no bump is lost even if two threads ever made one. The io thread's acquire load at a level's pop
  // sees it whenever that pop comes after the pop of anything main pushed after this call (the rings' release/acquire
  // carries it there), which is what an abort needs (render(), step 2).
  if (id == 0) return;
  slots_[slotIndex(id)].calibrationInvalidations.fetch_add(1, std::memory_order_seq_cst);
}

IoCore::Counters IoCore::counters() const noexcept {
  const Renderer::Stats rs = renderer_.stats();
  Counters c;
  c.late = rs.late;
  c.lateAnchors = rs.lateAnchors;
  c.dropped = rs.dropped;
  c.refused = rs.refused;
  c.fenced = rs.fenced;
  c.unanchored = unanchored_.load(std::memory_order_relaxed);
  c.cuts = cuts_.load(std::memory_order_relaxed);
  c.cutFenced = cutFenced_.load(std::memory_order_relaxed);
  c.rejected = rejected_.load(std::memory_order_relaxed);
  c.mismatched = mismatched_.load(std::memory_order_relaxed);
  c.zombies = zombies_.load(std::memory_order_relaxed);
  c.rewinds = rewinds_.load(std::memory_order_relaxed);
  c.rewindDropped = rewindDropped_.load(std::memory_order_relaxed);
  c.drained = drained_.load(std::memory_order_relaxed);
  c.inputLost = inputLost_.load(std::memory_order_relaxed);
  c.nonFinite = nonFinite_.load(std::memory_order_relaxed);
  c.trimStatsOverruns = trimStatsOverruns_.load(std::memory_order_relaxed);
  c.timelineReanchors = timelineReanchors_.load(std::memory_order_relaxed);
  c.timelineOutliers = timelineOutliers_.load(std::memory_order_relaxed);
  return c;
}

int IoCore::liveInstances() const noexcept {
  int n = 0;
  for (const Slot& s : slots_) {
    const uint64_t st = s.state.load(std::memory_order_acquire);
    if (idOf(st) != 0 && phaseOf(st) == Phase::Live) ++n;
  }
  return n;
}

uint32_t IoCore::allocate() {
  const uint32_t id = allocate(nextSeq_);
  if (id != 0) nextSeq_ = nextInstanceSequence(nextSeq_);
  return id;
}

uint32_t IoCore::allocate(uint32_t seq) {
  for (size_t i = 0; i < slots_.size(); ++i) {
    Slot& s = slots_[i];
    if (idOf(s.state.load(std::memory_order_acquire)) != 0) continue;   // live, or a zombie: never reused before reclaim()
    const uint32_t id = (seq << 4) | uint32_t(i);
    s.suspended.store(false, std::memory_order_relaxed);
    s.state.store(pack(Phase::Live, id), std::memory_order_release);   // the rings were cleared when the slot was freed
    return id;
  }
  return 0;
}

bool IoCore::isLive(uint32_t id) const {
  if (id == 0) return false;
  const uint64_t st = slots_[slotIndex(id)].state.load(std::memory_order_acquire);
  return idOf(st) == id && phaseOf(st) == Phase::Live;
}

void IoCore::freeSlot(Slot& s) {
  s.render.clear();
  s.control.clear();
  forgetRoutes(s);
  clearConfigCache(s);
  s.leaseRevision.store(0, std::memory_order_relaxed);
  s.clockRevision.store(0, std::memory_order_relaxed);
  publishClockTally(s, ClockTally{}, [] {});   // M7 Task 12d
  s.suspended.store(false, std::memory_order_relaxed);
  s.ackWanted.store(0, std::memory_order_relaxed);   // M7 Task 12a: a reused slot's instance starts with no hold
  s.ackDone.store(0, std::memory_order_relaxed);
  s.timelineHold.store(false, std::memory_order_relaxed);   // M7 Task 12c
  s.stopRequests.store(0, std::memory_order_relaxed);
  s.stopsMade.store(0, std::memory_order_relaxed);
  s.state.store(0, std::memory_order_release);
}

bool IoCore::retire(uint32_t id, std::chrono::nanoseconds timeout) {
  if (!isLive(id)) return true;
  Slot& s = slots_[slotIndex(id)];
  // The io thread is the consumer: it drains both rings, drops the instance from the renderer and acknowledges.
  s.state.store(pack(Phase::Retiring, id), std::memory_order_release);
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    if (phaseOf(s.state.load(std::memory_order_acquire)) == Phase::Retired) {
      freeSlot(s);   // the consumer role came back with the acknowledgement (acq_rel CAS, acquire load)
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  zombies_.fetch_add(1, std::memory_order_relaxed);   // device stalled: never reused until reclaim()
  return false;
}

void IoCore::release(uint32_t id) {
  if (!isLive(id)) return;
  renderer_.dropInstance(id);
  freeSlot(slots_[slotIndex(id)]);
}

void IoCore::prepare(const StartParams& p) {
  renderer_.setSilenced(false);
  renderer_.reset();
  renderer_.resetStats();   // the statistics count since this start
  unanchored_.store(0, std::memory_order_relaxed);
  cuts_.store(0, std::memory_order_relaxed);
  cutFenced_.store(0, std::memory_order_relaxed);
  undecided_ = {};          // M7 Task 15c: a start zeroes the cut record, its gauges included
  cutRec_ = CutRecord{};
  cutRecordLock_.publish(cutRec_);
  rejected_.store(0, std::memory_order_relaxed);
  mismatched_.store(0, std::memory_order_relaxed);
  rewindDropped_.store(0, std::memory_order_relaxed);
  drained_.store(0, std::memory_order_relaxed);   // rewinds_ stays: a lifetime diagnostic
  inputLost_.store(0, std::memory_order_relaxed);
  nonFinite_.store(0, std::memory_order_relaxed);
  trimStatsOverruns_.store(0, std::memory_order_relaxed);
  resetMeters();   // the clip counts restart with the start (and its new generation)
  resetHolds();   // a start holds nothing and owes no fence: a run that held something ended with the restart
  clearHoldTrack();
  renderer_.setSampleRate(p.sampleRate);
  renderer_.setOutputTable(p.table);
  renderer_.setLivenessFrames(int64_t(0.25 * p.sampleRate));
  anchor_.reset();
  timeline_.reset();   // M7 v9: a start is a new timeline (the counters are kept)
  timelineReady_.store(false, std::memory_order_release);
  haveLastValid_ = false;
  lines_ = timeline_.lines();
  restartRequested_.store(false, std::memory_order_release);
  for (Slot& s : slots_) {   // nothing from before this start is applied; the fresh renderer holds no grant or entry
    s.render.clear();
    s.control.clear();
    forgetRoutes(s);
    clearConfigCache(s);
    s.leaseRevision.store(0, std::memory_order_relaxed);
    s.clockRevision.store(0, std::memory_order_relaxed);
    publishClockTally(s, ClockTally{}, [] {});   // M7 Task 12d
  }
  trimFrames_.store(p.trimFrames, std::memory_order_relaxed);
  rateBits_.store(doubleBits(p.sampleRate), std::memory_order_relaxed);
  safetyOffset_.store(0, std::memory_order_relaxed);
  outputLatency_.store(0, std::memory_order_relaxed);
  silencePresentedNanos_.store(0, std::memory_order_relaxed);
  renderOrder_.store(uint8_t(RenderOrder::Unknown), std::memory_order_relaxed);
}

void IoCore::reclaim() {
  epoch_.store(0, std::memory_order_release);
  timelineReady_.store(false, std::memory_order_release);   // M7 Task 12a: stopped, the filter is not ready (the tap waits)
  resetMeters();   // stopped: nothing delivered, no counts
  resetHolds();   // nor any hold or fence (the runs that held them end with the stop)
  clearHoldTrack();
  renderer_.setSilenced(false);
  renderer_.reset();
  anchor_.reset();
  haveLastValid_ = false;
  restartRequested_.store(false, std::memory_order_release);   // the stop satisfies it: the next start is a new timeline
  silencePresentedNanos_.store(0, std::memory_order_relaxed);
  renderOrder_.store(uint8_t(RenderOrder::Unknown), std::memory_order_relaxed);
  for (Slot& s : slots_) {
    const uint64_t st = s.state.load(std::memory_order_acquire);
    if (idOf(st) == 0) continue;
    if (phaseOf(st) != Phase::Live) {   // a zombie (or Retired, never freed): no consumer runs now
      freeSlot(s);
    } else {
      // M7 Task 12a: a timeline hold's wait ends with the stop: everything the instance pushed before its request is
      // cleared here and the renderer was reset above (no clock, nothing pending).
      const uint32_t want = s.ackWanted.load(std::memory_order_acquire);
      s.render.clear();
      s.control.clear();
      s.ackDone.store(want, std::memory_order_release);
      // M7 Task 12c: the renderer reset above: no clock left to stop for the requests made so far.
      s.stopsMade.store(s.stopRequests.load(std::memory_order_acquire), std::memory_order_relaxed);
      forgetRoutes(s);
      clearConfigCache(s);
      // The renderer reset above dropped every grant and entry: main must not read a stale grant while stopped.
      s.leaseRevision.store(0, std::memory_order_relaxed);
      s.clockRevision.store(0, std::memory_order_relaxed);
      publishClockTally(s, ClockTally{}, [] {});   // M7 Task 12d
    }
  }
  zombies_.store(0, std::memory_order_relaxed);
}

void IoCore::setOutputTiming(uint32_t safetyOffset, uint32_t outputLatency) {
  safetyOffset_.store(safetyOffset, std::memory_order_relaxed);
  outputLatency_.store(outputLatency, std::memory_order_relaxed);
}

void IoCore::publishEpoch(uint32_t generation, uint32_t bufferFrames) {
  epoch_.store((uint64_t(generation) << 32) | uint64_t(bufferFrames), std::memory_order_release);
}

bool IoCore::republishBufferFrames(uint32_t generation, uint32_t bufferFrames) {
  if (generation == 0) return false;
  uint64_t e = epoch_.load(std::memory_order_acquire);
  for (;;) {
    if (uint32_t(e >> 32) != generation) return false;   // stopped, restarted, or closed by the io thread
    if (epoch_.compare_exchange_weak(e, (uint64_t(generation) << 32) | uint64_t(bufferFrames), std::memory_order_acq_rel,
                                     std::memory_order_acquire))
      return true;
  }
}

void IoCore::render(const CycleInfo& cycle, float* const* chans, int nChans) noexcept RB_NONBLOCKING {
  render(cycle, InputBlock{}, chans, nChans);
}

// M4: the inputs at the edge (the class comment): stats of the armed input (raw), trim in place, meters, counters.
void IoCore::applyInputs(const CycleInfo& cycle, const InputBlock& input, uint32_t generation, RouteInputs& out) noexcept RB_NONBLOCKING {
  const int frames = cycle.frames;
  if (input.on && (input.valid & input.mapped) != input.mapped) inputLost_.fetch_add(1, std::memory_order_relaxed);
  if (input.nonFinite != 0) nonFinite_.fetch_add(input.nonFinite, std::memory_order_relaxed);
  const uint64_t arm = trimArm_.load(std::memory_order_acquire);
  const int armed = int(arm & 0xff);
  const double rate = bitsDouble(rateBits_.load(std::memory_order_relaxed));
  const int64_t hold = int64_t(kMeterHoldSeconds * (rate > 0.0 ? rate : 48000.0));
  for (int i = 0; i < InputBlock::kInputs; ++i) {
    InputCell& cell = inputs_[size_t(i)];
    float* x = input.chans[size_t(i)];
    const bool delivered = (input.valid & (1u << i)) && x != nullptr && frames > 0;
    InputMeter& meter = meters_.in[size_t(i)];
    MeterState& ms = meterState_[size_t(i)];
    meter.delivered = delivered;
    meter.trimmed = cell.trimmed.load(std::memory_order_relaxed);
    if (armed == i + 1 && frames > 0) {
      InputCycleStats rec;
      rec.delivered = delivered;
      rec.arm = uint32_t(arm >> 8);
      rec.generation = generation;
      rec.raw.frames = uint32_t(frames);
      if (delivered) {
        rec.raw.min = rec.raw.max = x[0];
        for (int f = 0; f < frames; ++f) {
          rec.raw.sum += double(x[f]);
          rec.raw.min = x[f] < rec.raw.min ? x[f] : rec.raw.min;
          rec.raw.max = x[f] > rec.raw.max ? x[f] : rec.raw.max;
          rec.raw.clipped += std::fabs(x[f]) >= float(kTrimClipFraction) ? 1u : 0u;
        }
      }
      if (!trimStats_.push(rec)) trimStatsOverruns_.fetch_add(1, std::memory_order_relaxed);
    }
    if (!delivered) continue;
    float gain = 0.f, offset = 0.f;
    unpackTrim(cell.trim.load(std::memory_order_acquire), gain, offset);
    float peak = 0.f;
    double sum = 0.0;
    bool clipped = false;
    for (int f = 0; f < frames; ++f) {
      clipped = clipped || std::fabs(x[f]) >= float(kTrimClipFraction);
      const float v = gain * x[f] + offset;
      x[f] = v;
      peak = std::max(peak, std::fabs(v));
      sum += double(v);
    }
    // The held peak: a larger one replaces it at once; a smaller one only after kMeterHoldSeconds.
    ms.heldFrames += frames;
    if (peak >= ms.held || ms.heldFrames >= hold) { ms.held = peak; ms.heldFrames = 0; }
    meter.peakVolts = ms.held;
    meter.volts = float(sum / double(frames));
    if (clipped) ++meter.clips;
    out.volts[size_t(i)] = x;
    out.valid |= 1u << i;
    out.nonFinite |= input.nonFiniteInputs & (1u << i);   // M5: an Input envelope reads it low
  }
}

void IoCore::render(const CycleInfo& cycle, const InputBlock& input, float* const* chans, int nChans) noexcept RB_NONBLOCKING {
  // 0. An unexpected sample-time rewind: nothing of the old timeline survives this cycle.
  bool rewound = false;
  if (cycle.timestampValid) {
    rewound = haveLastValid_ && cycle.outputSample < lastValidSample_;
    lastValidSample_ = cycle.outputSample;
    haveLastValid_ = true;
  }
  if (rewound) {
    renderer_.reset();   // levels low, clock entries, leases and pending deadlines forgotten: this cycle renders zeros
    anchor_.reset();     // (onCycle() below would clear it too; explicit, so the rule does not hang on the anchor's guard)
    restartRequested_.store(true, std::memory_order_release);   // before the epoch closes: whoever sees the closed epoch sees the request
    epoch_.store(0, std::memory_order_release);   // the io-side exception to "main publishes the epoch": producers stop
    rewinds_.fetch_add(1, std::memory_order_relaxed);
  }

  // 1. The anchor.
  if (cycle.timestampValid) {
    // M7 v9 (Decision 60): a DueHost command converts with this device's filtered timeline, never with the cycle's raw
    // output stamps (a late HAL anchor holds them off the line for a whole anchor period). sampleFor (the Cycle time
    // base), the render order and everything else keep the raw cycle: the same-device path is unchanged.
    const double rate = bitsDouble(rateBits_.load(std::memory_order_relaxed));
    const TimelineOutput tl = timeline_.update(
        TimelineInput{cycle.outputSample, cycle.outputHostNanos, uint32_t(cycle.frames > 0 ? cycle.frames : 0), rate, cycle.rateScalar});
    timelineReanchors_.store(timeline_.reanchors(), std::memory_order_relaxed);
    timelineOutliers_.store(timeline_.outliers(), std::memory_order_relaxed);
    timelineReady_.store(tl.ready, std::memory_order_release);
    anchor_.onCycle(CycleStamp{cycle.cycleStartNanos, cycle.entryNanos, cycle.outputSample, cycle.frames, tl.hostNanos, rate,
                               tl.rateScalar});
  } else {
    anchor_.reset();
    // Phase D fixes (Codex gate D1 #1): the device's samples go on; the filtered line advances by the cycle's frames, so
    // the next valid cycle is not re-anchored onto a late stamp from this gap alone.
    timeline_.gap(uint32_t(cycle.frames > 0 ? cycle.frames : 0));
  }
  // Phase D fixes D, cut on anomaly (io_core.h): a cycle without a valid anchor converts no DueHost command; a cycle whose
  // filtered line restarted (any re-anchor, a new start) cuts every instance with DueHost commands converted on the old
  // line still pending (they cannot be mixed with conversions on the new one).
  const bool unanchoredCycle = !cycle.timestampValid;
  const bool lineRestarted = cycle.timestampValid && timeline_.lines() != lines_;
  lines_ = timeline_.lines();
  // M7 Task 15c (S12-B): the cycle's line restart is a break of the destination itself only by the sample-time
  // discontinuity rule. Undecided cuts (cycles without timestamps) older than the renderer's liveness window are
  // InvalidTimeout; a valid cycle decides the rest: InvalidThenBreak (joining this cycle's event) when its restart is a
  // break, else InvalidContinuous.
  const bool breakRestart = lineRestarted && timeline_.lastRestart() == TimelineFilter::Restart::Break;
  EventMembers event;
  {
    const double rate = bitsDouble(rateBits_.load(std::memory_order_relaxed));
    const uint64_t liveness = uint64_t(0.25 * (rate > 0.0 ? rate : 48000.0));
    for (size_t i = 0; i < undecided_.size(); ++i)   // timed out first: those are no part of this cycle's event
      if (undecided_[i].cuts != 0 && holdRendered_ - undecided_[i].firstFrame > liveness)
        decideUndecided(i, CutCause::InvalidTimeout, event);
    // The event's bound: the distinct instances live during its span (live now, or holding undecided cuts that join it).
    for (const Slot& s : slots_) {
      const uint64_t st = s.state.load(std::memory_order_acquire);
      if (idOf(st) != 0 && phaseOf(st) == Phase::Live) ++event.bound;
    }
    for (const Undecided& u : undecided_) {
      if (u.cuts == 0) continue;
      const uint64_t st = slots_[slotIndex(u.id)].state.load(std::memory_order_acquire);
      if (!(idOf(st) == u.id && phaseOf(st) == Phase::Live)) ++event.bound;
    }
    if (cycle.timestampValid)
      for (size_t i = 0; i < undecided_.size(); ++i)
        if (undecided_[i].cuts != 0)
          decideUndecided(i, breakRestart ? CutCause::InvalidThenBreak : CutCause::InvalidContinuous, event);
  }

  // 2. Drain every slot.
  const Epoch ep = rewound ? Epoch{0, 0} : epoch();
  uint32_t discarded = 0;   // popped in a rewind cycle and dropped
  const int64_t trim = trimFrames_.load(std::memory_order_relaxed);
  uint64_t drained = 0;
  // M6: a route fade's frames from this cycle's first (the class comment); holdRendered_ counts the frames before it.
  const double fadeRate = bitsDouble(rateBits_.load(std::memory_order_relaxed));
  const uint64_t fadeDeadline = holdRendered_ + uint64_t(std::ceil(kRouteFadeMs * (fadeRate > 0.0 ? fadeRate : 48000.0) / 1000.0)) + 1;
  for (Slot& slot : slots_) {
    const uint64_t st = slot.state.load(std::memory_order_acquire);
    const uint32_t id = idOf(st);
    if (id == 0) continue;
    const Phase phase = phaseOf(st);
    if (phase == Phase::Retired) continue;   // main owns it now
    if (phase == Phase::Retiring) {
      slot.control.clear();
      slot.render.clear();
      clearConfigCache(slot);
      renderer_.dropInstance(id);
      uint64_t expected = pack(Phase::Retiring, id);
      slot.state.compare_exchange_strong(expected, pack(Phase::Retired, id), std::memory_order_acq_rel);
      continue;
    }
    // M7 Task 12a: the timeline hold to acknowledge, loaded before the drains: every command the render thread
    // pushed before its request is then visible to them (the request's release store follows its pushes).
    const uint32_t ackWanted = slot.ackWanted.load(std::memory_order_acquire);
    Command c;
    size_t n = 0;
    for (; n < kControlDrainPerCycle && slot.control.pop(c); ++n) {
      // Producers stamp their own id; a mismatch is a stale id (an instance that detached, whose slot was reused)
      // or a wrong one. Counted apart from the renderer's dropped; status() folds it into dropped.
      if (c.instanceId != id) { mismatched_.fetch_add(1, std::memory_order_relaxed); continue; }
      if (c.type == CommandType::SetRoutes) {
        // M4: the bank of this epoch's generation goes to the renderer; either way the sequence is acknowledged last,
        // so main writes the other buffer only once the renderer let go of it (the class comment).
        if (ep.generation != 0 && c.generation == ep.generation && c.portMask < 2) {
          renderer_.setRoutes(id, &slot.banks[c.portMask]);
          slot.routeActive.store(int8_t(c.portMask), std::memory_order_release);
        } else if (rewound) {
          ++discarded;
        }
        // M6: its fade counts from this cycle (a newer sequence replaces the second entry: a delay, never a shortening).
        slot.fadeQueue[slot.fadeCount < 2 ? slot.fadeCount++ : 1] = Slot::FadePending{c.invalidationStamp, fadeDeadline};
        slot.routeAck.store(c.invalidationStamp, std::memory_order_release);
        continue;
      }
      if (ep.generation == 0 || c.generation != ep.generation) { if (rewound) ++discarded; continue; }   // another timeline
      if (c.type == CommandType::ClockPorts && !clockPortsValid(c)) { rejected_.fetch_add(1, std::memory_order_relaxed); continue; }
      // A calibration level (M3) never reaches a suspended instance's port: the suspension holds CV levels, so one
      // applied here would stand through the export or the deactivation. Nor one stamped (portMask) before a
      // suspension that was lifted before this drain (a suspension shorter than an io cycle, block_assembler.cpp):
      // the count moved since main stamped it. Both read per level, after its pop: a suspension stored before the
      // level was pushed is always seen. The run it belongs to is over (the plug-in aborts on every suspension);
      // every other control command drains as before. Nor one stamped (invalidationStamp) before an abort's
      // invalidateCalibrationLevels(): Cancel leaves the generation, the revision and the suspension count as they
      // were, and the level would land after the abort. A pop that follows the pop of anything main pushed after
      // the abort reads the new count (the rings' release/acquire, then coherence); one that precedes it applies
      // the level before that command, as if the abort came after it.
      if (c.type == CommandType::SetCv && (c.flags & kSetCvCalibration) &&
          (slot.suspended.load(std::memory_order_relaxed) || c.portMask != uint16_t(slot.suspensions.load(std::memory_order_acquire)) ||
           c.invalidationStamp != slot.calibrationInvalidations.load(std::memory_order_acquire)))
        continue;
      if (c.type == CommandType::ClockPorts && slot.configCached) {
        // The render ring's ClockConfig is authoritative (header comment): a claim built before it was sent must
        // not restore the older rate and width.
        c.rate = slot.cachedRate;
        c.pulseWidthMs = slot.cachedPulseWidthMs;
      }
      c.dueSample = cycle.outputSample;
      renderer_.applyNow(c);
    }
    drained += n;
    // Phase D fixes D: an anomaly for this instance (its DueHost commands drained here or pending predate it): cut below.
    const bool anomaly = unanchoredCycle || (lineRestarted && renderer_.hasPendingDueHost(id));
    bool cut = false;   // a DueHost command of this instance was discarded
    uint32_t discards = 0;                         // Task 15c: the cut's discards (each also counted in unanchored)
    CutCause plainWhy = CutCause::Unplaceable;     // Task 15c: outside an anomaly, why the first discard happened
    for (n = 0; n < kRenderDrainPerCycle && slot.render.pop(c); ++n) {
      if (c.instanceId != id) { mismatched_.fetch_add(1, std::memory_order_relaxed); continue; }
      if (ep.generation == 0 || c.generation != ep.generation) { if (rewound) ++discarded; continue; }
      if (c.type == CommandType::ClockPorts && !clockPortsValid(c)) { rejected_.fetch_add(1, std::memory_order_relaxed); continue; }
      // Silence applies at drain time like ClockConfig and is never queued (the renderer refuses a queued one): the
      // render thread pushes it on the first block after a suspension, so a gate pushed before the suspension and
      // still pending is dropped before that block's commands.
      if (c.type == CommandType::Silence) { renderer_.silenceInstance(id); continue; }
      if (c.type == CommandType::ClockConfig) {
        slot.configCached = true;   // the instance's latest intent, with or without a clock entry
        slot.cachedRate = c.rate;
        slot.cachedPulseWidthMs = c.pulseWidthMs;
        // Every ClockConfig applies at drain time, anchored or not, and is never queued: a queued older one (due
        // later through its cycle offset and the trim) could otherwise land after a newer one applied at once, and
        // the producer, which recorded the newer one as sent, would never correct it. Configuration is not
        // timing-critical: a rate or width change may land up to a buffer (plus the trim) early. The drain order
        // (control ring first) already lets a same-cycle ClockConfig win over a ClockPorts.
        c.dueSample = cycle.outputSample;
        renderer_.applyNow(c);
        continue;
      }
      int64_t due = c.dueSample;
      // Phase D fixes E: stamped before a cut of this instance (an older cut generation): dropped, its gate's port low.
      if (c.timeBase == TimeBase::DueHost && c.cutGeneration != uint16_t(slot.cuts.load(std::memory_order_relaxed))) {
        cutFenced_.fetch_add(1, std::memory_order_relaxed);
        c.dueSample = cycle.outputSample;
        renderer_.lowerDiscardedGate(c);
        continue;
      }
      if (c.hostNanos != 0 && c.timeBase == TimeBase::DueHost) {
        // M7 phase D (design §8.3): a foreign engine's command carries its due host time; this device's own newest
        // cycle converts it (its own clock, its own thread). Late ones apply at the buffer's first frame, as ever.
        // Phase D fixes D: cut, never kept, when it cannot be converted consistently: in an anomaly cycle (it predates the
        // anomaly), when the device line cannot place it, or when the pending list cannot take it. Counted in unanchored;
        // a gate command's port goes low now (it may hold a CV level still: the discard invariant, renderer.h).
        const std::optional<int64_t> s = anomaly ? std::nullopt : anchor_.sampleAtHost(c.hostNanos);
        if (!s || renderer_.pendingFull()) {
          unanchored_.fetch_add(1, std::memory_order_relaxed);
          if (discards++ == 0) plainWhy = s ? CutCause::PendingFull : CutCause::Unplaceable;
          cut = true;
          c.dueSample = cycle.outputSample;
          renderer_.lowerDiscardedGate(c);
          continue;
        }
        due = *s;
      } else if (c.hostNanos != 0) {
        const std::optional<int64_t> s = anchor_.sampleFor(c.hostNanos);
        if (!s) {   // no cycle yet, or too old to anchor honestly: dropped, no cut (Task 15c: always failing)
          unanchored_.fetch_add(1, std::memory_order_relaxed);
          ++cutRec_.unanchoredOther;
          continue;
        }
        if (c.type == CommandType::Transport)
          renderOrder_.store(uint8_t(anchor_.hostRenderedBeforeUs(c.hostNanos) ? RenderOrder::AfterHost : RenderOrder::BeforeHost),
                             std::memory_order_relaxed);
        due = addClamped(*s, c.cycleOffset);
      }
      c.dueSample = addClamped(due, trim);   // device frames, converted exactly once
      renderer_.queueCommand(c);             // a full pending list counts in dropped; the next Transport re-anchors
    }
    drained += n;
    // Phase D fixes D: an instance with DueHost commands drained or pending across an anomaly is cut: nothing converted
    // before it survives, its gates go low, and its producers learn of it (cuts(): a Silence and a restating resync).
    if (cut || (lineRestarted && anomaly) || (unanchoredCycle && renderer_.hasPendingDueHost(id))) {
      renderer_.cutInstance(id);
      slot.cuts.fetch_add(1, std::memory_order_release);
      cuts_.fetch_add(1, std::memory_order_relaxed);
      // Task 15c: classified here, at the cut. In a cycle without timestamps: undecided until the next valid cycle.
      if (unanchoredCycle) {
        addUndecided(id, discards);
      } else {
        CutCause why = anomaly ? (breakRestart ? CutCause::DestinationBreak : CutCause::ContinuousReanchor) : plainWhy;
        // The event's bound: one per instance, at most the instances live during its span.
        if (why == CutCause::DestinationBreak && !event.admit(id)) why = CutCause::OverBound;
        classifyCut(why, discards);
      }
    }
    // Both SetLease and ClockPorts apply at drain time (applyNow), so the renderer's revisions are current as of
    // this drain. A later slot's SetLease drained in this same cycle can still zero this slot's clock entry
    // revision, so the published clockRevision can lag by one cycle (harmless: main re-polls).
    slot.leaseRevision.store(renderer_.leaseRevision(id), std::memory_order_relaxed);
    slot.clockRevision.store(renderer_.clockRevision(id), std::memory_order_relaxed);
    publishClockTally(slot, renderer_.clockTally(id), [] {});   // M7 Task 12d: the clock's events by cause, of the last cycle
    // Read after both drains: a running Transport popped above was pushed after the render thread's lift (a seq_cst
    // store sequenced before the push), and the pop's acquire makes that store visible here, so this load cannot
    // return the suspension the lift replaced and turn that Transport into a stop. Read before the drains, a stale
    // true would hold a Transport pushed after the lift until the next Transport. M7 Task 12c: an acquire: a true read
    // from a suspension call makes that call's earlier stores (its stop request, the timeline mark) visible below.
    const bool suspended = slot.suspended.load(std::memory_order_acquire);
    // M7 Task 12c (the owner's decision of 2026-11-10, option (c)): a timeline hold keeps the instance's clock running
    // from its last applied anchor: no stop, no run-line drop, no reset at the lift, no lost pulse. Its one deadline is
    // the renderer's liveness window (0.25 s since the last Transport it applied: then the renderer stops the clock, and
    // the recovery's first Transport starts it with a reset, as before). A suspension of any other cause owes a stop
    // (a stop request, io_core.h) until a suspended cycle makes it; no timeline hold and no lift takes it back. Option
    // (a) is `keepClock = false`.
    const uint32_t stopRequests = slot.stopRequests.load(std::memory_order_acquire);
    const bool keepClock = suspended && slot.timelineHold.load(std::memory_order_acquire) &&
                           stopRequests == slot.stopsMade.load(std::memory_order_relaxed);
    if (keepClock) {
      renderer_.silenceInstance(id);
      renderer_.dropTransports(id);   // every cycle: nothing stamped before the loss acts during the hold or after it
      if (ackWanted != slot.ackDone.load(std::memory_order_relaxed) && slot.render.empty())
        slot.ackDone.store(ackWanted, std::memory_order_release);
    } else if (suspended) {
      // Every pending Transport of this instance becomes a stop (with a positive trim one can stay pending across
      // cycles), then a stop now, then the instance is silenced: its gates low, its pending SetCv/SetGate dropped,
      // its CVs held. The clock entry and its ports stay: the next Transport after reactivation runs the clock.
      renderer_.holdTransports(id);
      Command stop;
      stop.type = CommandType::Transport;
      stop.flags = kTransportHold;   // M5: no host numbers: the generators keep the last tempo
      stop.instanceId = id;
      stop.running = 0;
      stop.dueSample = cycle.outputSample;
      renderer_.applyNow(stop);
      renderer_.silenceInstance(id);
      slot.stopsMade.store(stopRequests, std::memory_order_relaxed);   // M7 Task 12c: the requests seen so far are covered
      // M7 Task 12a: a timeline hold is acknowledged once the slot was seen suspended with everything pushed
      // before the request drained: the stop above, the silence, the routes' fade below, and no Transport stamped
      // before the loss left to act after the recovery (the render thread pushes nothing until it reads the echo).
      if (ackWanted != slot.ackDone.load(std::memory_order_relaxed) && slot.render.empty()) {
        renderer_.dropTransports(id);
        slot.ackDone.store(ackWanted, std::memory_order_release);
      }
    }
    renderer_.holdRoutes(id, suspended);   // M4: a suspended instance's routes fade out (design §5)
  }
  if (drained != 0) drained_.fetch_add(drained, std::memory_order_relaxed);
  if (discarded != 0) rewindDropped_.fetch_add(discarded, std::memory_order_relaxed);
  if (event.n > 0) ++cutRec_.events;   // Task 15c: an eligible break is one event

  // 3. The holds this cycle renders with (read once), the inputs at the edge (M4), then render, then the clip flags.
  RouteInputs routeInputs;
  HoldState holds;
  if (readHolds(holds)) holdsRead_ = holds;   // M7: a torn read renders this cycle with the last good one
  else holds = holdsRead_;
  if (holds.seq != holdSeen_) {   // a new change: its deadline counts from this cycle; none is ever shortened
    holdSeen_ = holds.seq;
    const double rate = bitsDouble(rateBits_.load(std::memory_order_relaxed));
    const uint64_t need = uint64_t(std::ceil(kRouteFadeMs * (rate > 0.0 ? rate : 48000.0) / 1000.0)) + 1 + uint64_t(holds.fence);
    holdDeadline_ = std::max(holdDeadline_, holdRendered_ + need);   // the running maximum: nondecreasing along the FIFO
    if (holdQueueCount_ < kHoldQueue) {
      holdQueue_[(holdQueueHead_ + holdQueueCount_) % kHoldQueue] = HoldPending{holdSeen_, holdDeadline_};
      ++holdQueueCount_;
    } else {   // full: the newest entry takes this sequence and its (larger or equal) deadline
      holdQueue_[(holdQueueHead_ + kHoldQueue - 1) % kHoldQueue] = HoldPending{holdSeen_, holdDeadline_};
    }
    holdSeenPub_.store(holdSeen_, std::memory_order_release);   // its frames are in the deadline: not carried again
  }
  routeInputs.held = holds.inputs;
  routeInputs.heldOutputs = holds.outputs;
  applyInputs(cycle, input, ep.generation, routeInputs);
  const bool silent = renderer_.render(cycle.outputSample, cycle.frames, chans, nChans, routeInputs);
  if (cycle.frames > 0) holdRendered_ += uint64_t(cycle.frames);
  // The newest sequence whose deadline passed: every route it (and every earlier sequence) silenced is at zero.
  bool ack = false;
  uint32_t ackSeq = 0;
  while (holdQueueCount_ > 0 && holdRendered_ >= holdQueue_[holdQueueHead_].deadline) {
    ackSeq = holdQueue_[holdQueueHead_].seq;
    ack = true;
    holdQueueHead_ = (holdQueueHead_ + 1) % kHoldQueue;
    --holdQueueCount_;
  }
  if (ack) holdAck_.store(ackSeq, std::memory_order_release);
  const PortSet oc = renderer_.outputClips();
  for (int o = 0; o < kMaxPorts; ++o) if (oc.test(o)) ++meters_.outputClips[size_t(o)];
  for (Slot& slot : slots_) {
    const uint64_t st = slot.state.load(std::memory_order_acquire);
    const uint32_t id = idOf(st);
    if (id == 0) continue;
    if (const uint32_t rc = renderer_.routeClips(id)) slot.routeClips.fetch_or(rc, std::memory_order_relaxed);
    // M5: the editor's live value bars, only while Live: main clears the publication once the slot is Retired (or
    // freed and reused), and a Retiring slot's reads are refused anyway, so the io thread and main never write it at once.
    if (phaseOf(st) != Phase::Live) continue;
    // M6: the banks rendered for a whole fade since they were taken (routeFadeSettled()).
    if (slot.fadeCount > 0 && holdRendered_ >= slot.fadeQueue[0].deadline) {
      uint32_t faded = 0;
      while (slot.fadeCount > 0 && holdRendered_ >= slot.fadeQueue[0].deadline) {
        faded = slot.fadeQueue[0].seq;
        slot.fadeQueue[0] = slot.fadeQueue[1];
        --slot.fadeCount;
      }
      slot.routeFaded.store(faded, std::memory_order_release);
    }
    const Renderer::ModValues mv = renderer_.modValues(id);
    ModFrame frame;
    for (int n = 0; n < kLfos; ++n) {
      frame.volts[size_t(n)] = mv.lfo[size_t(n)];
      frame.phase[size_t(n)] = mv.lfoPhase[size_t(n)];
      frame.rate[size_t(n)] = mv.lfoRate[size_t(n)];
    }
    for (int n = 0; n < kEnvelopes; ++n) {
      frame.volts[size_t(kLfos + n)] = mv.env[size_t(n)];
      frame.phase[size_t(kLfos + n)] = mv.envPhase[size_t(n)];
      frame.stage[size_t(n)] = uint8_t(mv.envStage[size_t(n)]);
    }
    modPublish(slot.mod, id, frame, mv.live);
  }
  meters_.outputVolts = renderer_.outputVolts();   // M6: the outputs' volts at this cycle's last frame
  meters_.generation = ep.generation;
  ++meters_.cycle;
  inputsLock_.write(meters_);   // one write: every reader sees one cycle's meters and counts
  // M7 Task 15c: the cut record, once per render: every count as of the end of this cycle, in one publication.
  cutRec_.cutFenced = cutFenced_.load(std::memory_order_relaxed);
  cutRec_.mismatched = mismatched_.load(std::memory_order_relaxed);
  cutRec_.rewindDropped = rewindDropped_.load(std::memory_order_relaxed);
  cutRec_.rendererDropped = renderer_.stats().dropped;
  cutRecordLock_.publish(cutRec_);

  // 4. The first buffer that really took the silence branch: when its last frame has left the converter.
  //    inOutputTime (outputHostNanos) already includes the safety offset on this Mac (measured), so adding it
  //    again makes the wait about one safety offset conservative; kept on purpose (the plan's formula).
  if (silent && cycle.timestampValid && silencePresentedNanos_.load(std::memory_order_relaxed) == 0) {
    const double rate = bitsDouble(rateBits_.load(std::memory_order_relaxed));
    if (rate > 0.0) {
      const double frames = double(cycle.frames) + double(safetyOffset_.load(std::memory_order_relaxed)) +
                            double(outputLatency_.load(std::memory_order_relaxed));
      const uint64_t at = cycle.outputHostNanos + uint64_t(frames / rate * 1e9);
      silencePresentedNanos_.store(at != 0 ? at : 1, std::memory_order_release);
    }
  }
}

}  // namespace rackbridge::bridge
