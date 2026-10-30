#include "doctest/doctest.h"
#include "rackbridge/pitch_measure.h"
#include "synth_signals.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>
using namespace rackbridge;

namespace {
constexpr double kRate = 48000.0;
const double kRates[] = {44100.0, 48000.0, 96000.0};   // the capture-rate contract: 44.1 to 96 kHz
const double kFrequencies[] = {8.0, 32.7, 261.6, 440.0, 1000.0, 4186.0, 10000.0};
const synth::Shape kShapes[] = {synth::Shape::Sine, synth::Shape::Saw, synth::Shape::Square, synth::Shape::Pulse10,
                                synth::Shape::SawSub};

// The calibrator's path: the stream's high-pass (DcBlocker) runs over a 100 ms pre-roll, then over the window
// windowFor() gives, which is measured. The stream starts at `startCycles` of the tone's period.
PitchResult measureTone(PitchMeasure& pm, synth::Shape shape, double hz, double rate, const synth::Impairments& imp = {},
                        double startCycles = 0.0, double expectedHz = 0.0) {
  DcBlocker dc;
  dc.reset(rate);
  const size_t pre = dc.preRollSamples(), n = PitchMeasure::windowFor(hz, rate);
  std::vector<float> x = synth::tone(shape, hz, rate, pre + n, 0.5, imp, startCycles);
  dc.process(x.data(), x.data(), pre);
  const float peak = dc.process(x.data() + pre, x.data() + pre, n);
  return pm.measure(x.data() + pre, n, rate, peak, expectedHz);
}

// One window on its own: the stream starts with it (no pre-roll).
PitchResult measureWindow(PitchMeasure& pm, std::vector<float> x, double rate) {
  DcBlocker dc;
  dc.reset(rate);
  const float peak = dc.process(x.data(), x.data(), x.size());
  return pm.measure(x.data(), x.size(), rate, peak);
}
}  // namespace

TEST_CASE("pitch measure: the window holds 8 periods and 100 ms, at most 1 s") {
  CHECK(PitchMeasure::windowFor(1000.0, 48000.0) == 4800);      // 100 ms wins
  CHECK(PitchMeasure::windowFor(32.7, 48000.0) == 11744);       // 8 periods: 244.65 ms, rounded up
  CHECK(PitchMeasure::windowFor(8.0, 48000.0) == 48000);        // 8 periods = 1 s
  CHECK(PitchMeasure::windowFor(4.0, 44100.0) == 44100);        // capped at 1 s
  CHECK(PitchMeasure::windowFor(0.0, 44100.0) == 44100);        // unknown: 1 s
  CHECK(PitchMeasure::windowFor(8.0, 96000.0) == PitchMeasure::kMaxSamples);   // the scratch holds 1 s at 96 kHz
  DcBlocker dc;
  dc.reset(96000.0);
  CHECK(dc.preRollSamples() == 9600);
}

TEST_CASE("pitch measure: every waveform from 8 Hz to 10 kHz at 44.1, 48 and 96 kHz, clean, within 0.5 cent and clarity over 0.9") {
  PitchMeasure pm;
  for (const double rate : kRates)
    for (const synth::Shape shape : kShapes)
      for (const double hz : kFrequencies) {
        CAPTURE(rate);
        CAPTURE(synth::shapeName(shape));
        CAPTURE(hz);
        const PitchResult r = measureTone(pm, shape, hz, rate);
        REQUIRE(r.ok());
        CHECK(std::fabs(synth::cents(r.hz, hz)) < 0.5);
        CHECK(r.clarity > 0.9);
        CHECK_FALSE(r.clipped);
      }
}

