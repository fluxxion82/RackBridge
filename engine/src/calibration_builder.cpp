#include "rackbridge/calibration_builder.h"
#include <algorithm>
#include <cmath>

namespace rackbridge {

namespace {

// PCHIP derivatives of y(x) (x strictly increasing, at least two points): Fritsch-Carlson weighted harmonic means
// inside, the shape-preserving three-point formula at the ends (as SciPy's PchipInterpolator).
double endSlope(double h0, double h1, double d0, double d1) {
  double s = ((2.0 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
  if ((s > 0.0) != (d0 > 0.0) || d0 == 0.0) return 0.0;
  if ((d0 > 0.0) != (d1 > 0.0) && std::fabs(s) > 3.0 * std::fabs(d0)) s = 3.0 * d0;
  return s;
}

std::vector<double> pchipSlopes(const std::vector<double>& x, const std::vector<double>& y) {
  const size_t n = x.size();
  std::vector<double> m(n, 0.0);
  if (n < 2) return m;
  if (n == 2) {
    m[0] = m[1] = (y[1] - y[0]) / (x[1] - x[0]);
    return m;
  }
  std::vector<double> h(n - 1), d(n - 1);
  for (size_t i = 0; i + 1 < n; ++i) {
    h[i] = x[i + 1] - x[i];
    d[i] = (y[i + 1] - y[i]) / h[i];
  }
  for (size_t i = 1; i + 1 < n; ++i) {
    if (d[i - 1] * d[i] <= 0.0) continue;
    const double w1 = 2.0 * h[i] + h[i - 1], w2 = h[i] + 2.0 * h[i - 1];
    m[i] = (w1 + w2) / (w1 / d[i - 1] + w2 / d[i]);
  }
  m[0] = endSlope(h[0], h[1], d[0], d[1]);
  m[n - 1] = endSlope(h[n - 2], h[n - 3], d[n - 2], d[n - 3]);
  return m;
}

// The cubic Hermite of the interval holding xv; past either end, the end interval's cubic, extended.
double pchipAt(const std::vector<double>& x, const std::vector<double>& y, const std::vector<double>& m, double xv) {
  const size_t n = x.size();
  size_t k = size_t(std::upper_bound(x.begin(), x.end(), xv) - x.begin());
  k = k == 0 ? 0 : std::min(k - 1, n - 2);
  const double h = x[k + 1] - x[k];
  const double t = (xv - x[k]) / h;
  const double h00 = (1.0 + 2.0 * t) * (1.0 - t) * (1.0 - t), h10 = t * (1.0 - t) * (1.0 - t);
  const double h01 = t * t * (3.0 - 2.0 * t), h11 = t * t * (t - 1.0);
  return h00 * y[k] + h10 * h * m[k] + h01 * y[k + 1] + h11 * h * m[k + 1];
}

}  // namespace

double noteHz(double note, double a4) { return a4 * std::exp2((note - 69.0) / 12.0); }

const char* absentReasonName(AbsentReason r) {
  switch (r) {
    case AbsentReason::OctaveJump: return "octaveJump";
    case AbsentReason::Unstable: return "unstable";
    case AbsentReason::Silent: return "silent";
    case AbsentReason::Unsteady: return "unsteady";
    case AbsentReason::NonMonotonic: return "nonMonotonic";
  }
  return "unstable";
}

std::optional<AbsentReason> absentReasonFromName(const std::string& name) {
  for (AbsentReason r : {AbsentReason::OctaveJump, AbsentReason::Unstable, AbsentReason::Silent, AbsentReason::Unsteady,
                         AbsentReason::NonMonotonic})
    if (name == absentReasonName(r)) return r;
  return std::nullopt;
}

CalibrationResult CalibrationBuilder::build(const CalibrationInput& in) {
  CalibrationResult out;
  if (!std::isfinite(in.a4) || in.a4 < kMinA4 || in.a4 > kMaxA4) {
    out.error = "A4 must be within 415..466 Hz";
    return out;
  }
  if (!std::isfinite(in.gridVolts) || in.gridVolts <= 0.0) {
    out.error = "the grid step must be a positive number of volts";
    return out;
  }

  // 1. Drift, from the references in time order.
  std::vector<ReferencePoint> refs;
  for (const ReferencePoint& r : in.references)
    if (std::isfinite(r.hz) && r.hz > 0.0 && std::isfinite(r.seconds)) refs.push_back(r);
  std::stable_sort(refs.begin(), refs.end(), [](const ReferencePoint& a, const ReferencePoint& b) { return a.seconds < b.seconds; });
  for (const ReferencePoint& r : refs) out.drift.emplace_back(r.seconds, 1200.0 * std::log2(r.hz / refs.front().hz));
  if (!out.drift.empty()) out.driftCents = out.drift.back().second;
  const auto driftAt = [&](double t) {
    if (out.drift.empty() || t <= out.drift.front().first) return 0.0;
    if (t >= out.drift.back().first) return out.drift.back().second;
    const auto hi = std::upper_bound(out.drift.begin(), out.drift.end(), t,
                                     [](double v, const std::pair<double, double>& p) { return v < p.first; });
    const auto lo = hi - 1;
    const double span = hi->first - lo->first;
    return span > 0.0 ? lo->second + (hi->second - lo->second) * (t - lo->first) / span : hi->second;
  };

  // 2. Corrected, sorted, monotonic.
  std::vector<CalibrationPoint> pts;
  for (const CalibrationPoint& p : in.points) {
    if (!std::isfinite(p.volts) || !std::isfinite(p.hz) || p.hz <= 0.0 || !std::isfinite(p.seconds)) continue;
    // To the pitch at the last reference: playback hears the oscillator where the run left it, not where it began.
    CalibrationPoint c = p;
    c.hz = p.hz * std::exp2((out.driftCents - driftAt(p.seconds)) / 1200.0);
    pts.push_back(c);
  }
  // By volts; points at the same volts by falling frequency, so a strictly increasing run holds at most one of them.
  std::stable_sort(pts.begin(), pts.end(), [](const CalibrationPoint& a, const CalibrationPoint& b) {
    return a.volts < b.volts || (a.volts == b.volts && a.hz > b.hz);
  });
  std::vector<FailedStep> failed = in.failed;
  std::vector<double> xs, vs;
  {
    // The longest strictly increasing run of log2 f in volts order (patience sorting, O(n log n)); every other point
    // is NonMonotonic. A point measured too high is dropped on its own, never the good points after it.
    const size_t np = pts.size();
    std::vector<double> lx(np);
    for (size_t i = 0; i < np; ++i) lx[i] = std::log2(pts[i].hz);
    constexpr size_t kNone = size_t(-1);
    std::vector<size_t> tails, prev(np, kNone);   // tails[k]: the run of length k + 1 with the lowest last value
    for (size_t i = 0; i < np; ++i) {
      const auto it = std::lower_bound(tails.begin(), tails.end(), lx[i], [&](size_t j, double v) { return lx[j] < v; });
      if (it != tails.begin()) prev[i] = *(it - 1);
      if (it == tails.end()) tails.push_back(i);
      else *it = i;
    }
    std::vector<bool> keep(np, false);
    for (size_t i = tails.empty() ? kNone : tails.back(); i != kNone; i = prev[i]) keep[i] = true;
    for (size_t i = 0; i < np; ++i) {
      if (!keep[i]) {
        failed.push_back(FailedStep{pts[i].volts, AbsentReason::NonMonotonic});
        continue;
      }
      xs.push_back(lx[i]);
      vs.push_back(pts[i].volts);
      out.accepted.push_back(pts[i]);
    }
  }
  if (xs.size() < 2) {
    out.error = "fewer than two measured points";
    return out;
  }
  std::stable_sort(failed.begin(), failed.end(), [](const FailedStep& a, const FailedStep& b) { return a.volts < b.volts; });
  out.trackedLo = vs.front();
  out.trackedHi = vs.back();
  const std::vector<double> m = pchipSlopes(xs, vs);

  // 4 (first, the per-note residual reads them). Leave-one-out residuals, in cents of pitch at that point.
  const size_t n = xs.size();
  out.residuals.assign(n, 0.0);
  if (n >= 3) {
    for (size_t i = 0; i < n; ++i) {
      std::vector<double> x2, v2;
      for (size_t j = 0; j < n; ++j)
        if (j != i) { x2.push_back(xs[j]); v2.push_back(vs[j]); }
      const std::vector<double> m2 = pchipSlopes(x2, v2);
      const double predicted = pchipAt(x2, v2, m2, xs[i]);
      // An end slope the shape-preserving formula clamped to 0 (an end point far off): the end interval's secant.
      const size_t e = i == 0 ? 0 : (i + 1 == n ? n - 2 : i);
      const double slope = m[i] > 0.0 ? m[i] : (vs[e + 1] - vs[e]) / (xs[e + 1] - xs[e]);
      out.residuals[i] = slope > 0.0 ? 1200.0 * (vs[i] - predicted) / slope : 0.0;
      out.worstResidualCents = std::max(out.worstResidualCents, std::fabs(out.residuals[i]));
    }
  }

  // 3. The notes.
  const double gap = 1.5 * in.gridVolts;
  for (int note = 0; note < kTableNotes; ++note) {
    const double x = std::log2(noteHz(note, in.a4));
    if (x < xs.front() || x > xs.back()) continue;
    size_t k = size_t(std::upper_bound(xs.begin(), xs.end(), x) - xs.begin());
    k = k == 0 ? 0 : std::min(k - 1, n - 2);
    if (x > xs[k] && x < xs[k + 1] && vs[k + 1] - vs[k] > gap) {
      AbsentNote a{note, AbsentReason::Unstable, 0.5 * (vs[k] + vs[k + 1])};
      for (const FailedStep& f : failed)
        if (f.volts > vs[k] && f.volts < vs[k + 1]) { a.reason = f.reason; a.volts = f.volts; break; }
      out.absent.push_back(a);
      continue;
    }
    const double volts = pchipAt(xs, vs, m, x);
    out.table.cv[size_t(note)] = float(volts * kFsPerVolt);
    out.table.present[size_t(note)] = true;
    const size_t nearest = (k + 1 < n && std::fabs(xs[k + 1] - x) < std::fabs(x - xs[k])) ? k + 1 : k;
    out.residualCents[size_t(note)] = float(out.residuals[nearest]);
    if (out.firstNote < 0) out.firstNote = note;
    out.lastNote = note;
  }
  out.ok = true;
  return out;
}

}  // namespace rackbridge
