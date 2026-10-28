#pragma once
#include <optional>
#include <string>
#include <string_view>
#include "rackbridge/pitch.h"

namespace rackbridge::silentway {

// Silent Way's calibration text format:
//   Silent Way Calibration Data
//   version: 1
//   <note> <fraction>      (one line per calibrated note, 8 decimals)
// Main thread (allocates). parse accepts CRLF and blank lines, refuses a wrong header or version, a note outside
// 0..127, a value that is not a finite number within [-1.5, 1.5] (the ES-8 cannot exceed full scale; Silent Way
// never writes more than 1), or extra tokens on a line; the last duplicate note wins. The note is plain unsigned
// decimal digits (no sign, no overflow) and a space or tab must separate it from the value; the value is read with
// strtod (so exponents such as 1e-3 are accepted). Values are stored as float: format writes present notes in
// ascending order with "%d %.8f", which round-trips within float precision, not byte for byte.
std::optional<CalibrationTable> parse(std::string_view text, std::string& error);
std::string format(const CalibrationTable& t);

}  // namespace rackbridge::silentway
