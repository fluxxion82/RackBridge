#include "rackbridge/bridge/timing.h"
#include <CoreAudio/HostTime.h>
#include <cmath>
#include <cstring>

namespace rackbridge::bridge {

namespace {
uint64_t bits(double d) { uint64_t u; std::memcpy(&u, &d, sizeof u); return u; }
double unbits(uint64_t u) { double d; std::memcpy(&d, &u, sizeof d); return d; }
}  // namespace

int64_t sampleAtHostNanos(const TimingSnapshot& s, uint64_t hostNanos) {
  if (!(std::isfinite(s.sampleRate) && s.sampleRate > 0.0)) return s.sampleTime;
  const double scalar = (std::isfinite(s.rateScalar) && s.rateScalar > 0.0) ? s.rateScalar : 1.0;
  const double dNanos = double(int64_t(hostNanos) - int64_t(s.hostNanos));
  const double frames = dNanos * s.sampleRate / (1e9 * scalar);
  return s.sampleTime + int64_t(std::llround(frames));
}

int trimFrames(double trimMs, double sampleRate) { return int(std::llround(trimMs * sampleRate / 1000.0)); }

uint64_t hostNanosNow() noexcept RB_NONBLOCKING {
  return AudioConvertHostTimeToNanos(AudioGetCurrentHostTime());   // both CA_REALTIME_API
}

TimingSeqLock::TimingSeqLock() : sampleRateBits_(bits(48000.0)), rateScalarBits_(bits(1.0)) {}

void TimingSeqLock::store(const TimingSnapshot& s) noexcept RB_NONBLOCKING {
  const uint32_t v = seq_.load(std::memory_order_relaxed);
  seq_.store(v + 1, std::memory_order_relaxed);     // odd: write in progress
  std::atomic_thread_fence(std::memory_order_release);
  valid_.store(s.valid ? 1u : 0u, std::memory_order_relaxed);
  generation_.store(s.generation, std::memory_order_relaxed);
  sampleTime_.store(s.sampleTime, std::memory_order_relaxed);
  frames_.store(s.frames, std::memory_order_relaxed);
  hostNanos_.store(s.hostNanos, std::memory_order_relaxed);
  sampleRateBits_.store(bits(s.sampleRate), std::memory_order_relaxed);
  rateScalarBits_.store(bits(s.rateScalar), std::memory_order_relaxed);
  maxFrames_.store(s.maxFrames, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  seq_.store(v + 2, std::memory_order_relaxed);     // even: stable
}

void TimingSeqLock::write(const TimingSnapshot& s) noexcept RB_NONBLOCKING { store(s); }

void TimingSeqLock::invalidate(uint32_t generation) {
  // The caller owns the writer role, so nothing can be mid-write: plain relaxed loads give a consistent snapshot.
  TimingSnapshot s;
  s.sampleTime = sampleTime_.load(std::memory_order_relaxed);
  s.frames = frames_.load(std::memory_order_relaxed);
  s.hostNanos = hostNanos_.load(std::memory_order_relaxed);
  s.sampleRate = unbits(sampleRateBits_.load(std::memory_order_relaxed));
  s.rateScalar = unbits(rateScalarBits_.load(std::memory_order_relaxed));
  s.maxFrames = maxFrames_.load(std::memory_order_relaxed);
  s.valid = false;
  s.generation = generation;
  store(s);
}

bool TimingSeqLock::tryRead(TimingSnapshot& out, int maxSpins) const noexcept RB_NONBLOCKING {
  for (int spin = 0; spin < maxSpins; ++spin) {
    const uint32_t a = seq_.load(std::memory_order_acquire);
    if (a & 1u) continue;
    TimingSnapshot s;
    s.valid = valid_.load(std::memory_order_relaxed) != 0;
    s.generation = generation_.load(std::memory_order_relaxed);
    s.sampleTime = sampleTime_.load(std::memory_order_relaxed);
    s.frames = frames_.load(std::memory_order_relaxed);
    s.hostNanos = hostNanos_.load(std::memory_order_relaxed);
    s.sampleRate = unbits(sampleRateBits_.load(std::memory_order_relaxed));
    s.rateScalar = unbits(rateScalarBits_.load(std::memory_order_relaxed));
    s.maxFrames = maxFrames_.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (seq_.load(std::memory_order_relaxed) == a) { out = s; return true; }
  }
  return false;
}

}  // namespace rackbridge::bridge
