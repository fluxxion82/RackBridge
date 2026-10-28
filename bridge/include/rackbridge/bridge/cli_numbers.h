#pragma once
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <optional>

namespace rackbridge::bridge::cli {

// A whole-token finite number: strtod must consume every character, and nothing may precede it ("5x", "", " 5",
// "nan", "inf" and "0x10" are refused; strtod would accept the last three).
inline std::optional<double> parseDouble(const char* s) {
  if (!s || !*s || std::isspace(static_cast<unsigned char>(*s))) return std::nullopt;
  for (const char* p = s; *p; ++p)
    if (!(std::isdigit(static_cast<unsigned char>(*p)) || *p == '.' || *p == '-' || *p == '+' || *p == 'e' || *p == 'E')) return std::nullopt;
  char* end = nullptr;
  const double v = std::strtod(s, &end);
  if (end == s || *end != '\0' || !std::isfinite(v)) return std::nullopt;
  return v;
}

// A whole-token decimal integer in [lo, hi]; a value strtol clamps (ERANGE, as on a 32-bit long) is refused.
inline std::optional<int> parseInt(const char* s, int lo, int hi) {
  if (!s || !*s || std::isspace(static_cast<unsigned char>(*s))) return std::nullopt;
  char* end = nullptr;
  errno = 0;
  const long v = std::strtol(s, &end, 10);
  if (end == s || *end != '\0' || errno == ERANGE || v < lo || v > hi) return std::nullopt;
  return int(v);
}

}  // namespace rackbridge::bridge::cli
