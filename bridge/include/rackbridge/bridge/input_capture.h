#pragma once
// Input capture (design §4.1): a second, input-only IOProc on any CoreAudio device with inputs, one channel into a
// ring the calibrator's worker reads. Alive only while the plug-in listens or sweeps. The Bridge owns the one
// instance of the process (Bridge::inputCapture()). The capture proc is independent of the output proc: a device
// stop or restart of the output client leaves it running (the plug-in's run ends on the new generation, and that
// end stops the capture).
//
// Ownership (a contract on the caller; nothing here checks it): start() and stop() take no holder id, and the
// lifecycle mutex orders them but does not say whose capture it is. Only the instance that holds the calibration
// (Bridge::tryBeginCalibration) starts or stops it, and it stops it while it still holds, before
// Bridge::endCalibration(): a stop after the hold is given back can stop a capture another instance has just started.
// Bridge::detach() gives a hold back but never stops a capture: a holder that detaches without stopping leaves the
// proc (and the microphone indicator) running until the next start().
//
// Threads:
//  - main: inputs(), start(), stop(), the destructor, core().takePeaks(); stop() also from the AUv2's off-main
//    disposal (the plug-in's destructor). start(), stop() and the destructor are serialised by one lifecycle mutex,
//    whatever thread calls them, so proc_, the listeners and the core's layout have one owner at a time. They make
//    HAL calls and wait for the listener queue; never call them from the capture proc or a listener.
//  - capture (the HAL's io thread for that device): the proc only, which is CaptureCore::process(): no allocation,
//    no locks (RB_NONBLOCKING; input_capture.mm is in the -Werror=function-effects list).
//  - worker: core().pop() (the ring's only consumer), core().written(), core().overruns().
//  - any thread: state(), sampleRate(), latencySeconds(), channel(), the counters, lastError() and deviceUid()
//    (own small mutex).
// The ring is never cleared: a restart on another channel leaves the old channel's unread samples ahead of the new
// ones. origin() is written() as start() found it, before the proc ran: a new consumer discards everything before it
// unread (Calibrator, its first tick). written(), read() and overruns() are monotonic across starts, so the worker's
// sample positions stay valid.
// Microphone permission: an IOProc with an input stream on is what macOS asks permission for; the plug-in asks
// first (AVCaptureDevice, design §5). inputs() only reads properties and triggers nothing.
#include <CoreAudio/CoreAudio.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/spsc_ring.h"

