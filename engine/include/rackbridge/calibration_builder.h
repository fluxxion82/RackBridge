#pragma once
// From a sweep's measurements to a calibration table (design §3.2). Pure; allocates; worker thread (the
// calibrator calls it once, at the end of a run) or any test. Not in the -Werror=function-effects list.
//
// build():
//  1. Drift: the references (one voltage, measured at the start, every 24 steps and at the end) give cents
//     against the earliest reference as a function of time, linear between references and flat outside them;
//     every point's frequency is corrected to the pitch at the last reference (the pitch playback sees: an
//     oscillator that drifts during a run stays where it ended), hz * 2^((driftCents - drift(t)) / 1200).
//     driftCents is the last reference against the first.
//  2. The points, sorted by volts; the longest run strictly increasing in both volts and log2 f is accepted, every
//     other point is dropped (NonMonotonic): an outlier on either side goes on its own, and of two points at the
//     same volts one is kept. Fewer than two accepted points: ok is false.
//  3. Every MIDI note whose frequency (a4 * 2^((n - 69) / 12)) lies inside the accepted span gets
//     V = PCHIP(log2 f) (monotone cubic, Fritsch-Carlson) and cv = V / 10 (kFsPerVolt, the engine's nominal unit:
//     Decision 56; the renderer scales it to the port's own full scale, so a table holds on any port). A note strictly inside a
//     gap wider than 1.5 grid steps (a failed or dropped step between two accepted points) stays absent, with the
//     reason of the first failed step in that gap (none in it: Unstable, at the gap's middle volts). Notes outside
//     the span stay absent and are not listed:
//     CalibrationTable::filled() extrapolates them at use, as with the Silent Way files.
//  4. Residuals: each accepted point against the PCHIP curve through all the other points (leave one out; an end
//     point against the end interval's cubic, extended), in cents of pitch (the volts error over the full fit's slope
//     there; an end slope clamped to 0, the end interval's secant). A present note's residual is that of the
//     accepted point nearest to it in log2 f.
// ok is false for an A4 outside kMinA4..kMaxA4 (or NaN) and for a gridVolts that is not a positive finite number.
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "rackbridge/pitch.h"

namespace rackbridge {

inline constexpr double kDefaultA4 = 440.0;
inline constexpr double kMinA4 = 415.0, kMaxA4 = 466.0;
// The concert-pitch frequency of a (fractional) MIDI note: a4 * 2^((note - 69) / 12).
double noteHz(double note, double a4);

enum class AbsentReason : uint8_t { OctaveJump, Unstable, Silent, Unsteady, NonMonotonic };
const char* absentReasonName(AbsentReason r);   // "octaveJump", "unstable", "silent", "unsteady", "nonMonotonic"
std::optional<AbsentReason> absentReasonFromName(const std::string& name);

struct CalibrationPoint {
  double volts{0};
  double hz{0};
  double seconds{0};     // when it was measured, on the run's clock
};
struct ReferencePoint {
  double hz{0};
  double seconds{0};
};
struct FailedStep {
  double volts{0};
  AbsentReason reason{AbsentReason::Unstable};
};

struct CalibrationInput {
  std::vector<CalibrationPoint> points;       // any order
  std::vector<ReferencePoint> references;     // any order; the earliest is the drift baseline
  std::vector<FailedStep> failed;             // grid steps the sweep gave up on
  double a4{kDefaultA4};                      // kMinA4..kMaxA4
  double gridVolts{1.0 / 12.0};               // the fine step, > 0; a gap is wider than 1.5 of them
};

struct AbsentNote {
  int note{0};
  AbsentReason reason{AbsentReason::Unstable};
  double volts{0};       // the failed step that made the gap
};

struct CalibrationResult {
  bool ok{false};                                   // two points or more were accepted
  std::string error;                                // why not
  CalibrationTable table;                           // present notes only
  std::array<float, kTableNotes> residualCents{};   // per present note; 0 elsewhere
  std::vector<CalibrationPoint> accepted;           // drift-corrected, ascending volts
  std::vector<double> residuals;                    // cents, one per accepted point
  std::vector<std::pair<double, double>> drift;     // (seconds, cents against the first reference), by time
  double driftCents{0};                             // last reference against the first
  std::vector<AbsentNote> absent;                   // notes inside the span left out, ascending
  double trackedLo{0}, trackedHi{0};                // volts of the first and last accepted point
  int firstNote{-1}, lastNote{-1};                  // the present range; -1 when nothing is present
  double worstResidualCents{0};                     // max |residual| over the accepted points
};

class CalibrationBuilder {
public:
  static CalibrationResult build(const CalibrationInput& in);
};

}  // namespace rackbridge
