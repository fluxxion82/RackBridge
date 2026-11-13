#include "doctest/doctest.h"
#include "rackbridge/calibration_sidecar.h"
#include <cmath>
#include <limits>
#include <string>
#include <vector>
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
  s.drift = {{0.0, 0.0}, {10.4, 0.85}, {20.000000000000004, 1.6}};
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
  CHECK(back->drift == s.drift);
  CHECK(back->warnings == s.warnings);
  REQUIRE(back->points.size() == 3);
  CHECK(back->points[1].volts == s.points[1].volts);   // doubles survive exactly (nlohmann prints the shortest form that round-trips)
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
  CHECK_FALSE(err.empty());
  CHECK_FALSE(sidecarFromJson("[1,2]", err));
  CHECK(err.find("object") != std::string::npos);
  CHECK_FALSE(sidecarFromJson(R"({"version":2})", err));
  CHECK(err.find("version") != std::string::npos);
  CHECK_FALSE(sidecarFromJson(R"({"date":"x"})", err));   // no version
  const auto s = sidecarFromJson(R"({"version":1,"outputPort":9,"a4":"x","points":[[1,2,3],[1,2],"p",[1,"2",3]],)"
                                 R"("absent":[{"note":128,"reason":"octaveJump"},{"note":5,"reason":"bogus"},{"note":6,"reason":"unstable"}],)"
                                 R"("warnings":["drift","",42,"0123456789012345678901234567890123"],"tracked":[1],"requested":[1,"2"],)"
                                 R"("inputChannel":1025})", err);
  REQUIRE(s);
  CHECK(err.empty());   // a success clears the previous failure's text
  CHECK(s->outputPort == 0);
  CHECK(s->a4 == 440.0);
  REQUIRE(s->points.size() == 1);
  CHECK(s->points[0].residualCents == 3.0);
  REQUIRE(s->absent.size() == 1);
  CHECK(s->absent[0].note == 6);
  CHECK(s->warnings == std::vector<std::string>{"drift"});
  CHECK(s->trackedLo == 0.0);
  CHECK(s->requestedLo == -4.0);
  CHECK(s->requestedHi == 7.5);
  CHECK(s->inputChannel == 0);
  // A4 outside 415..466 (which no table can have) falls back; so does a negative port.
  for (const char* a4 : {"0", "-5", "414.9", "466.1", "1e300"}) {
    CAPTURE(a4);
    const auto t = sidecarFromJson(std::string(R"({"version":1,"outputPort":-1,"a4":)") + a4 + "}", err);
    REQUIRE(t);
    CHECK(t->a4 == 440.0);
    CHECK(t->outputPort == 0);
  }
  CHECK(sidecarFromJson(R"({"version":1,"a4":415})", err)->a4 == 415.0);
  // The drift series: pairs of numbers only.
  const auto d = sidecarFromJson(R"({"version":1,"drift":[[0,0],[1],[2,"x"],"p",[3,1.5,2],[4.5,-0.25]]})", err);
  REQUIRE(d);
  CHECK(d->drift == std::vector<std::pair<double, double>>{{0.0, 0.0}, {4.5, -0.25}});
  CHECK(sidecarFromJson(R"({"version":1,"drift":{"a":1}})", err)->drift.empty());
  CHECK(sidecarFromJson(R"({"version":1,"a4":466})", err)->a4 == 466.0);
}

TEST_CASE("calibration sidecar: a file saved before the drift series reads with an empty one") {
  // A version 1 sidecar as the first M3 builds wrote it: no "drift" key.
  std::string err;
  const auto s = sidecarFromJson(R"({"a4":440.0,"absent":[],"date":"2026-11-02T11:08:00","driftCents":3.42,)"
                                 R"("inputChannel":13,"inputDevice":"Clarett 8Pre","inputUid":"u","outputPort":1,)"
                                 R"("points":[[-3.0,12.4,0.01],[6.0,8000.0,0.2]],"requested":[-4.0,7.5],)"
                                 R"("tracked":[-3.0,6.0],"version":1,"warnings":[]})", err);
  REQUIRE(s);
  CHECK(s->driftCents == 3.42);
  CHECK(s->drift.empty());
  CHECK(s->points.size() == 2);
  // Written again, it carries an empty series.
  CHECK(toJson(*s).find(R"("drift":[])") != std::string::npos);
}

