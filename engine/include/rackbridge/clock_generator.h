#pragma once
#include <cstdint>
#include <limits>
#include "rackbridge/command.h"
#include "rackbridge/nonblocking.h"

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
// M7 Task 12d: an instance's clock events by cause (Renderer::clockTally, the smoke's readouts): starts and jumps (the
// generator's), stops from a stop Transport and from the liveness window (the renderer's), the newest jump's phase step.
struct ClockTally {
  uint32_t starts{0}, jumps{0}, stops{0}, timeouts{0};
  double lastJumpBeats{0.0};
};

// Operating domain. Inputs outside it are rejected (or clamped, by the renderer), which keeps every
// double-to-int64 conversion defined without checked arithmetic: |ppq| <= 1e12, tempo <= 2000 BPM, sample
// rate >= 8000 Hz and |anchor| <= 2^53 hold for a transport. The device sample s passed to render() and
// at() must satisfy |s| < 4e18 (the bridge rejects |mSampleTime| >= 4e18). Then |s - atSample| < 4e18 +
// 2^53 < 2^63 (no overflow) and |beat| <= 1e12 + 4.01e18 * 2000 / (60 * 8000) < 1.7e16, so
// beat * 48 PPQN < 8.1e17 < 2^63 = 9.2e18. Frames per tick (at most 60 * 384000 / 1) and the pulse width
// fit int32.
inline constexpr double kMinTempo = 1.0, kMaxTempo = 2000.0;                 // BPM
inline constexpr double kMinSampleRate = 8000.0, kMaxSampleRate = 384000.0;  // Hz
inline constexpr int64_t kMaxSampleMagnitude = int64_t(1) << 53;             // transport anchors, either sign

// io-thread object. No allocation. `at()` must be called with non-decreasing samples.
//
// Pulse train: every tick the beat crosses is owed one pulse (`pending_`, at most kMaxPending). A pulse
// rises when one is owed, the clock is low and it has been low for at least one pulse width since the
// last fall; it falls one effective width (the configured width, capped at (frames per tick - 1) / 2 so a pulse and
// its gap always fit inside one tick and owed pulses drain) after it rose.
// Normally a pulse rises exactly on its tick; ticks owed after a forward correction follow at twice the
// width, which always fits inside one tick. A pulse that is high is never restarted or extended, so
// edges never merge. A rate change keeps the owed pulses and the pulse in flight, which falls at the new
// width.
// Start and jump (Live kJumpBeats or more from the extrapolation, or owed ticks that would pass
// kMaxPending): the tick at or after the anchor fires next, late if the anchor is already in the past;
// the owed pulses are dropped, a pulse in flight falls at once and the next pulse waits a full width.
// Start and jump fire a reset (one due while the reset is high cuts it: it falls at once and rises a width later); stop drops all. Any fall (end of width, jump, stop) starts the gap, so a
// start after the clock has been low for at least one width fires its first tick at once.
// Known limitations:
// - A backward discrepancy smaller than kJumpBeats stalls the clock until the beat catches up (up to
//   3 ticks at 24 PPQN, 6 at 48).
// - A loop shorter than kJumpBeats (1/32 note) never resets.
// - A one-buffer anchor error fires no reset for buffers of up to 1024 frames below 320 BPM.
class ClockGenerator {
public:
  void setConfig(const ClockConfig& c) noexcept RB_NONBLOCKING;
  // false, and nothing changes, for a state outside the operating domain: tempo outside [kMinTempo,
  // kMaxTempo], sample rate outside [kMinSampleRate, kMaxSampleRate], non-finite ppq or |ppq| > 1e12,
  // |atSample| > kMaxSampleMagnitude. NaN fails every range check. A transport with running == false
  // is always accepted (true): it stops the clock and keeps the previous numeric fields if these are out of domain.
  bool onTransport(const TransportState& t) noexcept RB_NONBLOCKING;
  void stop() noexcept RB_NONBLOCKING;   // unconditional stop, whatever the last transport said (the renderer's liveness timeout)
  ClockOutputs at(int64_t sample) noexcept RB_NONBLOCKING;
  // M7 Task 12d (the smoke's readouts, Renderer::clockTally): what fired the resets. Starts: the first start and every
  // start after a stop. Jumps: a re-anchor of kJumpBeats or more, or an owed-pulse overflow; the newest one's phase step
  // in beats (signed, the Transport's beat minus the running one; for an overflow the owed ticks in beats).
  uint32_t starts() const noexcept { return starts_; }
  uint32_t jumps() const noexcept { return jumps_; }
  double lastJumpBeats() const noexcept { return lastJumpBeats_; }
private:
  double beatAt(int64_t s) const noexcept RB_NONBLOCKING;
  double framesPerTick() const noexcept RB_NONBLOCKING;
  int32_t effectivePulseWidth() const noexcept RB_NONBLOCKING;
  static constexpr int64_t kNever = std::numeric_limits<int64_t>::min();   // no pulse in flight / no fall yet
  static constexpr double kJumpBeats = 0.125;   // 1/32 note: smaller discrepancies are reporting jitter
  static constexpr int32_t kMaxPending = 16;    // owed pulses; more would have been a jump
  static bool high(int64_t s, int64_t start, int32_t width) noexcept { return start != kNever && s >= start && s - start < width; }
  void clearPulses() noexcept RB_NONBLOCKING;
  void fireReset(int64_t s) noexcept RB_NONBLOCKING;
  static bool domainOk(const TransportState& t) noexcept RB_NONBLOCKING;
  ClockConfig cfg_{};
  TransportState t_{};
  bool haveTransport_{false};
  bool wasRunning_{false};
  bool resetPending_{false};
  int64_t lastTick_{-1};
  int64_t lastSample_{0};
  bool haveSample_{false};           // at() has run, so lastSample_ is valid (any int64 is a legal sample)
  int32_t pending_{0};               // pulses owed
  bool lastResetHigh_{false};        // reset level the last at() returned; a new reset on a high one cuts it
  bool lastClockHigh_{false};        // clock level the last at() returned; high with no pulse in flight = cut
  int64_t pulseStart_{kNever};       // sample the high clock pulse rose at; kNever while low
  int64_t lastFall_{kNever};         // sample the clock last fell at, for any reason; clearPulses() keeps it
  int64_t resetStart_{kNever};
  uint32_t starts_{0}, jumps_{0};    // M7 Task 12d
  double pendingJumpBeats_{0.0}, lastJumpBeats_{0.0};
};

}  // namespace rackbridge
