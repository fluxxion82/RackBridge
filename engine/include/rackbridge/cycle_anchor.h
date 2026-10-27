#pragma once
#include <array>
#include <cstdint>
#include <optional>

namespace rackbridge {

struct CycleStamp {
  uint64_t startNanos{0};     // when the IO cycle started: the HAL's "now" for the cycle (Task 12)
  uint64_t entryNanos{0};     // when our IOProc was entered in that cycle
  int64_t outputSample{0};    // the cycle's inOutputTime.mSampleTime: when its first frame plays
  int frames{0};
};

// io-thread object. No allocation. onCycle() once per IOProc call, before draining the rings.
class CycleAnchor {
public:
  static constexpr int kHistory = 8;
  void onCycle(const CycleStamp& c);
  // Output sample of the cycle during which the host rendered a block at hostNanos: the newest
  // remembered cycle that started at or before hostNanos. nullopt before the first cycle and for a
  // block older than the history (kHistory cycles): such a command is dropped, never guessed.
  std::optional<int64_t> sampleFor(uint64_t hostNanos) const;
  // True when that block was rendered before our IOProc ran in its cycle (the usual order: Live's
  // IOProc was created first). False means ours runs first and a discontinuity lands one buffer late.
  bool hostRenderedBeforeUs(uint64_t hostNanos) const;
  void reset();
private:
  const CycleStamp* find(uint64_t hostNanos) const;
  std::array<CycleStamp, kHistory> hist_{};
  int count_{0};
  int newest_{-1};
};

}  // namespace rackbridge
