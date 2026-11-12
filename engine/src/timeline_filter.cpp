#include "rackbridge/timeline_filter.h"
#include <cmath>

namespace rackbridge {

using namespace timeline;

void TimelineFilter::start(const TimelineInput& in) noexcept RB_NONBLOCKING {
  period_ = 1e9 / in.rate;   // nominal: the HAL scalar is never trusted (v9.1)
  rate_ = in.rate;
  valid_ = true;
  readyFrames_ = 0;
  starting_ = true;
  startFrames_ = 0;
  slopeCount_ = 0;
  slopeNext_ = 0;
  slopeFrames_ = 0;
  chordBase_ = false;        // a new start forgets the previous Step
  fastFrames_ = 0;           // the fast-down window opens
  anchor(in);
}

void TimelineFilter::anchor(const TimelineInput& in) noexcept RB_NONBLOCKING {
  ++lines_;   // phase D fixes D: a new line (start or re-anchor)
  sample_ = in.sample;
  hostBase_ = in.hostNanos;
  frac_ = 0.0;
  nextSample_ = in.sample + int64_t(in.frames);
  runFrames_ = 0;
  runSign_ = 0;
  prevClean_ = true;         // the raw stamp the line now starts at
  prevHost_ = in.hostNanos;
  prevFrames_ = int64_t(in.frames);
}

void TimelineFilter::takeSlope(const TimelineInput& in) noexcept RB_NONBLOCKING {
  const double slope = double(int64_t(in.hostNanos - prevHost_)) / double(prevFrames_);
  const double nominal = 1e9 / in.rate;
  if (!(std::fabs(slope - nominal) <= kStartSlopeGate * nominal)) return;   // a HAL step, never a clock
  slopes_[size_t(slopeNext_)] = slope;
  slopeNext_ = (slopeNext_ + 1) % kMaxStartSlopes;
  if (slopeCount_ < kMaxStartSlopes) ++slopeCount_;
  if (slopeFrames_ < kStartCoverFrames) slopeFrames_ += prevFrames_;
}

double TimelineFilter::medianSlope() noexcept RB_NONBLOCKING {
  const int n = slopeCount_;
  for (int i = 0; i < n; ++i) scratch_[size_t(i)] = slopes_[size_t(i)];
  const int k = n / 2;
  int lo = 0, hi = n - 1;
  while (lo < hi) {   // quickselect (Hoare partition, middle pivot), no recursion, no allocation
    const double pivot = scratch_[size_t((lo + hi) / 2)];
    int i = lo, j = hi;
    while (i <= j) {
      while (scratch_[size_t(i)] < pivot) ++i;
      while (scratch_[size_t(j)] > pivot) --j;
      if (i <= j) {
        const double t = scratch_[size_t(i)];
        scratch_[size_t(i)] = scratch_[size_t(j)];
        scratch_[size_t(j)] = t;
        ++i;
        --j;
      }
    }
    if (k <= j) hi = j;
    else if (k >= i) lo = i;
    else break;
  }
  return scratch_[size_t(k)];
}

// Codex on 7c036f0 #2, 1b9c24f #1: the one notion of ready (the output's flag and the gap rule's "before ready"):
// kReadySeconds of cycles and the start-up handed over, never on a provisional median.
bool TimelineFilter::readyNow(double rate) const noexcept RB_NONBLOCKING {
  return double(readyFrames_) >= kReadySeconds * rate && !starting_;
}

TimelineOutput TimelineFilter::output(double rate) const noexcept RB_NONBLOCKING {
  TimelineOutput o;
  o.hostNanos = hostBase_ + (frac_ >= 0.5 ? 1u : 0u);
  o.rateScalar = period_ * rate / 1e9;
  o.ready = readyNow(rate);
  o.filtered = true;
  return o;
}

TimelineOutput TimelineFilter::update(const TimelineInput& in) noexcept RB_NONBLOCKING {
  if (!(std::isfinite(in.rate) && in.rate > 0.0) || in.frames == 0) {
    TimelineOutput o;   // passed through, the state untouched
    o.hostNanos = in.hostNanos;
    o.rateScalar = in.rateScalar;
    return o;
  }
  const int64_t frames = int64_t(in.frames);
  const double rate = in.rate;
  // Every valid cycle counts towards ready, the start-up and the fast-down window (whichever path it takes below).
  const auto account = [&]() noexcept RB_NONBLOCKING {
    if (double(readyFrames_) < kReadySeconds * rate) readyFrames_ += frames;
    if (double(startFrames_) < 2.0 * kReadySeconds * rate) startFrames_ += frames;
    if (fastFrames_ >= 0) {
      fastFrames_ += frames;
      if (double(fastFrames_) > kFastDownSeconds * rate) fastFrames_ = -1;   // closed
    }
    // Gate D rerun: kReadySeconds of the start-up's own clock (restarted by a fast-down during it; the same as ready's
    // otherwise) and slopes covering kStartCoverFrames, or twice that clock at most.
    if (starting_ && ((double(startFrames_) >= kReadySeconds * rate && slopeCount_ >= kMinStartSlopes &&
                       slopeFrames_ >= kStartCoverFrames) ||
                      double(startFrames_) >= 2.0 * kReadySeconds * rate))
      starting_ = false;   // the type-2 loop carries the period from here
  };

  if (!valid_ || rate != rate_) {   // the first cycle, or a new rate: a new start
    if (valid_) ++reanchors_;
    const bool newRate = valid_;
    start(in);
    lastRestart_ = newRate ? Restart::Rate : Restart::Start;
    account();
    return output(rate);
  }
  if (in.sample != nextSample_) {   // a sample-time discontinuity: host time stays on the line, so keep the period
    ++reanchors_;
    anchor(in);
    lastRestart_ = Restart::Break;
    chordBase_ = false;   // Gate D rerun: a break forgets the previous Step
    fastFrames_ = 0;   // v9.2: the break may fall inside a late period (a HAL clock-model restart): a one-shot window
    account();         // (phase D fixes: opened at this cycle's start, so its frames count, as after a start)
    return output(rate);
  }

  // The prediction and its error, relative to hostBase_ (the difference of two host times is exact in int64).
  const double pred = frac_ + double(in.sample - sample_) * period_;
  const double e = double(int64_t(in.hostNanos - hostBase_)) - pred;
  const bool out = std::fabs(e) > kClampNanos;
  const int sign = e > 0.0 ? 1 : -1;
  if (out) {
    ++outliers_;
    if (std::fabs(e) > kLargeOutlierNanos) ++largeOutliers_;
    if (sign == runSign_) {
      runFrames_ += frames;
    } else {
      runFrames_ = frames;
      runSign_ = sign;
      runPeriod_ = period_;   // the period before this run's clamped pushes
      runSample_ = in.sample;   // Codex on 7c036f0 #1: the run's first raw stamp
      runHost_ = in.hostNanos;
    }
  } else {
    runFrames_ = 0;
    runSign_ = 0;
  }
  // Phase D fixes (Codex gate D1 #3): the window is judged at this cycle's start (the span since it opened, gaps
  // included); `ready` counts to the end of the cycles seen. So a late period that ends within the window is corrected
  // at its step back even when that cycle ends past it (8192-frame cycles: 853 ms of late stamps, step back at 1.024 s).
  const bool fast = e < -kClampNanos && fastFrames_ >= 0 && double(fastFrames_) <= kFastDownSeconds * rate;
  if (fast) {   // the line started on a late stamp: restart on this one; the window is spent (one-shot)
    if (starting_) {   // the slopes so far were the late period's ramp
      period_ = 1e9 / rate;
      slopeCount_ = 0;
      slopeNext_ = 0;
      slopeFrames_ = 0;
      startFrames_ = 0;   // Gate D rerun: the start-up begins again here, its clock with its slopes
    }
    ++reanchors_;
    anchor(in);
    lastRestart_ = Restart::FastDown;
    if (chordBase_) {   // Gate D rerun: this stamp corrected the previous Step's anchor; the next chord starts here
      chordSample_ = in.sample;
      chordHost_ = in.hostNanos;
    }
    account();
    fastFrames_ = -1;
    return output(rate);
  }
  if (double(runFrames_) > kStepSeconds * rate) {   // a true step: restore the period, open a fast-down window
    // Gate D rerun: the second same-sign Step within kChordSeconds may be a wrong period: the chord of the two raw anchor
    // stamps, refused beyond kStartSlopeGate of nominal, adopted only when the run's own slope agrees (Codex on 7c036f0
    // #1: two close same-sign host steps make a chord too; their runs are flat).
    double period = runPeriod_;
    const int64_t span = in.sample - chordSample_;
    const int64_t runSpan = in.sample - runSample_;
    if (chordBase_ && runSign_ == chordSign_ && span > 0 && double(span) <= kChordSeconds * rate && runSpan > 0) {
      const double chord = double(int64_t(in.hostNanos - chordHost_)) / double(span);
      const double runSlope = double(int64_t(in.hostNanos - runHost_)) / double(runSpan);   // Codex on 7c036f0 #1
      const double nominal = 1e9 / rate;
      if (std::fabs(chord - nominal) <= kStartSlopeGate * nominal &&
          std::fabs(runSlope - chord) <= kChordAgreePpm * 1e-6 * nominal) {
        period = chord;
        starting_ = false;   // a measurement over a second and more: better than the start-up's median
      }
    }
    chordBase_ = true;
    chordSign_ = runSign_;
    chordSample_ = in.sample;
    chordHost_ = in.hostNanos;
    period_ = period;
    ++reanchors_;
    anchor(in);
    lastRestart_ = Restart::Step;
    fastFrames_ = 0;
    account();
    return output(rate);
  }

  if (starting_ && prevClean_ && !out) takeSlope(in);
  prevClean_ = !out;
  prevHost_ = in.hostNanos;
  prevFrames_ = frames;

  const double dt = double(frames) / rate;
  const double ec = e > kClampNanos ? kClampNanos : e < -kClampNanos ? -kClampNanos : e;
  const double g1 = 2.0 * dt / kTauSeconds;
  const double g2 = (dt / kTauSeconds) * (dt / kTauSeconds);
  const double filtered = pred + g1 * ec;   // relative to hostBase_
  if (starting_ && slopeCount_ >= kMinStartSlopes) period_ = medianSlope();
  else period_ += g2 * ec / double(frames);
  const double whole = std::floor(filtered);
  hostBase_ += uint64_t(int64_t(whole));   // modular: a negative whole moves the base back
  frac_ = filtered - whole;
  sample_ = in.sample;
  nextSample_ = in.sample + frames;
  account();
  return output(rate);
}

void TimelineFilter::gap(uint32_t frames) noexcept RB_NONBLOCKING {
  if (!valid_ || frames == 0) return;
  nextSample_ += int64_t(frames);   // the next prediction runs from sample_ on period_ across the gap
  prevClean_ = false;               // no start-up slope across it
  if (fastFrames_ >= 0) {           // the window is the time since it opened: the gap's frames count
    fastFrames_ += int64_t(frames);
    if (double(fastFrames_) > kFastDownSeconds * rate_) {
      fastFrames_ = -1;
      // Phase D fixes B, C (Codex fixD #6, fixD2 #2). The rule: before ready, any window that closes without having
      // been able to see a clean stamp restarts the warm-up. A gap is the only way a window closes unused before ready
      // (a window closed by valid cycles judged its last one first), whether it opened at the start or at a break.
      // The warm-up starts again at the next valid cycle (counters kept).
      if (!readyNow(rate_)) reset();   // Codex on 1b9c24f #1: the filter's ready, a restarted start-up included
    }
  }
}

void TimelineFilter::reset() noexcept RB_NONBLOCKING {
  valid_ = false;
  runFrames_ = 0;
  runSign_ = 0;
  readyFrames_ = 0;
  starting_ = false;
  fastFrames_ = -1;
}

const char* timelineRestartName(TimelineFilter::Restart r) noexcept {
  switch (r) {
    case TimelineFilter::Restart::None: return "none";
    case TimelineFilter::Restart::Start: return "start";
    case TimelineFilter::Restart::Rate: return "rate";
    case TimelineFilter::Restart::Break: return "break";
    case TimelineFilter::Restart::FastDown: return "fast-down";
    case TimelineFilter::Restart::Step: return "step";
  }
  return "?";
}

}  // namespace rackbridge