TEST_CASE("pitch measure: with a ±2 V offset, -40 dB of white noise and 1 % amplitude jitter, still within 0.5 cent at every rate") {
  PitchMeasure pm;
  uint32_t seed = 7;
  for (const double rate : kRates)
    for (const synth::Shape shape : kShapes)
      for (const double hz : kFrequencies) {
        synth::Impairments imp;
        imp.dc = (seed & 1) ? 0.2 : -0.2;   // ±2 V on a ±10 V input
        imp.noiseDb = -40.0;
        imp.jitter = 0.01;
        imp.seed = seed++;
        CAPTURE(rate);
        CAPTURE(synth::shapeName(shape));
        CAPTURE(hz);
        const PitchResult r = measureTone(pm, shape, hz, rate, imp);
        REQUIRE(r.ok());
        CHECK(std::fabs(synth::cents(r.hz, hz)) < 0.5);   // the saw + sub mix (sub at -20 dB) reports the saw
        CHECK(r.clarity > 0.9);
      }
}

TEST_CASE("pitch measure: the low tones do not depend on the phase the stream starts at") {
  // A high-pass restarted on every window rings from the window's first sample: a sine starting at its peak read
  // about 5 cents off at 8 Hz. The stream's filter (DcBlocker) and its 100 ms pre-roll leave no such transient.
  PitchMeasure pm;
  for (const double rate : kRates)
    for (const synth::Shape shape : {synth::Shape::Sine, synth::Shape::Saw})
      for (const double hz : {8.0, 32.7})
        for (const double phase : {0.0, 0.25, 0.5, 0.75})
          for (const double dc : {0.0, 0.2}) {
            CAPTURE(rate);
            CAPTURE(synth::shapeName(shape));
            CAPTURE(hz);
            CAPTURE(phase);
            CAPTURE(dc);
            synth::Impairments imp;
            imp.dc = dc;
            const PitchResult r = measureTone(pm, shape, hz, rate, imp, phase);
            REQUIRE(r.ok());
            CHECK(std::fabs(synth::cents(r.hz, hz)) < 0.5);
          }
}

TEST_CASE("pitch measure: a tone above 0.3 x the rate is never a pitch; 10 kHz at 44.1 kHz still is") {
  // Under about 3.3 samples a period the integer-lag autocorrelation is biased and the fine stage climbs onto aliased
  // maxima; a tone there read a sub-harmonic or up to 28 cents off, with clarity up to 1.0. It must be Unsteady.
  PitchMeasure pm;
  for (const double rate : kRates)
    for (const synth::Shape shape : {synth::Shape::Sine, synth::Shape::Saw})
      for (double fraction = 0.34; fraction <= 0.4501; fraction += 0.0025) {
        CAPTURE(rate);
        CAPTURE(synth::shapeName(shape));
        CAPTURE(fraction);
        const PitchResult r = measureTone(pm, shape, fraction * rate, rate);
        CHECK_FALSE(r.ok());
        CHECK(r.failure == PitchFailure::Unsteady);
      }
  // Just above the ceiling: refused or right, never wrong.
  for (const double rate : kRates)
    for (const double fraction : {0.301, 0.31, 0.32, 0.33}) {
      CAPTURE(rate);
      CAPTURE(fraction);
      const PitchResult r = measureTone(pm, synth::Shape::Sine, fraction * rate, rate);
      if (r.ok()) CHECK(std::fabs(synth::cents(r.hz, fraction * rate)) < 0.5);
    }
  for (const synth::Shape shape : {synth::Shape::Sine, synth::Shape::Saw}) {
    CAPTURE(synth::shapeName(shape));
    const PitchResult r = measureTone(pm, shape, 10000.0, 44100.0);
    REQUIRE(r.ok());
    CHECK(std::fabs(synth::cents(r.hz, 10000.0)) < 0.5);
  }
}

namespace {
// The calibrator's path over a pre-rendered stream: the DcBlocker over a 100 ms pre-roll, then one window.
PitchResult measureStream(PitchMeasure& pm, std::vector<float> x, double hz, double rate, double expectedHz = 0.0) {
  DcBlocker dc;
  dc.reset(rate);
  const size_t pre = dc.preRollSamples(), n = PitchMeasure::windowFor(hz, rate);
  REQUIRE(x.size() >= pre + n);
  dc.process(x.data(), x.data(), pre);
  const float peak = dc.process(x.data() + pre, x.data() + pre, n);
  return pm.measure(x.data() + pre, n, rate, peak, expectedHz);
}
}  // namespace

