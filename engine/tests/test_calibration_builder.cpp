#include "doctest/doctest.h"
#include "oscillator_model.h"
#include "rackbridge/calibration_builder.h"
#include "rackbridge/calibration_format.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
using namespace rackbridge;

namespace {

// A sweep as the calibrator records it: 1/12 V steps from lo to hi, 0.4 s apart, with a reference at 0 V before the
// first step, after every 24 steps and after the last.
CalibrationInput sweep(const oscmodel::Model& m, double lo, double hi, double a4 = kDefaultA4, bool references = true) {
  CalibrationInput in;
  in.a4 = a4;
  double t = 0.0;
  const auto reference = [&] {
    if (references) in.references.push_back(ReferencePoint{m.hz(0.0, t), t});
    t += 0.4;
  };
  reference();
  const int steps = int(std::lround((hi - lo) * 12.0));
  for (int i = 0; i <= steps; ++i) {
    const double v = lo + i / 12.0;
    in.points.push_back(CalibrationPoint{v, m.hz(v, t), t});
    t += 0.4;
    if ((i + 1) % 24 == 0) reference();
  }
  reference();
  return in;
}

// How far a present note of the result's table is from concert pitch on the model's curve at the time of the last
// reference (the pitch the builder corrects to; with no references, the static curve), in cents.
double noteError(const oscmodel::Model& m, const CalibrationResult& r, int note, double a4) {
  const double tEnd = r.drift.empty() ? 0.0 : r.drift.back().first;
  const double hz = m.staticHz(double(r.table.cv[size_t(note)]) / kFsPerVolt) *
                    std::exp2(m.driftCentsPerMinute * tEnd / 60.0 / 1200.0);
  return 1200.0 * std::log2(hz / noteHz(note, a4));
}

std::filesystem::path silentWayDir() {
  return std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "SilentWay_calibration";
}

}  // namespace

TEST_CASE("calibration builder: note frequencies and reason names") {
  CHECK(noteHz(69, 440.0) == doctest::Approx(440.0));
  CHECK(noteHz(60, 440.0) == doctest::Approx(261.6256).epsilon(1e-6));
  CHECK(noteHz(81, 415.0) == doctest::Approx(830.0));
  for (AbsentReason r : {AbsentReason::OctaveJump, AbsentReason::Unstable, AbsentReason::Silent, AbsentReason::Unsteady,
                         AbsentReason::NonMonotonic})
    CHECK(absentReasonFromName(absentReasonName(r)) == r);
  CHECK_FALSE(absentReasonFromName("bogus"));
}

TEST_CASE("calibration builder: a simulated oscillator inverts to within 0.5 cent on every present note") {
  const oscmodel::Model m;   // 100 Hz at 0 V, 1.003 oct/V, knee above 5 kHz, 2 cents per minute
  const CalibrationResult r = CalibrationBuilder::build(sweep(m, -3.0, 6.5));
  REQUIRE(r.ok);
  CHECK(r.trackedLo == doctest::Approx(-3.0));
  CHECK(r.trackedHi == doctest::Approx(6.5));
  CHECK(r.absent.empty());
  // The span: every note whose frequency the oscillator reached, and nothing else.
  int expectedFirst = -1, expectedLast = -1;
  for (int n = 0; n < kTableNotes; ++n) {
    const double f = noteHz(n, kDefaultA4);
    if (f >= m.staticHz(-3.0) && f <= m.staticHz(6.5)) { if (expectedFirst < 0) expectedFirst = n; expectedLast = n; }
  }
  CHECK(r.firstNote == expectedFirst);
  CHECK(r.lastNote == expectedLast);
  CHECK(r.table.count() == expectedLast - expectedFirst + 1);
  for (int n = r.firstNote; n <= r.lastNote; ++n) {
    CAPTURE(n);
    REQUIRE(r.table.present[size_t(n)]);
    CHECK(std::fabs(noteError(m, r, n, kDefaultA4)) < 0.5);
    CHECK(std::fabs(r.residualCents[size_t(n)]) < 0.25);   // 0.13 at the knee
  }
  CHECK(r.worstResidualCents < 0.25);
  // 115 steps and 6 references, 0.4 s each: 48.4 s at 2 cents per minute.
  CHECK(r.driftCents == doctest::Approx(2.0 * 48.0 / 60.0).epsilon(0.01));
  CHECK(r.drift.size() == 6);
}

TEST_CASE("calibration builder: A4 other than 440 moves every note") {
  const oscmodel::Model m;
  const CalibrationResult r = CalibrationBuilder::build(sweep(m, -2.0, 5.0, 415.3));
  REQUIRE(r.ok);
  REQUIRE(r.table.count() > 60);
  for (int n = r.firstNote; n <= r.lastNote; ++n) CHECK(std::fabs(noteError(m, r, n, 415.3)) < 0.5);
  CalibrationInput bad = sweep(m, -2.0, 5.0);
  bad.a4 = 470.0;
  CHECK_FALSE(CalibrationBuilder::build(bad).ok);
}

