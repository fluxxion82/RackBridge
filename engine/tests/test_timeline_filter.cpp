// M7 v9 (Decision 60, design §8.3 "Filtered timelines"): TimelineFilter on synthetic timelines and on real Clarett cycles.
#include "doctest/doctest.h"
#include "rackbridge/timeline_filter.h"
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using namespace rackbridge;

namespace {

// A device timeline: cycle k plays sample s0 + k·frames, truly at host h0 + truth (ns). The HAL reports truth + offset
// (a late stamp is a positive offset) and its rate scalar. h0 is a realistic absolute host time (15 days of uptime), so
// the filter's integer anchor is exercised.
constexpr uint64_t kH0 = 1'360'768'093'678'458;

struct Cycle {
  int64_t sample;
  double truth;    // ns after kH0
  double offset;   // what the HAL adds to the truth
  double scalar;   // what the HAL reports
  uint32_t frames;
};

struct Line {
  double rate{48000.0};
  uint32_t frames{256};
  double scalar{1.0};   // the true host ticks per frame over nominal
  double npf() const { return 1e9 * scalar / rate; }
  // n cycles from sample 4096; the HAL reports the true scalar.
  std::vector<Cycle> make(int n) const {
    std::vector<Cycle> cs;
    for (int k = 0; k < n; ++k)
      cs.push_back(Cycle{4096 + int64_t(k) * frames, double(k) * frames * npf(), 0.0, scalar, frames});
    return cs;
  }
  int cyclesIn(double seconds) const { return int(std::llround(seconds * rate / frames)); }
};

// Task 9b's late anchor period: from cycle k0 the stamps are late by d; the HAL's scalar rises by d / 3.6 s from the
// next cycle on and the stamps ramp with it, for `cycles` cycles (one anchor period: 8192 frames); then the line again.
void latePeriod(std::vector<Cycle>& cs, int k0, int cycles, double d) {
  const double jump = d / 3.6e9;   // the HAL scalar's rise (d in ns over 3.6 s)
  for (int k = k0; k < k0 + cycles && k < int(cs.size()); ++k) {
    cs[size_t(k)].offset += d + jump * (cs[size_t(k)].truth - cs[size_t(k0)].truth);
    if (k > k0) cs[size_t(k)].scalar += jump;
  }
  if (k0 + cycles < int(cs.size())) cs[size_t(k0 + cycles)].scalar += jump;   // it returns one cycle after the step back
}

struct Trace {
  std::vector<double> err;          // filtered − truth, ns
  std::vector<double> scalar;       // the output's rate scalar
  std::vector<uint32_t> reanchors;  // the counter after each cycle
  std::vector<bool> ready;
};

TimelineInput inputOf(const Cycle& c, double rate) {
  return TimelineInput{c.sample, kH0 + uint64_t(std::llround(c.truth + c.offset)), c.frames, rate, c.scalar};
}

Trace run(TimelineFilter& f, const std::vector<Cycle>& cs, double rate) {
  Trace t;
  for (const Cycle& c : cs) {
    const TimelineOutput o = f.update(inputOf(c, rate));
    t.err.push_back(double(int64_t(o.hostNanos - kH0)) - c.truth);
    t.scalar.push_back(o.rateScalar);
    t.reanchors.push_back(f.reanchors());
    t.ready.push_back(o.ready);
  }
  return t;
}

double maxAbs(const std::vector<double>& v, size_t from = 0, size_t to = std::numeric_limits<size_t>::max()) {
  double m = 0.0;
  for (size_t i = from; i < v.size() && i < to; ++i) m = std::fmax(m, std::fabs(v[i]));
  return m;
}

// The first cycle index at which the re-anchor counter exceeds `before`, or -1.
int firstReanchor(const Trace& t, uint32_t before = 0) {
  for (size_t i = 0; i < t.reanchors.size(); ++i)
    if (t.reanchors[i] > before) return int(i);
  return -1;
}

}  // namespace

