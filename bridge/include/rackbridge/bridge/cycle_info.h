#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include "rackbridge/studio_limits.h"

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
// M7 (design §9.1): the engine's device's input ports, up to kMaxDeviceInputs (device-local index i = the table's i-th
// input on this device; the migrated studio's first four are es8.in1..4).
struct InputBlock {
  static constexpr int kInputs = kMaxDeviceInputs;
  static_assert(kInputs <= 32, "the masks are 32-bit");
  std::array<float*, kInputs> chans{};
  bool on{false};          // the client runs with its input streams on (Bridge's enable latch)
  uint32_t mapped{0};      // bit i: input i+1 has a device channel in the client's plan
  uint32_t valid{0};       // bit i: delivered and validated this cycle; a mapped input without its bit is lost
  uint32_t nonFinite{0};   // samples replaced by 0 this cycle
  uint32_t nonFiniteInputs{0};   // M5: bit i: input i+1 had at least one of them (an Input envelope reads it low this cycle)
};

// M7: the device channels (0-based, -1 = not mapped) of the inputs InputBlock carries. A short list fills the rest with
// -1, so {{12, 13, 14, 15}} still means "four inputs on 13..16, nothing else".
struct InputChannels {
  std::array<int, InputBlock::kInputs> ch;
  InputChannels() { ch.fill(-1); }
  InputChannels(std::initializer_list<int> l) {
    ch.fill(-1);
    size_t i = 0;
    for (int c : l) if (i < ch.size()) ch[i++] = c;
  }
  int operator[](size_t i) const { return ch[i]; }
  int& operator[](size_t i) { return ch[i]; }
};

// Render callback: io thread, the cycle's inputs, and one float pointer per device output channel (scratch,
// caller-owned, zero-initialised once at start). Must not allocate, lock or block.
using RenderFn = std::function<void(const CycleInfo& cycle, const InputBlock& input, float* const* chans, int nChans)>;

}  // namespace rackbridge::bridge
