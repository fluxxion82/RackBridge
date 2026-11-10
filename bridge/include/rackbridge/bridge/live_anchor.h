#pragma once
// M7 phase D (design §8.3, "publication"): the newest IO cycle of Live's device, shared between the thread that sees
// it (the timing tap's IOProc, or a test) and every instance's render thread (FrameLock reads it once per block).
// TimingSeqLock's pattern: one writer at a time (the tap's io thread while it runs; main while it is stopped:
// invalidate()), any number of bounded readers, relaxed atomics fenced by an odd/even sequence (TSan-clean).
// generation 0 is "nothing published": a stopped or failed tap invalidates, and FrameLock unlocks at once.
#include <atomic>
#include <cstdint>
#include "rackbridge/bridge/cycle_info.h"
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/live_timeline.h"
#include "rackbridge/timeline_filter.h"

namespace rackbridge::bridge {

class LiveAnchorLock {
public:
  void write(const LiveCycle& c) noexcept RB_NONBLOCKING;
  void invalidate() noexcept RB_NONBLOCKING;   // generation 0, the rest kept
  // Bounded: false after maxSpins attempts that each met a write in flight (the caller learns nothing new).
  bool tryRead(LiveCycle& out, int maxSpins = 64) const noexcept RB_NONBLOCKING;

private:
  std::atomic<uint32_t> seq_{0};
  std::atomic<uint32_t> generation_{0};
  std::atomic<uint64_t> startNanos_{0};
  std::atomic<int64_t> outputSample_{0};
  std::atomic<uint64_t> outputHostNanos_{0};
  std::atomic<uint32_t> frames_{0};
  std::atomic<uint64_t> rateBits_{0};
  std::atomic<uint64_t> scalarBits_{0};
};

// M7 v9 (Decision 60): what the timing tap's IOProc does with each cycle. Live's device's raw stamps are never published:
// every valid cycle goes through the tap's own TimelineFilter, and the record carries the filtered outputHostNanos and
// rateScalar (startNanos, the HAL's "now", stays raw: FrameLock's windows are judged on it). Nothing is published until
// the filter is ready (kReadySeconds of cycles), so the anchor stays at generation 0 meanwhile (TimingTap::start
// invalidated it); a new generation (the next tap start) resets the filter. The tap's io thread only; the counters are
// mirrored into atomics for main (Bridge::status, Task 13).
class TapPublisher {
public:
  explicit TapPublisher(LiveAnchorLock& lock) : lock_(lock) {}
  // One call per IOProc cycle. True when a record was written.
  bool publish(const CycleInfo& c, uint32_t generation) noexcept RB_NONBLOCKING;
  uint32_t reanchors() const noexcept RB_NONBLOCKING { return reanchors_.load(std::memory_order_relaxed); }   // any thread
  uint32_t outliers() const noexcept RB_NONBLOCKING { return outliers_.load(std::memory_order_relaxed); }
  // M7 v9.2: publish only while *ready is also true (the engine's own filtered timeline, IoCore::timelineReadyFlag).
  // Set once, before any tap runs (Bridge's constructor); nullptr: no second condition (the tests).
  void holdUntil(const std::atomic<bool>* ready) noexcept { hold_ = ready; }

private:
  LiveAnchorLock& lock_;
  const std::atomic<bool>* hold_{nullptr};
  TimelineFilter filter_;
  uint32_t generation_{0};   // the generation the filter follows (0: none yet)
  std::atomic<uint32_t> reanchors_{0}, outliers_{0};   // the filter's cumulative counters
};

}  // namespace rackbridge::bridge
