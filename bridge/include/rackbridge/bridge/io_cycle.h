#pragma once
// The pure core of CoreAudioClient's IOProc, separated so it can be tested with fake timestamps and buffer
// lists. The real IOProc is a thin wrapper: it takes the entry time, calls runIoCycle() and counts the result.
#include <CoreAudio/CoreAudioTypes.h>
#include <cstdint>
#include "rackbridge/bridge/cycle_info.h"
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/bridge/timing.h"

namespace rackbridge::bridge {

// Per-client IOProc state. Written on the control queue before AudioDeviceStart; afterwards only the io thread
// touches it (lastSample/lastFrames change every cycle) until AudioDeviceStop hands it back.
struct IoCycleState {
  float* const* scratch{nullptr};   // nChans pointers to capacity floats each (caller-owned)
  int nChans{0};
  int capacity{0};                  // scratch frames per channel
  double sampleRate{48000.0};       // the nominal rate the client started with; published in every snapshot
  uint32_t maxFrames{0};            // the device's maximum buffer size (0: unknown); published in every snapshot
  int64_t lastSample{0};            // the previous cycle's outputSample (real or synthesised)
  int64_t lastFrames{0};            // the previous cycle's HAL frame count (unclamped: what the device advanced by)
};

struct IoCycleResult {
  CycleInfo cycle;        // what the render callback saw (or would have seen: no render when frames == 0)
  bool published{false};  // a valid snapshot was written to the seqlock
  bool rendered{false};   // the render callback ran and the HAL buffers were filled
  bool bad{false};        // count one bad cycle: invalid timestamps, odd or empty buffers, clamp, layout overflow
};

// One IO cycle, in the plan's order:
//  1. Timestamps. Valid when inOutputTime has sample and host time, a finite mSampleTime with |x| < 4e18,
//     inNow has host time, and (when kAudioTimeStampRateScalarValid is set) a finite positive mRateScalar
//     (1.0 when the flag is absent). Valid: publish {generation, mSampleTime, frames, host nanos, sampleRate, scalar, maxFrames}
//     in one seqlock write once step 2 has counted the frames (the HAL's count, unclamped; 0 without a buffer with
//     channels), before rendering. Invalid: bad, nothing published, outputSample synthesised as lastSample + lastFrames.
//  2. Buffers. A null or empty buffer list renders nothing and is bad. Frames come from the first buffer with
//     channels (floor on a byte size that is not a whole number of frames: bad), clamped to the capacity (bad).
//     Zero frames: bad, no render.
//  3. render(cycle, scratch, nChans), then interleave the scratch into the HAL buffers in order with a running
//     channel base: a buffer with null mData or no channels is skipped but advances the base; a buffer that
//     would run past nChans stops the walk (bad).
// io thread; no allocation, locks or blocking (the render callback is bound by the same contract).
IoCycleResult runIoCycle(const AudioTimeStamp* inNow, const AudioTimeStamp* inOutputTime, AudioBufferList* outData,
                         uint64_t entryNanos, uint32_t generation, IoCycleState& st, const RenderFn& render,
                         TimingSeqLock& seq) noexcept RB_NONBLOCKING;

}  // namespace rackbridge::bridge
