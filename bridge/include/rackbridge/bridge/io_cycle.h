#pragma once
// The pure core of CoreAudioClient's IOProc, separated so it can be tested with fake timestamps and buffer
// lists. The real IOProc is a thin wrapper: it takes the entry time, calls runIoCycle() and counts the result.
#include <CoreAudio/CoreAudioTypes.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/bridge/cycle_info.h"
#include "rackbridge/bridge/input_capture.h"   // InputChannelLocation, locateInputChannel, resolveTap
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/bridge/timing.h"

namespace rackbridge::bridge {

// M4: where the device's inputs (M7: device-local, any module's) are in its input streams, as the client planned them at
// start (planInputs()).
struct InputPlan {
  bool on{false};                     // the input streams the plan needs are on for our IOProc
  uint32_t totalStreams{0};           // the device's input streams
  uint32_t totalChannels{0};          // and their channels
  std::array<std::optional<InputChannelLocation>, InputBlock::kInputs> loc{};   // per device-local input; nullopt: not mapped
  uint32_t mapped{0};                 // bit i: loc[i] is set (M7: up to kMaxDeviceInputs)
  uint64_t streamMask{0};             // the input streams to switch on (bit = stream index; streams past 63 never)
  std::string error;                  // why the plan could not be made (then on is false)
  std::string skipped;                // phase D fixes (T15-1): why the first input left out of an applied plan was ("": none)
};
// Main/control. The plan for the device-local inputs on device input channels `channels` (0-based, -1 = not mapped), from
// the input scope's stream configuration (channels per stream) and whether each stream's virtual format is float32 linear
// PCM. Refused (on false, error set, nothing mapped): no input stream, or no input mapped at all ("no input is mapped").
// Phase D fixes (T15-1): an input whose channel the device does not have ("input N: device input M does not exist"), on
// a stream that is not float32 ("input N: input format is not float32") or past the 64th stream is left out alone (the
// first such reason in `skipped`, BridgeStatus::inputSkipped, the client's input error); only when no input is left is
// the plan refused, with that reason. M7 Task 17a: N is the device-local input (1-based), whatever module it belongs to.
InputPlan planInputs(const std::vector<uint32_t>& channelsPerStream, const std::vector<bool>& streamIsFloat32,
                     const InputChannels& channels);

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
  // M4: the input side. plan.on false: every cycle's InputBlock is off and empty. inScratch: kInputs pointers to
  // capacity floats each (caller-owned), where the inputs are copied out of the HAL's list.
  InputPlan plan{};
  float* const* inScratch{nullptr};
};

struct IoCycleResult {
  CycleInfo cycle;        // what the render callback saw (or would have seen: no render when frames == 0)
  bool published{false};  // a valid snapshot was written to the seqlock
  bool rendered{false};   // the render callback ran and the HAL buffers were filled
  bool bad{false};        // count one bad cycle: invalid timestamps, odd or empty buffers, clamp, layout overflow
  InputBlock input;       // M4: what the render callback was given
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
//  2b. Inputs (M4, design §4), validated independently of the output, only while st.plan.on and the cycle renders:
//     the input timestamp must carry a finite sample time; then each mapped ES-8 input is delivered when resolveTap()
//     finds its buffer in inInputData (a list of one buffer counts as the enabled stream alone only when the plan
//     enables exactly one stream, else no input is read from it), that buffer has data and exactly the output's frame count (the HAL's, before
//     any clamp) of float32 frames (mDataByteSize == halFrames x channels x 4). A delivered input's frames are copied
//     into st.inScratch, non-finite samples as 0 (counted, and the input's bit set in nonFiniteInputs: M5's Input
//     envelopes read such an input low for the cycle, design decision 8). An input that fails is lost for this cycle; a bad input
//     never makes the cycle bad (the output renders regardless).
//  3. render(cycle, input, scratch, nChans), then interleave the scratch into the HAL buffers in order with a running
//     channel base: a buffer with null mData or no channels is skipped but advances the base; a buffer that
//     would run past nChans stops the walk (bad).
// io thread; no allocation, locks or blocking (the render callback is bound by the same contract).
IoCycleResult runIoCycle(const AudioTimeStamp* inNow, const AudioBufferList* inInputData, const AudioTimeStamp* inInputTime,
                         const AudioTimeStamp* inOutputTime, AudioBufferList* outData, uint64_t entryNanos, uint32_t generation,
                         IoCycleState& st, const RenderFn& render, TimingSeqLock& seq) noexcept RB_NONBLOCKING;

}  // namespace rackbridge::bridge