TEST_CASE("timeline filter: a clean line at +-100 ppm is tracked from ready on, within 1 us after 5 s, its scalar with it") {
  for (const double ppm : {100.0, -100.0}) {
    Line l;
    l.scalar = 1.0 + ppm * 1e-6;
    std::vector<Cycle> cs = l.make(l.cyclesIn(10.0));
    for (Cycle& c : cs) c.scalar = 1.0;   // the HAL says nothing (v9.1: the filter never uses its scalar anyway)
    TimelineFilter f;
    const Trace t = run(f, cs, l.rate);
    CHECK(maxAbs(t.err, size_t(l.cyclesIn(timeline::kReadySeconds))) < 5'000.0);   // the start-up measured the rate
    CHECK(maxAbs(t.err, size_t(l.cyclesIn(5.0))) < 1000.0);
    CHECK(std::fabs(t.scalar.back() - l.scalar) < 1e-6);
    CHECK(f.reanchors() == 0);
    CHECK(f.outliers() == 0);
  }
}

TEST_CASE("timeline filter: a late anchor period (32 cycles, +2 ms, the HAL scalar with it) moves the line < 50 us") {
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(8.0));
  latePeriod(cs, l.cyclesIn(2.0), 32, 2'000'000.0);
  TimelineFilter f;
  const Trace t = run(f, cs, l.rate);
  CHECK(maxAbs(t.err) < 50'000.0);
  CHECK(f.reanchors() == 0);
  CHECK(f.outliers() == 32);
  CHECK(maxAbs(t.err, size_t(l.cyclesIn(7.0))) < 5'000.0);   // and it heals
}

TEST_CASE("timeline filter: two late anchor periods back to back (+2 ms, then +1 ms) move the line < 50 us") {
  // 64 cycles (341 ms) of late stamps of one sign: longer than the analysis's 0.3 s step, within kStepSeconds.
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(10.0));
  latePeriod(cs, l.cyclesIn(2.0), 32, 2'000'000.0);
  latePeriod(cs, l.cyclesIn(2.0) + 32, 32, 1'000'000.0);
  TimelineFilter f;
  const Trace t = run(f, cs, l.rate);
  CHECK(maxAbs(t.err) < 50'000.0);
  CHECK(f.reanchors() == 0);
  CHECK(f.outliers() == 64);
}

TEST_CASE("timeline filter: a true +-1 ms host step re-anchors after kStepSeconds, never before 0.9 s") {
  for (const double step : {1'000'000.0, -1'000'000.0}) {
    Line l;
    l.scalar = 1.00005;
    std::vector<Cycle> cs = l.make(l.cyclesIn(6.0));
    const int k0 = l.cyclesIn(2.0);
    for (size_t k = size_t(k0); k < cs.size(); ++k) cs[k].truth += step;   // the timeline itself moved
    TimelineFilter f;
    const Trace t = run(f, cs, l.rate);
    const int r = firstReanchor(t);
    REQUIRE(r > k0);
    const double after = double(r - k0) * l.frames / l.rate;   // seconds from the step to the re-anchor
    CHECK(after > 0.9);
    CHECK(after <= timeline::kStepSeconds + double(l.frames) / l.rate);
    CHECK(f.reanchors() == 1);
    CHECK(f.outliers() == uint32_t(r - k0 + 1));   // every cycle from the step to the re-anchoring one
    CHECK(maxAbs(t.err, size_t(r)) < 2'000.0);   // on the new line at once: the period from before the run
    CHECK(std::fabs(t.scalar.back() - l.scalar) < 2e-7);
  }
}

TEST_CASE("timeline filter: a 100 ppm rate step peaks below the clamp and settles within 5 us") {
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(27.0));
  const int k0 = l.cyclesIn(2.0);
  const double extra = 100e-6 * l.npf() * l.frames;   // 100 ppm more host time per cycle from k0 on
  for (size_t k = size_t(k0); k < cs.size(); ++k) cs[k].truth += extra * double(int(k) - k0);
  TimelineFilter f;
  const Trace t = run(f, cs, l.rate);
  CHECK(maxAbs(t.err) < 100'000.0);
  CHECK(maxAbs(t.err) > 50'000.0);   // a real transient (about 73 us at tau = 2 s), not a no-op
  CHECK(f.reanchors() == 0);
  CHECK(maxAbs(t.err, size_t(l.cyclesIn(22.0))) < 5'000.0);
  CHECK(std::fabs(t.scalar.back() - 1.0001) < 1e-6);
}

TEST_CASE("timeline filter: single glitches and bursts of five of either sign move the line < 5 us") {
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(12.0));
  cs[size_t(l.cyclesIn(2.0))].offset = 1'000'000.0;
  cs[size_t(l.cyclesIn(4.0))].offset = -1'000'000.0;
  for (int i = 0; i < 5; ++i) cs[size_t(l.cyclesIn(6.0) + i)].offset = 1'000'000.0;
  for (int i = 0; i < 5; ++i) cs[size_t(l.cyclesIn(8.0) + i)].offset = -1'000'000.0;
  TimelineFilter f;
  const Trace t = run(f, cs, l.rate);
  CHECK(maxAbs(t.err) < 5'000.0);
  CHECK(f.reanchors() == 0);
  CHECK(f.outliers() == 12);
}

TEST_CASE("timeline filter: a start on a late anchor period is corrected by fast-down at the step back") {
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(4.0));
  latePeriod(cs, 0, 32, 1'000'000.0);
  TimelineFilter f;
  const Trace t = run(f, cs, l.rate);
  CHECK(t.err[0] > 999'000.0);           // the first stamp is all the filter knows
  CHECK(firstReanchor(t) == 32);         // the step back: an early stamp inside the fast-down window
  CHECK(f.reanchors() == 1);
  CHECK(maxAbs(t.err, 32) < 5'000.0);
}

TEST_CASE("timeline filter (v9.1): starts on late anchor periods of 8192, 16384 and 32768 frames are corrected before ready") {
  // The HAL scalar carries the late period's jump from the very first cycle (Codex round 1 on v9: a start inside a late
  // period seeded the period from it). Starts before the period, on its first cycle, one cycle in, in the middle and on
  // its last cycle; from ready on the line stays within 60 us of the truth with at most 2 re-anchors.
  for (const double rate : {44100.0, 48000.0}) {
    for (const int periodFrames : {8192, 16384, 32768}) {
      Line l;
      l.rate = rate;
      l.scalar = 1.00004;
      const int cycles = periodFrames / int(l.frames);
      const int k0 = 40;
      std::vector<Cycle> all = l.make(k0 + l.cyclesIn(6.0));
      latePeriod(all, k0, cycles, 2'000'000.0);
      for (int k = k0; k <= k0 + cycles; ++k) all[size_t(k)].scalar = l.scalar + 2'000'000.0 / 3.6e9;
      for (const int start : {k0 - 5, k0, k0 + 1, k0 + cycles / 2, k0 + cycles - 1}) {
        CAPTURE(rate);
        CAPTURE(periodFrames);
        CAPTURE(start);
        const std::vector<Cycle> cs(all.begin() + start, all.end());
        TimelineFilter f;
        const Trace t = run(f, cs, l.rate);
        size_t ready = 0;
        while (ready < t.ready.size() && !t.ready[ready]) ++ready;
        REQUIRE(ready < t.ready.size());
        CHECK(maxAbs(t.err, ready) < 60'000.0);
        CHECK(f.reanchors() <= 2);
      }
    }
  }
}

TEST_CASE("timeline filter (v9.3): a start on a late period within the clamp leaves at most its size plus 2 us from ready on") {
  // Codex round 2 on v9.2: a late period of 60 or 80 us never crosses the clamp, so fast-down cannot see its end; the line
  // started on it carries that offset and the loop pulls it in (about 79 us at ready for 80 us over 32768 frames at
  // 44.1 kHz). Codex round 3 (v9.4): the start-up's rate estimate, taken partly on the period's ramp, adds a little at
  // -100 ppm (worst over this grid +0.91 us: 80.60 us for 80 us); the bound is the period's size plus 2 us. A period
  // beyond the clamp (120 us; 100 us with its ramp, except where a +100 ppm device's own slope keeps the step back inside
  // the clamp) is corrected before ready by fast-down.
  for (const double ppm : {-100.0, 40.0, 100.0}) {
    for (const double rate : {44100.0, 48000.0}) {
      for (const int periodFrames : {8192, 16384, 32768}) {
        for (const double d : {60'000.0, 80'000.0, 100'000.0, 120'000.0}) {
          Line l;
          l.rate = rate;
          l.scalar = 1.0 + ppm * 1e-6;
          const int cycles = periodFrames / int(l.frames);
          std::vector<Cycle> all = l.make(l.cyclesIn(6.0));
          latePeriod(all, 0, cycles, d);
          for (const int start : {0, cycles / 2}) {
            CAPTURE(ppm);
            CAPTURE(rate);
            CAPTURE(periodFrames);
            CAPTURE(d);
            CAPTURE(start);
            const std::vector<Cycle> cs(all.begin() + start, all.end());
            TimelineFilter f;
            const Trace t = run(f, cs, l.rate);
            size_t ready = 0;
            while (ready < t.ready.size() && !t.ready[ready]) ++ready;
            REQUIRE(ready < t.ready.size());
            CHECK(f.reanchors() <= 1);
            if (f.reanchors() == 1) CHECK(maxAbs(t.err, ready) < 60'000.0);   // corrected by fast-down
            else CHECK(maxAbs(t.err, ready) < d + 2'000.0);                    // the documented residual
            if (d > timeline::kClampNanos) CHECK(f.reanchors() == 1);
            if (d < 90'000.0) CHECK(f.reanchors() == 0);
          }
        }
      }
    }
  }
}

TEST_CASE("timeline filter: a sample-time break re-anchors at once and keeps the period; a new rate re-seeds it") {
  Line l;
  l.scalar = 1.0001;
  std::vector<Cycle> cs = l.make(l.cyclesIn(6.0));
  const int k0 = l.cyclesIn(3.0);
  for (size_t k = size_t(k0); k < cs.size(); ++k) {   // 48 frames skipped; the host clock did not jump
    cs[k].sample += 48;
    cs[k].truth += 48.0 * l.npf();
  }
  cs[size_t(k0)].scalar = 0.99999993;   // the HAL's clock-model restart: its start-up scalar, ignored by the filter
  TimelineFilter f;
  const Trace t = run(f, cs, l.rate);
  CHECK(firstReanchor(t) == k0);
  CHECK(f.reanchors() == 1);
  CHECK(t.scalar[size_t(k0)] == t.scalar[size_t(k0 - 1)]);
  CHECK(maxAbs(t.err, size_t(k0)) < 1'000.0);

  // Another rate (a device reopened at 44.1 kHz without a reset): a new start at nominal, not ready.
  const TimelineOutput o = f.update(TimelineInput{900'000, kH0 + 50'000'000'000, 256, 44100.0, 1.00002});
  CHECK(f.reanchors() == 2);
  CHECK(o.hostNanos == kH0 + 50'000'000'000);
  CHECK(o.rateScalar == doctest::Approx(1.0).epsilon(1e-12));
  CHECK_FALSE(o.ready);
}

TEST_CASE("timeline filter (v9.2): a sample-time break inside a late anchor period is corrected at the period's end") {
  // Fable review of v9.1: a break re-anchors on whatever stamp it meets; inside a late period that stamp is late. The
  // break opens a one-shot fast-down window, so the period's step back re-anchors at once (2 re-anchors in all).
  for (const double rate : {44100.0, 48000.0}) {
    CAPTURE(rate);
    Line l;
    l.rate = rate;
    std::vector<Cycle> cs = l.make(l.cyclesIn(8.0));
    const int k0 = l.cyclesIn(3.0);
    latePeriod(cs, k0, 32, 2'000'000.0);
    for (size_t k = size_t(k0 + 5); k < cs.size(); ++k) {   // 48 frames skipped at the period's cycle 5
      cs[k].sample += 48;
      cs[k].truth += 48.0 * l.npf();
      cs[k].offset += k < size_t(k0 + 32) ? 48.0 * l.npf() * 2'000'000.0 / 3.6e9 : 0.0;   // the ramp follows the samples
    }
    TimelineFilter f;
    const Trace t = run(f, cs, l.rate);
    CHECK(firstReanchor(t) == k0 + 5);
    CHECK(firstReanchor(t, 1) == k0 + 32);   // the step back: fast-down in the break's window
    CHECK(f.reanchors() == 2);
    CHECK(maxAbs(t.err, size_t(k0 + 32)) < 5'000.0);
    CHECK(maxAbs(t.err, 0, size_t(k0 + 5)) < 50'000.0);   // before the break: the clamped leak
  }
}

TEST_CASE("timeline filter (v9.2): late anchor periods of 16384 and 32768 frames after ready are clamped, never re-anchored") {
  // A 2 ms late period well after the start: no re-anchor; the line leaks about 2 x its length x C / tau, then heals.
  for (const double rate : {44100.0, 48000.0}) {
    for (const int periodFrames : {16384, 32768}) {
      CAPTURE(rate);
      CAPTURE(periodFrames);
      Line l;
      l.rate = rate;
      std::vector<Cycle> cs = l.make(l.cyclesIn(12.0));
      const int k0 = l.cyclesIn(3.0);
      latePeriod(cs, k0, periodFrames / int(l.frames), 2'000'000.0);
      TimelineFilter f;
      const Trace t = run(f, cs, l.rate);
      const double bound = 2.0 * (periodFrames / rate) * timeline::kClampNanos / timeline::kTauSeconds * 1.15;
      CHECK(maxAbs(t.err) < bound);   // 16384: 43 / 47 us; 32768: 85 / 94 us at 48 / 44.1 kHz
      CHECK(f.reanchors() == 0);
      CHECK(maxAbs(t.err, size_t(l.cyclesIn(11.0))) < 5'000.0);
    }
  }
}

TEST_CASE("timeline filter: ready after 1 s of cycles since construction or reset(); a re-anchor keeps it") {
  for (const uint32_t frames : {256u, 64u}) {
    Line l;
    l.frames = frames;
    std::vector<Cycle> cs = l.make(l.cyclesIn(4.0));
    const int k0 = l.cyclesIn(1.5);
    for (size_t k = size_t(k0); k < cs.size(); ++k) cs[k].truth += 1'000'000.0;   // re-anchors near 2.5 s
    TimelineFilter f;
    const Trace t = run(f, cs, l.rate);
    const int need = int(std::ceil(48000.0 / frames));   // 1 s at 48 kHz: 188 cycles of 256, 750 of 64
    CHECK_FALSE(t.ready[size_t(need - 2)]);
    CHECK(t.ready[size_t(need - 1)]);
    CHECK(f.reanchors() == 1);
    bool always = true;
    for (size_t k = size_t(need - 1); k < t.ready.size(); ++k) always = always && t.ready[k];
    CHECK(always);
    f.reset();
    const Trace u = run(f, l.make(need), l.rate);
    CHECK_FALSE(u.ready[size_t(need - 2)]);
    CHECK(u.ready[size_t(need - 1)]);
  }
}

TEST_CASE("timeline filter: buffers of 64 and 256 frames behave alike") {
  double peak[2]{};
  double stepAt[2]{};
  int i = 0;
  for (const uint32_t frames : {256u, 64u}) {
    Line l;
    l.frames = frames;
    std::vector<Cycle> cs = l.make(l.cyclesIn(8.0));
    latePeriod(cs, l.cyclesIn(2.0), int(8192 / frames), 2'000'000.0);   // one anchor period: 8192 frames
    TimelineFilter f;
    const Trace t = run(f, cs, l.rate);
    peak[i] = maxAbs(t.err);
    CHECK(f.reanchors() == 0);
    std::vector<Cycle> st = l.make(l.cyclesIn(5.0));
    for (size_t k = size_t(l.cyclesIn(2.0)); k < st.size(); ++k) st[k].truth += 1'000'000.0;
    TimelineFilter g;
    const Trace u = run(g, st, l.rate);
    stepAt[i] = double(firstReanchor(u) - l.cyclesIn(2.0)) * frames / l.rate;
    ++i;
  }
  CHECK(std::fabs(peak[0] - peak[1]) < 2'000.0);
  CHECK(std::fabs(stepAt[0] - stepAt[1]) <= 256.0 / 48000.0);
}

TEST_CASE("timeline filter: invalid input passes through unfiltered and leaves the state") {
  Line l;
  const std::vector<Cycle> cs = l.make(200);
  TimelineFilter f, twin;
  const TimelineInput bad[] = {
      {7, 123, 256, 0.0, 1.0}, {7, 123, 256, -48000.0, 1.0}, {7, 123, 256, std::numeric_limits<double>::quiet_NaN(), 1.0},
      {7, 123, 256, std::numeric_limits<double>::infinity(), 1.0}, {7, 123, 0, 48000.0, 1.25}};
  for (size_t k = 0; k < cs.size(); ++k) {
    if (k == 0 || k == 100) {   // before the first cycle and in the middle
      for (const TimelineInput& b : bad) {
        const TimelineOutput o = f.update(b);
        CHECK(o.hostNanos == b.hostNanos);
        CHECK(o.rateScalar == b.rateScalar);
        CHECK_FALSE(o.filtered);
        CHECK_FALSE(o.ready);
      }
    }
    const TimelineOutput a = f.update(inputOf(cs[k], l.rate));
    const TimelineOutput b = twin.update(inputOf(cs[k], l.rate));
    CHECK(a.filtered);
    CHECK(a.hostNanos == b.hostNanos);
    CHECK(a.rateScalar == b.rateScalar);
    CHECK(a.ready == b.ready);
  }
  CHECK(f.reanchors() == 0);
  CHECK(f.outliers() == 0);
}

TEST_CASE("timeline filter: the counters are cumulative; reset() keeps them and its first cycle is no re-anchor") {
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(7.0));
  latePeriod(cs, l.cyclesIn(2.0), 32, 2'000'000.0);
  for (size_t k = size_t(l.cyclesIn(4.0)); k < cs.size(); ++k) cs[k].truth += 1'000'000.0;
  TimelineFilter f;
  run(f, cs, l.rate);
  CHECK(f.reanchors() == 1);
  const uint32_t outliers = f.outliers();
  CHECK(outliers == 32 + 188);   // the late period, then the step's cycles up to its re-anchor (1 s of 256-frame cycles)
  f.reset();
  run(f, l.make(10), l.rate);
  CHECK(f.reanchors() == 1);
  CHECK(f.outliers() == outliers);
}

namespace {
// engine/tests/fixtures/clarett_48k_b256_excerpt.csv: 20 s of the spike's device-A cycles, with each cycle's offset from
// the robust reference line of the whole run (the evidence document's method; the scope confirmed that line).
struct RealCycle {
  TimelineInput in;
  int64_t refOffset;   // host − reference, ns
};
std::vector<RealCycle> loadFixture() {
  const std::filesystem::path p = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "clarett_48k_b256_excerpt.csv";
  std::ifstream in(p);
  std::vector<RealCycle> out;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#' || line[0] == 's') continue;
    size_t a = 0;
    auto field = [&](size_t& pos) {
      const size_t e = line.find(',', pos);
      const std::string s = line.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
      pos = e == std::string::npos ? line.size() : e + 1;
      return s;
    };
    RealCycle c;
    c.in.sample = std::stoll(field(a));
    c.in.hostNanos = std::stoull(field(a));
    c.in.frames = uint32_t(std::stoul(field(a)));
    c.in.rateScalar = std::stod(field(a));
    c.in.rate = 48000.0;
    c.refOffset = std::stoll(field(a));
    out.push_back(c);
  }
  return out;
}
double realError(const RealCycle& c, const TimelineOutput& o) {
  return double(int64_t(o.hostNanos - (c.in.hostNanos - uint64_t(c.refOffset))));
}
}  // namespace

TEST_CASE("timeline filter: real Clarett cycles (Task 9b, 48k-b256-2): late anchors of 1.4 and 2.1 ms move the line < 60 us") {
  const std::vector<RealCycle> cs = loadFixture();
  REQUIRE(cs.size() == 3750);
  TimelineFilter f;
  int big = 0;
  double rawMax = 0.0, errBig = 0.0, errReady = 0.0, sq = 0.0;
  size_t n = 0;
  for (const RealCycle& c : cs) {
    const TimelineOutput o = f.update(c.in);
    const double err = realError(c, o);
    rawMax = std::fmax(rawMax, std::fabs(double(c.refOffset)));
    if (std::fabs(double(c.refOffset)) > 1'000'000.0) {
      ++big;
      errBig = std::fmax(errBig, std::fabs(err));
    }
    if (o.ready) {
      errReady = std::fmax(errReady, std::fabs(err));
      sq += err * err;
      ++n;
    }
  }
  CHECK(rawMax > 2'000'000.0);
  CHECK(big == 64);   // two late anchor periods above 1 ms
  CHECK(errBig < 60'000.0);
  CHECK(errReady < 60'000.0);
  CHECK(std::sqrt(sq / double(n)) < 10'000.0);
  CHECK(f.reanchors() == 0);
  CHECK(f.outliers() >= 64);
  MESSAGE("raw max " << rawMax / 1000.0 << " us; filtered max " << errReady / 1000.0 << " us (cycles > 1 ms: "
                     << errBig / 1000.0 << " us), rms " << std::sqrt(sq / double(n)) / 1000.0 << " us; outliers "
                     << f.outliers());
}

TEST_CASE("timeline filter (v9.1): a start at every cycle of the real Clarett cycles holds within 60 us from ready on") {
  // Codex round 1 on v9: a start one cycle into the 2.1 ms late period gave 67 re-anchors and 190 us. Every cycle of the
  // excerpt is a start (before, at the edges of and throughout each late period); each run goes to the excerpt's end.
  const std::vector<RealCycle> cs = loadFixture();
  REQUIRE(cs.size() == 3750);
  double worst = 0.0;
  uint32_t worstReanchors = 0;
  size_t worstStart = 0, starts = 0;   // starts that reached ready (the last second of starts cannot)
  for (size_t s0 = 0; s0 < cs.size(); ++s0) {
    TimelineFilter f;
    double maxErr = 0.0;
    bool ready = false;
    for (size_t k = s0; k < cs.size(); ++k) {
      const TimelineOutput o = f.update(cs[k].in);
      if (o.ready) maxErr = std::fmax(maxErr, std::fabs(realError(cs[k], o)));
      ready = ready || o.ready;
    }
    if (maxErr > worst) {
      worst = maxErr;
      worstStart = s0;
    }
    worstReanchors = f.reanchors() > worstReanchors ? f.reanchors() : worstReanchors;
    if (ready) ++starts;
  }
  CHECK(starts == cs.size() - 187);
  CHECK(worst < 60'000.0);
  CHECK(worstReanchors <= 2);
  MESSAGE(starts << " starts: max error from ready on " << worst / 1000.0 << " us (start at cycle " << worstStart
                 << "), at most " << worstReanchors << " re-anchors");
}

TEST_CASE("timeline filter (Task 12a): outliers more than 1 ms off the line also count as large; cumulative like the others") {
  Line l;
  l.frames = 64;
  std::vector<Cycle> cs = l.make(l.cyclesIn(10.0));
  latePeriod(cs, l.cyclesIn(2.0), 128, 1'432'000.0);   // the largest late period seen at 64 frames (8192 frames)
  latePeriod(cs, l.cyclesIn(5.0), 128, 900'000.0);     // below 1 ms: outliers only
  TimelineFilter f;
  run(f, cs, l.rate);
  CHECK(f.outliers() == 256);
  CHECK(f.largeOutliers() == 128);
  CHECK(f.reanchors() == 0);
  f.reset();
  CHECK(f.largeOutliers() == 128);
}

TEST_CASE("phase D fixes (Codex gate D1 #1): a cycle without timestamps inside a late period leaves the line where it was") {
  // 48 kHz / 256 frames, a +2 ms late anchor period of 32 cycles after warm-up, its 11th cycle without valid timestamps
  // (the HAL synthesised them: the filter is told the frames only). The device's samples are continuous, so the next
  // valid cycle is judged against the line advanced by the gap: clamped like any late stamp, never re-anchored onto it.
  for (const int at : {0, 10, 31}) {
    CAPTURE(at);
    Line l;
    std::vector<Cycle> cs = l.make(l.cyclesIn(8.0));
    const int k0 = l.cyclesIn(2.0);
    latePeriod(cs, k0, 32, 2'000'000.0);
    TimelineFilter f;
    double maxErr = 0.0;
    for (size_t k = 0; k < cs.size(); ++k) {
      if (int(k) == k0 + at) { f.gap(cs[k].frames); continue; }
      const TimelineOutput o = f.update(inputOf(cs[k], l.rate));
      maxErr = std::fmax(maxErr, std::fabs(double(int64_t(o.hostNanos - kH0)) - cs[k].truth));
    }
    CHECK(maxErr < 50'000.0);   // as without the gap (a re-anchor on the late stamp: 2 ms)
    CHECK(f.reanchors() == 0);
    CHECK(f.outliers() == 31);
  }
}

TEST_CASE("phase D fixes: gaps that hide a sample skip, a gap before the first cycle, and several gaps in a row") {
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(4.0));
  TimelineFilter f;
  f.gap(256);   // nothing to advance yet: no effect
  const int k0 = l.cyclesIn(2.0);
  for (size_t k = 0; k < cs.size(); ++k) {
    if (int(k) >= k0 && int(k) < k0 + 3) { f.gap(cs[k].frames); continue; }   // three cycles in a row
    f.update(inputOf(cs[k], l.rate));
  }
  CHECK(f.reanchors() == 0);
  CHECK(f.outliers() == 0);
  // A gap whose device skipped 48 samples: the next valid sample does not follow the advanced line, a break as ever.
  std::vector<Cycle> ds = l.make(l.cyclesIn(4.0));
  for (size_t k = size_t(k0 + 1); k < ds.size(); ++k) { ds[k].sample += 48; ds[k].truth += 48.0 * l.npf(); }
  TimelineFilter g;
  for (size_t k = 0; k < ds.size(); ++k) {
    if (int(k) == k0) { g.gap(ds[k].frames); continue; }
    g.update(inputOf(ds[k], l.rate));
  }
  CHECK(g.reanchors() == 1);
}

TEST_CASE("phase D fixes (Codex gate D1 #3): starts on late stamps at 4096 and 8192 frames are corrected before ready") {
  // The fast-down window is measured to the start of the cycle being judged (the span since the window opened), ready
  // to the end of the cycles seen: 8192-frame cycles at 48 kHz, five late (853 ms) then the step back at 853 ms, inside
  // the window although that cycle ends at 1.024 s (Codex: ready with ~1.98 ms error before the fix).
  for (const double rate : {44100.0, 48000.0}) {
    for (const uint32_t frames : {4096u, 8192u}) {
      for (const double d : {2'000'000.0, 150'000.0}) {
        CAPTURE(rate);
        CAPTURE(frames);
        CAPTURE(d);
        Line l;
        l.rate = rate;
        l.frames = frames;
        l.scalar = 1.00003;
        std::vector<Cycle> cs = l.make(l.cyclesIn(8.0));
        const int late = int(0.9 * rate / frames);   // the late period: as many whole cycles as start before 0.9 s
        latePeriod(cs, 0, late, d);
        TimelineFilter f;
        const Trace t = run(f, cs, l.rate);
        size_t ready = 0;
        while (ready < t.ready.size() && !t.ready[ready]) ++ready;
        REQUIRE(ready < t.ready.size());
        CHECK(firstReanchor(t) == late);   // the step back: fast-down
        CHECK(f.reanchors() == 1);
        CHECK(maxAbs(t.err, ready) < 60'000.0);
      }
    }
  }
}

TEST_CASE("phase D fixes (Codex gate D1 #3): buffer changes to and from 8192 frames keep the line; a late 8192-frame cycle is clamped") {
  Line l;
  l.scalar = 0.99996;
  // 3 s of 256-frame cycles, 3 s of 8192-frame cycles (one of them 2 ms late), 3 s of 512-frame cycles, continuous.
  std::vector<Cycle> cs;
  int64_t s = 4096;
  double truth = 0.0;
  const auto add = [&](uint32_t frames, double seconds) {
    const int n = int(std::llround(seconds * l.rate / frames));
    for (int k = 0; k < n; ++k) {
      cs.push_back(Cycle{s, truth, 0.0, l.scalar, frames});
      s += frames;
      truth += frames * l.npf();
    }
  };
  add(256, 3.0);
  const size_t big = cs.size();
  add(8192, 3.0);
  add(512, 3.0);
  cs[big + 8].offset = 2'000'000.0;
  TimelineFilter f;
  const Trace t = run(f, cs, l.rate);
  CHECK(f.reanchors() == 0);
  CHECK(f.outliers() == 1);
  CHECK(maxAbs(t.err, size_t(l.cyclesIn(1.0))) < 60'000.0);
  CHECK(std::fabs(t.err.back()) < 5'000.0);
}

TEST_CASE("phase D fixes B (Codex fixD #6): a gap that closes an uncorrected start-up window restarts the warm-up") {
  // 48 kHz / 256 frames: a start on stamps 2 ms late for 853.3 ms (160 cycles), the timestamps missing from 800 ms to
  // 1013.3 ms (cycles 150-189). The gap's frames close the fast-down window before the first clean stamp is seen; before
  // the fix ready came at 1210.7 ms with the line ~1.98 ms late. Now the warm-up starts again at the first valid cycle.
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(5.0));
  latePeriod(cs, 0, 160, 2'000'000.0);
  TimelineFilter f;
  bool ready = false;
  double worst = 0.0;
  for (size_t k = 0; k < cs.size(); ++k) {
    if (k >= 150 && k < 190) { f.gap(cs[k].frames); continue; }
    const TimelineOutput o = f.update(inputOf(cs[k], l.rate));
    ready = ready || o.ready;
    if (o.ready) worst = std::fmax(worst, std::fabs(double(int64_t(o.hostNanos - kH0)) - cs[k].truth));
  }
  CHECK(ready);
  CHECK(worst < 60'000.0);
  // A gap after the start-up was corrected, or after ready, changes nothing of the kind (the line is advanced).
  TimelineFilter g;
  std::vector<Cycle> ds = l.make(l.cyclesIn(4.0));
  for (size_t k = 0; k < ds.size(); ++k) {
    if (k >= 150 && k < 190) { g.gap(ds[k].frames); continue; }
    g.update(inputOf(ds[k], l.rate));
  }
  CHECK(g.reanchors() == 0);
}

namespace {
// Phase D fixes C: a start on stamps 2 ms late for cycles 0-159 (48 kHz / 256: 853.3 ms), sample-time breaks (+48 samples)
// at `breaks`, timestamps missing over `gaps` ([from, to) cycles); the largest error from the first ready on.
double startUpError(const std::vector<int>& breaks, const std::vector<std::pair<int, int>>& gaps, bool& ready) {
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(6.0));
  latePeriod(cs, 0, 160, 2'000'000.0);
  for (int b : breaks)
    for (size_t k = size_t(b); k < cs.size(); ++k) {
      cs[k].sample += 48;
      cs[k].truth += 48.0 * l.npf();
    }
  TimelineFilter f;
  ready = false;
  double worst = 0.0;
  for (size_t k = 0; k < cs.size(); ++k) {
    bool gap = false;
    for (const auto& [from, to] : gaps) gap = gap || (int(k) >= from && int(k) < to);
    if (gap) { f.gap(cs[k].frames); continue; }
    const TimelineOutput o = f.update(inputOf(cs[k], l.rate));
    ready = ready || o.ready;
    if (o.ready) worst = std::fmax(worst, std::fabs(double(int64_t(o.hostNanos - kH0)) - cs[k].truth));
  }
  return worst;
}
}  // namespace

TEST_CASE("phase D fixes C (Codex fixD2 #2): before ready, any correction window a gap closes unused restarts the warm-up") {
  bool ready = false;
  // Codex's sequence: a break at cycle 1 reopens the window; the gap over cycles 150-189 then closes that one unused.
  CHECK(startUpError({1}, {{150, 190}}, ready) < 60'000.0);
  CHECK(ready);
  // Two breaks before ready.
  CHECK(startUpError({1, 60}, {{150, 190}}, ready) < 60'000.0);
  CHECK(ready);
  CHECK(startUpError({1, 120}, {{130, 210}}, ready) < 60'000.0);
  CHECK(ready);
  // A gap before a break and one after it.
  CHECK(startUpError({40}, {{20, 30}, {150, 190}}, ready) < 60'000.0);
  CHECK(ready);
  CHECK(startUpError({100}, {{10, 50}, {140, 260}}, ready) < 60'000.0);
  CHECK(ready);
}

TEST_CASE("phase D fixes D: lines() moves at every start and re-anchor, never at a clamped stamp or a gap") {
  Line l;
  std::vector<Cycle> cs = l.make(l.cyclesIn(6.0));
  latePeriod(cs, l.cyclesIn(2.0), 32, 2'000'000.0);   // clamped: no new line
  TimelineFilter f;
  CHECK(f.lines() == 0);
  f.update(inputOf(cs[0], l.rate));
  CHECK(f.lines() == 1);                               // the start
  for (size_t k = 1; k < cs.size(); ++k) {
    if (k == 100) { f.gap(cs[k].frames); continue; }   // a gap advances the line: the same line
    f.update(inputOf(cs[k], l.rate));
  }
  CHECK(f.lines() == 1);
  CHECK(f.reanchors() == 0);
  TimelineInput broken = inputOf(cs.back(), l.rate);   // a sample-time break: a new line
  broken.sample += 256 + 48;
  broken.hostNanos += uint64_t(std::llround((256 + 48) * l.npf()));
  f.update(broken);
  CHECK(f.lines() == 2);
  f.reset();
  f.update(inputOf(cs[0], l.rate));
  CHECK(f.lines() == 3);                               // a new start after reset()
}

TEST_CASE("timeline filter (Task 15c): lastRestart() names the rule of the newest new line: start, rate, break, fast-down, step") {
  // The io core classifies a cut by the rule that restarted the line (Task 15c, S12-B): only a sample-time break is a break
  // of the destination itself; a start, a new rate, a fast-down or a step re-anchor happened on continuous samples.
  using R = TimelineFilter::Restart;
  Line l;
  {
    TimelineFilter f;
    CHECK(f.lastRestart() == R::None);
    std::vector<Cycle> cs = l.make(l.cyclesIn(3.0));
    f.update(inputOf(cs[0], l.rate));
    CHECK(f.lastRestart() == R::Start);
    for (size_t k = 1; k < cs.size(); ++k) f.update(inputOf(cs[k], l.rate));
    CHECK(f.lastRestart() == R::Start);                // clamped stamps and plain cycles leave it
    f.gap(256);
    CHECK(f.lastRestart() == R::Start);                // a gap is no new line
    TimelineInput broken = inputOf(cs.back(), l.rate);
    broken.sample += 2 * 256 + 48;                     // the gap's frames, then 48 samples the device skipped
    broken.hostNanos += uint64_t(std::llround((2 * 256 + 48) * l.npf()));
    const uint32_t lines = f.lines();
    f.update(broken);
    CHECK(f.lines() == lines + 1);
    CHECK(f.lastRestart() == R::Break);
    TimelineInput other = broken;
    other.rate = 44100.0;
    f.update(other);
    CHECK(f.lastRestart() == R::Rate);
    f.reset();
    f.update(inputOf(cs[0], l.rate));
    CHECK(f.lastRestart() == R::Start);                // after reset(): a start, not a rate
  }
  {
    std::vector<Cycle> cs = l.make(l.cyclesIn(4.0));
    latePeriod(cs, 0, 32, 1'000'000.0);                // a start on a late period: fast-down at the step back
    TimelineFilter f;
    std::vector<R> seen;
    for (const Cycle& c : cs) {
      const uint32_t lines = f.lines();
      f.update(inputOf(c, l.rate));
      if (f.lines() != lines) seen.push_back(f.lastRestart());
    }
    CHECK(seen == std::vector<R>{R::Start, R::FastDown});
  }
  {
    std::vector<Cycle> cs = l.make(l.cyclesIn(6.0));
    for (size_t k = size_t(l.cyclesIn(2.0)); k < cs.size(); ++k) cs[k].truth += 1'000'000.0;   // a true host step
    TimelineFilter f;
    std::vector<R> seen;
    for (const Cycle& c : cs) {
      const uint32_t lines = f.lines();
      f.update(inputOf(c, l.rate));
      if (f.lines() != lines) seen.push_back(f.lastRestart());
    }
    CHECK(seen == std::vector<R>{R::Start, R::Step});
  }
}

namespace {
// Gate D rerun (2026-11-11, timing-live-64-44100, the first run after a 48 -> 44.1 kHz change): the tap filter's period
// came out about 650 ppm short and the step rule put it back at every Step (131 re-anchors, 23292 outliers, the clock
// up to 541 us early for 170 s). These helpers rebuild that start-up.

// The HAL's rebound after a large late period: for `cycles` cycles from k0 its scalar sits `ppm` below the truth and the
// stamps ramp early with it (the evidence document's D / 3.6 s rule, the other way); then the line again.
void reboundPeriod(std::vector<Cycle>& cs, int k0, int cycles, double ppm) {
  for (int k = k0; k < k0 + cycles && k < int(cs.size()); ++k) {
    cs[size_t(k)].offset -= ppm * 1e-6 * (cs[size_t(k)].truth - cs[size_t(k0)].truth);
    cs[size_t(k)].scalar -= ppm * 1e-6;
  }
}

// The rules that started each new line, in order (lines() moves exactly when lastRestart() is set).
struct Restarts {
  std::vector<TimelineFilter::Restart> seen;
  std::vector<size_t> at;   // the cycle of each
};

Trace runWithRestarts(TimelineFilter& f, const std::vector<Cycle>& cs, double rate, Restarts& r) {
  Trace t;
  for (size_t k = 0; k < cs.size(); ++k) {
    const uint32_t lines = f.lines();
    const TimelineOutput o = f.update(inputOf(cs[k], rate));
    if (f.lines() != lines) {
      r.seen.push_back(f.lastRestart());
      r.at.push_back(k);
    }
    t.err.push_back(double(int64_t(o.hostNanos - kH0)) - cs[k].truth);
    t.scalar.push_back(o.rateScalar);
    t.reanchors.push_back(f.reanchors());
    t.ready.push_back(o.ready);
  }
  return t;
}

// From cycle k0 on the device runs `ppm` faster in host time per frame (its true period moves; the HAL follows).
void rateStep(std::vector<Cycle>& cs, int k0, double ppm, const Line& l) {
  const double extra = ppm * 1e-6 * l.npf() * l.frames;
  for (size_t k = size_t(k0); k < cs.size(); ++k) {
    cs[k].truth += extra * double(int(k) - k0);
    cs[k].scalar += ppm * 1e-6;
  }
}
}  // namespace

TEST_CASE("Gate D rerun (the 650 ppm loop): a late period, its rebound and a fast-down at start-up leave no period error") {
  // 44.1 kHz / 256 frames (the Clarett's cycles at Gate D). At 0.5 s a 2.3 ms late anchor period (32 cycles, the HAL
  // scalar up by D / 3.6 s = 640 ppm), then one anchor period of the HAL's rebound (scalar 640 ppm low, stamps ramping
  // early). The rebound's ramp crosses -C inside the start's fast-down window: fast-down anchors on an early stamp and
  // discards the slopes, but the start-up kept its clocks, so it ended at ready on the median of the rebound's 8 short
  // slopes: the period 640 ppm short, a same-sign run, and every Step restoring that period (on the rig: 2 re-anchors
  // and 206 outliers 1.9 s after the tap's start, then one Step every 1.2 s for 170 s; this replica: the same counts).
  Line l;
  l.rate = 44100.0;
  std::vector<Cycle> cs = l.make(l.cyclesIn(200.0));
  const int k0 = int(0.5 * l.rate / l.frames);
  latePeriod(cs, k0, 32, 2'300'000.0);
  reboundPeriod(cs, k0 + 32, 32, 640.0);
  TimelineFilter f;
  Restarts r;
  const Trace t = runWithRestarts(f, cs, l.rate, r);
  using R = TimelineFilter::Restart;
  REQUIRE(r.seen.size() >= 2);
  CHECK(r.seen[0] == R::Start);
  CHECK(r.seen[1] == R::FastDown);                      // the rebound's ramp inside the start's window
  CHECK(double(r.at[1]) * l.frames / l.rate < 0.9);
  CHECK(f.largeOutliers() == 32);                       // the late period, as on the rig
  MESSAGE("re-anchors " << f.reanchors() << ", outliers " << f.outliers() << ", final scalar "
                        << (t.scalar.back() - 1.0) * 1e6 << " ppm");
  // The start-up must not hand over a period taken from one HAL anchor period: at most one Step corrects it, and nothing
  // is published (ready) while the restarted start-up's provisional median carries the line (Codex on 7c036f0 #2: ready
  // at 1 s on -640 ppm, 0.637 ms early before the Step).
  CHECK(f.reanchors() <= 2);
  size_t ready = 0;
  while (ready < t.ready.size() && !t.ready[ready]) ++ready;
  REQUIRE(ready < t.ready.size());
  CHECK(maxAbs(t.err, ready) < 60'000.0);
  CHECK(double(ready) * l.frames / l.rate < 3.0 + double(l.frames) / l.rate);
  CHECK(std::fabs(t.scalar.back() - 1.0) < 1e-6);
}

TEST_CASE("Gate D rerun: a period wrong by 200, 650 or 999 ppm either way is corrected at the second same-sign Step") {
  // The device's true rate moves after the start-up (the filter's period is then wrong by that much): beyond about
  // 140 ppm the loop's clamped transient exceeds C, the run passes kStepSeconds and the Step restores the run's period.
  // Before the fix that period came back at every Step (650 ppm: a Step every 1.2 s for about 170 s); now the second
  // same-sign Step within kChordSeconds takes the period from the chord of the two raw anchor stamps.
  for (const double rate : {44100.0, 48000.0}) {
    for (const uint32_t frames : {64u, 256u}) {
      for (const double ppm : {200.0, -200.0, 650.0, -650.0, 999.0, -999.0}) {
        CAPTURE(rate);
        CAPTURE(frames);
        CAPTURE(ppm);
        Line l;
        l.rate = rate;
        l.frames = frames;
        std::vector<Cycle> cs = l.make(l.cyclesIn(40.0));
        rateStep(cs, l.cyclesIn(5.0), ppm, l);
        TimelineFilter f;
        Restarts r;
        const Trace t = runWithRestarts(f, cs, l.rate, r);
        using R = TimelineFilter::Restart;
        // A period too short (ppm > 0: the line early, positive runs): Step, then the chord at the second Step. Too
        // long (negative runs): each Step's window sees the next negative ramp cross -C first, so a fast-down follows
        // the Step and the next chord starts at its stamp.
        const std::vector<R> want = ppm > 0.0 ? std::vector<R>{R::Start, R::Step, R::Step}
                                              : std::vector<R>{R::Start, R::Step, R::FastDown, R::Step};
        CHECK(r.seen == want);
        CHECK(f.reanchors() == uint32_t(want.size() - 1));
        REQUIRE(!r.at.empty());
        CHECK(maxAbs(t.err, r.at.back()) < 60'000.0);             // on the true line from the chord's Step on
        CHECK(std::fabs(t.scalar.back() - (1.0 + ppm * 1e-6)) < 1e-6);
      }
    }
  }
}

TEST_CASE("Gate D rerun: a rate change beyond the slope gate is not chased silently: the Steps go on and show") {
  // 1500 ppm is outside kStartSlopeGate (a HAL step, never a clock): the chord is refused and the Step restores the run's
  // period, so the loop Steps about every 1.1 s (reanchors() keeps moving, liveReanchors on the status) while its
  // in-clamp pushes learn the period slowly; the line is never silently wrong.
  for (const double ppm : {1500.0, -1500.0}) {
    CAPTURE(ppm);
    Line l;
    l.rate = 44100.0;
    std::vector<Cycle> cs = l.make(l.cyclesIn(25.0));
    rateStep(cs, l.cyclesIn(5.0), ppm, l);
    TimelineFilter f;
    Restarts r;
    const Trace t = runWithRestarts(f, cs, l.rate, r);
    CHECK(f.reanchors() >= 15);   // 20 s at about one Step per 1.1-1.2 s (negative runs: each followed by a fast-down)
    for (size_t i = 1; i < r.seen.size(); ++i)
      CHECK((r.seen[i] == TimelineFilter::Restart::Step || r.seen[i] == TimelineFilter::Restart::FastDown));
    CHECK(std::fabs(t.scalar.back() - 1.0) < timeline::kStartSlopeGate);   // no chord beyond the gate was adopted
  }
}

TEST_CASE("Gate D rerun: genuine host steps restore the run's period and adopt no chord") {
  // A single true step (no chord: there is no earlier Step), two same-sign steps further apart than kChordSeconds, and
  // two steps of opposite sign close together: each Step restores the period from before its run, exactly (the -1 ms
  // step 0.5 s after the first Step falls in its fast-down window: a fast-down, which keeps the period).
  struct Case { double at1, d1, at2, d2; };
  for (const Case c : {Case{2.0, 1'000'000.0, 0.0, 0.0}, Case{2.0, 1'000'000.0, 6.5, 1'000'000.0},
                       Case{2.0, -1'000'000.0, 6.5, -1'000'000.0}, Case{2.0, 1'000'000.0, 3.5, -1'000'000.0}}) {
    CAPTURE(c.at2);
    CAPTURE(c.d2);
    Line l;
    l.scalar = 1.00005;
    std::vector<Cycle> cs = l.make(l.cyclesIn(12.0));
    for (size_t k = size_t(l.cyclesIn(c.at1)); k < cs.size(); ++k) cs[k].truth += c.d1;
    if (c.d2 != 0.0)
      for (size_t k = size_t(l.cyclesIn(c.at2)); k < cs.size(); ++k) cs[k].truth += c.d2;
    TimelineFilter f;
    Restarts r;
    const Trace t = runWithRestarts(f, cs, l.rate, r);
    CHECK(f.reanchors() == (c.d2 != 0.0 ? 2u : 1u));
    for (size_t i = 1; i < r.at.size(); ++i) {
      if (r.seen[i] == TimelineFilter::Restart::FastDown) {
        CHECK(c.d2 < 0.0);
        CHECK(t.scalar[r.at[i]] == t.scalar[r.at[i] - 1]);
        continue;
      }
      CHECK(r.seen[i] == TimelineFilter::Restart::Step);
      CHECK(t.scalar[r.at[i]] == t.scalar[r.at[i] - 1 - size_t(timeline::kStepSeconds * l.rate / l.frames)]);
    }
    CHECK(maxAbs(t.err, r.at.back()) < 2'000.0);
    CHECK(std::fabs(t.scalar.back() - l.scalar) < 2e-7);
  }
}

TEST_CASE("Gate D rerun: Clarett late anchor periods (the HAL scalar corrupted for one anchor period) leave the period") {
  // After ready: late periods of 2 ms, 300 us and 80 us, each with the HAL's scalar jump (D / 3.6 s) and ramp. The
  // filter never uses the scalar; the clamped pushes move the period by a few ppm at most and the loop pulls it back.
  for (const double rate : {44100.0, 48000.0}) {
    CAPTURE(rate);
    Line l;
    l.rate = rate;
    l.scalar = 0.99998;
    std::vector<Cycle> cs = l.make(l.cyclesIn(30.0));
    latePeriod(cs, l.cyclesIn(3.0), 32, 2'000'000.0);
    latePeriod(cs, l.cyclesIn(10.0), 32, 300'000.0);
    latePeriod(cs, l.cyclesIn(17.0), 32, 80'000.0);
    TimelineFilter f;
    const Trace t = run(f, cs, l.rate);
    CHECK(f.reanchors() == 0);
    double worst = 0.0;
    for (size_t k = size_t(l.cyclesIn(2.0)); k < t.scalar.size(); ++k) worst = std::fmax(worst, std::fabs(t.scalar[k] - l.scalar));
    CHECK(worst < 10e-6);
    CHECK(std::fabs(t.scalar.back() - l.scalar) < 1e-6);
  }
}

TEST_CASE("Gate D rerun: a late anchor period at a looped Step's anchor delays the chord's correction, never holds it") {
  // The chord is taken between two raw stamps; one inside a late period skews it by D / span. A 300 us late period
  // around the second Step's anchor: that chord (about 250 ppm off) or a refusal, then the next same-sign pair corrects.
  for (const double d : {300'000.0, 2'000'000.0}) {
    CAPTURE(d);
    Line l;
    l.rate = 44100.0;
    std::vector<Cycle> base = l.make(l.cyclesIn(40.0));
    rateStep(base, l.cyclesIn(5.0), 650.0, l);
    TimelineFilter probe;
    Restarts pr;
    runWithRestarts(probe, base, l.rate, pr);
    REQUIRE(pr.at.size() >= 3);
    std::vector<Cycle> cs = base;
    latePeriod(cs, int(pr.at[2]) - 10, 32, d);   // the second Step's anchor stamp is 10 cycles into it
    TimelineFilter f;
    Restarts r;
    const Trace t = runWithRestarts(f, cs, l.rate, r);
    CHECK(f.reanchors() <= 6);
    CHECK(maxAbs(t.err, size_t(l.cyclesIn(20.0))) < 60'000.0);
    CHECK(std::fabs(t.scalar.back() - 1.00065) < 2e-6);
  }
}

TEST_CASE("Codex on 7c036f0 #1: close genuine host steps are never taken for a period error (no chord without slope evidence)") {
  // 44.1 kHz / 256 frames, sample times continuous. Same-sign +-1 ms host steps 1.5 s apart (the second Step's anchor
  // chord carries the second step: about 668 ppm), opposite-sign steps 2.2 s apart, and a step, a dropout (a sample-time
  // break, or timestamps missing for 10 cycles) and another same-sign step. The run before each Step is flat after its
  // jump (its own raw stamps' slope is the device's), so the chord is never corroborated: each Step restores the period
  // from before its run, exactly, as before the chord rule (the old code: within 35 ns).
  struct Case { double at1, d1, at2, d2; int dropout; };   // dropout: 0 none, 1 a break at 3.3 s, 2 a gap at 3.3 s
  for (const Case c : {Case{2.0, 1'000'000.0, 3.5, 1'000'000.0, 0}, Case{2.0, -1'000'000.0, 3.5, -1'000'000.0, 0},
                       Case{2.0, 1'000'000.0, 4.2, -1'000'000.0, 0}, Case{2.0, -1'000'000.0, 4.2, 1'000'000.0, 0},
                       Case{2.0, 1'000'000.0, 4.0, 1'000'000.0, 1}, Case{2.0, 1'000'000.0, 3.8, 1'000'000.0, 2}}) {
    CAPTURE(c.d1);
    CAPTURE(c.at2);
    CAPTURE(c.d2);
    CAPTURE(c.dropout);
    Line l;
    l.rate = 44100.0;
    l.scalar = 1.00002;
    std::vector<Cycle> cs = l.make(l.cyclesIn(12.0));
    for (size_t k = size_t(l.cyclesIn(c.at1)); k < cs.size(); ++k) cs[k].truth += c.d1;
    for (size_t k = size_t(l.cyclesIn(c.at2)); k < cs.size(); ++k) cs[k].truth += c.d2;
    const size_t drop = size_t(l.cyclesIn(3.3));
    if (c.dropout == 1)
      for (size_t k = drop; k < cs.size(); ++k) { cs[k].sample += 48; cs[k].truth += 48.0 * l.npf(); }
    TimelineFilter f;
    Restarts r;
    Trace t;
    for (size_t k = 0; k < cs.size(); ++k) {
      if (c.dropout == 2 && k >= drop && k < drop + 10) {
        f.gap(cs[k].frames);
        t.err.push_back(0.0);
        t.scalar.push_back(t.scalar.back());
        t.reanchors.push_back(f.reanchors());
        t.ready.push_back(true);
        continue;
      }
      const uint32_t lines = f.lines();
      const TimelineOutput o = f.update(inputOf(cs[k], l.rate));
      if (f.lines() != lines) { r.seen.push_back(f.lastRestart()); r.at.push_back(k); }
      t.err.push_back(double(int64_t(o.hostNanos - kH0)) - cs[k].truth);
      t.scalar.push_back(o.rateScalar);
      t.reanchors.push_back(f.reanchors());
      t.ready.push_back(o.ready);
    }
    CHECK(f.reanchors() == (c.dropout == 1 ? 3u : 2u));
    for (size_t i = 1; i < r.at.size(); ++i) {
      if (r.seen[i] == TimelineFilter::Restart::Break) continue;
      if (r.seen[i] == TimelineFilter::Restart::FastDown) {   // -1 ms 0.5 s after a negative Step: in its window
        CHECK((c.d1 < 0.0 && c.d2 < 0.0 && c.at2 - c.at1 < 2.0));
        CHECK(t.scalar[r.at[i]] == t.scalar[r.at[i] - 1]);      // a fast-down keeps the period
        continue;
      }
      CHECK(r.seen[i] == TimelineFilter::Restart::Step);
      CHECK(t.scalar[r.at[i]] == t.scalar[r.at[i] - 1 - size_t(timeline::kStepSeconds * l.rate / l.frames)]);
    }
    CHECK(maxAbs(t.err, r.at.back()) < 2'000.0);
    CHECK(std::fabs(t.scalar.back() - l.scalar) < 2e-7);
  }
}

TEST_CASE("Codex on 7c036f0 #2: time to ready at 64/256/2048 frames and 44.1/48/96 kHz, with and without a start-up fast-down") {
  // A clean start is ready after 1 s, as ever. A start on a 2 ms late period that ends inside the start's fast-down
  // window (as late as the window allows) restarts the start-up at the fast-down; ready waits for the restarted
  // start-up to end: 1 s of it with slopes covering kStartCoverFrames, or 2 s of it at most. Worst case: the window's
  // 1 s + 2 s, plus one cycle. From ready on the line is within 60 us.
  for (const double rate : {44100.0, 48000.0, 96000.0}) {
    for (const uint32_t frames : {64u, 256u, 2048u}) {
      CAPTURE(rate);
      CAPTURE(frames);
      Line l;
      l.rate = rate;
      l.frames = frames;
      l.scalar = 1.00003;
      const double cycle = double(frames) / rate;
      double readyAt[2]{};
      for (int late = 0; late < 2; ++late) {
        std::vector<Cycle> cs = l.make(l.cyclesIn(6.0));
        if (late) latePeriod(cs, 0, int(0.95 * rate / frames), 2'000'000.0);   // its step back at <= 0.95 s
        TimelineFilter f;
        const Trace t = run(f, cs, l.rate);
        size_t ready = 0;
        while (ready < t.ready.size() && !t.ready[ready]) ++ready;
        REQUIRE(ready < t.ready.size());
        readyAt[late] = double(ready + 1) * cycle;   // the end of the first ready cycle
        CHECK(maxAbs(t.err, ready) < 60'000.0);
      }
      CHECK(readyAt[0] <= timeline::kReadySeconds + cycle);
      CHECK(readyAt[1] <= timeline::kFastDownSeconds + 2.0 * timeline::kReadySeconds + cycle);
      MESSAGE("rate " << rate << ", " << frames << " frames: ready at " << readyAt[0] << " s; after a fast-down at "
                      << int(0.95 * rate / frames) * cycle << " s: " << readyAt[1] << " s");
    }
  }
}


TEST_CASE("Codex on 1b9c24f #1: a gap that closes a break's window unused during a restarted start-up restarts the warm-up") {
  // 44.1 kHz / 256 frames: the start 2 ms late until 0.8 s (fast-down at the step back restarts the start-up), a second
  // 2 ms late period from 1.25 s with a sample-time break inside it at 1.3 s (the break anchors on a late stamp and opens
  // a window), timestamps missing from 1.4 s to 2.5 s (the window closes unused inside the gap). readyFrames_ had passed
  // 1 s, so the old guard did not restart the warm-up: ready at 2.897 s, 1.960 ms late until a Step at 3.5 s. "Before
  // ready" is now the filter's own ready (the start-up included); the error is checked from the first ready output.
  Line l;
  l.rate = 44100.0;
  std::vector<Cycle> cs = l.make(l.cyclesIn(8.0));
  latePeriod(cs, 0, l.cyclesIn(0.8), 2'000'000.0);
  latePeriod(cs, l.cyclesIn(1.25), 32, 2'000'000.0);
  for (size_t k = size_t(l.cyclesIn(1.3)); k < cs.size(); ++k) { cs[k].sample += 48; cs[k].truth += 48.0 * l.npf(); }
  const size_t g0 = size_t(l.cyclesIn(1.4)), g1 = size_t(l.cyclesIn(2.5));
  TimelineFilter f;
  size_t ready = 0;
  bool seen = false;
  double worst = 0.0;
  for (size_t k = 0; k < cs.size(); ++k) {
    if (k >= g0 && k < g1) { f.gap(cs[k].frames); continue; }
    const TimelineOutput o = f.update(inputOf(cs[k], l.rate));
    if (o.ready && !seen) { seen = true; ready = k; }
    if (o.ready) worst = std::fmax(worst, std::fabs(double(int64_t(o.hostNanos - kH0)) - cs[k].truth));
  }
  REQUIRE(seen);
  CHECK(worst < 60'000.0);
  MESSAGE("first ready at " << double(ready + 1) * l.frames / l.rate << " s; worst from it " << worst / 1000.0 << " us; "
                            << f.reanchors() << " re-anchors");
}
