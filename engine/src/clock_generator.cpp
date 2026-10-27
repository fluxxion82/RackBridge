#include "rackbridge/clock_generator.h"
#include <algorithm>
#include <cmath>

namespace rackbridge {

void ClockGenerator::setConfig(const ClockConfig& c) {
  const bool rateChanged = c.rate != cfg_.rate;
  cfg_ = c;
  // Re-express the tick counter in the new rate, so a rate change mid-run neither stalls nor bursts.
  if (rateChanged && haveTransport_ && wasRunning_ && lastSample_ >= 0)
    lastTick_ = int64_t(std::floor(beatAt(lastSample_) * double(cfg_.rate) + 1e-9));
}

double ClockGenerator::beatAt(int64_t s) const {
  return t_.ppq + double(s - t_.atSample) * t_.tempo / (60.0 * t_.sampleRate);
}

double ClockGenerator::framesPerTick() const {
  return 60.0 * t_.sampleRate / (t_.tempo * double(cfg_.rate));
}

int32_t ClockGenerator::effectivePulseWidth() const {
  const double half = std::floor(framesPerTick() / 2.0);
  return int32_t(std::max(1.0, std::min(double(cfg_.pulseWidthFrames), half)));
}

void ClockGenerator::onTransport(const TransportState& t) {
  if (t.sampleRate <= 0.0 || t.tempo <= 0.0) return;   // a bad producer must not poison the divisions below
  const double ppqn = double(cfg_.rate);
  if (haveTransport_ && t_.running && t.running) {
    // Jitter tolerance: only a real jump (loop, seek) re-anchors the tick counter, drops the pulse in
    // flight and resets. A discrepancy within kJumpBeats just moves the phase; the monotonic counter
    // keeps a tick from firing twice, and a skipped tick fires once at the next sample.
    const double expected = beatAt(t.atSample);
    if (std::fabs(t.ppq - expected) > kJumpBeats) {
      lastTick_ = int64_t(std::ceil(t.ppq * ppqn - 1e-9)) - 1;
      pulseStart_ = kNever;
      resetPending_ = true;
    }
  }
  t_ = t;
  haveTransport_ = true;
  // A stop takes effect here, not in at(): a stop and a start applied in the same frame must still restart.
  if (!t.running) { wasRunning_ = false; resetPending_ = false; pulseStart_ = kNever; resetStart_ = kNever; }
}

ClockOutputs ClockGenerator::at(int64_t s) {
  ClockOutputs o;
  if (!haveTransport_) return o;
  lastSample_ = s;
  const double ppqn = double(cfg_.rate);
  if (t_.running && !wasRunning_) {
    wasRunning_ = true;
    resetStart_ = s;
    lastTick_ = int64_t(std::ceil(beatAt(s) * ppqn - 1e-9)) - 1;
  } else if (t_.running && resetPending_) {
    resetStart_ = s;
  }
  resetPending_ = false;
  o.run = t_.running;
  if (t_.running) {
    const int64_t tick = int64_t(std::floor(beatAt(s) * ppqn + 1e-9));
    if (tick > lastTick_) { lastTick_ = tick; pulseStart_ = s; }
    o.clock = high(s, pulseStart_, effectivePulseWidth());
  }
  o.reset = high(s, resetStart_, effectivePulseWidth());
  return o;
}

}  // namespace rackbridge
