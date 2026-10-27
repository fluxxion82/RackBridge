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

void ClockGenerator::clearPulses() {
  pending_ = 0;
  cutPulse_ = false;
  pulseStart_ = kNever;
  lastFall_ = kNever;
}

void ClockGenerator::onTransport(const TransportState& t) {
  // A bad producer must not poison the divisions and the beat extrapolation below.
  if (!(t.sampleRate > 0.0) || !(t.tempo > 0.0) || !std::isfinite(t.sampleRate) || !std::isfinite(t.tempo) ||
      !std::isfinite(t.ppq) || std::fabs(t.ppq) > 1e12)
    return;
  const double ppqn = double(cfg_.rate);
  if (haveTransport_ && t_.running && t.running) {
    // Jitter tolerance: only a real jump (loop, seek) re-anchors the tick counter, drops the pulse in
    // flight and resets. A discrepancy within kJumpBeats just moves the phase; the monotonic counter
    // keeps a tick from firing twice, and every skipped tick is owed a pulse.
    const double expected = beatAt(t.atSample);
    if (std::fabs(t.ppq - expected) > kJumpBeats) {
      lastTick_ = int64_t(std::ceil(t.ppq * ppqn - 1e-9)) - 1;
      const bool cut = pulseStart_ != kNever;
      clearPulses();
      cutPulse_ = cut;   // the cut pulse falls at the next at(), which starts a full gap
      resetPending_ = true;
    }
  }
  t_ = t;
  haveTransport_ = true;
  // A stop takes effect here, not in at(): a stop and a start applied in the same frame must still restart.
  if (!t.running) { wasRunning_ = false; resetPending_ = false; clearPulses(); resetStart_ = kNever; }
}

ClockOutputs ClockGenerator::at(int64_t s) {
  ClockOutputs o;
  if (!haveTransport_) return o;
  lastSample_ = s;
  const double ppqn = double(cfg_.rate);
  if (t_.running && !wasRunning_) {
    wasRunning_ = true;
    resetStart_ = s;
    // Same rule as a jump: the tick at or after the anchor fires, late if the anchor is in the past.
    lastTick_ = int64_t(std::ceil(t_.ppq * ppqn - 1e-9)) - 1;
    clearPulses();
  } else if (t_.running && resetPending_) {
    resetStart_ = s;
  }
  resetPending_ = false;
  o.run = t_.running;
  if (t_.running) {
    const int64_t tick = int64_t(std::floor(beatAt(s) * ppqn + 1e-9));
    if (tick > lastTick_) {
      pending_ = int32_t(std::min<int64_t>(int64_t(pending_) + std::min<int64_t>(tick - lastTick_, kMaxPending),
                                           kMaxPending));
      lastTick_ = tick;
    }
    const int32_t width = effectivePulseWidth();
    if (cutPulse_) { cutPulse_ = false; lastFall_ = s; }
    if (pulseStart_ != kNever && s >= pulseStart_ + width) { pulseStart_ = kNever; lastFall_ = s; }
    if (pulseStart_ == kNever && pending_ > 0 && (lastFall_ == kNever || s >= lastFall_ + width)) {
      pulseStart_ = s;
      --pending_;
    }
    o.clock = pulseStart_ != kNever;
  }
  o.reset = high(s, resetStart_, effectivePulseWidth());
  return o;
}

}  // namespace rackbridge
