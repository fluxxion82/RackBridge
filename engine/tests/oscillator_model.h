#pragma once
// A simulated VCO for the calibration tests (header-only, tests only). The engine's builder tests read its curve;
// the bridge's FakeSource (bridge/tests/calibrator_fakes.h) renders its waveform through synth_signals.h.
//  - exponential converter with a scale error: log2 f = log2 hz0 + octavesPerVolt * V (1.003: 0.3 % wide);
//  - a soft knee above kneeHz: log2 f -= kneeK * (log2 f - log2 kneeHz)^2 (the top octaves shrink, smoothly);
//  - drift: + driftCentsPerMinute * minutes since t = 0;
//  - optional faults: a tracking floor (the oscillator never goes below floorHz) and an octave jump (volts in
//    [jumpFrom, jumpTo) sound an octave down).
#include <cmath>

namespace oscmodel {

struct Model {
  double hz0{100.0};
  double octavesPerVolt{1.003};
  double kneeHz{5000.0};
  double kneeK{0.05};
  double driftCentsPerMinute{2.0};
  double floorHz{0.0};
  double jumpFrom{NAN}, jumpTo{NAN};

  // The curve the table must invert: no drift, no faults.
  double staticHz(double volts) const {
    double l = std::log2(hz0) + octavesPerVolt * volts;
    const double lk = std::log2(kneeHz);
    if (l > lk) l -= kneeK * (l - lk) * (l - lk);
    return std::exp2(l);
  }
  double hz(double volts, double seconds) const {
    double f = staticHz(volts) * std::exp2(driftCentsPerMinute * seconds / 60.0 / 1200.0);
    if (floorHz > 0.0 && f < floorHz) f = floorHz;
    if (volts >= jumpFrom && volts < jumpTo) f /= 2.0;   // false while either bound is NaN
    return f;
  }
  // Inverse of staticHz: the knee's quadratic solved for the smaller root.
  double voltsFor(double f) const {
    const double l = std::log2(f), lk = std::log2(kneeHz);
    double ideal = l;
    if (l > lk) ideal = lk + (1.0 - std::sqrt(1.0 - 4.0 * kneeK * (l - lk))) / (2.0 * kneeK);
    return (ideal - std::log2(hz0)) / octavesPerVolt;
  }
};

}  // namespace oscmodel
