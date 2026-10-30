#include "rackbridge/pitch_measure.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace rackbridge {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kHighBandLags = 128;     // full-rate lags searched on the 2x upsampled copy
constexpr int kMidBandLags = 1024;     // full-rate lags searched directly; longer ones on the 4x decimated copy
constexpr double kWindowRate = 48000.0;   // the YIN integration windows, in full-rate samples at this rate:
constexpr int kHighWindow = 512;          // 10.7 ms (1024 upsampled samples)
constexpr int kMidWindow = 2048;          // 42.7 ms
constexpr int kLowWindow = 8192;          // 171 ms (2048 decimated samples)
constexpr int kDecimation = 4;
constexpr int kHalfTaps = 24;          // the half-sample interpolator has 2 * kHalfTaps taps
constexpr double kLagMargin = 1.05;    // search 5 % past 1 / kMinHz so an 8 Hz dip is not on the edge
constexpr int kCeilingHalfTaps = 31;   // the ceiling's low-pass has 63 taps
constexpr double kMinBelowCeiling = 0.1;   // under this fraction of the energy below the ceiling: no fundamental there
constexpr double kShortDipBelowCeiling = 0.5;   // a dip under 1 / 0.3 samples is ripple only over this fraction

// The half-sample interpolator: a Blackman-windowed sinc, y(i + 0.5) = sum_k h[k] (y[i - k] + y[i + 1 + k]).
std::array<float, kHalfTaps> halfSampleTaps() {
  std::array<double, kHalfTaps> h{};
  double sum = 0;
  for (int k = 0; k < kHalfTaps; ++k) {
    const double x = k + 0.5;
    const double sinc = std::sin(kPi * x) / (kPi * x);
    const double w = 0.42 + 0.5 * std::cos(kPi * x / kHalfTaps) + 0.08 * std::cos(2.0 * kPi * x / kHalfTaps);
    h[size_t(k)] = sinc * w;
    sum += 2.0 * h[size_t(k)];
  }
  std::array<float, kHalfTaps> out{};
  for (int k = 0; k < kHalfTaps; ++k) out[size_t(k)] = float(h[size_t(k)] / sum);
  return out;
}

// The ceiling's low-pass: a Blackman-windowed sinc with its half-power point at kMaxHzFraction x the rate (2 *
// kCeilingHalfTaps + 1 taps, unit gain at DC). Power gain 0.25 at 0.3 x the rate, under 0.07 from 0.31, under 0.001
// from 0.33; over 0.96 up to 0.27 (12 kHz at 44.1 kHz).
std::array<float, 2 * kCeilingHalfTaps + 1> ceilingTaps() {
  constexpr int n = 2 * kCeilingHalfTaps + 1;
  std::array<double, n> h{};
  double sum = 0;
  for (int k = 0; k < n; ++k) {
    const double x = k - kCeilingHalfTaps;
    const double fc = PitchMeasure::kMaxHzFraction;
    const double sinc = x == 0.0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * x) / (kPi * x);
    const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * k / (n - 1)) + 0.08 * std::cos(4.0 * kPi * k / (n - 1));
    h[size_t(k)] = sinc * w;
    sum += h[size_t(k)];
  }
  std::array<float, n> out{};
  for (int k = 0; k < n; ++k) out[size_t(k)] = float(h[size_t(k)] / sum);
  return out;
}

// Sum of squared differences with eight independent accumulators: the loop pipelines (and vectorises) without
// -ffast-math, which the YIN bands need to stay inside the 10 ms budget.
float sumSqDiff(const float* a, const float* b, int n) {
  float s[8] = {};
  int j = 0;
  for (; j + 8 <= n; j += 8)
    for (int k = 0; k < 8; ++k) {
      const float t = a[j + k] - b[j + k];
      s[k] += t * t;
    }
  float r = ((s[0] + s[1]) + (s[2] + s[3])) + ((s[4] + s[5]) + (s[6] + s[7]));
  for (; j < n; ++j) {
    const float t = a[j] - b[j];
    r += t * t;
  }
  return r;
}

