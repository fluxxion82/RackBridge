#pragma once
// M7 Task 12a (design §8.3, Decision 28): one block's place on Live's timeline and the suspension it implies,
// host-independent so the bridge's tests drive the plug-in's sequence (RackBridge.mm's ProcessBlock calls
// timelineBlock() once per block, invalidates a calibration when `offline`, then performTimelineAction()).
//  - A foreign engine (its device is not Live's) places the block with the frame lock (live_timeline.h). Locked: the
//    block is stamped with lock.cycle and lock.liveSample. Unlocked: the block is held, exactly as an offline render's
//    (gates low, CVs hold, nothing queued, the producers forget their notes), and the gate suspends.
//  - The lift after a timeline hold owes no frames (an offline render's 0.25 s is for Live's freeze, M6 L14) but waits
//    until the io thread has handled the hold's suspension (the gate's sequence echoed, io_core.h): the stop, the
//    silence and the routes' fade have run, and nothing pushed before the hold is left, before any recovery command.
//  - From the hold's opening to its lift every block is `offline` for the producers and the assembler, relocked or not:
//    the instance pushes nothing at all while the io thread drains and echoes (its empty ring is the echo's condition),
//    and the lift block's own commands are the first after the hold.
//  - TimelineLossTally keeps each loss's reason (FrameLock clears lastUnlock() at the relock, which now follows within
//    milliseconds) for the status: the last loss's reason and a count per reason; TapOrderTally counts which side of
//    Live's IOProc the tap's runs on.
//  - The same-device path (foreign false) never touches the lock, the hold or the echo: unchanged.
#include <array>
#include <atomic>
#include <cstdint>
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/bridge/suspension_gate.h"
#include "rackbridge/live_timeline.h"

namespace rackbridge::bridge {

struct TimelineBlock {
  FrameLock::Result lock;        // locked: stamp with lock.cycle and lock.liveSample
  bool held{false};              // a foreign engine whose Live timeline is unknown this block
  bool offline{false};           // renderedOffline || held || a hold awaiting its lift: the producers' and the assembler's `offline`
  SuspensionGate::Action action{SuspensionGate::Action::None};
  uint32_t holdSequence{0};      // held: the gate's hold sequence, published after the suspension (performTimelineAction)
  bool holding{false};           // M7 Task 12b: offline for a timeline hold, not a render (the producers follow the notes)
  bool endsHold{false};          // M7 Task 12b: this block's Lift ends a timeline hold (the held notes sound again)
};

// read: the newest Live record read this block (nullptr: no read or a failed one); liftFrames:
// SuspensionGate::offlineLiftFrames for the host's block size and rate; ackSeen: the io thread's echo of the slot's
// hold sequence, read this block before the call (IoCore::suspendAck). Render thread.
inline TimelineBlock timelineBlock(FrameLock& lock, SuspensionGate& gate, bool foreign, bool renderedOffline, bool resetPending,
                                   uint64_t hostNanos, int frames, const LiveCycle* read, int64_t liftFrames,
                                   uint32_t ackSeen) noexcept RB_NONBLOCKING {
  TimelineBlock t;
  if (resetPending || renderedOffline) lock.reset();
  if (foreign && !renderedOffline) t.lock = lock.onBlock(hostNanos, frames, read);
  t.held = foreign && !renderedOffline && !t.lock.locked;
  t.offline = renderedOffline || t.held;
  const bool wasOpen = gate.holdOpen();
  t.action = gate.onBlock(renderedOffline, frames, liftFrames, t.held, ackSeen);
  t.offline = t.offline || gate.holdOpen();   // relocked, awaiting the echo (or a freeze's owed frames): still silent
  t.holdSequence = gate.holdSequence();
  t.holding = t.offline && !renderedOffline;
  t.endsHold = t.action == SuspensionGate::Action::Lift && wasOpen;
  return t;
}

// The reason of every loss, latched when FrameLock::losses() moves (render thread; the caller mirrors it into atomics).
// A block can add at most one loss, whose reason is lastUnlock() at that block.
struct TimelineLossTally {
  static constexpr size_t kReasons = size_t(FrameLock::Unlock::Mismatch) + 1;
  uint32_t seen{0};
  FrameLock::Unlock last{FrameLock::Unlock::None};
  std::array<uint32_t, kReasons> byReason{};   // indexed by FrameLock::Unlock (None stays 0)

  void note(const FrameLock& lock) noexcept RB_NONBLOCKING {
    const uint32_t n = lock.losses();
    if (n == seen) return;
    last = lock.lastUnlock();
    byReason[size_t(last) < kReasons ? size_t(last) : 0] += n - seen;
    seen = n;
  }
};

// Which side of Live's IOProc the timing tap's runs on, from cycle ownership (render thread): when a newer record
// arrives, the blocks whose host time lies in the window it closes, [previous record's start, its start), are that
// window's cycle's (Decision 27's rule, exact while `inNow` is the actual wake); a block of it that had read that cycle's
// own record counts `before` (the tap ran first), one that had read an older record `after`. Catch-up cycles, whose
// starts follow each other by far less than a period, are classified like any other. At most kPending blocks wait for
// their window (more, from loop splits, are not counted); a new generation starts afresh.
struct TapOrderTally {
  static constexpr int kPending = 16;
  uint32_t before{0}, after{0};