namespace rackbridge::bridge {

struct InputDeviceInfo {
  std::string uid;                         // kAudioDevicePropertyDeviceUID
  std::string name;
  std::vector<std::string> channelNames;   // one per input channel: kAudioObjectPropertyElementName, else "In <n>"
};

// Where a device input channel lives: the stream that carries it, the channel's index inside that stream, the
// stream's channel count and the device channel (0-based) of the stream's first channel.
struct InputChannelLocation {
  uint32_t stream{0};
  uint32_t offset{0};
  uint32_t streamChannels{0};
  uint32_t firstChannel{0};
};
// channelsPerStream: the input scope's stream configuration, in stream order. channel: 1-based. nullopt when the
// channel is 0 or past the last stream.
std::optional<InputChannelLocation> locateInputChannel(const std::vector<uint32_t>& channelsPerStream, uint32_t channel);

// One scope's kAudioDevicePropertyIOProcStreamUsage value, sized for its streams.
struct StreamUsage {
  std::vector<std::max_align_t> raw;
  UInt32 size{0};
  AudioHardwareIOProcStreamUsage* get() { return reinterpret_cast<AudioHardwareIOProcStreamUsage*>(raw.data()); }
  const AudioHardwareIOProcStreamUsage* get() const { return reinterpret_cast<const AudioHardwareIOProcStreamUsage*>(raw.data()); }
};
// `streams` flags, all off except stream `on` (-1: none), for the proc `proc`.
StreamUsage streamUsage(void* proc, uint32_t streams, int on);
// M4: the same with every stream whose bit is set in `onMask` on (stream k: bit k; streams past 63 stay off).
StreamUsage streamUsageMask(void* proc, uint32_t streams, uint64_t onMask);
// Writes one scope's usage for `proc` and reads it back (coreaudio_client.mm step 7's pattern): noErr only when the
// HAL returned the same flags. Main or the output client's control queue (HAL calls, allocates).
OSStatus applyStreamUsage(AudioDeviceID dev, AudioObjectPropertyScope scope, AudioDeviceIOProcID proc, StreamUsage& usage);
// The capture proc's usage, the mirror of the output proc's step 7 (coreaudio_client.mm): input scope, only the
// stream that carries the channel on; output scope, every stream off.
struct CaptureStreamUsage {
  StreamUsage input;
  StreamUsage output;
};
CaptureStreamUsage inputStreamUsage(void* proc, uint32_t inputStreams, uint32_t outputStreams, uint32_t chosenStream);
// The read-back check: the HAL returned the same number of streams with the same flags.
bool streamUsageMatches(const StreamUsage& asked, const AudioHardwareIOProcStreamUsage* back, UInt32 backSize);

// Which buffer of the proc's input list holds the channel, from the list's shape: one buffer per input stream (the
// HAL's list, disabled streams included), one buffer per channel (non-interleaved), or the enabled stream alone.
// nullopt for any other shape (the cycle is counted as bad). Called by the proc on every cycle.
struct CaptureTap {
  uint32_t buffer{0};
  uint32_t offset{0};    // the channel's index inside that buffer's interleaved frames
};
std::optional<CaptureTap> resolveTap(const AudioBufferList& list, uint32_t totalStreams, uint32_t totalChannels,
                                     const InputChannelLocation& loc) noexcept RB_NONBLOCKING;

// The capture proc's body without a CoreAudio call: the ring, the sample counter, the peaks and the counters.
// InputCapture owns one; the tests drive it with hand-built buffer lists.
// Threads: configure() and reset() while no proc runs (before AudioDeviceStart, after AudioDeviceStop), on main or,
// through stop(), the AUv2's off-main disposal; process() on the capture thread; pop() on the worker; takePeaks() on
// main, safe against a concurrent configure()/reset() (the meter count is atomic); the counters anywhere.
// Shapes not handled: a device whose input streams mix interleaved and non-interleaved buffers gives a started
// capture whose every cycle is bad (badCycles() grows, no sample arrives: the run ends as a lost input after its
// stall timeout); past kMaxMeterChannels device channels nothing is metered (size the meters from
// takePeaks().size(), not from inputs()).
class CaptureCore {
public:
  static constexpr size_t kRingSize = size_t(1) << 18;   // 262144 samples: 2.7 s at 96 kHz, 5.9 s at 44.1 kHz
  using Ring = SpscRing<float, kRingSize>;
  static constexpr int kMaxMeterChannels = 64;

  CaptureCore();
  // The channel to copy and the device's input layout; the channels of that channel's stream are metered from 0.
  void configure(const InputChannelLocation& loc, uint32_t totalStreams, uint32_t totalChannels);
  void reset();   // nothing metered, no layout: process() counts every cycle as bad
  // One proc cycle: resolveTap; the channel into the ring (the whole cycle, or nothing and one overrun when it does
  // not fit) and written() advanced; a max-hold peak per channel of the enabled stream, read where the list's shape
  // puts it (the tapped buffer's channels, or one buffer per channel in the per-channel layout). A list with no
  // usable buffer (no tap, no data) is one bad cycle.
  void process(const AudioBufferList* in) noexcept RB_NONBLOCKING;
  size_t pop(float* out, size_t max);   // worker: up to max samples, in order
  // Samples pushed, monotonic; a lower bound of what pop() can return (read() can pass it by up to one cycle, which
  // the proc pushes before it counts): never subtract read() from it unsigned.
  uint64_t written() const { return written_.load(std::memory_order_acquire); }
  // Samples popped, monotonic across consumers: the sample pop() returns next is number read() of the stream, so a
  // new Calibrator on a capture that has been running finds its place without counting itself.
  uint64_t read() const { return read_.load(std::memory_order_acquire); }
  uint32_t overruns() const { return overruns_.load(std::memory_order_relaxed); }   // cycles dropped: the ring was full
  uint32_t badCycles() const { return badCycles_.load(std::memory_order_relaxed); }
  // Main: the peak (fraction of full scale) of every device input channel since the last call, -1 for a channel that
  // is not metered (its stream is switched off). Empty before configure() and after reset().
  std::vector<float> takePeaks();

private:
  Ring ring_;
  std::atomic<uint64_t> written_{0}, read_{0};
  std::atomic<uint32_t> overruns_{0}, badCycles_{0};
  std::array<std::atomic<float>, kMaxMeterChannels> peaks_{};
  std::atomic<uint32_t> meterChannels_{0};   // takePeaks()'s count: configure()/reset() store it, takePeaks() loads it
  InputChannelLocation loc_{};   // process()'s layout: plain, ordered by AudioDeviceStart/Stop
  uint32_t totalStreams_{0}, totalChannels_{0};
};

class InputCapture {
public:
  enum class State : uint8_t { Stopped, Running, Lost };

