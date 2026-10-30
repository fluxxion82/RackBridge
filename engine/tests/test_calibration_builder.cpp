#include "doctest/doctest.h"
#include "oscillator_model.h"
#include "rackbridge/calibration_builder.h"
#include "rackbridge/calibration_format.h"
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

// How far a present note of the table is from concert pitch on the model's static curve, in cents.
double noteError(const oscmodel::Model& m, const CalibrationTable& t, int note, double a4) {
  return 1200.0 * std::log2(m.staticHz(double(t.cv[size_t(note)]) / kFsPerVolt) / noteHz(note, a4));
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
    CHECK(std::fabs(noteError(m, r.table, n, kDefaultA4)) < 0.5);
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
  for (int n = r.firstNote; n <= r.lastNote; ++n) CHECK(std::fabs(noteError(m, r.table, n, 415.3)) < 0.5);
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
  CHECK(std::fabs(noteError(m, plain.table, plain.lastNote, kDefaultA4)) > 1.5);   // ~40 s late, 4 c/min
  CHECK(std::fabs(noteError(m, fixed.table, fixed.lastNote, kDefaultA4)) < 0.5);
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
    if (r.table.present[size_t(n)]) CHECK(std::fabs(noteError(m, r.table, n, kDefaultA4)) < 0.5);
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