// The fraction of the window's energy below the ceiling (the ceiling's low-pass over the whole window, against the
// same samples unfiltered). y: n samples, mean removed; energy: their prefix sums of squares. A periodic tone has
// its fundamental below the ceiling only if some of its energy is there.
double belowCeilingFraction(const float* y, const double* energy, size_t n) {
  static const std::array<float, 2 * kCeilingHalfTaps + 1> h = ceilingTaps();
  constexpr size_t taps = 2 * kCeilingHalfTaps + 1;
  if (n <= taps) return 1.0;
  const size_t outputs = n - taps + 1;   // output i is centred on y[i + kCeilingHalfTaps]
  constexpr size_t kBlock = 256;
  float out[kBlock];
  double low = 0.0;
  for (size_t i0 = 0; i0 < outputs; i0 += kBlock) {
    const size_t m = std::min(kBlock, outputs - i0);
    std::fill(out, out + m, 0.f);
    for (size_t k = 0; k < taps; ++k) {   // tap-major: the inner loop vectorises without a reduction
      const float hk = h[k];
      const float* src = y + i0 + k;
      for (size_t j = 0; j < m; ++j) out[j] += hk * src[j];
    }
    static const float zeros[kBlock] = {};
    low += double(sumSqDiff(out, zeros, int(m)));
  }
  const double all = energy[outputs + kCeilingHalfTaps] - energy[kCeilingHalfTaps];
  return all > 0.0 ? low / all : 1.0;
}

// Dot product in double (float products are exact in double): the fine stage compares autocorrelation values
// that differ by 1e-7 at an 8 Hz peak.
double dot(const float* a, const float* b, size_t n) {
  double s[4] = {};
  size_t j = 0;
  for (; j + 4 <= n; j += 4)
    for (size_t k = 0; k < 4; ++k) s[k] += double(a[j + k]) * double(b[j + k]);
  double r = (s[0] + s[1]) + (s[2] + s[3]);
  for (; j < n; ++j) r += double(a[j]) * double(b[j]);
  return r;
}

// Vertex of the parabola through (-1, a), (0, b), (1, c): its offset in [-1, 1] and its value.
void parabola(double a, double b, double c, double& offset, double& value) {
  const double denom = a - 2.0 * b + c;
  offset = denom != 0.0 ? std::clamp(0.5 * (a - c) / denom, -1.0, 1.0) : 0.0;
  value = b - 0.25 * (a - c) * offset;
}

}  // namespace

const char* pitchFailureName(PitchFailure f) {
  switch (f) {
    case PitchFailure::None: return "";
    case PitchFailure::Silent: return "silent";
    case PitchFailure::Unsteady: return "unsteady";
    case PitchFailure::TooShort: return "tooShort";
    case PitchFailure::UnsupportedRate: return "unsupportedRate";
  }
  return "";
}

void DcBlocker::reset(double rate) {
  rate_ = rate;
  a_ = rate > 0.0 ? 1.0 / (1.0 + 2.0 * kPi * kHighPassHz / rate) : 0.0;
  prevX_ = prevY_ = 0.0;
  count_ = 0;
  nonFinite_ = 0;
}

float DcBlocker::process(const float* in, float* out, size_t n) {
  float peak = 0.f;
  for (size_t i = 0; i < n; ++i) {
    double x = in[i];
    if (!std::isfinite(x)) {   // one bad sample must not leave the filter's state NaN for the rest of the stream
      x = count_ == 0 ? 0.0 : prevX_;
      ++nonFinite_;
    } else {
      peak = std::max(peak, std::fabs(in[i]));
    }
    if (count_ == 0) prevX_ = x;   // the stream's first sample is its history: an offset makes no step
    const double y = a_ * (prevY_ + x - prevX_);
    prevX_ = x;
    prevY_ = y;
    out[i] = float(y);
    ++count_;
  }
  return peak;
}

size_t DcBlocker::preRollSamples() const { return size_t(std::ceil(kPreRollSeconds * rate_)); }

PitchMeasure::PitchMeasure()
    : y_(kMaxSamples), up_(size_t(2 * (2 * kHighWindow + 2 * kHighBandLags + 4))), dec_(kMaxSamples / kDecimation + 1),
      dp_(size_t(kMaxSamples / 2 + 4)), energy_(kMaxSamples + 1) {}

size_t PitchMeasure::windowFor(double hz, double rate) {
  const double seconds = hz > 0.0 ? std::clamp(kMinPeriods / hz, kMinWindowSeconds, kMaxWindowSeconds) : kMaxWindowSeconds;
  return size_t(std::ceil(seconds * rate));
}

