// Pure helpers of the timing spike (docs/plans/2026-11-06-m7-module-chains.md, Task 9b). No device, no CoreAudio calls:
// only the AudioTimeStamp flag constants, so test_spike_math.cpp builds and runs without hardware.
#pragma once

#include <CoreAudioTypes/CoreAudioTypes.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace spike {

// The scalar convention of bridge/src/timing.cpp (sampleAtHostNanos): mRateScalar is the actual host ticks per frame over
// the nominal ones, so a displacement in host ticks is divided by it. A missing, non-finite or non-positive scalar is 1.
inline double effectiveScalar(uint32_t flags, double rateScalar) {
  if ((flags & kAudioTimeStampRateScalarValid) != 0 && std::isfinite(rateScalar) && rateScalar > 0.0) return rateScalar;
  return 1.0;
}

// The output frame (sample time) at which host time T plays, from one cycle's inOutputTime:
// sampleTime + (T - hostTime) * rate / (ticksPerSecond * scalar). T and hostTime are host ticks; the difference is taken
// as a signed 64-bit value, so a T before the cycle's host time gives an earlier frame.
inline double frameAtHost(double sampleTime, uint64_t hostTime, double scalar, double rate, double ticksPerSecond,
                          uint64_t T) {
  const double dTicks = double(int64_t(T - hostTime));
  return sampleTime + dTicks * rate / (ticksPerSecond * scalar);
}

// The overrun experiment (--overrun-pct p): the host ticks device A's IOProc spins past a cycle's inNow, (1 + p/100) times the
// nominal period (frames / rate).
inline uint64_t overrunSpinTicks(double pct, double frames, double rate, double ticksPerSecond) {
  return uint64_t(std::llround((1.0 + pct / 100.0) * frames / rate * ticksPerSecond));
}

// The host time the spin ends at: inNow + spin, but never later than the IOProc's own entry + spin, so a bogus inNow (far in
// the future) cannot hold the real-time thread longer than one spin. Wrap-free for host times below 2^63.
inline uint64_t overrunDeadline(uint64_t nowHost, uint64_t entryHost, uint64_t spinTicks) {
  return std::min(nowHost, entryHost) + spinTicks;
}

// Whether the n-th eligible cycle after the warm-up (n counted from 1) is an overrun cycle: every `every`-th one.
inline bool isOverrunCycle(uint64_t n, uint64_t every) { return every > 0 && n > 0 && n % every == 0; }

}  // namespace spike
