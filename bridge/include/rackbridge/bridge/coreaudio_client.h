#pragma once
#include <CoreAudio/CoreAudio.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/bridge/buffer_request.h"
#include "rackbridge/bridge/cycle_info.h"
#include "rackbridge/bridge/io_cycle.h"   // InputPlan
#include "rackbridge/bridge/timing.h"
#include "rackbridge/bridge/timing_publication.h"
#include "rackbridge/alignment.h"

namespace rackbridge::bridge {

// Review round 1: start() fails with this when the nominal rate, read again once its listener is installed, is no longer
// the rate the client opened (the bridge re-checks the studio's rate rule at the new rate).
inline constexpr const char* kRateMovedAtStart = "sample rate changed during start";

struct DeviceInfo {
  AudioDeviceID id{kAudioObjectUnknown};
  std::string uid;                         // kAudioDevicePropertyDeviceUID, stable across replugs
  std::string name;
  uint32_t outputChannels{0};
  uint32_t inputChannels{0};
  std::vector<std::string> channelNames;   // per output channel, may be generic ("Out N")
  std::vector<std::string> inputChannelNames;   // M7: per input channel, may be generic ("In N")
  double nominalRate{0};                   // M7: kAudioDevicePropertyNominalSampleRate, 0 when unreadable
};

// Any non-real-time thread (allocates, makes HAL calls): the main thread and the bridge's device-list listener
// queue call it. Devices with at least one output channel, in HAL order.
std::vector<DeviceInfo> listOutputDevices();
// M7 phase D (design §8.4): a device's output timing for the alignment: nominal rate, buffer size, output safety offset
// and latency, and every output stream's first channel, channel count and latency. False when a required property
// (rate, buffer size, the streams) cannot be read; an optional one (a stream's latency, the safety offset) reads 0.
bool readDeviceLatency(AudioDeviceID dev, DeviceLatency& out);
// M7 Task 15b: the HAL's BufferHal for a device (requestBufferFrames): kAudioDevicePropertyBufferFrameSizeRange (the
// whole sizes inside it), and kAudioDevicePropertyBufferFrameSize set and read back (this process's setting; nothing
// restores it). Main thread; compiled, never run by the tests (the first run is a hand check on hardware).
BufferHal deviceBufferHal(AudioDeviceID dev);
// Case-insensitive match on DeviceInfo::name: the first device whose whole name equals nameSubstring, else the first
// whose name contains it.
std::optional<DeviceInfo> findDevice(const std::vector<DeviceInfo>& devs, const std::string& nameSubstring);

enum class ClientState { Stopped, Running, DeviceLost, Error };

// M4: what start() is asked for on the input side. on: the ES-8 inputs on device input channels `channels` (0-based,
// -1 = not mapped; HardwareMap::es8InChannel); off: every input stream off for our IOProc, as M1-M3.
struct InputRequest {
  bool on{false};
  InputChannels channels;   // M7: up to kMaxDeviceInputs, unmapped by default
};

// M4, start() step 7's input decision, pure (the HAL reads and the stream-usage write are the caller's). inputStreams:
// the device's input streams; channelsPerStream and streamIsFloat32: their configuration and virtual formats;
// writeUsage(mask) switches exactly the masked input streams on for our IOProc and reads it back (noErr: taken).
//  - no input stream: nothing to write (allOff false); asked for inputs: error "the device has no input streams";
//  - not asked: allOff (every input stream off, M1-M3);
//  - asked: planInputs(); a refused plan, a plan whose stream count is not inputStreams, or a failed usage write gives
//    the reason in error, plan off and allOff: the start goes on output-only (decision 7). Else plan on, allOff false.
struct InputSetup {
  InputPlan plan;          // on: the planned streams are on for our IOProc
  std::string error;       // why inputs were asked for and are off; "" otherwise
  bool allOff{false};      // the caller switches every input stream off
};
InputSetup setupInputs(const InputRequest& request, size_t inputStreams, const std::vector<uint32_t>& channelsPerStream,
                       const std::vector<bool>& streamIsFloat32, const std::function<OSStatus(uint64_t streamMask)>& writeUsage);

// Threads: start()/stop()/the destructor on the main thread (any one non-control thread); their work
// and every device listener run on the client's private serial control queue. The IOProc runs on the
// HAL's io thread. The accessors below are callable from any thread.
// Forbidden (not checked):
//  - calling stop() (or start(), or the destructor) from the io thread, e.g. inside the render callback: it
//    blocks the io thread on the control queue, whose teardown waits in AudioDeviceStop for the running IOProc
//    to return: a deadlock, with the device's IO stalled;
//  - destroying the client from inside onStateChange: that callback runs on the control queue inside a
//    listener block, and the destructor would free the std::function being executed and the state the block
//    returns through (use after free).
class CoreAudioClient {
public:
  CoreAudioClient();
  ~CoreAudioClient();                       // calls stop(), then cuts every listener off from the client (see Impl)
  CoreAudioClient(const CoreAudioClient&) = delete;
  CoreAudioClient& operator=(const CoreAudioClient&) = delete;

