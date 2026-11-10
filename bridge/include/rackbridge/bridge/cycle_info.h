#pragma once
#include <array>
#include <cstdint>
#include <functional>

namespace rackbridge::bridge {

// One IO cycle as seen by our IOProc (io thread).
struct CycleInfo {
  int64_t outputSample{0};       // inOutputTime.mSampleTime: the device sample at which frame 0 plays
  uint64_t outputHostNanos{0};   // inOutputTime.mHostTime in nanoseconds
  uint64_t cycleStartNanos{0};   // inNow.mHostTime in nanoseconds: the HAL took it before calling any IOProc
  uint64_t entryNanos{0};        // hostNanosNow() at our IOProc's entry
  int frames{0};
  bool timestampValid{true};     // false: outputSample was synthesised (previous + frames); do not feed the anchor
  double rateScalar{1.0};        // M7: inOutputTime.mRateScalar (1 when the HAL did not say); valid cycles only
  double sampleRate{0.0};        // M7: the nominal rate the client started with (IoCycleState::sampleRate)
};

// M4 (design §4): the ES-8 inputs of one cycle, as runIoCycle() validated and copied them out of the HAL's input
// buffer list: per input, `frames` raw samples (fractions of full scale, untrimmed, every non-finite sample already
// replaced by 0) in the client's input scratch, which the render callback may overwrite in place (IoCore trims there).
// An input is delivered when its bit is set in `valid`; its pointer is then not null.
struct InputBlock {
  static constexpr int kInputs = 4;
  std::array<float*, kInputs> chans{};
  bool on{false};          // the client runs with its input streams on (Bridge's enable latch)
  uint8_t mapped{0};       // bit i: ES-8 input i+1 has a device channel in the client's plan
  uint8_t valid{0};        // bit i: delivered and validated this cycle; a mapped input without its bit is lost
  uint32_t nonFinite{0};   // samples replaced by 0 this cycle
  uint8_t nonFiniteInputs{0};   // M5: bit i: input i+1 had at least one of them (an Input envelope reads it low this cycle)
};

// Render callback: io thread, the cycle's inputs, and one float pointer per device output channel (scratch,
// caller-owned, zero-initialised once at start). Must not allocate, lock or block.
using RenderFn = std::function<void(const CycleInfo& cycle, const InputBlock& input, float* const* chans, int nChans)>;

}  // namespace rackbridge::bridge
