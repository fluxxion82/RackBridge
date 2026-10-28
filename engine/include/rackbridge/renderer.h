#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include "rackbridge/clock_generator.h"
#include "rackbridge/command.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/nonblocking.h"

namespace rackbridge {

// io-thread object. Threads, per public function:
//   IOProc only:                  queueCommand(), applyNow(), holdTransports(), render()
//   IOProc, or any single thread while the device is stopped (Task 13 calls it from main):
//                                 dropInstance()
//   only while the device is stopped: setHardwareMap(), setSampleRate(), setLivenessFrames(), reset(), resetStats()
//   any thread:                   setSilenced(), stats(), clockOwner()
//
// Levels (design §3.2). Every ES-8 output carries a level, a target and a per-frame step: SetCv sets the target
// and the step (full scale / (slewMs * sampleRate / 1000) per frame; slewMs <= 0 or non-finite: the level jumps),
// (in double: a float accumulator drifts over a long slew) and every rendered frame moves the level toward the target by at most one step. SetGate on an ES-8 output sets
// the level to 0.5 or 0 at once, no slew. writeFrame() writes clamp(level * scale[i] + offset[i], -1, 1)
// (HardwareMap::es8OutScale/Offset) unless the level is raw (SetCv with kSetCvRaw: a calibration fraction, written
// as is); ES-8 out 7 carries the ES-5 word untrimmed while the ES-5 is enabled. A SetGate with kSetGateRetrigger
// takes the gate low at its due sample and high again retriggerFrames later (1 ms at the device rate); a gate off,
// a plain gate on or a SetCv on that port meanwhile cancels the rise.
class Renderer {
public:
  static constexpr int kMaxPending = 256;
  // Counted since the last resetStats() (the bridge calls it at every device start), not since construction.
  // late:        deadlines (SetCv/SetGate) whose due sample was already rendered; applied at the next buffer start.
  // dropped:     commands refused (queue full, due sample out of range).
  // lateAnchors: the clock owner's Transport applied after its anchor sample (dueSample < the buffer start) and
  //              accepted by the clock (one outside its operating domain is refused and not counted). Ticks in
  //              [dueSample, start) fire late at frame 0; later ticks land correctly. In the plug-in a late
  //              anchor means our IOProc ran before the host's: a diagnostic, not an error. Control commands
  //              (dueSample 0) are not Transports and never count.
  struct Stats { uint32_t late{0}; uint32_t dropped{0}; uint32_t lateAnchors{0}; };

