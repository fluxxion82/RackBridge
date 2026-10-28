#include "rackbridge/calibration_format.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace rackbridge::silentway {

namespace {
std::string trimCr(std::string s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  return s;
}
}  // namespace

std::optional<CalibrationTable> parse(std::string_view text, std::string& error) {
  std::istringstream in{std::string(text)};
  std::string line;
  if (!std::getline(in, line) || trimCr(line) != "Silent Way Calibration Data") { error = "not a Silent Way calibration file (header)"; return std::nullopt; }
  if (!std::getline(in, line) || trimCr(line) != "version: 1") { error = "unsupported version (only version: 1)"; return std::nullopt; }
  CalibrationTable t;
  int lineNo = 2;
  while (std::getline(in, line)) {
    ++lineNo;
    line = trimCr(line);
    if (line.empty()) continue;
    int note = 0;
    double cv = 0.0;
    int consumed = 0;
    if (std::sscanf(line.c_str(), "%d %lf%n", &note, &cv, &consumed) != 2 || size_t(consumed) != line.size()) {
      error = "line " + std::to_string(lineNo) + ": expected \"<note> <fraction>\"";
      return std::nullopt;
    }
    if (note < 0 || note >= kTableNotes) { error = "line " + std::to_string(lineNo) + ": note out of range"; return std::nullopt; }
    if (!std::isfinite(cv) || cv < -1.5 || cv > 1.5) { error = "line " + std::to_string(lineNo) + ": value is not a fraction of full scale"; return std::nullopt; }
    t.cv[size_t(note)] = float(cv);
    t.present[size_t(note)] = true;
  }
  return t;
}

std::string format(const CalibrationTable& t) {
  std::string out = "Silent Way Calibration Data\nversion: 1\n";
  char buf[48];
  for (int i = 0; i < kTableNotes; ++i) {
    if (!t.present[size_t(i)]) continue;
    std::snprintf(buf, sizeof buf, "%d %.8f\n", i, double(t.cv[size_t(i)]));
    out += buf;
  }
  return out;
}

}  // namespace rackbridge::silentway
