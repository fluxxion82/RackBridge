#pragma once
// Direct capture's device side (design §9.3): RackBridge Input reads a port that is not on Live's device from that
// device's own input-only IOProc. One hub per image (CaptureHub::shared(): RackBridge Input's; RackBridge's image
// compiles it through bridge/src and never calls it), at most one proc per device UID, reference-counted by the
// instances that read a direct port on it. Every input channel of the device (up to kCaptureChannels) goes into one
// CaptureRing that any number of instances read (capture_ring.h). It follows InputCapture's rules (input_capture.h):
// a refusal leaves nothing behind, a device hogged by another process is refused, and a disabled hub
// (RACKBRIDGE_NO_DEVICE) has no HAL at all. A capture is long-lived, so everything its proc relies on is watched: the
// device going away or being replaced (another AudioObjectID for the UID), its nominal rate, its buffer size, its input
// stream configuration and list (the stream objects themselves, not only their channel counts), every input
// stream's virtual format, and hog mode (another process taking the device). Any change re-reads the device's facts
// and checks them in one place (checkLocked); a fact that no longer holds turns the device Lost, and service() reopens
// it (a new proc, new listeners, a new ring generation) or refuses it. A proc that stops being called while every
// property still reads fine is caught by service()'s watchdog on the ring's write position (19a-R3: Lost, "no input
// from 'ES-8'", after kCaptureStall without a write). Live's microphone authorization is read before every open and
// again, at most once a second, from service() while a device is held: denied or restricted closes it (Denied, 0 V)
// until it is granted; not determined (19a-R2) asks macOS once (its prompt, attributed to the host) and starts nothing
// (Asking, 0 V) until it is authorized. Since RackBridge Input acquires only after a real-time block asked (its
// DirectDemand), none of this happens at load, in a scan or under auval.
//
// The HAL sits behind CaptureHal (capture_hub.mm's CoreAudio one; tests a fake), so the lifecycle, the listeners'
// late notifications and the permission are tested without a device. The CoreAudio one's listener blocks are tested
// too: their two CoreAudio calls sit behind CaptureListenerCalls.
//
// Threads:
//  - main: acquire(), service() (OnIdle), release(); release() also from an instance's destructor on the AUv2's
//    off-main disposal. One lifecycle mutex serialises them (as InputCapture's start/stop): they make HAL calls; never
//    call them from a render thread, the capture proc or a listener.
//  - capture (the HAL's io thread of that device): ioProc -> captureCycle(): no allocation, no locks (RB_NONBLOCKING;
//    capture_hub.mm is on the -Werror=function-effects list).
//  - listener (the HAL's serial queue): a notification reaches its Device only through a ListenerGuard (a shared_ptr
//    the sink holds) under the guard's mutex; close nulls the guard under that mutex after unsubscribing, so a late
//    notification (CoreAudio may still deliver one) finds null and returns without touching freed storage.
//  - render: only the CaptureRing a reference keeps alive (never the hub).
//  - any non-render thread: status(), disabled().
// The ring acquire() returns stays valid, at the same address, until the matching release(); it exists also while the
// device is not Running (its state() says so); a reopen reuses it with a new generation.
#include <CoreAudio/CoreAudio.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <unistd.h>
#include "rackbridge/bridge/capture_ring.h"
#include "rackbridge/bridge/nonblocking.h"

