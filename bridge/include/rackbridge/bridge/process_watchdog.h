#pragma once
// The process watchdog (M4 fixes, R19): suspends an instance whose host stopped calling process() in real time
// without telling it. Live's device activator sends an instrument neither setActive(false) nor a bypass (an
// instrument declares no kIsBypass parameter), and a frozen track's device is not called once the freeze has rendered;
// meanwhile the bridge's io thread keeps rendering the instance's routes from the ES-8 inputs (and M5's generators),
// so the rack followed the inputs with the device off. The suspension gate (suspension_gate.h) sees only activations,
// offline blocks and bypasses; this sees the calls stop.
//
// Main samples the render thread's real-time block count every OnIdle tick. Once the count has not moved for
// `timeout` (since it last moved, or since the first sample: an instance the host never calls, on a track frozen at
// load, is caught too), observe() returns true exactly once, and the caller suspends the slot, then arms the gate
// (SuspensionGate::armAfterStall), so the next real-time block lifts as after an activation. Count-based: a stalled
// main thread only delays a suspension (the first tick after the stall sees the count moved), it never causes one.
// The timeout is the renderer's clock liveness window (M1: 0.25 s) or four of the host's maximum blocks, whichever is
// longer, with no upper bound: Live calls an instrument once per buffer, playing or stopped, and no wrapper limits the
// block size, so a cap could fall between two healthy calls (65536 frames at 44.1 kHz are 1.49 s apart).
//
// observeAt() reads the count, then the clock, then the count again: the time a tick spent before the call
// (Bridge::serviceRestart's restart, a ports pass) is never stamped on a count read after it, and a count that moved
// while the clock was read (main descheduled between the two reads while the host kept rendering) is never paired
// with the fresh time; the moved count is taken instead, stamped with a clock read after it, so it rebases and cannot
// fire. observe() is the pure core (tests drive it with fake time points).
//
// Invariant (M5 coordination, "Notes for M5" in docs/plans/2026-11-03-m4-fixes.md): a stall changes no transport
// state of its own. The caller only suspends the slot (the io core's existing stop for a suspended slot) and arms the
// gate; the gate's active flag is untouched, so the plug-in never sends a stopped Transport because of a stall, and
// the host's last running state is cleared only by a stop the host itself sends.
//
// Main thread only.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace rackbridge::bridge {

class ProcessWatchdog {
public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::milliseconds kMinTimeout{250};
  static constexpr int kBlocks = 4;   // the margin: four of the host's maximum blocks

  // max(kMinTimeout, kBlocks x the host's maximum block), unbounded above; kMinTimeout while the block size or the
  // rate is unknown (a VST3 or AU host calls setupProcessing / sets the format before the first block).
  static std::chrono::nanoseconds timeout(int hostBlockFrames, double sampleRate) noexcept {
    using std::chrono::nanoseconds;
    if (hostBlockFrames <= 0 || !(sampleRate > 0)) return kMinTimeout;
    const auto blocks = std::chrono::duration_cast<nanoseconds>(
        std::chrono::duration<double>(double(kBlocks) * double(hostBlockFrames) / sampleRate));
    return std::max(blocks, nanoseconds(kMinTimeout));
  }

  // The production entry: the count first (relaxed), then `now()`, then the count again. Unchanged, the count held
  // across the clock read and observe() sees the exact pair; moved, the host rendered while main was between the reads
  // (descheduled), so the new count is observed with a clock read after it: a moved count rebases, never fires.
  // Returns the time it used through `at` (the log line stamps the same instant).
  template <class Now>
  bool observeAt(const std::atomic<uint64_t>& blocks, Now now, std::chrono::nanoseconds timeout,
                 Clock::time_point& at) noexcept {
    const uint64_t b = blocks.load(std::memory_order_relaxed);
    at = now();
    const uint64_t again = blocks.load(std::memory_order_relaxed);
    if (again != b) {
      at = now();
      return observe(again, at, timeout);
    }
    return observe(b, at, timeout);
  }

  // One tick: `blocks` is the render thread's real-time block count (a relaxed load). True once per stall, at the
  // first tick at least `timeout` after the count last moved; a moved count ends the stall.
  bool observe(uint64_t blocks, Clock::time_point now, std::chrono::nanoseconds timeout) noexcept {
    if (!started_ || blocks != last_) {
      started_ = true;
      last_ = blocks;
      lastMove_ = now;
      stalled_ = false;
      return false;
    }
    if (stalled_ || now - lastMove_ < timeout) return false;
    stalled_ = true;
    ++stalls_;
    return true;
  }

  bool stalled() const noexcept { return stalled_; }
  uint32_t stalls() const noexcept { return stalls_; }   // since construction (the log line)
  std::chrono::nanoseconds idleFor(Clock::time_point now) const noexcept {
    return started_ ? std::chrono::nanoseconds(now - lastMove_) : std::chrono::nanoseconds(0);
  }

private:
  bool started_{false};
  bool stalled_{false};
  uint64_t last_{0};
  Clock::time_point lastMove_{};
  uint32_t stalls_{0};
};

}  // namespace rackbridge::bridge
