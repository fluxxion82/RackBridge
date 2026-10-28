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
    // <note><space|tab>+<value>: note is unsigned decimal digits fitting 0..127, value is whatever strtod
    // accepts (as the old %lf did: exponents, hex floats) provided it is finite and within [-1.5, 1.5].
    const char* p = line.c_str();
    while (*p == ' ' || *p == '\t') ++p;
    const std::string badLine = "line " + std::to_string(lineNo) + ": expected \"<note> <fraction>\"";
    if (*p < '0' || *p > '9') { error = badLine; return std::nullopt; }
    long note = 0;
    while (*p >= '0' && *p <= '9') {
      note = note * 10 + (*p - '0');
      if (note >= kTableNotes) {
        while (*p >= '0' && *p <= '9') ++p;
        if (*p != ' ' && *p != '\t') { error = badLine; return std::nullopt; }
        error = "line " + std::to_string(lineNo) + ": note out of range";
        return std::nullopt;
      }
      ++p;
    }
    if (*p != ' ' && *p != '\t') { error = badLine; return std::nullopt; }
    while (*p == ' ' || *p == '\t') ++p;
    char* end = nullptr;
    const double cv = std::strtod(p, &end);
    if (end == p || end != line.data() + line.size()) { error = badLine; return std::nullopt; }   // an embedded NUL is not the line's end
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