TEST_CASE("calibration sidecar: non-finite numbers are written as 0; the builder's result fills the measurements") {
  CalibrationSidecar s = sample();
  s.driftCents = std::numeric_limits<double>::quiet_NaN();
  s.points[0].hz = std::numeric_limits<double>::infinity();
  s.drift[1].second = std::numeric_limits<double>::quiet_NaN();
  s.a4 = std::numeric_limits<double>::quiet_NaN();
  std::string err;
  const auto back = sidecarFromJson(toJson(s), err);
  REQUIRE(back);
  CHECK(back->driftCents == 0.0);
  CHECK(back->points[0].hz == 0.0);
  CHECK(back->drift[1].second == 0.0);
  CHECK(back->a4 == 440.0);   // a non-finite A4 is written as the default, not 0

  CalibrationResult r;
  r.ok = true;
  r.accepted = {CalibrationPoint{-1.0, 50.0, 0.4}, CalibrationPoint{0.0, 100.0, 0.8}};
  r.residuals = {0.25, -1.5};
  r.trackedLo = -1.0;
  r.trackedHi = 0.0;
  r.driftCents = -0.5;
  r.drift = {{0.2, 0.0}, {30.0, -0.5}};
  r.absent = {AbsentNote{40, AbsentReason::Unstable, -0.5}};
  const CalibrationSidecar f = sidecarFrom(r, 432.0, -3.5, 6.25);   // none of them the defaults
  REQUIRE(f.points.size() == 2);
  CHECK(f.points[0].volts == -1.0);
  CHECK(f.points[1].hz == 100.0);
  CHECK(f.points[0].residualCents == 0.25);
  CHECK(f.points[1].residualCents == -1.5);
  CHECK(f.a4 == 432.0);
  CHECK(f.requestedLo == -3.5);
  CHECK(f.requestedHi == 6.25);
  CHECK(f.trackedHi == 0.0);
  CHECK(f.trackedLo == -1.0);
  CHECK(f.driftCents == -0.5);
  CHECK(f.drift == r.drift);
  REQUIRE(f.absent.size() == 1);
  CHECK(f.absent[0].reason == AbsentReason::Unstable);
  r.residuals = {0.25};   // fewer residuals than points: the rest are 0
  const CalibrationSidecar g = sidecarFrom(r, 440.0, -4.0, 7.5);
  REQUIRE(g.points.size() == 2);
  CHECK(g.points[0].residualCents == 0.25);
  CHECK(g.points[1].residualCents == 0.0);
}

TEST_CASE("sidecar (M7): the output's name, written and read; a v0.1 sidecar's number reads as es8.out<n>") {
  CalibrationSidecar s;
  s.outputPort = 0;
  s.outputPortName = "es3.out2";
  std::string err;
  auto back = sidecarFromJson(toJson(s), err);
  REQUIRE(back);
  CHECK(back->outputPortName == "es3.out2");
  CHECK(back->outputPort == 0);
  const auto old = sidecarFromJson(R"({"version":1,"outputPort":3})", err);
  REQUIRE(old);
  CHECK(old->outputPortName == "es8.out3");
  CHECK(old->outputPort == 3);
  CalibrationSidecar n;
  n.outputPort = 5;   // made by older code: the name follows the number
  back = sidecarFromJson(toJson(n), err);
  REQUIRE(back);
  CHECK(back->outputPortName == "es8.out5");
}

TEST_CASE("calibration sidecar (M7 Task 17a): the port's volts at full scale ride with the table") {
  CalibrationSidecar s = sample();
  CHECK(s.voltsFs == 10.0);   // the default: every table measured before M7 was on a 10 V port
  s.voltsFs = 8.5;
  std::string err;
  auto back = sidecarFromJson(toJson(s), err);
  REQUIRE(back);
  CHECK(back->voltsFs == 8.5);
  CHECK(toJson(s).find("\"voltsFs\":8.5") != std::string::npos);   // written always
  CHECK(toJson(sample()).find("\"voltsFs\":10.0") != std::string::npos);
  // An older sidecar (no key) reads 10, as does a value that is not a number; the version stays 1.
  const std::string old = R"({"version":1,"outputPort":3,"a4":440.0})";
  back = sidecarFromJson(old, err);
  REQUIRE(back);
  CHECK(back->voltsFs == 10.0);
  back = sidecarFromJson(R"({"version":1,"voltsFs":"8.5"})", err);
  REQUIRE(back);
  CHECK(back->voltsFs == 10.0);
  back = sidecarFromJson(R"({"version":1,"voltsFs":null})", err);
  REQUIRE(back);
  CHECK(back->voltsFs == 10.0);
  CHECK(CalibrationSidecar::kVersion == 1);
}