  Renderer();
  void setHardwareMap(const HardwareMap& m);
  void setSampleRate(double sr);               // the device's rate: beats, pulse widths, slews and the retrigger gap are counted in its frames.
                                               // Clamped to [kMinSampleRate, kMaxSampleRate]; NaN, inf and <= 0 are ignored.
  void setLivenessFrames(int64_t frames);      // default 12000 (0.25 s at 48 kHz)
  // Both drop (dropped++) a command whose |dueSample| exceeds kMaxSampleMagnitude (2^53).
  bool queueCommand(const Command& c) noexcept RB_NONBLOCKING;         // held until dueSample; false (and dropped++) when full or out of range
  void applyNow(const Command& c) noexcept RB_NONBLOCKING;             // control commands: take effect from the next rendered frame
  void dropInstance(uint32_t id) noexcept RB_NONBLOCKING;              // forget its queued commands and levels; free the clock if it owns it
  void holdTransports(uint32_t id) noexcept RB_NONBLOCKING;            // rewrite its pending Transports to stopped (they still anchor): the bridge calls it every cycle while the host has the instance suspended
  // Contract with the HAL caller: nFrames > 0. A broken call (nFrames <= 0) returns false and does nothing.
  // chans[i] points to nFrames floats for device output channel i. Every channel is written for
  // every frame: mapped ones with their level, unmapped ones with zero.
  bool render(int64_t startSample, int nFrames, float* const* chans, int nChans) noexcept RB_NONBLOCKING;   // true: this buffer is all zeros (silenced)
  void setSilenced(bool on) noexcept { silenced_.store(on, std::memory_order_release); }
  void reset() noexcept RB_NONBLOCKING;           // forget owner, ports, pending commands, levels, slews and rises
  // Zeroes the statistics. Called between runs, with no render in flight (relaxed stores; reset() keeps them).
  void resetStats() noexcept {
    late_.store(0, std::memory_order_relaxed);
    dropped_.store(0, std::memory_order_relaxed);
    lateAnchors_.store(0, std::memory_order_relaxed);
  }
  Stats stats() const noexcept {
    return Stats{late_.load(std::memory_order_relaxed), dropped_.load(std::memory_order_relaxed), lateAnchors_.load(std::memory_order_relaxed)};
  }
  uint32_t clockOwner() const noexcept { return ownerPublished_.load(std::memory_order_relaxed); }
  int32_t retriggerFrames() const noexcept { return retriggerFrames_; }   // tests

private:
  struct Level { double level{0.0}; double target{0.0}; double step{0.0}; bool raw{false}; bool gate{false}; };
  static constexpr int64_t kNoRise = std::numeric_limits<int64_t>::min();
  static PortId portOfOrdinal(int o) noexcept RB_NONBLOCKING {
    return o < 8 ? PortId{PortKind::Es8Out, uint8_t(o + 1)} : PortId{PortKind::Es5Gate, uint8_t(o - 7)};
  }
  bool apply(const Command& c, int64_t now) noexcept RB_NONBLOCKING;   // now: the sample being rendered (a retrigger rises now + retriggerFrames_); false: a Transport that is not the owner's or that the clock refused
  void setGate(PortId p, bool on) noexcept RB_NONBLOCKING;
  void clearLevel(int ordinal) noexcept RB_NONBLOCKING;   // level 0 (ES-5: bit low), no slew, no pending rise
  void dropClockPorts() noexcept RB_NONBLOCKING;
  void freeClock() noexcept RB_NONBLOCKING;
  void writeFrame(int f, float* const* chans, int nChans) noexcept RB_NONBLOCKING;
  int32_t pulseFrames(double ms) const noexcept RB_NONBLOCKING;
  void setPulseWidthMs(double ms) noexcept RB_NONBLOCKING;

  HardwareMap map_{};
  double sampleRate_{48000.0};
  int32_t retriggerFrames_{48};       // 1 ms at sampleRate_
  ClockRate clockRate_{};             // the owner's current rate, to rebuild its config on a sample-rate change
  double pulseWidthMs_{5.0};          // kept in ms so a rate change after a claim keeps the width
  std::array<Level, 8> out_{};        // ES-8 outs 1..8, fractions of full scale
  uint8_t es5Gates_{0};               // the ES-5's own eight gates, bit i = gate i+1
  std::array<uint32_t, 16> levelOwner_{};   // per port ordinal: the instance that last set it by command
  std::array<int64_t, 16> riseAt_{};  // per port ordinal: the sample a retriggered gate rises at; kNoRise when none
  std::array<Command, kMaxPending> pending_{};
  int nPending_{0};
  ClockGenerator clock_;
  uint32_t owner_{0};
  PortId clockPort_{}, runPort_{}, resetPort_{};
  uint8_t clockPortFlags_{0};
  ClockOutputs lastClock_{};
  bool transportLive_{false};         // the clock runs on an accepted transport that the liveness window times out
  int64_t lastTransportSample_{0};    // that transport's due sample; negative with a negative trim near sample 0
  int64_t livenessFrames_{12000};
  std::atomic<bool> silenced_{false};
  std::atomic<uint32_t> late_{0}, dropped_{0}, lateAnchors_{0}, ownerPublished_{0};
};

}  // namespace rackbridge
