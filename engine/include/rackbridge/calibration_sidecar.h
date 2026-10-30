#pragma once
// The measurements behind a table (design §3.3): "<name>.json" next to "<name>.txt" in the calibration library,
// invisible to the library's listing. Written by the bridge's CalibrationLibrary::save, read back by
// CalibrationLibrary::sidecar for the editor's curve. Pure; allocates; main or worker thread. Not in the
// -Werror=function-effects list.
//
// JSON, version 1, keys sorted (nlohmann's object order), no whitespace:
//   {"a4":440.0,"absent":[{"note":93,"reason":"octaveJump"}],"date":"2026-10-29T14:03:00","driftCents":1.6,
//    "inputChannel":13,"inputDevice":"Clarett 8Pre","inputUid":"...","outputPort":1,
//    "points":[[-3.0,12.4,0.01],...],"requested":[-4.0,7.5],"tracked":[-3.0,6.5],"version":1,
//    "warnings":["drift"]}
// sidecarFromJson refuses text that is not a JSON object (a number outside the range of a double anywhere in the
// text makes it unparseable, so refused too) and a version other than 1; every other field falls back to its
// default when missing, of the wrong type or out of range (a4 outside kMinA4..kMaxA4 included). A point is kept
// only as three finite numbers, an absent note only with a note in 0..127 and a known reason (absentReasonName), a
// warning only as a string of 1..32 bytes; at most kMaxPoints points, 128 absent notes and 16 warnings are read.
// toJson writes a non-finite a4 as kDefaultA4 and every other non-finite number as 0, never throws (invalid UTF-8 is
// replaced) and does not validate: what the reader would drop (more than its caps, an empty warning) is written
// anyway; sidecarFrom never produces it.
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/calibration_builder.h"

namespace rackbridge {

struct CalibrationSidecar {
  static constexpr int kVersion = 1;
  static constexpr size_t kMaxPoints = 4096;
  int version{kVersion};
  std::string date;                  // local time of the save, "YYYY-MM-DDTHH:MM:SS"
  int outputPort{0};                 // the ES-8 output (1..8) the table was measured on; 0 = unknown
  std::string inputDevice;           // the capture device's name, UID and 1-based channel
  std::string inputUid;
  int inputChannel{0};
  double a4{kDefaultA4};
  double requestedLo{-4.0}, requestedHi{7.5};   // the range asked for
  double trackedLo{0.0}, trackedHi{0.0};        // the first and last accepted point
  double driftCents{0.0};
  std::vector<std::string> warnings; // "drift", "clipping", "fewNotes", "overruns" (Calibrator::warningName)
  struct Point { double volts{0}; double hz{0}; double residualCents{0}; };
  std::vector<Point> points;         // as written: ascending volts from sidecarFrom; the reader keeps file order
  struct Absent { int note{0}; AbsentReason reason{AbsentReason::Unstable}; };
  std::vector<Absent> absent;
};

// The measurement fields of a sidecar from a builder result; the caller adds date, ports, input and warnings.
CalibrationSidecar sidecarFrom(const CalibrationResult& r, double a4, double requestedLo, double requestedHi);
std::string toJson(const CalibrationSidecar& s);
std::optional<CalibrationSidecar> sidecarFromJson(const std::string& text, std::string& error);

}  // namespace rackbridge