  // Main thread (runs the work synchronously on the control queue). Never changes sample rate,
  // buffer size or hog-mode policy. Refuses a hogged device, a rate other than 44.1/48 kHz, a
  // non-float32 output format, and a device whose input streams cannot be switched off for our
  // IOProc. A failed start leaves nothing behind (no IOProc, no listeners) and reports Error with
  // lastError() set. Starting while Running fails with "already running" and leaves the running client
  // (and lastError()) alone. Reads the device's maximum buffer size once (kAudioDevicePropertyBufferFrameSizeRange,
  // output scope) and publishes it in every timing snapshot as maxFrames (0 when that query failed; the start
  // does not fail for it).
  // M4: with inputs.on, step 7 switches on the input streams that carry the requested channels (planInputs) instead of
  // switching every input stream off, and the IOProc hands each cycle's inputs to the render callback. A plan or a
  // stream-usage write that fails never fails the start: every input stream goes off as before, inputsOn() reads false
  // and inputError() says why. The microphone permission is the caller's to check before asking (design §4).
  bool start(AudioDeviceID dev, RenderFn render, std::string& error, const InputRequest& inputs = {});
  void stop();                               // main thread; idempotent in every state; state becomes Stopped

  ClientState state() const { return state_.load(std::memory_order_acquire); }
  std::string lastError() const;             // own small mutex
  // M4: the running IOProc reads the ES-8 inputs (start() was asked for them and planned them); false while stopped.
  bool inputsOn() const { return inputsOn_.load(std::memory_order_acquire); }
  std::string inputError() const;            // why the last start asked for inputs and runs without; "" otherwise (own small mutex)
  DeviceTiming deviceTiming() const;         // own small mutex; re-read on buffer-size notifications
  // The latest IOProc cycle: sampleTime is the device sample of frame 0 of the buffer the IOProc wrote last,
  // so the next cycle writes from sampleTime + bufferFrames. Deadlines must be stamped from this (e.g.
  // sampleTime + 2 * bufferFrames), never from deviceSampleNow().
  // Lock-free and bounded (TimingSeqLock::tryRead): callable from real-time threads.
  bool tryTiming(TimingSnapshot& out) const noexcept RB_NONBLOCKING { return seq_.tryRead(out); }
  // Presentation-side "now": the snapshot extrapolated to the current host time, i.e. roughly the sample
  // leaving the converter. It lags the write head (the next sample our IOProc will write) by about
  // buffer + safety offset (measured: 586 frames at 512 frames, safety offset 74), so a deadline computed as
  // deviceSampleNow() + 2 * buffer can land in a buffer that is already rendered. Diagnostics only.
  // nullopt unless a valid snapshot exists.
  std::optional<int64_t> deviceSampleNow() const;
  uint32_t generation() const { return generation_.load(std::memory_order_acquire); }   // bumped by every invalidate
  // Review rounds 2-3: the timing as a completed publication (timing_publication.h): a coherent snapshot taken between
  // two equal even sequence reads (false while a listener's update runs), and whether anything began since.
  bool timingSnapshot(DeviceTiming& out, uint64_t& seq) const;
  bool timingUnchanged(uint64_t seq) const;
  // M3: moves (seq_cst) as every teardown begins, on the client's control queue (a device loss or a sample-rate change
  // tears down there directly; stop() and a failed start reach it through runSync), before the teardown stops the
  // IOProc or removes a listener; generation() moves only at the teardown's end. The plug-in's Save compares it at
  // its commit point (Bridge::clientInvalidations).
  uint32_t invalidations() const { return invalidations_.load(std::memory_order_seq_cst); }
  // Every kAudioDeviceProcessorOverload the HAL reports for the device in this process, whoever's IOProc
  // overran: in the plug-in that includes Live's own. Since the last resetCounters().
  uint32_t overloads() const;
  // Since the last resetCounters(); start() and stop() leave them.
  uint32_t badCycles() const { return badCycles_.load(std::memory_order_relaxed); }     // invalid timestamps, odd buffers, clamps
  uint64_t cycles() const { return cycles_.load(std::memory_order_relaxed); }
  // Zero overloads, badCycles and cycles. Main thread, with no IOProc and no overload listener installed (after stop(),
  // before start()): the bridge calls it at every device start.
  void resetCounters();

  // Called on the control queue after the client tore itself down because of a device event
  // (DeviceLost, or Error with lastError() explaining), or after a buffer-size change (Running, only when
  // the new timing could be read). By then no IOProc of this client runs any more (except after a
  // buffer-size change, where the client keeps running), so the callee may post to the main thread and touch
  // the renderer there. The callback must not call start() or stop() synchronously, and must not destroy the
  // client. Set it before start().
  std::function<void(ClientState)> onStateChange;
  // Called at the start of every teardown, on the thread that runs it, right after invalidations() moved and before
  // anything is stopped (a teardown in progress, for the commit-point test; nothing in production sets it). Same rules
  // as onStateChange: no start() or stop(), never destroy the client. Set it before start() or stop(); the
  // destructor's stop() calls it too.
  std::function<void()> onTeardownBegin;

private:
  struct Impl;
  Impl* impl_;
  TimingSeqLock seq_;
  std::atomic<ClientState> state_{ClientState::Stopped};
  std::atomic<uint32_t> generation_{0};
  std::atomic<uint32_t> invalidations_{0};
  std::atomic<bool> inputsOn_{false};
  std::atomic<uint32_t> badCycles_{0};
  std::atomic<uint64_t> cycles_{0};
};

}  // namespace rackbridge::bridge