namespace rackbridge::bridge {

inline constexpr uint32_t kMaxCaptureStreams = 16;
inline constexpr std::chrono::seconds kCaptureRetry{2};   // design §9.3: a missing device is retried every 2 s
inline constexpr std::chrono::seconds kPermissionCheck{1};   // a running capture's authorization is re-read this often
// 19a-R3: a Running device whose ring has not moved for this long is Lost ("no input from"): 500 ms, at least four
// device cycles at the largest buffer (4096 frames at 44.1 kHz: 93 ms each). Before an open's first write the bound is
// kCaptureStartGrace (a USB device can take a while to start). Each reader already plays 0 V after its hold bound
// (capture_ring.h kHoldBoundSeconds, 250 ms); this turns the device itself Lost and reopens it every kCaptureRetry.
inline constexpr std::chrono::milliseconds kCaptureStall{500};
inline constexpr std::chrono::seconds kCaptureStartGrace{2};

// The device's input streams in order: each one's channel count and the device channel (0-based) of its first channel.
struct CaptureLayout {
  uint32_t streams{0};
  uint32_t channels{0};   // every input channel of the device
  std::array<uint32_t, kMaxCaptureStreams> first{};
  std::array<uint32_t, kMaxCaptureStreams> count{};
};
// From the input scope's stream configuration; nullopt for no stream, a stream of no channel or more than
// kMaxCaptureStreams streams.
std::optional<CaptureLayout> captureLayout(const std::vector<uint32_t>& channelsPerStream);

// The proc's body: one cycle of the device's input buffer list into the ring, every channel below ring.channels().
// Shapes (resolveTap's): one buffer per input stream (interleaved within it), or one buffer per channel. A buffer whose
// data is null (a stream the HAL left out) writes zeros for its channels, provided another buffer carries frames. Every
// non-null buffer must hold whole frames of its width and all the same number of them; any other cycle (another shape,
// a zero-length or short buffer beside full ones, no data at all, more than kMaxCaptureCycle frames) is one bad cycle
// (ring.badCycle()) and nothing is written.
bool captureCycle(const AudioBufferList* in, const CaptureLayout& layout, CaptureRing& ring) noexcept RB_NONBLOCKING;

// ---- The HAL as the hub uses it ----
enum class CapturePermission : uint8_t { Authorized, NotDetermined, Denied, Restricted };
enum class CaptureEvent : uint8_t { Alive, Rate, Buffer, Streams, Format, Hog };

// What the hub needs to know about a device, read in one go (main or the listener queue).
struct CaptureDeviceFacts {
  bool found{false};                       // a device with that UID exists
  std::string error;                       // found but not readable (its input streams, its rate)
  AudioObjectID device{kAudioObjectUnknown};
  bool alive{true};
  pid_t hogPid{-1};
  std::vector<uint32_t> streamChannels;    // input streams, in order
  std::vector<AudioObjectID> streamIds;    // the input stream objects, in the same order
  uint32_t outputStreams{0};
  bool float32{false};                     // every input stream's virtual format is float32 linear PCM
  double rate{0.0};
  uint32_t bufferFrames{0};
  double inputLatencySeconds{0.0};         // buffer + safety offset + device and first stream's input latency
};

class CaptureHal {
public:
  virtual ~CaptureHal() = default;
  // Live's microphone authorization (the process's; no dialog is shown by reading it).
  virtual CapturePermission permission() = 0;
  // Not determined: asks for it (requestAccessForMediaType:; macOS shows its prompt, attributed to the host). Returns at
  // once; the answer is read back through permission().
  virtual void requestPermission() = 0;
  virtual CaptureDeviceFacts facts(const std::string& uid) = 0;
  // The input-only proc: created with every input stream on and every output stream off, read back. "" or why not
  // (nothing left behind).
  virtual std::string createProc(const CaptureDeviceFacts& f, AudioDeviceIOProc proc, void* context, AudioDeviceIOProcID& id) = 0;
  virtual std::string start(AudioObjectID device, AudioDeviceIOProcID id) = 0;
  virtual void destroyProc(AudioObjectID device, AudioDeviceIOProcID id) = 0;   // stops first; returns once it does not run
  // Listeners for every CaptureEvent on f.device and on each of f.streamIds (the format); each notification calls
  // sink(event) on one serial queue. nullptr: not all could be installed (none is left). unsubscribe() removes them and
  // drains the queue; a late notification may still reach the sink afterwards (CoreAudio's caveat), which is why the
  // hub's sink goes through a guard. Every listener owns a reference to the sink (I-D3), so the sink lives as long as
  // anything can call it.
  virtual void* subscribe(const CaptureDeviceFacts& f, std::function<void(CaptureEvent)> sink) = 0;
  virtual void unsubscribe(void* subscription) = 0;
};

// The two CoreAudio calls behind the CoreAudio CaptureHal's subscribe() and unsubscribe():
// AudioObjectAddPropertyListenerBlock and AudioObjectRemovePropertyListenerBlock. The queue (a dispatch_queue_t) and the
// block (an AudioObjectPropertyListenerBlock) are passed as opaque pointers, since their types differ between
// Objective-C++ and C++ translation units. The default makes the real calls. The tests pass a fake that keeps its own
// copy of each block, as CoreAudio does, and calls the blocks in the orders CoreAudio can: during the device's
// teardown, while unsubscribe() removes them, after it has returned, from another thread. That way the blocks
// subscribe() builds, what they capture and when they are released are tested without a device (I-D3).
class CaptureListenerCalls {
public:
  virtual ~CaptureListenerCalls() = default;
  virtual OSStatus add(AudioObjectID object, const AudioObjectPropertyAddress& address, void* queue, void* block) = 0;
  virtual OSStatus remove(AudioObjectID object, const AudioObjectPropertyAddress& address, void* queue, void* block) = 0;
};
// `listeners` null: the real CoreAudio calls.
std::unique_ptr<CaptureHal> makeCoreAudioCaptureHal(std::shared_ptr<CaptureListenerCalls> listeners = nullptr);

struct CaptureDeviceStatus {
  CaptureDeviceState state{CaptureDeviceState::Closed};
  std::string error;                 // why it is not Running: "'ES-8' is not connected", "the inputs of 'ES-8' changed", ...
  std::string name;                  // as acquire() named it
  double rate{0.0};                  // the nominal rate it was opened at (0 while not Running)
  uint32_t bufferFrames{0};
  double inputLatencySeconds{0.0};
  uint32_t channels{0};              // the device's input channels (the ring keeps up to kCaptureChannels)
  uint32_t refs{0};
};

class CaptureHub {
public:
  // hal null: disabled (RACKBRIDGE_NO_DEVICE): every device reads Disabled and nothing reaches CoreAudio.
  explicit CaptureHub(std::unique_ptr<CaptureHal> hal);
  ~CaptureHub();   // closes every device (tests; shared() is never destroyed)
  CaptureHub(const CaptureHub&) = delete;
  CaptureHub& operator=(const CaptureHub&) = delete;

