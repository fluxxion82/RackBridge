#pragma once
#include <atomic>
#include <cstdint>
#include "rackbridge/bridge/nonblocking.h"

namespace rackbridge::bridge {

struct TimingSnapshot {
  bool valid{false};          // false until the IOProc has published once since the last (re)start
  uint32_t generation{0};     // set by every invalidate(); a device restart changes the sample timeline
  int64_t sampleTime{0};      // inOutputTime.mSampleTime of the latest IOProc cycle
  uint32_t frames{0};         // that cycle's frame count as the HAL gave it (unclamped; 0 when the buffer list had none).
                              // Published with sampleTime in one write, so sampleTime + 2 * frames is one consistent read:
                              // deadlines never mix it with a buffer size a listener republishes later.
  uint64_t hostNanos{0};      // its mHostTime converted to nanoseconds
  double sampleRate{48000.0};
  double rateScalar{1.0};     // AudioTimeStamp.mRateScalar (1.0 when not valid)
  uint32_t maxFrames{0};      // the device's maximum buffer size (kAudioDevicePropertyBufferFrameSizeRange.mMaximum,
                              // output scope), read once by CoreAudioClient::start and constant for that start; 0 when
                              // the query failed. Unlike a buffer size republished by a listener it cannot lag a
                              // buffer-size change: it bounds the plug-in's cycle-offset guard (block_producer.h).
};

struct DeviceTiming {
  double sampleRate{48000.0};
  uint32_t bufferFrames{512};
  uint32_t safetyOffset{0};
  uint32_t outputLatency{0};   // device latency (output scope) + stream latency; used with the safety offset to wait for silence (Task 13)
  // M4: the input side, for the loopback trim's settle (0 when the device does not say): the input scope's safety
  // offset, and its device latency plus the first input stream's latency.
  uint32_t inputSafetyOffset{0};
  uint32_t inputLatency{0};
  // The device's maximum buffer size (kAudioDevicePropertyBufferFrameSizeRange.mMaximum, as TimingSnapshot::maxFrames),
  // read once at start and kept across buffer-size changes; 0 when unknown. Bounds any fence that must outlast a
  // buffer-size change (Bridge::roundTripFrames()).
  uint32_t maxBufferFrames{0};
};

int64_t sampleAtHostNanos(const TimingSnapshot& s, uint64_t hostNanos);
int trimFrames(double trimMs, double sampleRate);   // the single calibrated constant (Task 16), in device frames
uint64_t hostNanosNow() noexcept RB_NONBLOCKING;   // mach_absolute_time converted with AudioConvertHostTimeToNanos

// Writer: the io thread (write) or the control thread while the device is stopped (invalidate).
// Readers: any thread. No locks; a reader retries a bounded number of times while a write is in
// flight and reports failure instead of spinning. Fields live in relaxed atomics (TSan-clean).
// Pattern: Boehm's seqlock (odd/even sequence, release fences around the payload stores, acquire fence
// before the re-check of the sequence).
// Thread contract: there is exactly one writer at a time; the writer role moves between the io thread and
// the control thread only across a happens-before edge (AudioDeviceStop / AudioDeviceDestroyIOProcID in the client).
class TimingSeqLock {
public:
  TimingSeqLock();
  void write(const TimingSnapshot& s) noexcept RB_NONBLOCKING;
  // valid = false, generation = the caller's new generation (the client passes its own counter + 1, so the
  // snapshot's generation and CoreAudioClient::generation() are one number and cannot drift).
  void invalidate(uint32_t generation);
  // Bounded: at most maxSpins attempts, then false (never waits for the writer). Real-time safe (render threads).
  bool tryRead(TimingSnapshot& out, int maxSpins = 64) const noexcept RB_NONBLOCKING;
private:
  void store(const TimingSnapshot& s) noexcept RB_NONBLOCKING;
  std::atomic<uint32_t> seq_{0};
  std::atomic<uint32_t> valid_{0};
  std::atomic<uint32_t> generation_{0};
  std::atomic<int64_t> sampleTime_{0};
  std::atomic<uint32_t> frames_{0};
  std::atomic<uint64_t> hostNanos_{0};
  std::atomic<uint64_t> sampleRateBits_{0};   // double bits
  std::atomic<uint64_t> rateScalarBits_{0};   // double bits
  std::atomic<uint32_t> maxFrames_{0};
};
static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<int64_t>::is_always_lock_free);

}  // namespace rackbridge::bridge
