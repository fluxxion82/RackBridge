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
//
// Pulse train: every tick the beat crosses is owed one pulse (`pending_`, capped at kMaxPending; a
// larger forward step is a jump). A pulse rises when one is owed, the clock is low and it has been low
// for at least one pulse width since the last fall; it falls one effective width (the configured width,
// capped at half a tick) after it rose. Normally a pulse rises exactly on its tick; ticks owed after a
// forward correction follow at twice the width, which always fits inside one tick. A pulse that is high
// is never restarted or extended, so edges never merge. A rate change keeps the owed pulses and the pulse
// in flight, which falls at the new width.
// Start and jump (Live more than kJumpBeats from the extrapolation): the tick at or after the anchor
// fires next, late if the anchor is already in the past; the owed pulses are dropped, a pulse in flight
// falls at once and the next pulse waits a full width. Start and jump fire a reset; stop drops all.
// Known limitations:
// - A backward discrepancy smaller than kJumpBeats stalls the clock until the beat catches up (up to
//   3 ticks at 24 PPQN, 6 at 48).
// - A loop shorter than kJumpBeats (1/32 note) never resets.
// - A one-buffer anchor error fires no reset for buffers of up to 1024 frames below 320 BPM.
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
  static constexpr int32_t kMaxPending = 16;    // owed pulses; more would have been a jump
  static bool high(int64_t s, int64_t start, int32_t width) { return start != kNever && s >= start && s - start < width; }
  void clearPulses();
  ClockConfig cfg_{};
  TransportState t_{};
  bool haveTransport_{false};
  bool wasRunning_{false};
  bool resetPending_{false};
  int64_t lastTick_{-1};
  int64_t lastSample_{-1};
  int32_t pending_{0};               // pulses owed
  bool cutPulse_{false};             // a jump cut a pulse: the next at() starts its gap
  int64_t pulseStart_{kNever};       // sample the high clock pulse rose at; kNever while low
  int64_t lastFall_{kNever};         // sample the last clock pulse fell at
  int64_t resetStart_{kNever};
};

}  // namespace rackbridge
