#include "doctest/doctest.h"
#include "rackbridge/pitch.h"
using namespace rackbridge;

TEST_CASE("linear pitch: 0.1 full scale per volt, note 60 = 0 V") {
  CHECK(linearPitch(60.0) == 0.f);
  CHECK(linearPitch(72.0) == doctest::Approx(0.1f));
  CHECK(linearPitch(48.0) == doctest::Approx(-0.1f));
  CHECK(linearPitch(61.0) == doctest::Approx(0.1f / 12.f));
  CHECK(pitchNote(60, 1, 0.0, 0.0) == doctest::Approx(72.0));
  CHECK(pitchNote(60, 0, 50.0, 0.0) == doctest::Approx(60.5));
  CHECK(pitchNote(60, -1, -100.0, 2.0) == doctest::Approx(49.0));
}

TEST_CASE("a table interpolates between its notes and extrapolates past its ends") {
  CalibrationTable t;
  t.cv[36] = -0.2f; t.present[36] = true;
  t.cv[48] = -0.1f; t.present[48] = true;
  t.cv[60] = 0.0f;  t.present[60] = true;
  t.cv[72] = 0.11f; t.present[72] = true;   // a stretched top octave
  CHECK(t.count() == 4);
  const CalibrationTable f = t.filled();
  CHECK(f.count() == 128);
  CHECK(f.cv[42] == doctest::Approx(-0.15f));
  CHECK(f.cv[66] == doctest::Approx(0.055f));
  CHECK(f.cv[24] == doctest::Approx(-0.3f));                 // below 36: the 36..48 slope continues
  CHECK(f.cv[84] == doctest::Approx(0.22f));                 // above 72: the 60..72 slope continues
  CHECK(tableAt(f.cv, 60.0) == 0.f);
  CHECK(tableAt(f.cv, 60.5) == doctest::Approx(0.11f / 24.f));
  CHECK(tableAt(f.cv, -12.0) == doctest::Approx(f.cv[0] - 12.f * (f.cv[1] - f.cv[0])));
  CHECK(tableAt(f.cv, 139.0) == doctest::Approx(f.cv[127] + 12.f * (f.cv[127] - f.cv[126])));
}

TEST_CASE("a table with one note is flat, an empty one is linear") {
  CalibrationTable one;
  one.cv[60] = 0.25f; one.present[60] = true;
  const CalibrationTable f = one.filled();
  CHECK(f.cv[0] == 0.25f);
  CHECK(f.cv[127] == 0.25f);
  CalibrationTable none;
  CHECK(none.filled().cv[72] == doctest::Approx(0.1f));
}

TEST_CASE("cv ranges, velocity and mod map to fractions") {
  CHECK(cvFraction(0.0, CvRangeMode::Pm5) == doctest::Approx(-0.5f));
  CHECK(cvFraction(1.0, CvRangeMode::Pm5) == doctest::Approx(0.5f));
  CHECK(cvFraction(0.5, CvRangeMode::Zero5) == doctest::Approx(0.25f));
  CHECK(cvFraction(1.0, CvRangeMode::Zero10) == doctest::Approx(1.0f));
  CHECK(cvFraction(0.25, CvRangeMode::Pm10) == doctest::Approx(-0.5f));
  CHECK(cvFraction(2.0, CvRangeMode::Zero5) == doctest::Approx(0.5f));   // clamped to 0..1
  CHECK(velocityCv(127, VelocityRange::V5) == doctest::Approx(0.5f));
  CHECK(velocityCv(127, VelocityRange::V8) == doctest::Approx(0.8f));
  CHECK(velocityCv(0, VelocityRange::V8) == 0.f);
  CHECK(modCv(127) == doctest::Approx(0.5f));
  CHECK(modCv(64) == doctest::Approx(64.f / 127.f * 0.5f));
}
