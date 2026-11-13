#include "rackbridge/clock_generator.h"
#include <algorithm>
#include <cmath>

namespace rackbridge {

void ClockGenerator::setConfig(const ClockConfig& c) noexcept RB_NONBLOCKING {
  const bool rateChanged = c.rate != cfg_.rate;
  cfg_ = c;
  // Re-express the tick counter in the new rate, so a rate change mid-run neither stalls nor bursts.
  if (rateChanged && haveTransport_ && wasRunning_ && haveSample_)
    lastTick_ = int64_t(std::floor(beatAt(lastSample_) * double(cfg_.rate) + 1e-9));
}

double ClockGenerator::beatAt(int64_t s) const noexcept RB_NONBLOCKING {
  return t_.ppq + double(s - t_.atSample) * t_.tempo / (60.0 * t_.sampleRate);
}

double ClockGenerator::framesPerTick() const noexcept RB_NONBLOCKING {
  return 60.0 * t_.sampleRate / (t_.tempo * double(cfg_.rate));
}

int32_t ClockGenerator::effectivePulseWidth() const noexcept RB_NONBLOCKING {
  // A pulse and its gap must fit inside one tick with a frame to spare, or owed pulses never drain: at
  // exactly half a tick, pulse + gap equals the tick period and every forward correction piles up.
  const double cap = std::floor((framesPerTick() - 1.0) / 2.0);
  return int32_t(std::max(1.0, std::min(double(cfg_.pulseWidthFrames), cap)));
}

// Drops the owed pulses and the pulse in flight. lastFall_ stays: at() turns a pulse that was high into a
// fall (and a full gap) when it finds no pulse in flight, and an old fall only lets the next rise come sooner.
void ClockGenerator::clearPulses() noexcept RB_NONBLOCKING {
  pending_ = 0;
  pulseStart_ = kNever;
}

// A reset due at s. If the reset was high at the previous sample it is cut: it falls at s and rises one
// width later, like a cut clock pulse. A rise already scheduled in the future is kept.
void ClockGenerator::fireReset(int64_t s) noexcept RB_NONBLOCKING {
  if (lastResetHigh_) resetStart_ = s + effectivePulseWidth();
  else if (resetStart_ == kNever || resetStart_ <= s) resetStart_ = s;
}

void ClockGenerator::stop() noexcept RB_NONBLOCKING {
  t_.running = false;
  wasRunning_ = false;
  resetPending_ = false;
  clearPulses();
  resetStart_ = kNever;
}

bool ClockGenerator::domainOk(const TransportState& t) noexcept RB_NONBLOCKING {
  return t.tempo >= kMinTempo && t.tempo <= kMaxTempo &&
         t.sampleRate >= kMinSampleRate && t.sampleRate <= kMaxSampleRate &&
         std::fabs(t.ppq) <= 1e12 &&
         t.atSample <= kMaxSampleMagnitude && t.atSample >= -kMaxSampleMagnitude;
}

bool ClockGenerator::onTransport(const TransportState& t) noexcept RB_NONBLOCKING {
  // A stop is accepted whatever its numeric fields say: it needs none of them, and refusing it would
  // leave the clock running on a producer that is telling us to stop. The previous numbers are kept.
  if (!t.running) {
    if (domainOk(t)) { t_ = t; haveTransport_ = true; }
    stop();   // a stop takes effect here, not in at(): a stop and a start in the same frame must still restart
    return true;
  }
  // A bad producer must not poison the divisions, the beat extrapolation or its int64 conversions (see
  // the operating domain in the header). Written so that NaN fails every check.
  if (!domainOk(t)) return false;
  const double ppqn = double(cfg_.rate);
  if (haveTransport_ && t_.running && t.running) {
    // Jitter tolerance: only a real jump (loop, seek: 1/32 note or more) re-anchors the tick counter,
    // drops the pulse in flight and resets. A smaller discrepancy just moves the phase; the monotonic
    // counter keeps a tick from firing twice, and every skipped tick is owed a pulse.
    const double expected = beatAt(t.atSample);
    if (std::fabs(t.ppq - expected) >= kJumpBeats - 1e-9) {
      pendingJumpBeats_ = t.ppq - expected;   // M7 Task 12d
      lastTick_ = int64_t(std::ceil(t.ppq * ppqn - 1e-9)) - 1;
      clearPulses();   // a pulse in flight is cut: the next at() makes it fall and starts a full gap
      resetPending_ = true;
    }
  }
  t_ = t;
  haveTransport_ = true;
  return true;
}

ClockOutputs ClockGenerator::at(int64_t s) noexcept RB_NONBLOCKING {
  ClockOutputs o;
  if (!haveTransport_) return o;
  lastSample_ = s;
  haveSample_ = true;
  const double ppqn = double(cfg_.rate);
  if (t_.running && !wasRunning_) {
    wasRunning_ = true;
    ++starts_;   // M7 Task 12d
    fireReset(s);
    // Same rule as a jump: the tick at or after the anchor fires, late if the anchor is in the past.
    lastTick_ = int64_t(std::ceil(t_.ppq * ppqn - 1e-9)) - 1;
    clearPulses();
  } else if (t_.running && resetPending_) {
    ++jumps_;   // M7 Task 12d
    lastJumpBeats_ = pendingJumpBeats_;
    fireReset(s);
  }
  resetPending_ = false;
  o.run = t_.running;
  if (t_.running) {
    const int64_t tick = int64_t(std::floor(beatAt(s) * ppqn + 1e-9));
    if (tick > lastTick_) {
      if (tick - lastTick_ > kMaxPending - pending_) {
        // More owed pulses than the cap: a jump (an anchor far in the past, or corrections the pulse train
        // cannot drain). Drop the debt and the pulse in flight, fire this tick once, reset.
        ++jumps_;   // M7 Task 12d
        lastJumpBeats_ = double(tick - lastTick_) / ppqn;
        clearPulses();
        lastTick_ = tick - 1;
        fireReset(s);
      }
      pending_ += int32_t(tick - lastTick_);
      lastTick_ = tick;
    }
    const int32_t width = effectivePulseWidth();
    // High at the last sample but no pulse in flight: a jump, an overflow or a stop and start cut it. It
    // falls here, and the next rise waits a full width.
    if (pulseStart_ == kNever && lastClockHigh_) lastFall_ = s;
    if (pulseStart_ != kNever && s >= pulseStart_ + width) { pulseStart_ = kNever; lastFall_ = s; }
    if (pulseStart_ == kNever && pending_ > 0 && (lastFall_ == kNever || s >= lastFall_ + width)) {
      pulseStart_ = s;
      --pending_;
    }
    o.clock = pulseStart_ != kNever;
  } else if (lastClockHigh_) {
    lastFall_ = s;   // a stop cut the pulse
  }
  o.reset = high(s, resetStart_, effectivePulseWidth());
  lastClockHigh_ = o.clock;
  lastResetHigh_ = o.reset;
  return o;
}

}  // namespace rackbridge