  // disabled (RACKBRIDGE_NO_DEVICE): inputs() is empty and start() refuses, so no HAL call is ever made.
  explicit InputCapture(bool disabled);
  ~InputCapture();
  InputCapture(const InputCapture&) = delete;
  InputCapture& operator=(const InputCapture&) = delete;

  std::vector<InputDeviceInfo> inputs() const;
  // Stops a running capture, then opens the proc on the device with that UID, channel 1-based. Refuses (false,
  // error set, nothing left behind): disabled, no such device, a channel the device does not have, a hogged device,
  // a stream that is not float32 linear PCM, a stream-usage write that does not read back as asked, a failed
  // proc creation or start. A device whose rate changes or that disappears turns the state to Lost (lastError()
  // says which); the proc stays until stop(). The state is Running before the listeners go in, so a loss or a rate
  // change during start() is never overwritten: start() can return true with state() already Lost (lastError()
  // naming it); a caller checks state(), not only the return value. A buffer-size change of the device updates
  // latencySeconds() (its listener re-reads the timing); the calibrator reads it at every step.
  bool start(const std::string& deviceUid, uint32_t channel, std::string& error);
  void stop();   // idempotent; state Stopped

  State state() const { return state_.load(std::memory_order_acquire); }
  std::string lastError() const;
  double sampleRate() const { return rate_.load(std::memory_order_acquire); }        // 0 while stopped
  double latencySeconds() const { return latency_.load(std::memory_order_acquire); } // input latency + safety offset + buffer, 0 while stopped
  uint64_t origin() const { return origin_.load(std::memory_order_acquire); }        // core().written() when the current capture started
  uint32_t channel() const { return channel_.load(std::memory_order_acquire); }      // 1-based, 0 while stopped
  std::string deviceUid() const;                                                     // "" while stopped

  CaptureCore& core() { return *core_; }   // pop(), written(), overruns(), badCycles(), takePeaks()
  const CaptureCore& core() const { return *core_; }

private:
  static OSStatus ioProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp*, AudioBufferList*,
                         const AudioTimeStamp*, void* self) noexcept RB_NONBLOCKING;
  void setLost(const std::string& why);
  void stopLocked();            // under lifecycle_
  void removeListeners();

  const bool disabled_;
  std::unique_ptr<CaptureCore> core_;   // 1 MiB of ring: on the heap
  std::atomic<State> state_{State::Stopped};
  std::atomic<double> rate_{0.0}, latency_{0.0};
  std::atomic<uint64_t> origin_{0};
  std::atomic<uint32_t> channel_{0};
  std::atomic<uint64_t> startToken_{0};   // moved by stopLocked(); a listener block of an earlier start returns
  std::mutex lifecycle_;        // start(), stop(), the destructor: proc_, device_, listeners_, the core's layout
  AudioDeviceID device_{kAudioObjectUnknown};
  AudioDeviceIOProcID proc_{nullptr};
  void* listeners_{nullptr};    // the listener blocks and their queue (input_capture.mm)
  mutable std::mutex mutex_;    // error_ and uid_
  std::string error_, uid_;
};

}  // namespace rackbridge::bridge