// YIN over one band: d'(tau) for tau in 1..lagHi + 1 (the extra lag for the vertex), integration window `window`;
// s must hold window + lagHi + 2 samples. found: the first lag in [lagLo, lagHi] under the threshold, walked down
// to its local minimum; otherwise the band's deepest lag. tau is the interpolated vertex, dprime its value.
PitchMeasure::Dip PitchMeasure::yinBand(const float* s, int window, int lagLo, int lagHi) {
  Dip dip;
  lagLo = std::max(lagLo, 2);
  if (lagHi < lagLo || window < 16) return dip;
  double running = 0.0;
  dp_[0] = 1.0;
  for (int tau = 1; tau <= lagHi + 1; ++tau) {
    const double d = sumSqDiff(s, s + tau, window);
    running += d;
    dp_[size_t(tau)] = running > 0.0 ? d * tau / running : 1.0;
  }
  int at = -1;
  for (int tau = lagLo; tau <= lagHi; ++tau)
    if (dp_[size_t(tau)] < kYinThreshold) {
      while (tau + 1 <= lagHi && dp_[size_t(tau + 1)] < dp_[size_t(tau)]) ++tau;
      at = tau;
      dip.found = true;
      break;
    }
  if (at < 0) {
    at = lagLo;
    for (int tau = lagLo + 1; tau <= lagHi; ++tau)
      if (dp_[size_t(tau)] < dp_[size_t(at)]) at = tau;
  }
  double offset = 0.0, value = 0.0;
  parabola(dp_[size_t(at - 1)], dp_[size_t(at)], dp_[size_t(at + 1)], offset, value);
  dip.tau = at + offset;
  dip.dprime = std::max(0.0, value);
  return dip;
}

double PitchMeasure::normalisedAc(size_t n, int lag) const {
  if (lag <= 0 || size_t(lag) >= n) return -1.0;
  const size_t m = n - size_t(lag);
  const double e1 = energy_[m];
  const double e2 = energy_[n] - energy_[size_t(lag)];
  if (e1 <= 0.0 || e2 <= 0.0) return 0.0;
  return dot(y_.data(), y_.data() + lag, m) / std::sqrt(e1 * e2);
}

// Fine period: the autocorrelation peak at K periods, K = 1, 4, 16, ... up to the largest count that fits in half
// the window; each stage starts from the previous stage's period, so its predicted lag is off by well under half a
// period. A stage climbs (5 lags, re-centred while the best one is on an edge) to an interior maximum, never further
// than the agreement limit (2 % of the lag, plus 2) from its prediction: a peak beyond it could not pass measure()'s
// agreement check, and an edge is never taken for a peak. The vertex needs a downward curvature.
std::optional<double> PitchMeasure::fine(size_t n, double period) const {
  const int kMax = int(std::floor(double(n) / 2.0 / period));
  if (kMax < 1) return std::nullopt;
  int k = 1;
  for (;;) {
    const int predicted = int(std::lround(k * period));
    const int reach = int(std::ceil(kMaxDisagreement * k * period)) + 2;
    int centre = predicted;
    int best = centre;
    double rBest = -2.0;
    for (;;) {
      rBest = -2.0;
      for (int lag = centre - 2; lag <= centre + 2; ++lag) {
        const double r = normalisedAc(n, lag);
        if (r > rBest) { rBest = r; best = lag; }
      }
      if (best != centre - 2 && best != centre + 2) break;   // an interior maximum
      if (std::abs(best - predicted) > reach) return std::nullopt;
      centre = best;
    }
    const double a = normalisedAc(n, best - 1), c = normalisedAc(n, best + 1);
    if (!(a - 2.0 * rBest + c < 0.0)) return std::nullopt;   // flat or a minimum: no peak to locate
    double offset = 0.0, value = 0.0;
    parabola(a, rBest, c, offset, value);
    period = (best + std::clamp(offset, -0.5, 0.5)) / k;
    if (k >= kMax) break;
    k = std::min(kMax, k * 4);
  }
  if (!(period > 0.0)) return std::nullopt;
  return period;
}

void PitchMeasure::load(const float* y, size_t n) {
  double mean = 0.0;
  for (size_t i = 0; i < n; ++i) mean += y[i];
  mean /= double(n);
  energy_[0] = 0.0;
  for (size_t i = 0; i < n; ++i) {
    y_[i] = float(double(y[i]) - mean);
    energy_[i + 1] = energy_[i] + double(y_[i]) * double(y_[i]);
  }
}

std::optional<double> PitchMeasure::finePeriod(const float* y, size_t n, double coarsePeriod) {
  if (y == nullptr || n < 4 || !(coarsePeriod >= 1.0)) return std::nullopt;
  n = std::min(n, kMaxSamples);
  load(y, n);
  return fine(n, coarsePeriod);
}

