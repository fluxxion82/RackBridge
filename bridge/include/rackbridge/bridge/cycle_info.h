#pragma once
#include <cstdint>
#include <functional>

namespace rackbridge::bridge {

// One IO cycle as seen by our IOProc (io thread).
struct CycleInfo {
  int64_t outputSample{0};       // inOutputTime.mSampleTime: the device sample at which frame 0 plays
  uint64_t outputHostNanos{0};   // inOutputTime.mHostTime in nanoseconds
  uint64_t cycleStartNanos{0};   // inNow.mHostTime in nanoseconds: the HAL took it before calling any IOProc
  uint64_t entryNanos{0};        // hostNanosNow() at our IOProc's entry
  int frames{0};
  bool timestampValid{true};     // false: outputSample was synthesised (previous + frames); do not feed the anchor
};
// Render callback: io thread, one float pointer per device output channel (scratch, caller-owned,
// zero-initialised once at start). Must not allocate, lock or block.
using RenderFn = std::function<void(const CycleInfo& cycle, float* const* chans, int nChans)>;

}  // namespace rackbridge::bridge
