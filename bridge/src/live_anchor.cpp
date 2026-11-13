#include "rackbridge/bridge/live_anchor.h"
#include <cstring>

namespace rackbridge::bridge {

namespace {
uint64_t bits(double d) noexcept RB_NONBLOCKING { uint64_t u; std::memcpy(&u, &d, sizeof u); return u; }
double unbits(uint64_t u) noexcept RB_NONBLOCKING { double d; std::memcpy(&d, &u, sizeof d); return d; }
}  // namespace

void LiveAnchorLock::write(const LiveCycle& c) noexcept RB_NONBLOCKING {
  const uint32_t v = seq_.load(std::memory_order_relaxed);
  seq_.store(v + 1, std::memory_order_relaxed);   // odd: a write is in flight
  std::atomic_thread_fence(std::memory_order_release);
  generation_.store(c.generation, std::memory_order_relaxed);
  startNanos_.store(c.startNanos, std::memory_order_relaxed);
  outputSample_.store(c.outputSample, std::memory_order_relaxed);
  outputHostNanos_.store(c.outputHostNanos, std::memory_order_relaxed);
  frames_.store(c.frames, std::memory_order_relaxed);
  rateBits_.store(bits(c.rate), std::memory_order_relaxed);
  scalarBits_.store(bits(c.rateScalar), std::memory_order_relaxed);
  breaks_.store(c.breaks, std::memory_order_relaxed);
  gaps_.store(c.gaps, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  seq_.store(v + 2, std::memory_order_relaxed);
}

void LiveAnchorLock::invalidate() noexcept RB_NONBLOCKING {
  LiveCycle c;   // the writer role is the caller's, so nothing is mid-write: relaxed loads are a consistent read
  c.startNanos = startNanos_.load(std::memory_order_relaxed);
  c.outputSample = outputSample_.load(std::memory_order_relaxed);
  c.outputHostNanos = outputHostNanos_.load(std::memory_order_relaxed);
  c.frames = frames_.load(std::memory_order_relaxed);
  c.rate = unbits(rateBits_.load(std::memory_order_relaxed));
  c.rateScalar = unbits(scalarBits_.load(std::memory_order_relaxed));
  c.breaks = breaks_.load(std::memory_order_relaxed);
  c.gaps = gaps_.load(std::memory_order_relaxed);
  c.generation = 0;
  write(c);
}

bool LiveAnchorLock::tryRead(LiveCycle& out, int maxSpins) const noexcept RB_NONBLOCKING {
  for (int spin = 0; spin < maxSpins; ++spin) {
    const uint32_t a = seq_.load(std::memory_order_acquire);
    if (a & 1u) continue;
    LiveCycle c;
    c.generation = generation_.load(std::memory_order_relaxed);
    c.startNanos = startNanos_.load(std::memory_order_relaxed);
    c.outputSample = outputSample_.load(std::memory_order_relaxed);
    c.outputHostNanos = outputHostNanos_.load(std::memory_order_relaxed);
    c.frames = frames_.load(std::memory_order_relaxed);
    c.rate = unbits(rateBits_.load(std::memory_order_relaxed));
    c.rateScalar = unbits(scalarBits_.load(std::memory_order_relaxed));
    c.breaks = breaks_.load(std::memory_order_relaxed);
    c.gaps = gaps_.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (seq_.load(std::memory_order_relaxed) == a) { out = c; return true; }
  }
  return false;
}

bool TapPublisher::publish(const CycleInfo& c, uint32_t generation) noexcept RB_NONBLOCKING {
  if (generation != generation_) {   // a new tap start: a new timeline
    filter_.reset();
    generation_ = generation;
    lastReturn_ = 0;
    haveNext_ = false;
  }
  if (c.timestampValid && lastReturn_ != 0 && c.cycleStartNanos < lastReturn_)
    earlyStarts_.store(earlyStarts_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);   // the only writer
  // An observed sample-time break: a valid cycle whose sample does not continue the cycle before it (either sign, any
  // size). The sample origin comes only from a valid cycle (the first of each generation sets it, no break); a cycle
  // with synthesised stamps is a timestamp gap, counted apart: it shows no discontinuity of its own and only advances an
  // origin already set by its frames (never creates one, never uses its synthesised sample).
  if (c.frames > 0) {
    if (c.timestampValid) {
      if (haveNext_ && c.outputSample != nextSample_)
        breaks_.store(breaks_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
      haveNext_ = true;
      nextSample_ = c.outputSample + c.frames;
    } else {
      gaps_.store(gaps_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
      if (haveNext_) nextSample_ += c.frames;
      filter_.gap(uint32_t(c.frames));   // phase D fixes (Codex gate D1 #1): the line advances; no re-anchor from a gap
    }
  }
  if (!c.timestampValid || c.frames <= 0) return false;   // a cycle with synthesised stamps publishes nothing
  const TimelineOutput f = filter_.update(TimelineInput{c.outputSample, c.outputHostNanos, uint32_t(c.frames), c.sampleRate, c.rateScalar});
  reanchors_.store(filter_.reanchors(), std::memory_order_relaxed);
  outliers_.store(filter_.outliers(), std::memory_order_relaxed);
  largeOutliers_.store(filter_.largeOutliers(), std::memory_order_relaxed);
  if (f.filtered) periodPpmBits_.store(bits((f.rateScalar - 1.0) * 1e6), std::memory_order_relaxed);   // Gate D rerun
  lastRestart_.store(uint8_t(filter_.lastRestart()), std::memory_order_relaxed);
  if (!f.filtered || !f.ready) return false;
  if (hold_ && !hold_->load(std::memory_order_acquire)) return false;   // v9.2: the engine's timeline still starting
  LiveCycle lc;
  lc.generation = generation;
  lc.startNanos = c.cycleStartNanos;
  lc.outputSample = c.outputSample;
  lc.outputHostNanos = f.hostNanos;
  lc.frames = uint32_t(c.frames);
  lc.rate = c.sampleRate;
  lc.rateScalar = f.rateScalar;
  lc.breaks = breaks_.load(std::memory_order_relaxed);
  lc.gaps = gaps_.load(std::memory_order_relaxed);
  lock_.write(lc);
  return true;
}

double TapPublisher::periodPpm() const noexcept RB_NONBLOCKING {   // Gate D rerun
  return unbits(periodPpmBits_.load(std::memory_order_relaxed));
}

}  // namespace rackbridge::bridge
