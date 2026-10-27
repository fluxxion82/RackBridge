#pragma once
#include <cstdint>
#include "rackbridge/command.h"

namespace rackbridge {

struct TransportState {
  double ppq{0.0};          // beat position (quarter notes) at `atSample`
  double tempo{120.0};
  bool running{false};
  int64_t atSample{0};      // device sample time this state applies to
  double sampleRate{48000.0};
};

struct ClockConfig {
  ClockRate rate{ClockRate::Ppqn24};
  int32_t pulseWidthFrames{240};
};

struct ClockOutputs { bool clock{false}; bool run{false}; bool reset{false}; };

// io-thread object. No allocation. `at()` must be called with non-decreasing samples.
class ClockGenerator {
public:
  void setConfig(const ClockConfig& c);
  void onTransport(const TransportState& t);
  ClockOutputs at(int64_t sample);
private:
  double beatAt(int64_t s) const;
  double framesPerTick() const;
  int32_t effectivePulseWidth() const;
  static constexpr int64_t kNever = -1;   // no pulse in flight; sample times are never negative
  static constexpr double kJumpBeats = 0.125;   // 1/32 note: smaller discrepancies are reporting jitter
  static bool high(int64_t s, int64_t start, int32_t width) { return start != kNever && s >= start && s - start < width; }
  ClockConfig cfg_{};
  TransportState t_{};
  bool haveTransport_{false};
  bool wasRunning_{false};
  bool resetPending_{false};
  int64_t lastTick_{-1};
  int64_t lastSample_{-1};
  int64_t pulseStart_{kNever};
  int64_t resetStart_{kNever};
};

}  // namespace rackbridge