TEST_CASE("pitch measure: harmonic-rich tones from 2 to 10 kHz, harmonics up to 0.45 x the rate, at four phases") {
  // A harmonic above the ceiling is not a fundamental above it: a 9.8 kHz 10 % pulse at 44.1 kHz has its second
  // harmonic (0.44 x the rate) about as strong as its fundamental, and it was refused (9.45 to 9.92 kHz).
  PitchMeasure pm;
  for (const double rate : {44100.0, 48000.0})
    for (const synth::Shape shape : {synth::Shape::Pulse10, synth::Shape::Saw, synth::Shape::Square})
      for (const double hz : {2000.0, 4186.0, 6500.0, 8000.0, 9450.0, 9742.0, 9800.0, 9920.0, 10000.0}) {
        const synth::PeriodTable table(shape, hz, rate, 0.45);
        for (const double phase : {0.0, 0.25, 0.5, 0.75}) {
          CAPTURE(rate);
          CAPTURE(synth::shapeName(shape));
          CAPTURE(hz);
          CAPTURE(phase);
          const size_t n = size_t(0.1 * rate) + PitchMeasure::windowFor(hz, rate);
          const PitchResult r = measureStream(pm, table.render(hz, rate, n, 0.5, phase), hz, rate);
          REQUIRE(r.ok());
          CHECK(std::fabs(synth::cents(r.hz, hz)) < 0.5);
        }
      }
}

TEST_CASE("pitch measure: low saws and pulses from 8 to 12 Hz with every harmonic up to 0.4 x the rate, at four phases") {
  // A band-limited edge rings at about 0.4 x the rate; when it falls inside the high band's 10.7 ms integration window
  // (an 8.75 Hz saw starting half a period in) that ripple dips under a period of 1 / 0.3 samples. It is not the
  // window's period and must not refuse the tone.
  PitchMeasure pm;
  for (const double rate : {44100.0, 48000.0})
    for (const synth::Shape shape : {synth::Shape::Saw, synth::Shape::Pulse10})
      for (const double hz : {8.0, 8.75, 10.0, 12.0}) {
        const synth::PeriodTable table(shape, hz, rate, 0.4);
        for (const double phase : {0.0, 0.25, 0.5, 0.75}) {
          CAPTURE(rate);
          CAPTURE(synth::shapeName(shape));
          CAPTURE(hz);
          CAPTURE(phase);
          const size_t n = size_t(0.1 * rate) + PitchMeasure::windowFor(hz, rate);
          const double expected = phase == 0.25 || phase == 0.75 ? hz : 0.0;   // the calibrator's windows, and a free one
          CAPTURE(expected);
          const PitchResult r = measureStream(pm, table.render(hz, rate, n, 0.5, phase), hz, rate, expected);
          REQUIRE(r.ok());
          CHECK(std::fabs(synth::cents(r.hz, hz)) < 0.5);
        }
      }
}

