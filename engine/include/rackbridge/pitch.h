#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include "rackbridge/nonblocking.h"
#include "rackbridge/role_types.h"

namespace rackbridge {

// The engine's nominal level unit (Decision 56): every level up to the renderer (routes, voices, generators, test and
// calibration levels, calibration tables) is volts x kFsPerVolt, full scale 1.0 = +10 V. A level port whose volts at
// full scale differ (a generic interface) is scaled once, by the device table's gain (10 / voltsFs), as it is written.
inline constexpr double kFsPerVolt = 0.1;
inline constexpr int kLinearZeroNote = 60;    // MIDI note 60 (C3 in Live) is 0 V in Linear mode
inline constexpr int kTableNotes = 128;

// The fractional note a voice plays: the MIDI note shifted by the octave and fine trims and the bend.
inline double pitchNote(int midiNote, int octave, double fineCents, double bendSemitones) noexcept RB_NONBLOCKING {
  return double(midiNote) + 12.0 * octave + fineCents / 100.0 + bendSemitones;
}
// Linear 1 V/oct. Unclamped: the renderer clamps every level to full scale.
inline float linearPitch(double note) noexcept RB_NONBLOCKING {
  return float((note - kLinearZeroNote) * kFsPerVolt / 12.0);
}
// A filled table (every note present) at a fractional note: linear between the two nearest notes; past 0 or 127
// the end segment's slope continues. A non-finite note gives 0.
float tableAt(const std::array<float, kTableNotes>& cv, double note) noexcept RB_NONBLOCKING;

// A calibration table as the library stores it: a fraction per MIDI note, with notes that were never measured
// absent. Main-thread value type (filled() copies 1 KB).
struct CalibrationTable {
  std::array<float, kTableNotes> cv{};
  std::array<bool, kTableNotes> present{};
  int count() const noexcept;
  // Every note present: gaps interpolated between present neighbours, each end extrapolated along the two nearest
  // present notes; a single present note gives a flat table; an empty table is Linear 1 V/oct.
  CalibrationTable filled() const noexcept;
};

// Range mode -> fraction. value01 is clamped to [0, 1].
inline float cvFraction(double value01, CvRangeMode m) noexcept RB_NONBLOCKING {
  const double v = value01 < 0.0 ? 0.0 : (value01 > 1.0 ? 1.0 : value01);
  switch (m) {
    case CvRangeMode::Pm5: return float(v - 0.5);
    case CvRangeMode::Zero5: return float(v * 0.5);
    case CvRangeMode::Zero10: return float(v);
    case CvRangeMode::Pm10: return float(v * 2.0 - 1.0);
  }
  return float(v * 0.5);
}
inline float velocityCv(int velocity, VelocityRange r) noexcept RB_NONBLOCKING {
  const int v = velocity < 0 ? 0 : (velocity > 127 ? 127 : velocity);
  return float(v / 127.0 * (r == VelocityRange::V8 ? 0.8 : 0.5));
}
inline float modCv(int value127) noexcept RB_NONBLOCKING {
  const int v = value127 < 0 ? 0 : (value127 > 127 ? 127 : value127);
  return float(v / 127.0 * 0.5);
}

}  // namespace rackbridge