TEST_CASE("calibration builder: without the references the drift is not compensated") {
  oscmodel::Model m;
  m.driftCentsPerMinute = 4.0;
  const CalibrationResult plain = CalibrationBuilder::build(sweep(m, -2.0, 6.0, kDefaultA4, false));
  const CalibrationResult fixed = CalibrationBuilder::build(sweep(m, -2.0, 6.0));
  REQUIRE(plain.ok);
  REQUIRE(fixed.ok);
  CHECK(plain.driftCents == 0.0);
  CHECK(std::fabs(noteError(m, plain, plain.lastNote, kDefaultA4)) > 1.5);   // ~40 s late, 4 c/min
  CHECK(std::fabs(noteError(m, fixed, fixed.lastNote, kDefaultA4)) < 0.5);
}

TEST_CASE("calibration builder: a failed step leaves the notes of its gap absent with its reason") {
  const oscmodel::Model m;
  CalibrationInput in = sweep(m, -3.0, 6.5);
  const double jump = in.points[100].volts;   // +5.333 V
  in.points.erase(in.points.begin() + 100);
  in.failed.push_back(FailedStep{jump, AbsentReason::OctaveJump});
  const CalibrationResult r = CalibrationBuilder::build(in);
  REQUIRE(r.ok);
  REQUIRE(!r.absent.empty());
  CHECK(r.absent.size() <= 2);   // two grid steps span about two semitones
  for (const AbsentNote& a : r.absent) {
    CHECK(a.reason == AbsentReason::OctaveJump);
    CHECK(a.volts == doctest::Approx(jump));
    CHECK_FALSE(r.table.present[size_t(a.note)]);
  }
  for (int n = r.firstNote; n <= r.lastNote; ++n)
    if (r.table.present[size_t(n)]) CHECK(std::fabs(noteError(m, r, n, kDefaultA4)) < 0.5);
  CHECK(r.table.count() + int(r.absent.size()) == r.lastNote - r.firstNote + 1);
}

TEST_CASE("calibration builder: a point below the previous one is dropped as non-monotonic") {
  const oscmodel::Model m;
  CalibrationInput in = sweep(m, -3.0, 6.5);
  in.points[60].hz *= 0.85;   // lower than point 59
  const CalibrationResult r = CalibrationBuilder::build(in);
  REQUIRE(r.ok);
  CHECK(r.accepted.size() == in.points.size() - 1);
  REQUIRE(!r.absent.empty());
  for (const AbsentNote& a : r.absent) CHECK(a.reason == AbsentReason::NonMonotonic);
  CalibrationInput two;
  two.points = {CalibrationPoint{0.0, 100.0, 0.0}};
  CHECK_FALSE(CalibrationBuilder::build(two).ok);
}

TEST_CASE("calibration builder: an upward outlier is dropped, not the good points after it") {
  const oscmodel::Model m;
  // Mid-sweep, under the calibrator's 3-semitone octave check: only the outlier goes.
  for (const double cents : {150.0, 281.0}) {
    CAPTURE(cents);
    CalibrationInput in = sweep(m, -3.0, 6.5);
    const double outlier = in.points[60].volts;
    in.points[60].hz *= std::exp2(cents / 1200.0);
    const CalibrationResult r = CalibrationBuilder::build(in);
    REQUIRE(r.ok);
    CHECK(r.accepted.size() == in.points.size() - 1);
    for (const CalibrationPoint& p : r.accepted) CHECK(p.volts != outlier);
    REQUIRE(!r.absent.empty());
    for (const AbsentNote& a : r.absent) {
      CHECK(a.reason == AbsentReason::NonMonotonic);
      CHECK(a.volts == doctest::Approx(outlier));
    }
    for (int n = r.firstNote; n <= r.lastNote; ++n)
      if (r.table.present[size_t(n)]) CHECK(std::fabs(noteError(m, r, n, kDefaultA4)) < 0.5);
  }
  // The first point: dropped, the sweep starts one step later.
  CalibrationInput in = sweep(m, -3.0, 6.5);
  in.points[0].hz *= std::exp2(300.0 / 1200.0);
  const CalibrationResult r = CalibrationBuilder::build(in);
  REQUIRE(r.ok);
  CHECK(r.accepted.size() == in.points.size() - 1);
  CHECK(r.trackedLo == doctest::Approx(-3.0 + 1.0 / 12.0));
  for (int n = r.firstNote; n <= r.lastNote; ++n) CHECK(std::fabs(noteError(m, r, n, kDefaultA4)) < 0.5);
}

