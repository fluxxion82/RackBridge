#include "rackbridge/bridge/io_cycle.h"
#include <CoreAudio/HostTime.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rackbridge::bridge {

namespace {
constexpr bool has(UInt32 flags, UInt32 bit) noexcept RB_NONBLOCKING { return (flags & bit) != 0; }
uint64_t toNanos(UInt64 hostTime) noexcept RB_NONBLOCKING {
  return AudioConvertHostTimeToNanos(hostTime);   // CA_REALTIME_API
}
}  // namespace

IoCycleResult runIoCycle(const AudioTimeStamp* inNow, const AudioTimeStamp* inOutputTime, AudioBufferList* outData,
                         uint64_t entryNanos, uint32_t generation, IoCycleState& st, const RenderFn& render,
                         TimingSeqLock& seq) noexcept RB_NONBLOCKING {
  IoCycleResult r;
  CycleInfo& cycle = r.cycle;
  cycle.entryNanos = entryNanos;

  // 1. Timestamps: validate (published with the frame count, below, before rendering).
  bool valid = inOutputTime && inNow && has(inOutputTime->mFlags, kAudioTimeStampSampleTimeValid) &&
               has(inOutputTime->mFlags, kAudioTimeStampHostTimeValid) && std::isfinite(inOutputTime->mSampleTime) &&
               std::fabs(inOutputTime->mSampleTime) < 4.0e18 && has(inNow->mFlags, kAudioTimeStampHostTimeValid);
  double rateScalar = 1.0;
  if (valid && has(inOutputTime->mFlags, kAudioTimeStampRateScalarValid)) {
    const double rs = inOutputTime->mRateScalar;
    if (std::isfinite(rs) && rs > 0.0) rateScalar = rs; else valid = false;
  }
  TimingSnapshot snap;   // published after step 2, which knows the cycle's frame count
  if (valid) {
    const double t = inOutputTime->mSampleTime;
    cycle.outputSample = int64_t(t < 0.0 ? std::ceil(t - 0.5) : std::floor(t + 0.5));   // round half away from zero
    cycle.outputHostNanos = toNanos(inOutputTime->mHostTime);
    cycle.cycleStartNanos = toNanos(inNow->mHostTime);
    cycle.timestampValid = true;
    snap.valid = true;
    snap.generation = generation;
    snap.sampleTime = cycle.outputSample;
    snap.hostNanos = cycle.outputHostNanos;
    snap.sampleRate = st.sampleRate;
    snap.rateScalar = rateScalar;
    snap.maxFrames = st.maxFrames;
  } else {
    r.bad = true;
    cycle.outputSample = st.lastSample + st.lastFrames;
    cycle.outputHostNanos = 0;
    cycle.cycleStartNanos = 0;
    cycle.timestampValid = false;
  }

  // 2. Frames, from the first buffer that carries channels.
  int frames = 0;
  uint32_t halFrames = 0;   // the HAL's count, unclamped: what the device really advances by this cycle
  bool found = false;
  if (outData) {
    for (UInt32 i = 0; i < outData->mNumberBuffers; ++i) {
      const AudioBuffer& b = outData->mBuffers[i];
      if (b.mNumberChannels == 0) continue;
      const uint64_t frameBytes = uint64_t(b.mNumberChannels) * sizeof(float);
      if (b.mDataByteSize % frameBytes != 0) r.bad = true;   // floor
      const uint64_t n = b.mDataByteSize / frameBytes;
      halFrames = uint32_t(std::min<uint64_t>(n, uint64_t(UINT32_MAX)));
      frames = int(std::min<uint64_t>(n, uint64_t(st.capacity > 0 ? st.capacity : 0)));
      if (n > uint64_t(frames)) r.bad = true;                  // clamped to the scratch capacity
      found = true;
      break;
    }
  }
  if (!found) r.bad = true;   // null or empty buffer list, or no buffer with channels
  if (snap.valid) {   // one seqlock write: sampleTime and frames always belong to the same cycle
    snap.frames = halFrames;
    seq.write(snap);
    r.published = true;
  }
  cycle.frames = frames;
  st.lastSample = cycle.outputSample;
  st.lastFrames = halFrames;   // the device advanced by the HAL's count, whatever was clamped or skipped
  if (frames <= 0 || !render) {
    r.bad = true;
    return r;
  }

  // 3. Render into the scratch, then interleave into the HAL's buffers in buffer order.
  RB_NONBLOCKING_UNSAFE(render(cycle, st.scratch, st.nChans));   // RenderFn's contract: no allocation, locks or blocking
  r.rendered = true;
  int base = 0;
  for (UInt32 i = 0; i < outData->mNumberBuffers; ++i) {
    AudioBuffer& b = outData->mBuffers[i];
    if (uint64_t(b.mNumberChannels) > uint64_t(st.nChans - base)) { r.bad = true; break; }   // more device channels than scratch
    const int C = int(b.mNumberChannels);
    if (b.mData && C > 0) {
      const int n = int(std::min<uint64_t>(uint64_t(frames), b.mDataByteSize / (uint64_t(C) * sizeof(float))));
      float* out = static_cast<float*>(b.mData);
      for (int c = 0; c < C; ++c) {
        const float* src = st.scratch[base + c];
        for (int f = 0; f < n; ++f) out[f * C + c] = src[f];
      }
    }
    base += C;
  }
  return r;
}

}  // namespace rackbridge::bridge
