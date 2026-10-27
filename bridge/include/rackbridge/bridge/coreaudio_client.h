#pragma once
#include <CoreAudio/CoreAudio.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/bridge/timing.h"

namespace rackbridge::bridge {

struct DeviceInfo {
  AudioDeviceID id{kAudioObjectUnknown};
  std::string uid;                         // kAudioDevicePropertyDeviceUID, stable across replugs
  std::string name;
  uint32_t outputChannels{0};
  uint32_t inputChannels{0};
  std::vector<std::string> channelNames;   // per output channel, may be generic ("Out N")
};

// Main thread (allocates). Devices with at least one output channel, in HAL order.
std::vector<DeviceInfo> listOutputDevices();
// Case-insensitive substring match on DeviceInfo::name; the first match wins.
std::optional<DeviceInfo> findDevice(const std::vector<DeviceInfo>& devs, const std::string& nameSubstring);

enum class ClientState { Stopped, Running, DeviceLost, Error };

// One IO cycle as seen by our IOProc (io thread).
struct CycleInfo {
  int64_t outputSample{0};       // inOutputTime.mSampleTime: the device sample at which frame 0 plays
  uint64_t outputHostNanos{0};   // inOutputTime.mHostTime in nanoseconds
  uint64_t cycleStartNanos{0};   // inNow.mHostTime in nanoseconds: the HAL took it before calling any IOProc
  uint64_t entryNanos{0};        // hostNanosNow() at our IOProc's entry
  int frames{0};
  bool timestampValid{true};     // false: outputSample was synthesised (previous + frames); do not feed the anchor
};
// Render callback: io thread, one float pointer per device output channel (scratch, caller-owned,
// zero-initialised once at start). Must not allocate, lock or block.
using RenderFn = std::function<void(const CycleInfo& cycle, float* const* chans, int nChans)>;

// Threads: start()/stop()/the destructor on the main thread (any one non-control thread); their work
// and every device listener run on the client's private serial control queue. The IOProc runs on the
// HAL's io thread. The accessors below are callable from any thread.
class CoreAudioClient {
public:
  CoreAudioClient();
  ~CoreAudioClient();                       // calls stop(), drains the control queue
  CoreAudioClient(const CoreAudioClient&) = delete;
  CoreAudioClient& operator=(const CoreAudioClient&) = delete;

  // Main thread (runs the work synchronously on the control queue). Never changes sample rate,
  // buffer size or hog-mode policy. Refuses a hogged device, a rate other than 44.1/48 kHz, a
  // non-float32 output format, and a device whose input streams cannot be switched off for our
  // IOProc. A failed start leaves nothing behind (no IOProc, no listeners) and reports Error with
  // lastError() set. Starting while Running fails with an error and leaves the running client alone.
  bool start(AudioDeviceID dev, RenderFn render, std::string& error);
  void stop();                               // main thread; idempotent in every state; state becomes Stopped

  ClientState state() const { return state_.load(std::memory_order_acquire); }
  std::string lastError() const;             // own small mutex
  DeviceTiming deviceTiming() const;         // own small mutex; re-read on buffer-size notifications
  bool tryTiming(TimingSnapshot& out) const { return seq_.tryRead(out); }
  std::optional<int64_t> deviceSampleNow() const;   // nullopt unless a valid snapshot exists (bridge_cli only)
  uint32_t generation() const { return generation_.load(std::memory_order_acquire); }   // bumped by every invalidate
  uint32_t overloads() const { return overloads_.load(std::memory_order_relaxed); }
  uint32_t badCycles() const { return badCycles_.load(std::memory_order_relaxed); }     // invalid timestamps, odd buffers, clamps
  uint64_t cycles() const { return cycles_.load(std::memory_order_relaxed); }

  // Called on the control queue after the client tore itself down because of a device event
  // (DeviceLost, or Error with lastError() explaining), or after a buffer-size change (Running).
  // By then no IOProc of this client runs any more (except after a buffer-size change, where the
  // client keeps running), so the callee may post to the main thread and touch the renderer there.
  // The callback must not call start() or stop() synchronously. Set it before start().
  std::function<void(ClientState)> onStateChange;

private:
  struct Impl;
  Impl* impl_;
  TimingSeqLock seq_;
  std::atomic<ClientState> state_{ClientState::Stopped};
  std::atomic<uint32_t> generation_{0};
  std::atomic<uint32_t> overloads_{0}, badCycles_{0};
  std::atomic<uint64_t> cycles_{0};
};

}  // namespace rackbridge::bridge