  void note(uint64_t hostNanos, const LiveCycle* read) noexcept RB_NONBLOCKING {
    if (!read || read->generation == 0) return;
    if (read->generation != generation_) {
      generation_ = read->generation;
      last_ = read->startNanos;
      n_ = 0;
    } else if (read->startNanos > last_) {
      int keep = 0;
      for (int i = 0; i < n_; ++i) {
        const Pending& p = pending_[size_t(i)];
        if (p.h >= read->startNanos) { pending_[size_t(keep++)] = p; continue; }   // a later window's
        if (p.h < last_) continue;                                                 // before the window: unknown
        if (p.read == last_) ++before;
        else if (p.read < last_) ++after;
      }
      n_ = keep;
      last_ = read->startNanos;
    }
    if (n_ < kPending) pending_[size_t(n_++)] = Pending{hostNanos, read->startNanos};
  }

private:
  struct Pending { uint64_t h, read; };
  std::array<Pending, kPending> pending_{};
  int n_{0};
  uint32_t generation_{0};
  uint64_t last_{0};   // the newest record's start
};

// M7 Task 12b: a gap in the instance's own blocks (Live's device activator, an AU bypass, a stall): host time between two
// ProcessBlock calls above blockGapNanos() = max(50 ms, 8 host blocks). The voice producer then forgets the notes it holds
// (a note-off may have been lost meanwhile), so nothing re-sounds at the next lift. Render thread.
inline int64_t blockGapNanos(int hostBlockFrames, double sampleRate) noexcept RB_NONBLOCKING {
  const double rate = sampleRate > 0.0 && sampleRate < 1e7 ? sampleRate : 48000.0;
  const int64_t blocks = hostBlockFrames > 0 ? int64_t(8.0 * double(hostBlockFrames) * 1e9 / rate) : 0;
  return blocks > 50'000'000 ? blocks : 50'000'000;
}
struct BlockGap {
  uint64_t last{0};
  bool note(uint64_t hostNanos, int64_t boundNanos) noexcept RB_NONBLOCKING {
    const bool gap = last != 0 && hostNanos > last && int64_t(hostNanos - last) > boundNanos;
    last = hostNanos;
    return gap;
  }
};

// Performs the gate's action on the instance's slot as ProcessBlock does (Core: Bridge or IoCore): a suspension (for a
// held block suspendTimeline(), which publishes the hold's sequence with it, so the io thread keeps the clock running
// through a short hold, Task 12c); a lift, then the re-suspension of an instance found inactive (suspension_gate.h).
// Returns true on a lift.
template <class Core>
inline bool performTimelineAction(Core& core, uint32_t id, const SuspensionGate& gate, const TimelineBlock& t) {
  switch (t.action) {
    case SuspensionGate::Action::Suspend:
      if (t.held) {
        core.suspendTimeline(id, t.holdSequence);   // the request with the suspension, in one call
      } else {
        core.setSuspended(id, true);
      }
      return false;
    case SuspensionGate::Action::Lift:
      core.setSuspended(id, false);
      if (!gate.active()) core.setSuspended(id, true);
      return true;
    case SuspensionGate::Action::None:
      break;
  }
  return false;
}

// M7 Task 15a fixes 5: this instance's timeline as ONE coherent record for main (the snapshot and the host line). The
// evaluator reconciles held, locks, losses and the reasons per snapshot interval (Gate D), so they must come from one
// block, never from separate atomics read across a loss. Written once per real-time block by the render thread that owns
// the FrameLock: held, the last unlock and FrameLock's counters, the loss tally (reasons, last loss), the tap-order
// tally, and the timing tap's counters (breaks, generation, gaps) as they stood in the LiveCycle record this block read
// from the LiveAnchorLock (itself one coherent seqlock read of what the tap's IO thread published; a block without a
// read keeps the previous values). So the whole record is as of one block.
struct TimelineRecord {
  bool held{false};
  uint8_t reason{0};     // FrameLock::lastUnlock()
  uint8_t lastLoss{0};   // TimelineLossTally::last
  uint32_t locks{0}, losses{0}, maxBlocksPerCycle{0};
  std::array<uint32_t, TimelineLossTally::kReasons> lossesBy{};   // indexed by FrameLock::Unlock
  uint32_t tapBefore{0}, tapAfter{0};
  uint32_t liveBreaks{0}, liveGeneration{0}, liveGaps{0};
  bool operator==(const TimelineRecord& o) const noexcept {
    return held == o.held && reason == o.reason && lastLoss == o.lastLoss && locks == o.locks && losses == o.losses &&
           maxBlocksPerCycle == o.maxBlocksPerCycle && lossesBy == o.lossesBy && tapBefore == o.tapBefore &&
           tapAfter == o.tapAfter && liveBreaks == o.liveBreaks && liveGeneration == o.liveGeneration && liveGaps == o.liveGaps;
  }
};

// The record of this block (render thread): `held` timelineBlock's held (a foreign real-time block not locked); `read`
// the LiveCycle the block read (nullptr: none; the tap's counters stay as in `prev`).
inline TimelineRecord timelineRecordOf(const FrameLock& lock, const TimelineLossTally& tally, const TapOrderTally& order,
                                       const LiveCycle* read, const TimelineRecord& prev, bool held) noexcept RB_NONBLOCKING {
  TimelineRecord r = prev;
  r.held = held;
  r.reason = uint8_t(lock.lastUnlock());
  r.lastLoss = uint8_t(tally.last);
  r.locks = lock.locks();
  r.losses = lock.losses();
  r.maxBlocksPerCycle = lock.maxBlocksPerCycle();
  r.lossesBy = tally.byReason;
  r.tapBefore = order.before;
  r.tapAfter = order.after;
  if (read) {
    r.liveBreaks = read->breaks;
    r.liveGeneration = read->generation;
    r.liveGaps = read->gaps;
  }
  return r;
}

// A sequence lock over TimelineRecord (the clock tally's pattern, io_core.h): one writer (the render thread, publish),
// readers on any thread (main). read() is bounded: false, `out` untouched, after maxSpins reads that each met a
// publication in flight (the caller keeps its last record). Lock-free, no allocation.
class TimelineRecordLock {
public:
  void publish(const TimelineRecord& r) noexcept RB_NONBLOCKING { publishSteps(r, [] {}); }
  // The publication with a step between its halves (tests read there). The writer's only.
  template <class Between>
  void publishSteps(const TimelineRecord& r, Between&& between) noexcept {
    std::array<uint32_t, kWords> w{};
    pack(r, w);
    const uint32_t v = seq_.load(std::memory_order_relaxed);
    seq_.store(v + 1, std::memory_order_relaxed);   // odd: a publication is in flight
    std::atomic_thread_fence(std::memory_order_release);
    for (size_t i = 0; i < kWords / 2; ++i) words_[i].store(w[i], std::memory_order_relaxed);
    between();
    for (size_t i = kWords / 2; i < kWords; ++i) words_[i].store(w[i], std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    seq_.store(v + 2, std::memory_order_relaxed);
  }
  bool read(TimelineRecord& out, int maxSpins = 64) const noexcept {
    for (int spin = 0; spin < maxSpins; ++spin) {
      const uint32_t a = seq_.load(std::memory_order_acquire);
      if (a & 1u) continue;
      std::array<uint32_t, kWords> w{};
      for (size_t i = 0; i < kWords; ++i) w[i] = words_[i].load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (seq_.load(std::memory_order_relaxed) != a) continue;
      out = unpack(w);
      return true;
    }
    return false;
  }

private:
  static constexpr size_t kWords = 4 + TimelineLossTally::kReasons + 5;
  static void pack(const TimelineRecord& r, std::array<uint32_t, kWords>& w) noexcept {
    w[0] = (r.held ? 1u : 0u) | (uint32_t(r.reason) << 8) | (uint32_t(r.lastLoss) << 16);
    w[1] = r.locks;
    w[2] = r.losses;
    w[3] = r.maxBlocksPerCycle;
    for (size_t i = 0; i < r.lossesBy.size(); ++i) w[4 + i] = r.lossesBy[i];
    const size_t t = 4 + r.lossesBy.size();
    w[t] = r.tapBefore;
    w[t + 1] = r.tapAfter;
    w[t + 2] = r.liveBreaks;
    w[t + 3] = r.liveGeneration;
    w[t + 4] = r.liveGaps;
  }
  static TimelineRecord unpack(const std::array<uint32_t, kWords>& w) noexcept {
    TimelineRecord r;
    r.held = (w[0] & 1u) != 0;
    r.reason = uint8_t(w[0] >> 8);
    r.lastLoss = uint8_t(w[0] >> 16);
    r.locks = w[1];
    r.losses = w[2];
    r.maxBlocksPerCycle = w[3];
    for (size_t i = 0; i < r.lossesBy.size(); ++i) r.lossesBy[i] = w[4 + i];
    const size_t t = 4 + r.lossesBy.size();
    r.tapBefore = w[t];
    r.tapAfter = w[t + 1];
    r.liveBreaks = w[t + 2];
    r.liveGeneration = w[t + 3];
    r.liveGaps = w[t + 4];
    return r;
  }
  std::atomic<uint32_t> seq_{0};
  std::array<std::atomic<uint32_t>, kWords> words_{};
};

}  // namespace rackbridge::bridge