TEST_CASE("pitch measure: a non-finite sample neither poisons the stream nor reports a NaN level") {
  PitchMeasure pm;
  const double hz = 440.0;
  DcBlocker dc;
  dc.reset(kRate);
  const size_t pre = dc.preRollSamples(), n = PitchMeasure::windowFor(hz, kRate);
  std::vector<float> x = synth::tone(synth::Shape::Saw, hz, kRate, pre + 2 * n, 0.5);
  x[pre / 2] = NAN;                                    // in the pre-roll
  x[pre + n + n / 2] = std::numeric_limits<float>::infinity();   // in the second window
  dc.process(x.data(), x.data(), pre);
  CHECK(dc.nonFinite() == 1);
  float peak = dc.process(x.data() + pre, x.data() + pre, n);
  CHECK(std::isfinite(peak));
  PitchResult r = pm.measure(x.data() + pre, n, kRate, peak);
  REQUIRE(r.ok());                                     // the stream recovered: the filter's state is finite
  CHECK(std::fabs(synth::cents(r.hz, hz)) < 0.5);
  peak = dc.process(x.data() + pre + n, x.data() + pre + n, n);
  CHECK(dc.nonFinite() == 2);
  CHECK(std::isfinite(peak));
  r = pm.measure(x.data() + pre + n, n, kRate, peak);
  CHECK(std::isfinite(r.rms));
  if (r.ok()) CHECK(std::fabs(synth::cents(r.hz, hz)) < 0.5);

  // A window that itself holds a NaN (not through a DcBlocker): Unsteady, with a finite level.
  std::vector<float> w = synth::tone(synth::Shape::Sine, hz, kRate, n, 0.5);
  w[n / 3] = NAN;
  r = pm.measure(w.data(), n, kRate, 0.5);
  CHECK(r.failure == PitchFailure::Unsteady);
  CHECK(r.rms == 0.0);
}

TEST_CASE("pitch measure: one stream, consecutive windows, each within 0.5 cent (the filter's state persists)") {
  PitchMeasure pm;
  for (const double rate : kRates) {
    CAPTURE(rate);
    const double hz = 8.0;
    DcBlocker dc;
    dc.reset(rate);
    const size_t pre = dc.preRollSamples(), n = PitchMeasure::windowFor(hz, rate);
    synth::Impairments imp;
    imp.dc = 0.2;   // +2 V
    std::vector<float> x = synth::tone(synth::Shape::Saw, hz, rate, pre + 3 * n, 0.5, imp);
    dc.process(x.data(), x.data(), pre);
    CHECK(dc.filtered() == pre);
    for (size_t k = 0; k < 3; ++k) {
      CAPTURE(k);
      float* w = x.data() + pre + k * n;
      const float peak = dc.process(w, w, n);
      CHECK(dc.filtered() == pre + (k + 1) * n);
      const PitchResult r = pm.measure(w, n, rate, peak);
      REQUIRE(r.ok());
      CHECK(std::fabs(synth::cents(r.hz, hz)) < 0.5);
    }
  }
}

TEST_CASE("pitch measure: an expected frequency only shortens the search; the sub-octave mix still reports the saw") {
  PitchMeasure pm;
  const PitchResult free = measureTone(pm, synth::Shape::SawSub, 220.0, kRate);
  const PitchResult hinted = measureTone(pm, synth::Shape::SawSub, 220.0, kRate, {}, 0.0, 110.0);   // an octave low
  REQUIRE(free.ok());
  REQUIRE(hinted.ok());
  CHECK(std::fabs(synth::cents(free.hz, 220.0)) < 0.5);
  CHECK(std::fabs(synth::cents(hinted.hz, 220.0)) < 0.5);
}

TEST_CASE("pitch measure: noise is unsteady, near silence is silent, a short window is too short, a hot one is clipped") {
  PitchMeasure pm;
  PitchResult r = measureWindow(pm, synth::noise(0.1, 9600, 3), kRate);
  CHECK(r.failure == PitchFailure::Unsteady);
  CHECK(r.clarity < 0.8);

  r = measureWindow(pm, synth::noise(0.001, 9600, 4), kRate);   // -60 dBFS
  CHECK(r.failure == PitchFailure::Silent);
  CHECK(r.rms < 0.0032);

  r = measureWindow(pm, std::vector<float>(9600, 0.3f), kRate);   // a patched but silent oscillator: offset, no tone
  CHECK(r.failure == PitchFailure::Silent);

  r = measureWindow(pm, synth::tone(synth::Shape::Sine, 440.0, kRate, 4000, 0.5), kRate);   // 83 ms
  CHECK(r.failure == PitchFailure::TooShort);
  CHECK(std::string(pitchFailureName(r.failure)) == "tooShort");
  r = measureWindow(pm, synth::tone(synth::Shape::Sine, 440.0, 96000.0, 9000, 0.5), 96000.0);   // 94 ms at 96 kHz
  CHECK(r.failure == PitchFailure::TooShort);

  r = measureWindow(pm, synth::tone(synth::Shape::Square, 440.0, kRate, 4800, 0.98), kRate);
  REQUIRE(r.ok());
  CHECK(r.clipped);
  CHECK(r.peak > 0.95);
  CHECK(std::fabs(synth::cents(r.hz, 440.0)) < 0.5);
}

