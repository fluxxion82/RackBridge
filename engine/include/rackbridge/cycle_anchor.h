#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include "rackbridge/nonblocking.h"

namespace rackbridge {

struct CycleStamp {
  uint64_t startNanos{0};     // when the IO cycle started: the HAL's "now" for the cycle (Task 12)
  uint64_t entryNanos{0};     // when our IOProc was entered in that cycle
  int64_t outputSample{0};    // the cycle's inOutputTime.mSampleTime: when its first frame plays
  int frames{0};
  // M7 phase D: what sampleAtHost() converts with (the device's own clock): the host time of outputSample, the device's
  // nominal rate and the cycle's rate scalar.
  uint64_t outputHostNanos{0};
  double rate{0.0};
  double rateScalar{1.0};
};

// No allocation.
// Threads: onCycle(), sampleFor() and hostRenderedBeforeUs() are io-thread only (onCycle() once per
// IOProc call, before draining the rings). reset() runs either on the io thread inside the render
// callback (the bridge resets on a cycle with invalid timestamps, so a later block is never mapped to a
// stale cycle) or on the main thread while no IOProc runs: before AudioDeviceStart or after AudioDeviceStop.
class CycleAnchor {
public:
  static constexpr size_t kHistory = 8;
  // A cycle whose outputSample is below the newest remembered one means the device's sample
  // timeline restarted (an IO restart we did not trigger): the history is cleared first, since
  // stamps from before the restart must not be mapped onto the new timeline.
  void onCycle(const CycleStamp& c) noexcept RB_NONBLOCKING;
  // Output sample of the cycle during which the host rendered a block at hostNanos: the newest
  // remembered cycle that started at or before hostNanos. nullopt before the first cycle and for a
  // block older than the history (kHistory cycles): such a command is dropped, never guessed.
  std::optional<int64_t> sampleFor(uint64_t hostNanos) const noexcept RB_NONBLOCKING;
  // True when that block was rendered before our IOProc ran in its cycle (the usual order: Live's
  // IOProc was created first). False means ours runs first and a discontinuity lands one buffer late.
  // Also false whenever sampleFor() would be nullopt. A stamp equal to our entry counts as after us.
  bool hostRenderedBeforeUs(uint64_t hostNanos) const noexcept RB_NONBLOCKING;
  // M7 phase D (design §8.3): the device sample that plays at hostNanos (a foreign engine's DueHost command), from the
  // newest remembered cycle: hostToDeviceSample (live_timeline.h). nullopt before the first cycle, for a cycle without
  // output host time or rate, or when the result leaves the renderer's range. Late or early alike: never refused here.
  std::optional<int64_t> sampleAtHost(uint64_t hostNanos) const noexcept RB_NONBLOCKING;
  void reset() noexcept RB_NONBLOCKING;
private:
  const CycleStamp* find(uint64_t hostNanos) const noexcept RB_NONBLOCKING;
  std::array<CycleStamp, kHistory> hist_{};
  size_t count_{0};   // remembered cycles, at most kHistory
  size_t next_{0};    // slot the next cycle is written to; the newest is at next_ - 1
};

}  // namespace rackbridge
