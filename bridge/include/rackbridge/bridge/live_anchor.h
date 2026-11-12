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
  std::atomic<uint32_t> breaks_{0}, gaps_{0};   // M7 Task 12a: LiveCycle::breaks, gaps
};

// M7 v9 (Decision 60): what the timing tap's IOProc does with each cycle. Live's device's raw stamps are never published:
// every valid cycle goes through the tap's own TimelineFilter, and the record carries the filtered outputHostNanos and
// rateScalar (startNanos, the HAL's "now", stays raw: FrameLock's windows are judged on it); a cycle without valid
// timestamps advances the filter's line by its frames (TimelineFilter::gap: no re-anchor from a gap alone). Nothing is published until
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
  // M7 Task 12a: the filter's outliers more than 1 ms off the line (TimelineFilter::largeOutliers), and the cycles whose
  // start (`inNow`) came before the tap's own previous IOProc return (returned()): impossible while `inNow` is the IO
  // thread's actual wake, as on the Clarett; a driver that reports the scheduled start shows here after an overrun that
  // reached the tap. Cumulative, any thread.
  uint32_t largeOutliers() const noexcept RB_NONBLOCKING { return largeOutliers_.load(std::memory_order_relaxed); }
  uint32_t earlyStarts() const noexcept RB_NONBLOCKING { return earlyStarts_.load(std::memory_order_relaxed); }
  // M7 Task 12a: the sample-time breaks of Live's device the tap saw (cumulative; published in LiveCycle::breaks): what
  // corroborates a FrameLock loss as a genuine break at Gate D.
  uint32_t breaks() const noexcept RB_NONBLOCKING { return breaks_.load(std::memory_order_relaxed); }
  // M7 Task 12a: cycles without valid timestamps (published in LiveCycle::gaps): logged, never a corroboration.
  uint32_t gaps() const noexcept RB_NONBLOCKING { return gaps_.load(std::memory_order_relaxed); }
  // Gate D rerun (2026-11-11): the filter's period as parts per million from nominal (its output rate scalar − 1, × 1e6;
  // negative: fewer host nanoseconds per frame than nominal, the line running ahead of a nominal device; 0 before the
  // first filtered cycle) and the rule that started its newest line (TimelineFilter::lastRestart). Any thread.
  double periodPpm() const noexcept RB_NONBLOCKING;
  TimelineFilter::Restart lastRestart() const noexcept RB_NONBLOCKING {
    return TimelineFilter::Restart(lastRestart_.load(std::memory_order_relaxed));
  }
  // The tap's IOProc, last thing in each call: the host time it returns at (hostNanosNow()).
  void returned(uint64_t hostNanos) noexcept RB_NONBLOCKING { lastReturn_ = hostNanos; }
  // M7 v9.2: publish only while *ready is also true (the engine's own filtered timeline, IoCore::timelineReadyFlag).
  // Set once, before any tap runs (Bridge's constructor); nullptr: no second condition (the tests).
  void holdUntil(const std::atomic<bool>* ready) noexcept { hold_ = ready; }

private:
  LiveAnchorLock& lock_;
  const std::atomic<bool>* hold_{nullptr};
  TimelineFilter filter_;
  uint32_t generation_{0};   // the generation the filter follows (0: none yet)
  std::atomic<uint32_t> reanchors_{0}, outliers_{0};   // the filter's cumulative counters
  std::atomic<uint32_t> largeOutliers_{0}, earlyStarts_{0}, breaks_{0}, gaps_{0};
  std::atomic<uint64_t> periodPpmBits_{0};   // Gate D rerun: periodPpm()'s double (0 bits: 0.0)
  std::atomic<uint8_t> lastRestart_{0};       // Gate D rerun: TimelineFilter::Restart
  uint64_t lastReturn_{0};   // the tap's previous return (0: none in this generation)
  bool haveNext_{false};     // a valid cycle seen in this generation: nextSample_ is the sample the next one starts at
                             // (gaps after it advance nextSample_ by their frames)
  int64_t nextSample_{0};
};

}  // namespace rackbridge::bridge