TEST_CASE("calibration builder: a tracking floor keeps only its last step") {
  oscmodel::Model m;
  m.floorHz = 40.0;   // below about -1.32 V the oscillator stays at 40 Hz
  const CalibrationResult r = CalibrationBuilder::build(sweep(m, -3.0, 2.0));
  REQUIRE(r.ok);
  CHECK(r.trackedLo == doctest::Approx(-4.0 / 3.0));   // the last floored step; the ones before it are dropped
  CHECK(r.accepted.size() == size_t(std::lround((2.0 + 4.0 / 3.0) * 12.0)) + 1);
  // The kept floor step reads about 17 cents high; it bends the curve over its own two intervals, no further.
  for (int n = r.firstNote; n <= r.lastNote; ++n)
    if (noteHz(n, kDefaultA4) > m.staticHz(-1.0)) CHECK(std::fabs(noteError(m, r, n, kDefaultA4)) < 0.5);
}

TEST_CASE("calibration builder: the residuals see a bad point") {
  const oscmodel::Model m;
  const CalibrationResult clean = CalibrationBuilder::build(sweep(m, -3.0, 6.5));
  REQUIRE(clean.ok);
  CHECK(clean.worstResidualCents > 0.05);   // 0.13 at the knee: not a constant 0
  CalibrationInput in = sweep(m, -3.0, 6.5);
  in.points[60].hz *= std::exp2(20.0 / 1200.0);   // +20 cents, still monotonic
  const CalibrationResult r = CalibrationBuilder::build(in);
  REQUIRE(r.ok);
  REQUIRE(r.accepted.size() == in.points.size());
  CHECK(r.residuals[60] < -10.0);   // measured high: its volts sit below the others' curve
  CHECK(r.worstResidualCents > 10.0);
  // The note nearest to the bad point carries its residual.
  const double x = std::log2(r.accepted[60].hz);
  int nearest = -1;
  for (int n = r.firstNote; n <= r.lastNote; ++n)
    if (nearest < 0 || std::fabs(std::log2(noteHz(n, kDefaultA4)) - x) < std::fabs(std::log2(noteHz(nearest, kDefaultA4)) - x))
      nearest = n;
  CHECK(r.residualCents[size_t(nearest)] < -10.0f);
  // An end point three semitones low (still monotonic): its residual is not forced to 0.
  CalibrationInput low = sweep(m, -3.0, 6.5);
  low.points[0].hz *= std::exp2(-300.0 / 1200.0);
  const CalibrationResult e = CalibrationBuilder::build(low);
  REQUIRE(e.ok);
  REQUIRE(e.accepted.size() == low.points.size());
  CHECK(std::fabs(e.residuals[0]) > 100.0);
}

TEST_CASE("calibration builder: drift between references follows every reference; the table plays at the last one") {
  // As on the hardware: the oscillator rises during the run and stays where it ended, so the table is pitched to the
  // last reference, not the first (a table pinned to the first plays sharp by the whole drift).
  oscmodel::Model m;
  m.driftCentsPerMinute = 0.0;
  CalibrationInput in = sweep(m, -2.0, 6.0);
  REQUIRE(in.references.size() >= 4);
  const double knee = in.references[2].seconds;   // 20 cents up to the third reference, flat after it
  const auto drift = [&](double t) { return 20.0 * std::min(t, knee) / knee; };
  for (CalibrationPoint& p : in.points) p.hz *= std::exp2(drift(p.seconds) / 1200.0);
  for (ReferencePoint& r : in.references) r.hz *= std::exp2(drift(r.seconds) / 1200.0);
  const CalibrationResult r = CalibrationBuilder::build(in);
  REQUIRE(r.ok);
  CHECK(r.driftCents == doctest::Approx(20.0));
  // The oscillator ends 20 cents above its start: on the start (static) curve every note's volts play 20 cents flat,
  // on the curve it ended on they play in tune.
  for (int n = r.firstNote; n <= r.lastNote; ++n) CHECK(std::fabs(noteError(m, r, n, kDefaultA4) + 20.0) < 0.5);
  // Every accepted point is the measured pitch moved to the last reference.
  for (const CalibrationPoint& p : r.accepted)
    CHECK(1200.0 * std::log2(p.hz / m.staticHz(p.volts)) == doctest::Approx(20.0).epsilon(1e-9));
}

TEST_CASE("calibration builder: points and references in any order give the same table") {
  const oscmodel::Model m;
  const CalibrationInput in = sweep(m, -3.0, 6.5);
  CalibrationInput shuffled = in;
  std::reverse(shuffled.points.begin(), shuffled.points.end());
  std::rotate(shuffled.points.begin(), shuffled.points.begin() + 37, shuffled.points.end());
  std::reverse(shuffled.references.begin(), shuffled.references.end());
  const CalibrationResult a = CalibrationBuilder::build(in), b = CalibrationBuilder::build(shuffled);
  REQUIRE(a.ok);
  REQUIRE(b.ok);
  CHECK(a.table.present == b.table.present);
  CHECK(a.table.cv == b.table.cv);
  CHECK(a.driftCents == b.driftCents);
}

