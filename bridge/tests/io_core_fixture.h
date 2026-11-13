#pragma once
// A fake device for IoCore: scratch output buffers and a cycle generator. Allocates; build it before a counted region.
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>
#include "rackbridge/bridge/io_core.h"

namespace iocorefix {

using namespace rackbridge;
using namespace rackbridge::bridge;

constexpr uint32_t kGen = 7;
constexpr int kChans = 8;      // ES-8 out N on channel N - 1, no ES-5
constexpr int kFrames = 512;
constexpr uint32_t kMaxFrames = 4096;           // the fake device's maximum buffer size, as the client's snapshot publishes it
constexpr double kRate = 48000.0;
constexpr uint64_t kCycleNanos = 10'666'667;   // 512 frames at 48 kHz
constexpr uint64_t kEntryDelay = 100'000;      // our IOProc runs 100 us into each cycle

inline PortId out(int n) { return PortId{V01Port::Es8Out, uint8_t(n)}; }

inline HardwareMap identityMap() {
  HardwareMap m;
  m.es5Enabled = false;
  for (int i = 0; i < 8; ++i) m.es8OutChannel[size_t(i)] = i;
  return m;
}

struct Rig {
  std::unique_ptr<IoCore> io{std::make_unique<IoCore>()};   // ~1.6 MB of rings: never on the stack
  std::vector<std::vector<float>> buf;
  std::vector<float*> ptrs;
  int64_t sample{10'000};
  uint64_t nanos{5'000'000'000};

  explicit Rig(int trimFrames = 0) : buf(kChans, std::vector<float>(kFrames, 0.f)) {
    for (auto& b : buf) ptrs.push_back(b.data());
    io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), trimFrames});
    io->publishEpoch(kGen, kFrames);
  }
  // The next cycle: contiguous samples, one cycle of host time later. valid = false is a cycle with synthesised timestamps.
  // frames (1..kFrames) is the device buffer of this cycle; host time advances in proportion.
  CycleInfo next(bool valid = true, int frames = kFrames) {
    const uint64_t cycleNanos = kCycleNanos * uint64_t(frames) / uint64_t(kFrames);
    CycleInfo c;
    c.outputSample = sample;
    c.frames = frames;
    c.cycleStartNanos = nanos;
    c.entryNanos = nanos + kEntryDelay;
    c.outputHostNanos = nanos + 2 * cycleNanos;
    c.timestampValid = valid;
    sample += frames;
    nanos += cycleNanos;
    return c;
  }
  CycleInfo run(bool valid = true, int frames = kFrames) {
    const CycleInfo c = next(valid, frames);
    io->render(c, ptrs.data(), kChans);
    return c;
  }
  // M4: a cycle with ES-8 inputs: `volts[i]` is input i+1's raw sample (fraction of full scale) for every frame, NaN
  // for an input not delivered; on: the client runs with inputs on, all four mapped (off: none delivered). The raw samples go through
  // the io core's scratch (trimmed in place there).
  std::array<std::vector<float>, 4> in{{std::vector<float>(kFrames), std::vector<float>(kFrames), std::vector<float>(kFrames),
                                        std::vector<float>(kFrames)}};
  CycleInfo runInputs(const std::array<float, 4>& raw, bool on = true, int frames = kFrames) {
    const CycleInfo c = next(true, frames);
    InputBlock b;
    b.on = on;
    b.mapped = on ? 0x0f : 0;
    for (int i = 0; i < 4; ++i) {
      if (!on || raw[size_t(i)] != raw[size_t(i)]) continue;   // off: nothing delivered; NaN: lost
      std::fill(in[size_t(i)].begin(), in[size_t(i)].end(), raw[size_t(i)]);
      b.chans[size_t(i)] = in[size_t(i)].data();
      b.valid = uint8_t(b.valid | (1u << i));
    }
    io->render(c, b, ptrs.data(), kChans);
    return c;
  }
  float at(int ch, int frame) const { return buf[size_t(ch)][size_t(frame)]; }
  bool allZero(int ch) const {
    for (float v : buf[size_t(ch)]) if (v != 0.f) return false;
    return true;
  }
  int firstFrameNot(int ch, float v) const {
    for (int f = 0; f < kFrames; ++f) if (at(ch, f) != v) return f;
    return -1;
  }
};

inline Command cmd(uint32_t id, CommandType t) {
  Command c;
  c.type = t;
  c.instanceId = id;
  c.generation = kGen;
  return c;
}

inline Command setCv(uint32_t id, int port, float value) {
  Command c = cmd(id, CommandType::SetCv);
  c.port = out(port);
  c.value = value;
  return c;
}

// The clock on ES-8 outs 1 (clock), 2 (run), 3 (reset).
inline Command clockPorts(uint32_t id) {
  Command c = cmd(id, CommandType::ClockPorts);
  c.flags = 7;
  c.rate = ClockRate::Quarter;
  c.port = out(1);
  c.port2 = out(2);
  c.port3 = out(3);
  return c;
}

inline Command transport(uint32_t id, bool running, int64_t dueSample) {
  Command c = cmd(id, CommandType::Transport);
  c.running = running ? 1 : 0;
  c.tempo = 120.0;
  c.ppq = 0.0;
  c.dueSample = dueSample;
  return c;
}

}  // namespace iocorefix
