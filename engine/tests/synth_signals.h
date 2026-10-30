#pragma once
// Synthetic test signals for PitchMeasure and the calibrator's fake source (header-only, tests only).
// Every tone is band-limited the way a converter delivers it: additive harmonics below 0.4 x the sample rate,
// at most kMaxHarmonics of them (a naive saw aliases, and no ADC produces one). Amplitudes are fractions of full
// scale (1.0 = 10 V on an ES-8 input).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace synth {

constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxHarmonics = 48;

enum class Shape { Sine, Saw, Square, Pulse10, SawSub };
inline const char* shapeName(Shape s) {
  switch (s) {
    case Shape::Sine: return "sine";
    case Shape::Saw: return "saw";
    case Shape::Square: return "square";
    case Shape::Pulse10: return "pulse 10%";
    case Shape::SawSub: return "saw + sub-octave square";
  }
  return "?";
}

inline int harmonicsFor(double hz, double rate, int cap = kMaxHarmonics) {
  const int n = int(std::floor(0.4 * rate / hz));
  return n < 1 ? 1 : (n > cap ? cap : n);
}

// Band-limited saw / square / 10 % pulse at `phase` (radians), peak about 1, by the Chebyshev recurrences
// sin(k x) = 2 cos x sin((k-1) x) - sin((k-2) x) (and the same for cos): two trig calls per sample.
inline double sawAt(double phase, int harmonics) {
  const double c2 = 2.0 * std::cos(phase);
  double s1 = std::sin(phase), s0 = 0.0, sum = 0.0;
  for (int k = 1; k <= harmonics; ++k) {
    sum += ((k & 1) ? 1.0 : -1.0) * s1 / k;
    const double next = c2 * s1 - s0;
    s0 = s1;
    s1 = next;
  }
  return sum * 2.0 / kPi;
}
inline double squareAt(double phase, int harmonics) {
  const double c2 = 2.0 * std::cos(phase);
  double s1 = std::sin(phase), s0 = 0.0, sum = 0.0;
  for (int k = 1; k <= harmonics; ++k) {
    if (k & 1) sum += s1 / k;
    const double next = c2 * s1 - s0;
    s0 = s1;
    s1 = next;
  }
  return sum * 4.0 / kPi;
}
// A 10 % pulse without its DC term: sum 2 sin(pi k d) / (pi k) cos(k (x - pi d)), scaled to a peak near 1.
inline double pulse10At(double phase, int harmonics) {
  const double d = 0.1;
  const double x = phase - kPi * d;
  const double c2 = 2.0 * std::cos(x);
  double c1 = std::cos(x), c0 = 1.0, sum = 0.0;
  for (int k = 1; k <= harmonics; ++k) {
    sum += 2.0 * std::sin(kPi * k * d) / (kPi * k) * c1;
    const double next = c2 * c1 - c0;
    c0 = c1;
    c1 = next;
  }
  return sum / (1.0 - d);
}

// One sample of `shape` at `cycles` (periods of the main tone since the start; SawSub needs two periods to repeat).
inline double waveAt(Shape shape, double cycles, double hz, double rate, int cap = kMaxHarmonics) {
  const double phase = 2.0 * kPi * (cycles - std::floor(cycles));
  const int h = harmonicsFor(hz, rate, cap);
  switch (shape) {
    case Shape::Sine: return std::sin(phase);
    case Shape::Saw: return sawAt(phase, h);
    case Shape::Square: return squareAt(phase, h);
    case Shape::Pulse10: return pulse10At(phase, h);
    case Shape::SawSub: {
      // The sub-octave square at -20 dB under the saw: the tested limit. At equal level the waveform's true period IS
      // the sub's and any detector reports the sub-octave; nothing in the calibrator catches that (see "Known M3
      // limitations").
      const double sub = cycles / 2.0;
      const double subPhase = 2.0 * kPi * (sub - std::floor(sub));
      return (sawAt(phase, h) + 0.1 * squareAt(subPhase, harmonicsFor(hz / 2.0, rate, cap))) / 1.1;
    }
  }
  return 0.0;
}

