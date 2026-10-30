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

IoCore::IoCore() {
  // The inert rings are full from the start and never popped: a push into them always fails.
  for (size_t i = 0; i < RenderRing::kCapacity; ++i) inertRender_.push(Command{});
  for (size_t i = 0; i < ControlRing::kCapacity; ++i) inertControl_.push(Command{});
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
  // The io thread's load stays relaxed: it only needs eventual visibility.
  if (id == 0) return;
  Slot& s = slots_[slotIndex(id)];
  if (on) s.suspensions.fetch_add(1, std::memory_order_seq_cst);   // M3: counted first (suspensions())
  s.suspended.store(on, std::memory_order_seq_cst);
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
  c.rejected = rejected_.load(std::memory_order_relaxed);
  c.mismatched = mismatched_.load(std::memory_order_relaxed);
  c.zombies = zombies_.load(std::memory_order_relaxed);
  c.rewinds = rewinds_.load(std::memory_order_relaxed);
  c.rewindDropped = rewindDropped_.load(std::memory_order_relaxed);
  c.drained = drained_.load(std::memory_order_relaxed);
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
  for (size_t i = 0; i < slots_.size(); ++i) {
    Slot& s = slots_[i];
    if (idOf(s.state.load(std::memory_order_acquire)) != 0) continue;   // live, or a zombie: never reused before reclaim()
    const uint32_t seq = nextSeq_;
    nextSeq_ = nextInstanceSequence(seq);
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
  clearConfigCache(s);
  s.leaseRevision.store(0, std::memory_order_relaxed);
  s.clockRevision.store(0, std::memory_order_relaxed);
  s.suspended.store(false, std::memory_order_relaxed);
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
  rejected_.store(0, std::memory_order_relaxed);
  mismatched_.store(0, std::memory_order_relaxed);
  rewindDropped_.store(0, std::memory_order_relaxed);
  drained_.store(0, std::memory_order_relaxed);   // rewinds_ stays: a lifetime diagnostic
  renderer_.setSampleRate(p.sampleRate);
  renderer_.setHardwareMap(p.map);
  renderer_.setLivenessFrames(int64_t(0.25 * p.sampleRate));
  anchor_.reset();
  haveLastValid_ = false;
  restartRequested_.store(false, std::memory_order_release);
  for (Slot& s : slots_) {   // nothing from before this start is applied; the fresh renderer holds no grant or entry
    s.render.clear();
    s.control.clear();
    clearConfigCache(s);
    s.leaseRevision.store(0, std::memory_order_relaxed);
    s.clockRevision.store(0, std::memory_order_relaxed);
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
      s.render.clear();
      s.control.clear();
      clearConfigCache(s);
      // The renderer reset above dropped every grant and entry: main must not read a stale grant while stopped.
      s.leaseRevision.store(0, std::memory_order_relaxed);
      s.clockRevision.store(0, std::memory_order_relaxed);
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
  if (cycle.timestampValid)
    anchor_.onCycle(CycleStamp{cycle.cycleStartNanos, cycle.entryNanos, cycle.outputSample, cycle.frames});
  else
    anchor_.reset();

  // 2. Drain every slot.
  const Epoch ep = rewound ? Epoch{0, 0} : epoch();
  uint32_t discarded = 0;   // popped in a rewind cycle and dropped
  const int64_t trim = trimFrames_.load(std::memory_order_relaxed);
  uint64_t drained = 0;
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
    Command c;
    size_t n = 0;
    for (; n < kControlDrainPerCycle && slot.control.pop(c); ++n) {
      // Producers stamp their own id; a mismatch is a stale id (an instance that detached, whose slot was reused)
      // or a wrong one. Counted apart from the renderer's dropped; status() folds it into dropped.
      if (c.instanceId != id) { mismatched_.fetch_add(1, std::memory_order_relaxed); continue; }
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
      if (c.hostNanos != 0) {
        const std::optional<int64_t> s = anchor_.sampleFor(c.hostNanos);
        if (!s) { unanchored_.fetch_add(1, std::memory_order_relaxed); continue; }   // no cycle yet, or too old to anchor honestly
        if (c.type == CommandType::Transport)
          renderOrder_.store(uint8_t(anchor_.hostRenderedBeforeUs(c.hostNanos) ? RenderOrder::AfterHost : RenderOrder::BeforeHost),
                             std::memory_order_relaxed);
        due = addClamped(*s, c.cycleOffset);
      }
      c.dueSample = addClamped(due, trim);   // device frames, converted exactly once
      renderer_.queueCommand(c);             // a full pending list counts in dropped; the next Transport re-anchors
    }
    drained += n;
    // Both SetLease and ClockPorts apply at drain time (applyNow), so the renderer's revisions are current as of
    // this drain. A later slot's SetLease drained in this same cycle can still zero this slot's clock entry
    // revision, so the published clockRevision can lag by one cycle (harmless: main re-polls).
    slot.leaseRevision.store(renderer_.leaseRevision(id), std::memory_order_relaxed);
    slot.clockRevision.store(renderer_.clockRevision(id), std::memory_order_relaxed);
    // Read after both drains: a running Transport popped above was pushed after the render thread's lift (a seq_cst
    // store sequenced before the push), and the pop's acquire makes that store visible here, so this load, which
    // may stay relaxed, cannot return the suspension the lift replaced and turn that Transport into a stop. Read
    // before the drains, a stale true would hold a Transport pushed after the lift until the next Transport.
    const bool suspended = slot.suspended.load(std::memory_order_relaxed);
    if (suspended) {
      // Every pending Transport of this instance becomes a stop (with a positive trim one can stay pending across
      // cycles), then a stop now, then the instance is silenced: its gates low, its pending SetCv/SetGate dropped,
      // its CVs held. The clock entry and its ports stay: the next Transport after reactivation runs the clock.
      renderer_.holdTransports(id);
      Command stop;
      stop.type = CommandType::Transport;
      stop.instanceId = id;
      stop.running = 0;
      stop.dueSample = cycle.outputSample;
      renderer_.applyNow(stop);
      renderer_.silenceInstance(id);
    }
  }
  if (drained != 0) drained_.fetch_add(drained, std::memory_order_relaxed);
  if (discarded != 0) rewindDropped_.fetch_add(discarded, std::memory_order_relaxed);

  // 3. Render.
  const bool silent = renderer_.render(cycle.outputSample, cycle.frames, chans, nChans);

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