TEST_CASE("calibration builder: the input's shape is checked") {
  const oscmodel::Model m;
  for (const double a4 : {415.0, 466.0}) {
    CalibrationInput in = sweep(m, -2.0, 5.0, a4);
    CHECK(CalibrationBuilder::build(in).ok);
  }
  for (const double a4 : {414.99, 466.01, double(NAN)}) {
    CalibrationInput in = sweep(m, -2.0, 5.0);
    in.a4 = a4;
    CHECK_FALSE(CalibrationBuilder::build(in).ok);
  }
  for (const double grid : {0.0, -1.0 / 12.0, double(NAN), double(INFINITY)}) {
    CAPTURE(grid);
    CalibrationInput in = sweep(m, -2.0, 5.0);
    in.gridVolts = grid;
    const CalibrationResult r = CalibrationBuilder::build(in);
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.error.empty());
  }
  // Two points, the second lower: one accepted, so no table.
  CalibrationInput two;
  two.points = {CalibrationPoint{0.0, 100.0, 0.0}, CalibrationPoint{1.0 / 12.0, 99.0, 0.4}};
  CHECK_FALSE(CalibrationBuilder::build(two).ok);
  // Two points at the same volts: one kept, the other dropped as non-monotonic.
  CalibrationInput dup = sweep(m, -3.0, 6.5);
  CalibrationPoint again = dup.points[60];
  again.hz *= std::exp2(0.5 / 1200.0);
  again.seconds += 0.1;
  dup.points.push_back(again);
  const CalibrationResult r = CalibrationBuilder::build(dup);
  REQUIRE(r.ok);
  CHECK(r.accepted.size() == dup.points.size() - 1);
  for (size_t i = 1; i < r.accepted.size(); ++i) CHECK(r.accepted[i].volts > r.accepted[i - 1].volts);
  for (int n = r.firstNote; n <= r.lastNote; ++n)
    if (r.table.present[size_t(n)]) CHECK(std::fabs(noteError(m, r, n, kDefaultA4)) < 0.5);
}

TEST_CASE("calibration builder: a gap with no failed step in it is listed as unstable, at its middle") {
  const oscmodel::Model m;
  CalibrationInput in = sweep(m, -3.0, 6.5);
  const double lo = in.points[59].volts, hi = in.points[61].volts;
  in.points.erase(in.points.begin() + 60);
  const CalibrationResult r = CalibrationBuilder::build(in);
  REQUIRE(r.ok);
  REQUIRE(!r.absent.empty());
  for (const AbsentNote& a : r.absent) {
    CHECK(a.reason == AbsentReason::Unstable);
    CHECK(a.volts == doctest::Approx(0.5 * (lo + hi)));
  }
}

TEST_CASE("calibration builder: the table survives the Silent Way format and fills to 128 notes") {
  const oscmodel::Model m;
  const CalibrationResult r = CalibrationBuilder::build(sweep(m, -3.0, 6.5));
  REQUIRE(r.ok);
  std::string err;
  const auto back = silentway::parse(silentway::format(r.table), err);
  REQUIRE(back);
  CHECK(back->present == r.table.present);
  for (int n = 0; n < kTableNotes; ++n) CHECK(back->cv[size_t(n)] == doctest::Approx(r.table.cv[size_t(n)]).epsilon(1e-6));
  const CalibrationTable f = back->filled();
  CHECK(f.count() == kTableNotes);
  for (int n = r.firstNote; n <= r.lastNote; ++n) CHECK(f.cv[size_t(n)] == doctest::Approx(r.table.cv[size_t(n)]).epsilon(1e-6));
}

TEST_CASE("calibration builder: the six Cwejman tables still parse, round-trip and fill") {
  const std::filesystem::path dir = silentWayDir();
  if (!std::filesystem::is_directory(dir)) {
    MESSAGE("skipped: " << dir.string() << " is not here (the folder is untracked)");
    return;
  }
  int files = 0;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    if (e.path().extension() != ".txt") continue;
    CAPTURE(e.path().filename().string());
    std::ifstream f(e.path(), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string err;
    const auto t = silentway::parse(text, err);
    REQUIRE(t);
    CHECK(t->count() >= 100);
    const auto again = silentway::parse(silentway::format(*t), err);
    REQUIRE(again);
    CHECK(again->present == t->present);
    CHECK(t->filled().count() == kTableNotes);
    ++files;
  }
  CHECK(files == 6);
}
