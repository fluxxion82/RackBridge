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

InputPlan planInputs(const std::vector<uint32_t>& channelsPerStream, const std::vector<bool>& streamIsFloat32,
                     const InputChannels& channels) {
  InputPlan p;
  p.totalStreams = uint32_t(channelsPerStream.size());
  for (uint32_t n : channelsPerStream) p.totalChannels += n;
  auto refuse = [&p](std::string why) {
    InputPlan r;
    r.totalStreams = p.totalStreams;
    r.totalChannels = p.totalChannels;
    r.error = std::move(why);
    return r;
  };
  if (channelsPerStream.empty()) return refuse("the device has no input streams");
  for (int i = 0; i < InputBlock::kInputs; ++i) {
    const int ch = channels[size_t(i)];
    if (ch < 0) continue;
    const std::string name = "input " + std::to_string(i + 1);   // M7 Task 17a: the device-local input, any module's
    // Phase D fixes (T15-1): an input the device cannot carry is left out (its first reason kept); the rest stay on.
    const auto skip = [&p](std::string why) { if (p.skipped.empty()) p.skipped = std::move(why); };
    const std::optional<InputChannelLocation> loc = locateInputChannel(channelsPerStream, uint32_t(ch) + 1);
    if (!loc) { skip(name + ": device input " + std::to_string(ch + 1) + " does not exist"); continue; }
    if (loc->stream >= streamIsFloat32.size() || !streamIsFloat32[loc->stream]) { skip(name + ": input format is not float32"); continue; }
    if (loc->stream > 63) { skip(name + ": input stream " + std::to_string(loc->stream + 1) + " is past the 64th"); continue; }
    p.loc[size_t(i)] = loc;
    p.mapped |= 1u << i;
    p.streamMask |= uint64_t(1) << loc->stream;
  }
  if (p.mapped == 0) return refuse(!p.skipped.empty() ? p.skipped : std::string("no input is mapped"));
  p.on = true;
  return p;
}

IoCycleResult runIoCycle(const AudioTimeStamp* inNow, const AudioBufferList* inInputData, const AudioTimeStamp* inInputTime,
                         const AudioTimeStamp* inOutputTime, AudioBufferList* outData, uint64_t entryNanos, uint32_t generation,
                         IoCycleState& st, const RenderFn& render, TimingSeqLock& seq) noexcept RB_NONBLOCKING {
  IoCycleResult r;
  CycleInfo& cycle = r.cycle;
  cycle.entryNanos = entryNanos;
  cycle.sampleRate = st.sampleRate;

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
    cycle.rateScalar = rateScalar;   // M7: the tap publishes it; the io core converts host time with it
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

  // 2b. Inputs (M4), independently of the output.
  InputBlock& in = r.input;
  in.on = st.plan.on && st.inScratch != nullptr;
  in.mapped = in.on ? st.plan.mapped : 0u;
  const bool inputTime = inInputTime && has(inInputTime->mFlags, kAudioTimeStampSampleTimeValid) && std::isfinite(inInputTime->mSampleTime);
  // A list of one buffer is "the enabled stream alone" (resolveTap's last shape) only when the plan enables exactly one
  // stream: with two or more on it is ambiguous which stream it carries, so no input is read from it (batch B, Codex B).
  const bool ambiguous = inInputData && inInputData->mNumberBuffers == 1 && st.plan.totalStreams != 1 &&
                         __builtin_popcountll(st.plan.streamMask) != 1;
  if (in.on && inInputData && inputTime && !ambiguous) {
    for (int i = 0; i < InputBlock::kInputs; ++i) {
      const std::optional<InputChannelLocation>& loc = st.plan.loc[size_t(i)];
      if (!loc) continue;
      const std::optional<CaptureTap> tap = resolveTap(*inInputData, st.plan.totalStreams, st.plan.totalChannels, *loc);
      if (!tap) continue;
      const AudioBuffer& b = inInputData->mBuffers[tap->buffer];
      const uint32_t stride = b.mNumberChannels;
      if (b.mData == nullptr || stride == 0 || tap->offset >= stride) continue;
      if (uint64_t(b.mDataByteSize) != uint64_t(halFrames) * stride * sizeof(float)) continue;   // float32, the output's frames
      const float* src = static_cast<const float*>(b.mData);
      float* dst = st.inScratch[i];
      bool bad = false;
      for (int f = 0; f < frames; ++f) {
        const float x = src[size_t(f) * stride + tap->offset];
        if (std::isfinite(x)) dst[f] = x; else { dst[f] = 0.f; ++in.nonFinite; bad = true; }
      }
      if (bad) in.nonFiniteInputs |= 1u << i;
      in.chans[size_t(i)] = dst;
      in.valid |= 1u << i;
    }
  }

  // 3. Render into the scratch, then interleave into the HAL's buffers in buffer order.
  RB_NONBLOCKING_UNSAFE(render(cycle, in, st.scratch, st.nChans));   // RenderFn's contract: no allocation, locks or blocking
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