  // The image's hub, created at the first call: disabled when RACKBRIDGE_NO_DEVICE is set (not empty, not "0"), else on
  // makeCoreAudioCaptureHal(). Leaked on purpose and the image pinned (RTLD_NODELETE), as Bridge::shared().
  static CaptureHub& shared();

  // Main. One more reference on the device with that UID (`name` only for the texts, fixed by the first acquire); the
  // first opens it. Returns its ring (never null). A refusal leaves nothing open; the status says why; service() retries.
  const CaptureRing* acquire(const std::string& uid, const std::string& name);
  // Main (or the AUv2's off-main disposal). One reference less; at 0 the proc is destroyed, the listeners removed and
  // guarded, the ring freed. The caller guarantees no render thread still reads the ring (RackBridge Input's pins).
  void release(const std::string& uid);
  // Main, from OnIdle (any number of instances call it): at most every kPermissionCheck, Live's microphone authorization
  // is read and, when denied or restricted, every running capture is gated (its ring Lost: 0 V at once), closed and
  // marked Denied (not determined: Asking, asked again); once authorized, every Asking or Denied device opens at once;
  // a running device whose ring has not moved for kCaptureStall (kCaptureStartGrace before its first
  // write) turns Lost, "no input from '<name>'"; then every device with a reference that is Missing, Lost, Refused or
  // Denied is closed and opened again once kCaptureRetry passed since its last attempt (a new generation: readers
  // re-prime).
  void service(std::chrono::steady_clock::time_point now);

  CaptureDeviceStatus status(const std::string& uid) const;   // Closed with refs 0 for a UID nobody holds
  bool disabled() const { return hal_ == nullptr; }

private:
  struct Device;          // capture_hub.mm: the ring, the proc, the layout, the subscription, the status
  struct ListenerGuard;   // capture_hub.mm: the Device a sink may reach, under its own mutex
  void openLocked(Device& d, std::chrono::steady_clock::time_point now);   // under lifecycle_
  void askLocked();   // under lifecycle_: requestPermission() once while not determined (permissionAsked_)
  void closeLocked(Device& d);
  // The open's facts against `f` (the notification and the post-subscription paths alike): Lost with the reason when
  // one no longer holds, else the buffer size and latency updated. Under the device's guard mutex.
  void checkLocked(Device& d, const CaptureDeviceFacts& f);
  static OSStatus ioProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp*, AudioBufferList*,
                         const AudioTimeStamp*, void* device) noexcept RB_NONBLOCKING;

  const std::unique_ptr<CaptureHal> hal_;
  mutable std::mutex lifecycle_;   // acquire, release, service, status, the destructor: devices_, every proc and subscription
  std::map<std::string, std::unique_ptr<Device>> devices_;
  std::chrono::steady_clock::time_point lastPermissionCheck_{};   // under lifecycle_
  bool permissionAsked_{false};   // under lifecycle_: requestPermission() made; cleared once the answer is read
};

}  // namespace rackbridge::bridge
