#pragma once
// M4 input trim by loopback (design §7), the pure part: the steps a run sends, the window statistics it averages,
// the least-squares fit V = gain x sample + offset and the checks that accept or refuse it. Runs on the trim run's
// worker (the bridge's InputTrimmer) and in tests; allocates nothing, but it is worker code, not io code.
#include <array>
#include <cstddef>
#include <cstdint>
#include "rackbridge/config.h"

namespace rackbridge {

inline constexpr std::array<double, 5> kTrimFitVolts{{-4.0, -2.0, 0.0, 2.0, 4.0}};
inline constexpr std::array<double, 2> kTrimCheckVolts{{-3.0, 3.0}};
inline constexpr double kTrimMaxResidualVolts = 0.005;   // a check further off than 5 mV refuses the trim
inline constexpr double kTrimClipFraction = 0.999;       // a raw sample at or beyond this magnitude is clipping
inline constexpr double kUntrimmedGain = 10.0;           // an untrimmed input reads full scale 1.0 as 10 V

// Why a trim run ended without a trim. Clipping, Unstable, NoSignal and CheckFailed name a measurement; the others the
// run's own end.
enum class TrimRefusal : uint8_t { None = 0, Clipping, Unstable, NoSignal, CheckFailed, InputLost, SinkFailed, Cancelled };
// "", "clipping", "unstable", "noSignal", "checkFailed", "inputLost", "sinkFailed", "cancelled"
const char* trimRefusalName(TrimRefusal r);

// The raw samples of one window (or one IO cycle) of one input: what the io thread records and the worker sums.
struct SampleStats {
  uint32_t frames{0};
  double sum{0.0};
  float min{0.f};
  float max{0.f};
  uint32_t clipped{0};   // samples at or beyond kTrimClipFraction
  void add(const SampleStats& o);   // frames 0 on either side: the other one alone
  double mean() const { return frames ? sum / double(frames) : 0.0; }
};

struct TrimPoint {
  double volts{0.0};    // the level the reference output was sent
  double sample{0.0};   // the mean raw sample read back
};

struct InputTrimFit {
  double gain{kUntrimmedGain};
  double offset{0.0};
};

// M7 Task 17a (Decision 56): the run's levels (kTrimFitVolts, kTrimCheckVolts) scaled to the narrower of the input and
// the reference: min(1, min(inputVolts, referenceVolts) / 10), 1 for two Expert Sleepers ports (today's levels). The
// scaled levels are what the reference is sent and what TrimPoint::volts and the checks carry.
inline double trimLevelScale(double inputVolts, double referenceVolts) {
  const double v = inputVolts < referenceVolts ? inputVolts : referenceVolts;
  return v / 10.0 < 1.0 ? v / 10.0 : 1.0;
}

// Least squares over n points (two at least). False (fit untouched): fewer than two points, a non-finite value, or a
// fit that does not fit an input of `voltsFs` volts at full scale (inputTrimFits: gain within voltsFs / 2 .. x 2, offset
// within InputTrim::kMaxTrimOffset; kMinTrimGain..kMaxTrimGain on an Expert Sleepers input): the reference does not reach
// the input (NoSignal, which also covers a flat line).
bool fitInputTrim(const TrimPoint* points, size_t n, InputTrimFit& fit, double voltsFs = kUntrimmedGain);
// The fit's error at a check, volts: (gain x sample + offset) - volts.
double trimResidual(const InputTrimFit& fit, const TrimPoint& check);
// The trimmed value of a raw sample.
inline double trimmedVolts(const InputTrimFit& fit, double sample) { return fit.gain * sample + fit.offset; }

// Decision 56: what an input port is read with: its stored trim when that fits the port (inputTrimFits: gain within
// voltsFs / 2 .. x 2), else untrimmed at the port's own volts at full scale (kUntrimmedGain on an Expert Sleepers input).
struct AppliedInputTrim {
  double gain{kUntrimmedGain};
  double offset{0.0};
  bool trimmed{false};
};
inline AppliedInputTrim appliedInputTrim(double voltsFs, const InputTrim* stored) {
  if (stored && inputTrimFits(stored->gain, stored->offset, voltsFs)) return {stored->gain, stored->offset, true};
  return {voltsFs, 0.0, false};
}

}  // namespace rackbridge
