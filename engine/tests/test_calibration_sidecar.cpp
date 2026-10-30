#include "doctest/doctest.h"
#include "rackbridge/calibration_sidecar.h"
#include <cmath>
#include <limits>
#include <string>
using namespace rackbridge;

namespace {
CalibrationSidecar sample() {
  CalibrationSidecar s;
  s.date = "2026-10-29T14:03:00";
  s.outputPort = 1;
  s.inputDevice = "Clarett 8Pre";
  s.inputUid = "AppleUSBAudioEngine:Focusrite:Clarett 8Pre:1:1,2";
  s.inputChannel = 13;   // ADAT 1: ES-8 in 1 over ADAT
  s.a4 = 441.5;
  s.requestedLo = -4.0;
  s.requestedHi = 7.5;
  s.trackedLo = -3.0;
  s.trackedHi = 6.5;
  s.driftCents = 1.6;
  s.warnings = {"drift", "clipping"};
  s.points = {{-3.0, 12.41, 0.01}, {-2.9166666666666665, 13.15, -0.02}, {6.5, 8950.0, 0.2}};
  s.absent = {{93, AbsentReason::OctaveJump}, {94, AbsentReason::OctaveJump}};
  return s;
}
}  // namespace

TEST_CASE("calibration sidecar: JSON round trip keeps every field") {
  const CalibrationSidecar s = sample();
  std::string err;
  const auto back = sidecarFromJson(toJson(s), err);
  REQUIRE(back);
  CHECK(err.empty());
  CHECK(back->version == 1);
  CHECK(back->date == s.date);
  CHECK(back->outputPort == 1);
  CHECK(back->inputDevice == s.inputDevice);
  CHECK(back->inputUid == s.inputUid);
  CHECK(back->inputChannel == 13);
  CHECK(back->a4 == 441.5);
  CHECK(back->requestedLo == -4.0);
  CHECK(back->requestedHi == 7.5);
  CHECK(back->trackedLo == -3.0);
  CHECK(back->trackedHi == 6.5);
  CHECK(back->driftCents == 1.6);
  CHECK(back->warnings == s.warnings);
  REQUIRE(back->points.size() == 3);
  CHECK(back->points[1].volts == s.points[1].volts);   // doubles survive exactly (nlohmann prints 17 digits)
  CHECK(back->points[2].hz == 8950.0);
  CHECK(back->points[0].residualCents == 0.01);
  REQUIRE(back->absent.size() == 2);
  CHECK(back->absent[0].note == 93);
  CHECK(back->absent[1].reason == AbsentReason::OctaveJump);
  CHECK(toJson(*back) == toJson(s));
}

TEST_CASE("calibration sidecar: not an object or another version is refused; bad entries are skipped") {
  std::string err;
  CHECK_FALSE(sidecarFromJson("", err));
  CHECK_FALSE(sidecarFromJson("[1,2]", err));
  CHECK(err.find("object") != std::string::npos);
  CHECK_FALSE(sidecarFromJson(R"({"version":2})", err));
  CHECK(err.find("version") != std::string::npos);
  CHECK_FALSE(sidecarFromJson(R"({"date":"x"})", err));   // no version
  const auto s = sidecarFromJson(R"({"version":1,"outputPort":9,"a4":"x","points":[[1,2,3],[1,2],"p",[1,"2",3]],)"
                                 R"("absent":[{"note":128,"reason":"octaveJump"},{"note":5,"reason":"bogus"},{"note":6,"reason":"unstable"}],)"
                                 R"("warnings":["drift","",42,"0123456789012345678901234567890123"],"tracked":[1]})", err);
  REQUIRE(s);
  CHECK(s->outputPort == 0);
  CHECK(s->a4 == 440.0);
  REQUIRE(s->points.size() == 1);
  CHECK(s->points[0].residualCents == 3.0);
  REQUIRE(s->absent.size() == 1);
  CHECK(s->absent[0].note == 6);
  CHECK(s->warnings == std::vector<std::string>{"drift"});
  CHECK(s->trackedLo == 0.0);
}

TEST_CASE("calibration sidecar: non-finite numbers are written as 0; the builder's result fills the measurements") {
  CalibrationSidecar s = sample();
  s.driftCents = std::numeric_limits<double>::quiet_NaN();
  s.points[0].hz = std::numeric_limits<double>::infinity();
  std::string err;
  const auto back = sidecarFromJson(toJson(s), err);
  REQUIRE(back);
  CHECK(back->driftCents == 0.0);
  CHECK(back->points[0].hz == 0.0);

  CalibrationResult r;
  r.ok = true;
  r.accepted = {CalibrationPoint{-1.0, 50.0, 0.4}, CalibrationPoint{0.0, 100.0, 0.8}};
  r.residuals = {0.0, 0.0};
  r.trackedLo = -1.0;
  r.trackedHi = 0.0;
  r.driftCents = -0.5;
  r.absent = {AbsentNote{40, AbsentReason::Unstable, -0.5}};
  const CalibrationSidecar f = sidecarFrom(r, 440.0, -4.0, 7.5);
  CHECK(f.points.size() == 2);
  CHECK(f.points[1].hz == 100.0);
  CHECK(f.trackedLo == -1.0);
  CHECK(f.driftCents == -0.5);
  REQUIRE(f.absent.size() == 1);
  CHECK(f.absent[0].reason == AbsentReason::Unstable);
  CHECK(f.requestedHi == 7.5);
}
