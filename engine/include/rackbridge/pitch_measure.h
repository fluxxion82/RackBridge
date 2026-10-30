#pragma once
// The pitch detector of the calibrator (design §3.1): one window of input samples in, its frequency out.
// Thread: the calibrator's worker only. It allocates its scratch once, in the constructor (sized for 1 s at
// 96 kHz), and measure() does not allocate after that; it is still never called on an io or render thread, so
// pitch_measure.cpp is NOT in the -Werror=function-effects list and carries no RB_NONBLOCKING.
//
// Capture rates: 44.1 to 96 kHz (kMinRate..kMaxRate; the ES-8's ADAT return works at 44.1/48 kHz only, USB up to
// 96 kHz). Every window length, gate and scratch buffer is in seconds and sized for 1 s at 96 kHz; any other rate is
// refused (UnsupportedRate), never measured with truncated windows.
//
// DC removal is a stream, not a window (DcBlocker): the 5 Hz one-pole high-pass runs over every sample in arrival
// order, its state kept across the windows of a run, so no window starts on a filter transient (one restarted per
// window costs up to ~5 cents at 8 Hz, depending on the phase the window starts at). A stream's first scored window
// follows at least kPreRollSeconds of filtered samples.
//
// measure(), per window of DcBlocker output:
//  1. Rate outside 44.1..96 kHz -> UnsupportedRate. Under 100 ms -> TooShort. At most 1 s is analysed (the first
//     samples); the caller sizes windows with windowFor().
//  2. The window's mean is subtracted (what the high-pass left of a slow drift). rms is of that signal; peak is the
//     caller's: the raw window's max |sample| (DcBlocker::process returns it).
//  3. Gates: a NaN or infinite sample in the window -> Unsteady (rms 0). rms under -50 dBFS -> Silent. peak over
//     -0.5 dBFS sets clipped (still measured). The ceiling, kMaxHzFraction = 0.3 x the rate (13.2 kHz at 44.1 kHz),
//     is on the fundamental, judged over the whole window: under 10 % of the window's energy below the ceiling (a
//     63-tap low-pass with its half-power point there) -> Unsteady, since a fundamental under it would put energy
//     there; harmonics above it do not count (a 9.8 kHz 10 % pulse at 44.1 kHz is measured). A high-band dip under
//     1 / 0.3 samples (step 4) -> Unsteady unless over half the energy is below the ceiling, when it is a band-limited
//     edge's ripple (an 8 Hz saw's edge inside the 10.7 ms integration window) and the band is searched again from
//     1 / 0.3 samples. A period found under 1 / 0.3 samples by any band -> Unsteady. Under ~3.3 samples a period the
//     integer-lag autocorrelation is biased and the fine stage would climb onto aliased maxima (or a longer lag the
//     tone nearly repeats at): a confident wrong pitch, never reported.
//  4. Coarse period, YIN (cumulative mean normalised difference d'), first dip under 0.15, in three bands:
//     lags 1..128 samples on a 2x upsampled copy (half-sample lags, so a 4 kHz pulse still dips), lags up to 1024
//     at the full rate, longer lags (to 1/8 Hz, or half the window) on a 4x decimated copy refined at the full
//     rate around the decimated dip. No dip under 0.15 in any band: the deepest one. clarity = 1 - d' at the dip's
//     interpolated vertex; under 0.8 -> Unsteady. expectedHz > 0 ends the search at 2.5 of its periods.
//  5. Fine period (finePeriod): normalised autocorrelation at lag K * T, K growing by 4 from 1 to the largest whole
//     count that fits in half the window. Each stage climbs from its predicted lag to an interior maximum (never
//     further than 2 % of the lag, the agreement limit, from the prediction) and needs a downward curvature there;
//     the peak is located by parabolic interpolation; f = K * rate / lag. A stage that does not converge, and coarse
//     and fine estimates more than 2 % apart, are Unsteady.
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace rackbridge {

enum class PitchFailure : uint8_t { None = 0, Silent, Unsteady, TooShort, UnsupportedRate };
const char* pitchFailureName(PitchFailure f);   // "", "silent", "unsteady", "tooShort", "unsupportedRate"

struct PitchResult {
  PitchFailure failure{PitchFailure::None};
  double hz{0};          // when ok()
  double clarity{0};     // 1 - d'(T0) in [0, 1]; 0 when Silent, TooShort or UnsupportedRate
  double rms{0};         // after DC removal, fraction of full scale
  double peak{0};        // max |sample| of the raw window, fraction of full scale (the caller's rawPeak)
  bool clipped{false};   // peak over -0.5 dBFS
  bool ok() const { return failure == PitchFailure::None; }
};

// The DC removal of design §3.1, 1.: a one-pole high-pass at 5 Hz over a stream of samples in arrival order. Its
// state persists across calls, so consecutive windows of a stream see no start transient. The stream starts at the
// first sample after reset() (taken as the filter's history, so an offset makes no step); the first window scored
// must follow at least kPreRollSeconds of filtered samples (filtered() counts them). A NaN or infinite input sample
// is replaced by the previous one (0 at the stream's start) and counted (nonFinite()); it is not in the peak.
class DcBlocker {
public:
  static constexpr double kHighPassHz = 5.0;
  static constexpr double kPreRollSeconds = 0.1;
  void reset(double rate);
  // Filters n samples into out (out may be in) and returns the raw max |in| (the clipping gate's peak).
  float process(const float* in, float* out, size_t n);
  double rate() const { return rate_; }
  uint64_t filtered() const { return count_; }   // samples since reset()
  uint64_t nonFinite() const { return nonFinite_; }   // NaN or infinite samples since reset(), each taken as the previous one
  size_t preRollSamples() const;                 // kPreRollSeconds at this rate

private:
  double a_{0.0}, rate_{0.0};
  double prevX_{0.0}, prevY_{0.0};
  uint64_t count_{0};
  uint64_t nonFinite_{0};
};

class PitchMeasure {
public:
  static constexpr double kMinRate = 44100.0, kMaxRate = 96000.0;   // the capture-rate contract
  static constexpr double kMinHz = 8.0;              // the longest period searched is 1 / 8 Hz
  static constexpr double kMinWindowSeconds = 0.1, kMaxWindowSeconds = 1.0;
  static constexpr int kMinPeriods = 8;              // a window holds at least 8 periods (windowFor)
  static constexpr size_t kMaxSamples = 96000;       // 1 s at kMaxRate: the scratch size
  static constexpr double kSilentDb = -50.0, kClipDb = -0.5;
  static constexpr double kYinThreshold = 0.15, kMinClarity = 0.8, kMaxDisagreement = 0.02;
  static constexpr double kMaxHzFraction = 0.3;      // the ceiling: no tone above 0.3 x the rate is measured

  static bool supportsRate(double rate) { return rate >= kMinRate && rate <= kMaxRate; }

  PitchMeasure();
  // y: a window of DcBlocker output; rawPeak: the raw window's max |sample| (DcBlocker::process's return).
  PitchResult measure(const float* y, size_t n, double rate, double rawPeak, double expectedHz = 0.0);
  // The window to take for a tone near hz: max(8 periods, 100 ms), at most 1 s, in samples. hz <= 0 (unknown): 1 s.
  static size_t windowFor(double hz, double rate);
  // Step 5 on its own: the period (in samples, fractional) of the window y near coarsePeriod, or nullopt when a stage
  // does not converge to an interior maximum with a downward curvature within 2 % of its predicted lag. measure()
  // runs it after the coarse search; public so its convergence rule is tested directly.
  std::optional<double> finePeriod(const float* y, size_t n, double coarsePeriod);

private:
  struct Dip { bool found{false}; double tau{0}; double dprime{1}; };
  Dip yinBand(const float* s, int window, int lagLo, int lagHi);
  void load(const float* y, size_t n);                    // y_ (mean removed) and energy_
  std::optional<double> fine(size_t n, double coarsePeriod) const;   // over y_ and energy_
  double normalisedAc(size_t n, int lag) const;

  std::vector<float> y_;          // the window, mean removed
  std::vector<float> up_;         // 2x upsampled head of y_
  std::vector<float> dec_;        // 4x decimated y_
  std::vector<double> dp_;        // d'(tau) of the band being searched
  std::vector<double> energy_;    // prefix sums of y_^2
};

}  // namespace rackbridge
