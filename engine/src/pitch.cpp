#include "rackbridge/pitch.h"

namespace rackbridge {

float tableAt(const std::array<float, kTableNotes>& cv, double note) noexcept RB_NONBLOCKING {
  if (!std::isfinite(note)) return 0.f;
  if (note <= 0.0) return float(cv[0] + (cv[1] - cv[0]) * note);
  if (note >= 127.0) return float(cv[127] + (cv[127] - cv[126]) * (note - 127.0));
  const int i = int(note);                     // 0..126
  const double f = note - i;
  return float(cv[size_t(i)] + (cv[size_t(i) + 1] - cv[size_t(i)]) * f);
}

int CalibrationTable::count() const noexcept {
  int n = 0;
  for (bool p : present) n += p ? 1 : 0;
  return n;
}

CalibrationTable CalibrationTable::filled() const noexcept {
  CalibrationTable t;
  int first = -1, last = -1;
  for (int i = 0; i < kTableNotes; ++i) if (present[size_t(i)]) { if (first < 0) first = i; last = i; }
  t.present.fill(true);
  if (first < 0) {
    for (int i = 0; i < kTableNotes; ++i) t.cv[size_t(i)] = linearPitch(i);
    return t;
  }
  if (first == last) { t.cv.fill(cv[size_t(first)]); return t; }
  int prev = first;
  for (int i = first + 1; i <= last; ++i) {
    if (!present[size_t(i)]) continue;
    for (int k = prev; k <= i; ++k)
      t.cv[size_t(k)] = cv[size_t(prev)] + (cv[size_t(i)] - cv[size_t(prev)]) * float(k - prev) / float(i - prev);
    prev = i;
  }
  int second = first + 1;
  while (!present[size_t(second)]) ++second;
  int secondLast = last - 1;
  while (!present[size_t(secondLast)]) --secondLast;
  const float s0 = (cv[size_t(second)] - cv[size_t(first)]) / float(second - first);
  for (int k = 0; k < first; ++k) t.cv[size_t(k)] = cv[size_t(first)] - s0 * float(first - k);
  const float s1 = (cv[size_t(last)] - cv[size_t(secondLast)]) / float(last - secondLast);
  for (int k = last + 1; k < kTableNotes; ++k) t.cv[size_t(k)] = cv[size_t(last)] + s1 * float(k - last);
  return t;
}

}  // namespace rackbridge