TEST_CASE("pitch measure: a rate outside 44.1 to 96 kHz is refused, never measured") {
  PitchMeasure pm;
  CHECK(PitchMeasure::supportsRate(44100.0));
  CHECK(PitchMeasure::supportsRate(96000.0));
  for (const double rate : {8000.0, 32000.0, 44099.0, 96001.0, 192000.0, 0.0, -48000.0, double(NAN)}) {
    CAPTURE(rate);
    CHECK_FALSE(PitchMeasure::supportsRate(rate));
    const std::vector<float> x = synth::tone(synth::Shape::Sine, 440.0, 48000.0, 48000, 0.5);
    const PitchResult r = pm.measure(x.data(), x.size(), rate, 0.5);
    CHECK(r.failure == PitchFailure::UnsupportedRate);
    CHECK(std::string(pitchFailureName(r.failure)) == "unsupportedRate");
  }
}

TEST_CASE("pitch measure: the fine stage only takes a converged interior peak within 2 % of its prediction") {
  PitchMeasure pm;
  DcBlocker dc;
  dc.reset(kRate);
  const size_t pre = dc.preRollSamples();
  std::vector<float> x = synth::tone(synth::Shape::Sine, 8.0, kRate, pre + 48000, 0.5);   // period 6000 samples
  dc.process(x.data(), x.data(), pre + 48000);
  const float* w = x.data() + pre;
  const std::optional<double> near = pm.finePeriod(w, 48000, 6000.0 - 57.0);   // 1 % short: climbs to the peak
  REQUIRE(near);
  CHECK(*near == doctest::Approx(6000.0).epsilon(1e-4));   // 0.6 sample: 0.17 cent
  CHECK_FALSE(pm.finePeriod(w, 48000, 6000.0 * 1.05));   // 5 % long: no interior peak within 2 %, never an edge
  CHECK_FALSE(pm.finePeriod(w, 48000, 0.5));
  const std::vector<float> flat(48000, 0.f);
  CHECK_FALSE(pm.finePeriod(flat.data(), flat.size(), 6000.0));   // no curvature: no peak
}

// Design §3.1: a 1 s window at 44.1 kHz costs under 10 ms. Enforced in an optimised build (NDEBUG, which the Release
// configuration defines: check.sh's "engine Release timing" section, part of --all); the Debug and sanitizer builds
// only bound it at 250 ms so they cannot flake, and print the time.
TEST_CASE("pitch measure: a 1 s window at 44.1 kHz costs under 10 ms") {
  PitchMeasure pm;
  synth::Impairments imp;
  imp.noiseDb = -40.0;
  imp.jitter = 0.01;
  std::vector<float> x = synth::tone(synth::Shape::Saw, 8.0, 44100.0, 44100, 0.5, imp);   // the slowest: all three bands
  DcBlocker dc;
  dc.reset(44100.0);
  const float peak = dc.process(x.data(), x.data(), x.size());
  double best = 1e9;
  for (int i = 0; i < 5; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    const PitchResult r = pm.measure(x.data(), x.size(), 44100.0, peak);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(r.ok());
    best = std::min(best, ms);
  }
  MESSAGE("1 s window at 44.1 kHz: " << best << " ms (best of 5)");
#ifdef NDEBUG
  CHECK(best < 10.0);
#else
  CHECK(best < 250.0);
#endif
}