PitchResult PitchMeasure::measure(const float* y, size_t n, double rate, double rawPeak, double expectedHz) {
  PitchResult r;
  if (!supportsRate(rate)) {
    r.failure = PitchFailure::UnsupportedRate;
    return r;
  }
  if (y == nullptr || double(n) + 0.5 < kMinWindowSeconds * rate) {
    r.failure = PitchFailure::TooShort;
    return r;
  }
  const size_t N = std::min({n, size_t(std::lround(kMaxWindowSeconds * rate)), kMaxSamples});

  // 1. What the stream's high-pass (DcBlocker) left of a slow drift: the window's mean.
  load(y, N);

  // 2. Gates.
  r.peak = rawPeak;
  r.clipped = rawPeak > std::pow(10.0, kClipDb / 20.0);
  if (!std::isfinite(energy_[N])) {   // a NaN or infinite sample in the window: no level, no pitch
    r.failure = PitchFailure::Unsteady;
    return r;
  }
  r.rms = std::sqrt(energy_[N] / double(N));
  if (r.rms < std::pow(10.0, kSilentDb / 20.0)) {
    r.failure = PitchFailure::Silent;
    return r;
  }
  // The ceiling (kMaxHzFraction), on the evidence of the whole window: a tone whose fundamental is under 0.3 x the
  // rate has energy there. Under 10 % of the energy below the ceiling, the fundamental is above it, where the fine
  // stage cannot follow (it climbs onto aliased maxima of the integer-lag autocorrelation, or a longer lag the tone
  // nearly repeats at): refused, never measured. A harmonic above the ceiling does not count against a fundamental
  // under it (a 9.8 kHz 10 % pulse at 44.1 kHz has its stronger second harmonic at 0.44 x the rate).
  const double below = belowCeilingFraction(y_.data(), energy_.data(), N);
  if (below < kMinBelowCeiling) {
    r.failure = PitchFailure::Unsteady;
    return r;
  }

  // 3 and 4. Coarse period (YIN) in three bands, from the shortest lags up; a band's first dip under the threshold is
  // taken only once the fine stage confirms it (an interior autocorrelation peak within 2 % of it): a dip the whole
  // window does not repeat at (a band-limited saw's ripple next to its edge, at a fraction of an 8 Hz period) is
  // passed over and the longer lags are searched. The YIN integration windows are durations (512, 2048 and 8192
  // full-rate samples at 48 kHz), so every rate integrates over the same span of the tone.
  int maxLag = int(std::floor(std::min(kLagMargin * rate / kMinHz, double(N) / 2.0 - 2.0)));
  if (expectedHz > 0.0) maxLag = std::min(maxLag, int(std::ceil(2.5 * rate / expectedHz)));
  if (maxLag < 2) {
    r.failure = PitchFailure::TooShort;
    return r;
  }
  const double scale = rate / kWindowRate;
  const int highWindow = int(std::lround(kHighWindow * scale));
  const int midWindow = int(std::lround(kMidWindow * scale));
  const int lowWindow = int(std::lround(kLowWindow * scale));
  Dip deepest;                     // the deepest dip of the bands searched, with its period in full-rate samples
  double deepestPeriod = 0.0;
  bool anyFound = false;
  std::optional<double> fineP;     // the confirmed period
  Dip confirmed;
  const auto consider = [&](const Dip& d, double p) {
    if (d.dprime < deepest.dprime) { deepest = d; deepestPeriod = p; }
    if (!d.found || !(p >= 1.0)) return false;
    anyFound = true;
    const std::optional<double> f = fine(N, p);
    if (!f || std::fabs(p / *f - 1.0) > kMaxDisagreement) return false;
    fineP = f;
    confirmed = d;
    return true;
  };
  bool done = false;
  {
    // High band: lags 1..128 at half-sample resolution. up_[2m] = y[i0 + m], up_[2m + 1] = y at i0 + m + 0.5.
    static const std::array<float, kHalfTaps> h = halfSampleTaps();
    const int lagHi = std::min(2 * kHighBandLags, 2 * maxLag);
    const int needU = 2 * highWindow + lagHi + 2;
    const int i0 = kHalfTaps - 1;
    for (int m = 0; 2 * m < needU; ++m) {
      const int i = i0 + m;
      up_[size_t(2 * m)] = y_[size_t(i)];
      float v = 0.f;
      for (int k = 0; k < kHalfTaps; ++k) v += h[size_t(k)] * (y_[size_t(i - k)] + y_[size_t(i + 1 + k)]);
      up_[size_t(2 * m + 1)] = v;
    }
    Dip high = yinBand(up_.data(), 2 * highWindow, 2, lagHi);
    if (high.found && high.tau / 2.0 < 1.0 / kMaxHzFraction) {
      if (below < kShortDipBelowCeiling) {
        // A dip under 1 / 0.3 samples and most of the energy near or above the ceiling: a tone above it. Never fall
        // through to a longer lag the tone merely nearly repeats at (0.31 x the rate repeats exactly after 100
        // samples, 31 periods).
        r.failure = PitchFailure::Unsteady;
        r.clarity = std::clamp(1.0 - high.dprime, 0.0, 1.0);
        return r;
      }
      // Most of the energy is well below the ceiling, so the short dip is not the window's period: the ripple next to
      // a band-limited edge inside the 10.7 ms integration window (an 8.75 Hz saw starting on its edge). The band is
      // searched again from 1 / 0.3 samples up.
      high = yinBand(up_.data(), 2 * highWindow, int(std::ceil(2.0 / kMaxHzFraction)), lagHi);
    }
    done = consider(high, high.tau / 2.0);
  }
  if (!done && maxLag > kHighBandLags) {
    // Mid band: full-rate lags up to 1024.
    const int lagHi = std::min(kMidBandLags, maxLag);
    const int window = std::min(midWindow, int(N) - lagHi - 2);
    const Dip mid = yinBand(y_.data(), window, kHighBandLags + 1, lagHi);
    done = consider(mid, mid.tau);
  }
  if (!done && maxLag > kMidBandLags) {
    // Low band: the 4x decimated copy (a 7-tap triangle as the anti-alias filter), then the full-rate minimum of
    // the difference function around four times the decimated dip.
    const int nd = int(N) / kDecimation - 1;
    for (int i = 0; i < nd; ++i) {
      const size_t c = size_t(kDecimation * (i + 1));
      dec_[size_t(i)] = (y_[c - 3] + 2.f * y_[c - 2] + 3.f * y_[c - 1] + 4.f * y_[c] + 3.f * y_[c + 1] + 2.f * y_[c + 2] + y_[c + 3]) / 16.f;
    }
    const int lagHi = maxLag / kDecimation;
    const int window = std::min(lowWindow / kDecimation, nd - lagHi - 2);
    Dip low = yinBand(dec_.data(), window, kMidBandLags / kDecimation, lagHi);
    if (low.found || low.dprime < deepest.dprime) {
      const int centre = int(std::lround(low.tau * kDecimation));
      const int fullWindow = std::min(lowWindow, int(N) - centre - 8);
      int best = centre;
      double dBest = 0.0;
      double d[13];
      for (int j = 0; j < 13; ++j) {
        d[j] = sumSqDiff(y_.data(), y_.data() + centre - 6 + j, fullWindow);
        if (j == 0 || d[j] < dBest) { dBest = d[j]; best = j; }
      }
      double offset = 0.0, value = 0.0;
      if (best > 0 && best < 12) parabola(d[best - 1], d[best], d[best + 1], offset, value);
      low.tau = centre - 6 + best + offset;
      done = consider(low, low.tau);
    }
  }
  // A fundamental reported above the ceiling is refused too, whichever band found it.
  const auto ceiling = [&](double period) { return rate / period <= kMaxHzFraction * rate; };
  if (fineP) {
    r.clarity = std::clamp(1.0 - confirmed.dprime, 0.0, 1.0);
    if (ceiling(*fineP)) {
      r.hz = rate / *fineP;
      return r;
    }
    r.failure = PitchFailure::Unsteady;
    return r;
  }
  r.clarity = std::clamp(1.0 - deepest.dprime, 0.0, 1.0);
  // No band's dip was confirmed. Without any dip under the threshold the deepest one is judged by its clarity and
  // the fine stage; a dip under the threshold that the fine stage refused is Unsteady.
  if (!anyFound && r.clarity >= kMinClarity && deepestPeriod >= 1.0) {
    const std::optional<double> f = fine(N, deepestPeriod);
    if (f && std::fabs(deepestPeriod / *f - 1.0) <= kMaxDisagreement && ceiling(*f)) {
      r.hz = rate / *f;
      return r;
    }
  }
  r.failure = PitchFailure::Unsteady;
  return r;
}

}  // namespace rackbridge