// One period of a sine, saw, square or 10 % pulse whose harmonics reach `cutoff` x the rate with no cap on their
// count (a converter passes up to about 0.45 x the rate): tabulated at 4 points per period of the highest harmonic
// and read with linear interpolation, so a low saw's thousands of harmonics cost one table, not a sum per sample.
// The interpolation error repeats with the period: it moves the harmonics' levels a little, never the pitch.
class PeriodTable {
public:
  PeriodTable(Shape shape, double hz, double rate, double cutoff) {
    harmonics_ = int(std::floor(cutoff * rate / hz));
    if (harmonics_ < 1) harmonics_ = 1;
    const size_t m = std::max(size_t(1024), size_t(4) * size_t(harmonics_));
    t_.resize(m + 1);
    for (size_t i = 0; i <= m; ++i) {
      const double phase = 2.0 * kPi * double(i % m) / double(m);
      switch (shape) {
        case Shape::Saw: t_[i] = sawAt(phase, harmonics_); break;
        case Shape::Square: t_[i] = squareAt(phase, harmonics_); break;
        case Shape::Pulse10: t_[i] = pulse10At(phase, harmonics_); break;
        default: t_[i] = std::sin(phase); break;
      }
    }
  }
  int harmonics() const { return harmonics_; }
  // n samples at hz (the table's own), peak amplitude amp, starting at startCycles of the period.
  std::vector<float> render(double hz, double rate, size_t n, double amp, double startCycles = 0.0) const {
    std::vector<float> out(n);
    const double m = double(t_.size() - 1);
    for (size_t i = 0; i < n; ++i) {
      const double cycles = startCycles + hz * double(i) / rate;
      const double x = (cycles - std::floor(cycles)) * m;
      const size_t k = std::min(size_t(x), t_.size() - 2);
      const double frac = x - double(k);
      out[i] = float(amp * (t_[k] + frac * (t_[k + 1] - t_[k])));
    }
    return out;
  }

private:
  int harmonics_{1};
  std::vector<double> t_;
};

// A small deterministic generator (xorshift32) for the noise and the jitter.
struct Rng {
  uint32_t s;
  explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
  double uniform() {   // [-1, 1)
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return double(s) / 2147483648.0 - 1.0;
  }
  double gaussian() {  // mean 0, sd 1 (sum of 12 uniforms)
    double sum = 0.0;
    for (int i = 0; i < 12; ++i) sum += uniform();
    return sum / 2.0;
  }
};

struct Impairments {
  double dc{0.0};             // added offset, fraction of full scale (0.2 = 2 V)
  double noiseDb{-400.0};     // white noise RMS relative to the tone's RMS
  double jitter{0.0};         // amplitude jitter: a new gain in [1 - jitter, 1 + jitter] every period
  uint32_t seed{1};
};

// n samples of `shape` at hz, peak amplitude amp, starting at `startCycles` (a fraction of a period: 0.25 = 90 degrees).
inline std::vector<float> tone(Shape shape, double hz, double rate, size_t n, double amp, const Impairments& imp = {},
                               double startCycles = 0.0) {
  std::vector<float> out(n);
  Rng rng(imp.seed);
  const double toneRms = amp * (shape == Shape::Sine ? 0.7071 : 0.6);   // close enough to scale the noise
  const double noiseRms = toneRms * std::pow(10.0, imp.noiseDb / 20.0);
  double gain = 1.0;
  long lastCycle = -1;
  for (size_t i = 0; i < n; ++i) {
    const double cycles = startCycles + hz * double(i) / rate;
    const long whole = long(std::floor(cycles));
    if (imp.jitter > 0.0 && whole != lastCycle) { gain = 1.0 + imp.jitter * rng.uniform(); lastCycle = whole; }
    const double v = amp * gain * waveAt(shape, std::fmod(cycles, 2.0), hz, rate) + imp.dc + noiseRms * rng.gaussian();
    out[i] = float(v);
  }
  return out;
}

inline std::vector<float> noise(double rms, size_t n, uint32_t seed) {
  std::vector<float> out(n);
  Rng rng(seed);
  for (float& v : out) v = float(rms * rng.gaussian());
  return out;
}

inline double cents(double a, double b) { return 1200.0 * std::log2(a / b); }

}  // namespace synth
