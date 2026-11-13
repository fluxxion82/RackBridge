// Direct capture's hub (design §9.3, capture_hub.h) and its CoreAudio HAL. Objective-C++ only for blocks and a dispatch
// queue (the device listeners), as input_capture.mm; no Objective-C class and no Objective-C syntax (the microphone
// authorization is read through the Objective-C runtime's C API), so it builds as C++ too, with or without ARC.
#include "rackbridge/bridge/capture_hub.h"
#include "rackbridge/bridge/input_capture.h"   // streamUsageMask, applyStreamUsage (input_capture.mm)
#include <Block.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <algorithm>
#include <cstdlib>
#include "hal_props.h"

#if __has_feature(objc_arc)
#define RB_BLOCK_COPY(b) (b)
#define RB_BLOCK_RELEASE(b) ((void)0)
#define RB_QUEUE_RELEASE(q) ((void)0)
#define RB_OPAQUE(p) ((__bridge void*)(p))
#define RB_FROM_OPAQUE(T, p) ((__bridge T)(p))
#else
#define RB_BLOCK_COPY(b) Block_copy(b)
#define RB_BLOCK_RELEASE(b) Block_release(b)
#define RB_QUEUE_RELEASE(q) dispatch_release(q)
#define RB_OPAQUE(p) ((void*)(p))
#define RB_FROM_OPAQUE(T, p) ((T)(p))
#endif

namespace rackbridge::bridge {

using namespace hal;

namespace {

bool envFlag(const char* name) {
  const char* v = std::getenv(name);
  return v && *v && std::string(v) != "0";
}

// Pins this image for the life of the process (bridge.mm's pinOwnImage, which RackBridge Input's image does not have):
// the hub is leaked and its listener blocks jump into this image.
void hubImageAnchor() {}
void pinHubImage() {
  Dl_info info{};
  if (dladdr(reinterpret_cast<const void*>(&hubImageAnchor), &info) == 0 || info.dli_fname == nullptr) return;
  if (dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE) == nullptr) dlopen(info.dli_fname, RTLD_NOW | RTLD_NODELETE);
}

// ---- CoreAudio ----

// [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] ("soun") through the runtime's C API: reading it
// shows nothing. AVFoundation is linked (bridge/CMakeLists.txt, the effect's xcconfig); without the class, NotDetermined.
CapturePermission microphonePermission() {
  Class cls = objc_getClass("AVCaptureDevice");
  if (cls == nullptr) return CapturePermission::NotDetermined;
  using Fn = long (*)(Class, SEL, CFStringRef);
  const long status = reinterpret_cast<Fn>(objc_msgSend)(cls, sel_registerName("authorizationStatusForMediaType:"), CFSTR("soun"));
  switch (status) {   // AVAuthorizationStatus
    case 1: return CapturePermission::Restricted;
    case 2: return CapturePermission::Denied;
    case 3: return CapturePermission::Authorized;
    default: return CapturePermission::NotDetermined;
  }
}

const AudioObjectPropertyAddress kAlive{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
const AudioObjectPropertyAddress kRate{kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
const AudioObjectPropertyAddress kBuffer{kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
const AudioObjectPropertyAddress kConfig{kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain};
const AudioObjectPropertyAddress kStreams{kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain};
const AudioObjectPropertyAddress kFormat{kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
const AudioObjectPropertyAddress kHog{kAudioDevicePropertyHogMode, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

// [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:] through the runtime's C API (19a-R2):
// macOS shows its prompt, attributed to the host (Live); the hub reads the answer back with microphonePermission().
// Called only by CaptureHub::askLocked: on main, after a real-time block asked for a direct port, never at load.
void requestMicrophone() {
  Class cls = objc_getClass("AVCaptureDevice");
  if (cls == nullptr) return;
  using Fn = void (*)(Class, SEL, CFStringRef, void (^)(BOOL));
  reinterpret_cast<Fn>(objc_msgSend)(cls, sel_registerName("requestAccessForMediaType:completionHandler:"), CFSTR("soun"),
                                     ^(BOOL) {});
}

// The sink every listener block of one subscription calls.
using Sink = std::shared_ptr<const std::function<void(CaptureEvent)>>;

// One listener block, owning a reference to the sink (+1: Block_copy under MRC, strong under ARC). Built here, in a
// plain function from its parameters, never inside a lambda (I-D3): a block literal inside a lambda that captured a
// variable by reference captures that reference too, not a copy (clang). subscribe() used to build its blocks in a
// [&] lambda, so every block pointed at subscribe()'s `shared` on its stack frame, and the first notification after
// subscribe() returned, the ES-8's teardown when its cable was pulled, called through whatever that dead stack slot
// held (Live: SIGSEGV at 0x18 in std::function::operator()). A block that owns the sink stays valid for as long as
// CoreAudio holds it, also for a notification it delivers after unsubscribe() (the hub's guard makes that one do
// nothing).
AudioObjectPropertyListenerBlock makeListenerBlock(Sink sink, CaptureEvent e) {
  AudioObjectPropertyListenerBlock b = ^(UInt32, const AudioObjectPropertyAddress*) { (*sink)(e); };
  return RB_BLOCK_COPY(b);
}

// CaptureListenerCalls' default: the real calls.
class RealListenerCalls final : public CaptureListenerCalls {
public:
  OSStatus add(AudioObjectID object, const AudioObjectPropertyAddress& address, void* queue, void* block) override {
    return AudioObjectAddPropertyListenerBlock(object, &address, RB_FROM_OPAQUE(dispatch_queue_t, queue),
                                               RB_FROM_OPAQUE(AudioObjectPropertyListenerBlock, block));
  }
  OSStatus remove(AudioObjectID object, const AudioObjectPropertyAddress& address, void* queue, void* block) override {
    return AudioObjectRemovePropertyListenerBlock(object, &address, RB_FROM_OPAQUE(dispatch_queue_t, queue),
                                                  RB_FROM_OPAQUE(AudioObjectPropertyListenerBlock, block));
  }
};

class CoreAudioCaptureHal final : public CaptureHal {
public:
  explicit CoreAudioCaptureHal(std::shared_ptr<CaptureListenerCalls> listeners)
      : listeners_(listeners ? std::move(listeners) : std::make_shared<RealListenerCalls>()) {}
  CapturePermission permission() override { return microphonePermission(); }
  void requestPermission() override { requestMicrophone(); }

  CaptureDeviceFacts facts(const std::string& uid) override {
    CaptureDeviceFacts f;
    const AudioDeviceID dev = deviceForUid(uid);
    if (dev == kAudioObjectUnknown) return f;
    f.found = true;
    f.device = dev;
    UInt32 alive = 1;
    if (getProp(dev, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, alive) == noErr) f.alive = alive != 0;
    pid_t hog = -1;
    if (getProp(dev, kAudioDevicePropertyHogMode, kAudioObjectPropertyScopeGlobal, hog) == noErr) f.hogPid = hog;
    f.streamChannels = streamChannels(dev, kAudioObjectPropertyScopeInput);
    const auto inStreams = objectList(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
    f.streamIds.assign(inStreams.begin(), inStreams.end());
    f.outputStreams = uint32_t(objectList(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput).size());
    if (f.streamChannels.empty() || f.streamChannels.size() != inStreams.size()) {
      f.error = "its input streams cannot be read";
      return f;
    }
    f.float32 = true;
    for (const AudioStreamID s : inStreams) {
      AudioStreamBasicDescription d{};
      if (getProp(s, kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, d) != noErr ||
          d.mFormatID != kAudioFormatLinearPCM || !(d.mFormatFlags & kAudioFormatFlagIsFloat) || d.mBitsPerChannel != 32)
        f.float32 = false;
    }
    Float64 rate = 0;
    UInt32 buffer = 0;
    if (getProp(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rate) != noErr || !(rate > 0) ||
        getProp(dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, buffer) != noErr) {
      f.error = "its rate or buffer cannot be read";
      return f;
    }
    f.rate = rate;
    f.bufferFrames = buffer;
    f.inputLatencySeconds = inputLatency(dev, inStreams[0], rate);
    return f;
  }

  std::string createProc(const CaptureDeviceFacts& f, AudioDeviceIOProc proc, void* context, AudioDeviceIOProcID& id) override {
    id = nullptr;
    OSStatus st = AudioDeviceCreateIOProcID(f.device, proc, context, &id);
    if (st != noErr || !id) {
      id = nullptr;
      return statusText("AudioDeviceCreateIOProcID failed", st);
    }
    const uint32_t streams = uint32_t(f.streamChannels.size());
    const uint64_t allOn = streams >= 64 ? ~uint64_t(0) : (uint64_t(1) << streams) - 1;
    StreamUsage in = streamUsageMask(reinterpret_cast<void*>(id), streams, allOn);
    st = applyStreamUsage(f.device, kAudioObjectPropertyScopeInput, id, in);
    if (st == noErr && f.outputStreams > 0) {
      StreamUsage out = streamUsageMask(reinterpret_cast<void*>(id), f.outputStreams, 0);
      st = applyStreamUsage(f.device, kAudioObjectPropertyScopeOutput, id, out);
    }
    if (st != noErr) {
      AudioDeviceDestroyIOProcID(f.device, id);
      id = nullptr;
      return statusText("could not set the capture's stream usage", st);
    }
    return {};
  }

  std::string start(AudioObjectID device, AudioDeviceIOProcID id) override {
    const OSStatus st = AudioDeviceStart(device, id);
    return st == noErr ? std::string() : statusText("AudioDeviceStart failed", st);
  }

  void destroyProc(AudioObjectID device, AudioDeviceIOProcID id) override {
    AudioDeviceStop(device, id);   // returns once the proc is not running
    AudioDeviceDestroyIOProcID(device, id);
  }

  void* subscribe(const CaptureDeviceFacts& f, std::function<void(CaptureEvent)> sink) override {
    auto* s = new Subscription;
    s->queue = dispatch_queue_create("com.rackbridge.capturehub", DISPATCH_QUEUE_SERIAL);
    const Sink shared = std::make_shared<const std::function<void(CaptureEvent)>>(std::move(sink));
    bool ok = listen(*s, f.device, kAlive, shared, CaptureEvent::Alive) &&
              listen(*s, f.device, kRate, shared, CaptureEvent::Rate) &&
              listen(*s, f.device, kBuffer, shared, CaptureEvent::Buffer) &&
              listen(*s, f.device, kConfig, shared, CaptureEvent::Streams) &&
              listen(*s, f.device, kStreams, shared, CaptureEvent::Streams) &&
              listen(*s, f.device, kHog, shared, CaptureEvent::Hog);
    for (const AudioObjectID st : f.streamIds) ok = ok && listen(*s, st, kFormat, shared, CaptureEvent::Format);   // the opened streams
    if (!ok) {
      unsubscribe(s);
      return nullptr;
    }
    return s;
  }

  void unsubscribe(void* subscription) override {
    auto* s = static_cast<Subscription*>(subscription);
    if (!s) return;
    for (const Listener& l : s->listeners) listeners_->remove(l.object, l.address, RB_OPAQUE(s->queue), RB_OPAQUE(l.block));
    dispatch_sync(s->queue, ^{});   // a block already queued has run
    for (Listener& l : s->listeners) {
      RB_BLOCK_RELEASE(l.block);
      l.block = nullptr;
    }
    RB_QUEUE_RELEASE(s->queue);
    delete s;
  }

private:
  struct Listener {
    AudioObjectID object;
    AudioObjectPropertyAddress address;
    AudioObjectPropertyListenerBlock block;
  };
  struct Subscription {
    dispatch_queue_t queue{nullptr};
    std::vector<Listener> listeners;
  };

  // One listener: its block, installed on the subscription's queue and kept for unsubscribe(). False: not installed.
  bool listen(Subscription& s, AudioObjectID object, const AudioObjectPropertyAddress& a, const Sink& sink, CaptureEvent e) {
    AudioObjectPropertyListenerBlock block = makeListenerBlock(sink, e);
    if (listeners_->add(object, a, RB_OPAQUE(s.queue), RB_OPAQUE(block)) != noErr) {
      RB_BLOCK_RELEASE(block);
      return false;
    }
    s.listeners.push_back({object, a, block});
    return true;
  }

  const std::shared_ptr<CaptureListenerCalls> listeners_;
};

}  // namespace

std::unique_ptr<CaptureHal> makeCoreAudioCaptureHal(std::shared_ptr<CaptureListenerCalls> listeners) {
  return std::make_unique<CoreAudioCaptureHal>(std::move(listeners));
}

// ---- the proc's body ----

std::optional<CaptureLayout> captureLayout(const std::vector<uint32_t>& channelsPerStream) {
  if (channelsPerStream.empty() || channelsPerStream.size() > kMaxCaptureStreams) return std::nullopt;
  CaptureLayout l;
  for (const uint32_t n : channelsPerStream) {
    if (n == 0) return std::nullopt;
    l.first[l.streams] = l.channels;
    l.count[l.streams] = n;
    l.channels += n;
    ++l.streams;
  }
  return l;
}

bool captureCycle(const AudioBufferList* in, const CaptureLayout& layout, CaptureRing& ring) noexcept RB_NONBLOCKING {
  if (in == nullptr || layout.streams == 0) { ring.badCycle(); return false; }
  const uint32_t n = in->mNumberBuffers;
  const bool perStream = n == layout.streams;                  // the HAL's list: one buffer per input stream
  const bool perChannel = !perStream && n == layout.channels;  // non-interleaved: one buffer per channel
  if (!perStream && !perChannel) { ring.badCycle(); return false; }
  // Every buffer with data: its width, whole frames, the same count as the others. Nothing is written before all pass.
  bool seen = false;
  uint32_t frames = 0;
  for (uint32_t b = 0; b < n; ++b) {
    const AudioBuffer& ab = in->mBuffers[b];
    const uint32_t width = perStream ? layout.count[b] : 1;
    if (ab.mData == nullptr) continue;
    const uint32_t frameBytes = uint32_t(sizeof(float)) * width;
    if (ab.mNumberChannels != width || ab.mDataByteSize % frameBytes != 0) { ring.badCycle(); return false; }
    const uint32_t f = ab.mDataByteSize / frameBytes;
    if (seen && f != frames) { ring.badCycle(); return false; }
    frames = f;
    seen = true;
  }
  if (!seen || frames == 0 || frames > kMaxCaptureCycle) { ring.badCycle(); return false; }
  const uint32_t kept = ring.channels();
  const uint64_t f0 = ring.begin(frames);
  for (uint32_t b = 0; b < n; ++b) {
    const AudioBuffer& ab = in->mBuffers[b];
    const uint32_t width = perStream ? layout.count[b] : 1;
    const uint32_t first = perStream ? layout.first[b] : b;
    const float* data = static_cast<const float*>(ab.mData);
    for (uint32_t c = 0; c < width && first + c < kept; ++c)
      for (uint32_t i = 0; i < frames; ++i) ring.put(f0 + i, first + c, data ? data[size_t(i) * width + c] : 0.f);
  }
  ring.end(frames);
  return true;
}

// ---- the hub ----

struct CaptureHub::ListenerGuard {
  std::mutex mutex;          // held by a sink for its whole handling and by close while it nulls `device`
  Device* device{nullptr};
};

// One device: its ring (for the life of the entry), the proc and subscription while open, the status.
struct CaptureHub::Device {
  std::string uid, name;     // fixed at the first acquire (sinks read the name)
  uint32_t refs{0};
  std::unique_ptr<CaptureRing> ring{std::make_unique<CaptureRing>()};
  CaptureLayout layout;                       // the proc's: plain, ordered by start/destroyProc
  std::vector<uint32_t> openStreams;          // the facts the open relied on (checkLocked compares them)
  std::vector<AudioObjectID> openStreamIds;
  double openRate{0.0};
  AudioObjectID device{kAudioObjectUnknown};
  AudioDeviceIOProcID proc{nullptr};
  void* subscription{nullptr};
  std::shared_ptr<ListenerGuard> guard;       // this open's; the sink holds a copy
  std::chrono::steady_clock::time_point lastAttempt{};
  // service()'s watchdog (under lifecycle_): the ring's write position it last saw, since when, and whether this open
  // has written at all (before the first write the bound is kCaptureStartGrace).
  uint64_t watchWritten{0};
  std::chrono::steady_clock::time_point watchSince{};
  bool delivered{false};
  mutable std::mutex statusMutex;             // status (sinks write Lost, the buffer and the latency)
  CaptureDeviceStatus status;
  void setStatus(CaptureDeviceState s, std::string error) {
    std::lock_guard<std::mutex> g(statusMutex);
    status.state = s;
    status.error = std::move(error);
  }
  CaptureDeviceState state() const {
    std::lock_guard<std::mutex> g(statusMutex);
    return status.state;
  }
};

CaptureHub::CaptureHub(std::unique_ptr<CaptureHal> hal) : hal_(std::move(hal)) {}

CaptureHub::~CaptureHub() {
  std::lock_guard<std::mutex> life(lifecycle_);
  for (auto& [uid, d] : devices_) closeLocked(*d);
  devices_.clear();
}

CaptureHub& CaptureHub::shared() {
  static CaptureHub* const hub = [] {
    pinHubImage();
    return new CaptureHub(envFlag("RACKBRIDGE_NO_DEVICE") ? nullptr : makeCoreAudioCaptureHal());
  }();
  return *hub;
}

const CaptureRing* CaptureHub::acquire(const std::string& uid, const std::string& name) {
  std::lock_guard<std::mutex> life(lifecycle_);
  std::unique_ptr<Device>& slot = devices_[uid];
  if (!slot) {
    slot = std::make_unique<Device>();
    slot->uid = uid;
    slot->name = name;
    slot->status.name = name;
  }
  Device& d = *slot;
  {
    std::lock_guard<std::mutex> g(d.statusMutex);
    d.status.refs = ++d.refs;
  }
  if (d.refs == 1) openLocked(d, std::chrono::steady_clock::now());
  return d.ring.get();
}

void CaptureHub::release(const std::string& uid) {
  std::lock_guard<std::mutex> life(lifecycle_);
  const auto it = devices_.find(uid);
  if (it == devices_.end() || it->second->refs == 0) return;
  Device& d = *it->second;
  {
    std::lock_guard<std::mutex> g(d.statusMutex);
    d.status.refs = --d.refs;
  }
  if (d.refs > 0) return;
  closeLocked(d);
  devices_.erase(it);   // the ring goes with it: no reader holds it (the caller's guarantee); no sink can reach it
}

void CaptureHub::service(std::chrono::steady_clock::time_point now) {
  if (disabled()) return;
  std::lock_guard<std::mutex> life(lifecycle_);
  if (devices_.empty()) return;   // every instance's OnIdle calls this: nothing to read while nobody captures
  // A grant can be withdrawn while a capture runs (a "Don't Allow" on the prompt a NotDetermined start raised, or a
  // revocation in System Settings), and macOS then delivers silence that the trim would turn into a voltage.
  // A reset to not determined (tccutil) likewise: the capture closes and macOS is asked again (19a-R2). A grant opens
  // every device waiting on the answer at once, not at its next retry.
  if (now - lastPermissionCheck_ >= kPermissionCheck) {
    lastPermissionCheck_ = now;
    const CapturePermission perm = hal_->permission();
    if (perm != CapturePermission::NotDetermined) permissionAsked_ = false;   // answered: a later reset asks again
    const bool denied = perm == CapturePermission::Denied || perm == CapturePermission::Restricted;
    const bool asking = perm == CapturePermission::NotDetermined;
    for (auto& [uid, d] : devices_) {
      if (d->refs == 0) continue;
      const CaptureDeviceState s = d->state();
      if (s == CaptureDeviceState::Running && (denied || asking)) {
        d->ring->setLost();   // render plays 0 V from its next block, before the close below
        closeLocked(*d);
        d->setStatus(denied ? CaptureDeviceState::Denied : CaptureDeviceState::Asking,
                     denied ? kMicrophoneDenied : kMicrophoneAsking);
        d->lastAttempt = now;
        if (asking) askLocked();
      } else if (denied && s == CaptureDeviceState::Asking) {
        d->setStatus(CaptureDeviceState::Denied, kMicrophoneDenied);   // "Don't Allow": say so now
      } else if (perm == CapturePermission::Authorized &&
                 (s == CaptureDeviceState::Asking || s == CaptureDeviceState::Denied)) {
        closeLocked(*d);
        openLocked(*d, now);
      }
    }
  }
  // The watchdog (19a-R3): a proc that stopped being called (another process's hog mode before its notification, a USB
  // stream that stops without a property change, HAL I/O stopped) leaves the ring Running and unmoved. Judged by the
  // write position between ticks, so a main thread that stalls never makes a delivering device look stopped.
  for (auto& [uid, d] : devices_) {
    if (d->refs == 0 || d->state() != CaptureDeviceState::Running) continue;
    const uint64_t w = d->ring->written();
    if (w != d->watchWritten) {
      d->watchWritten = w;
      d->watchSince = now;
      d->delivered = true;
    } else if (now - d->watchSince > (d->delivered ? std::chrono::steady_clock::duration(kCaptureStall)
                                                   : std::chrono::steady_clock::duration(kCaptureStartGrace))) {
      d->ring->setLost();   // render plays 0 V from its next block
      d->setStatus(CaptureDeviceState::Lost, "no input from '" + d->name + "'");
      d->lastAttempt = now;   // reopened after kCaptureRetry
    }
  }
  for (auto& [uid, d] : devices_) {
    if (d->refs == 0 || now - d->lastAttempt < kCaptureRetry) continue;
    const CaptureDeviceState s = d->state();
    if (s == CaptureDeviceState::Missing || s == CaptureDeviceState::Lost || s == CaptureDeviceState::Refused ||
        s == CaptureDeviceState::Denied || s == CaptureDeviceState::Asking) {
      closeLocked(*d);
      openLocked(*d, now);
    }
  }
}

CaptureDeviceStatus CaptureHub::status(const std::string& uid) const {
  std::lock_guard<std::mutex> life(lifecycle_);
  const auto it = devices_.find(uid);
  if (it == devices_.end()) return CaptureDeviceStatus{};
  std::lock_guard<std::mutex> g(it->second->statusMutex);
  return it->second->status;
}

void CaptureHub::checkLocked(Device& d, const CaptureDeviceFacts& f) {
  if (d.state() != CaptureDeviceState::Running) return;   // an earlier notice already said why
  std::string why;
  if (!f.found || !f.alive) why = "'" + d.name + "' was lost";
  else if (f.device != d.device) why = "'" + d.name + "' was replaced";
  else if (!f.error.empty()) why = "'" + d.name + "': " + f.error;
  else if (f.rate != d.openRate) why = "the sample rate of '" + d.name + "' changed";
  else if (f.streamChannels != d.openStreams || f.streamIds != d.openStreamIds) why = "the inputs of '" + d.name + "' changed";
  else if (!f.float32) why = "the input format of '" + d.name + "' changed (float32 only)";
  else if (f.hogPid != -1 && f.hogPid != getpid()) why = "'" + d.name + "' is hogged by pid " + std::to_string(f.hogPid);
  else if (f.bufferFrames == 0 || f.bufferFrames > kMaxCaptureCycle)
    why = "the buffer of '" + d.name + "' is " + std::to_string(f.bufferFrames) + " frames (direct capture takes 1 to " +
          std::to_string(kMaxCaptureCycle) + ")";
  if (!why.empty()) {
    d.ring->setLost();   // render plays 0 V from its next block
    d.setStatus(CaptureDeviceState::Lost, std::move(why));
    return;
  }
  d.ring->setBufferFrames(f.bufferFrames);
  std::lock_guard<std::mutex> g(d.statusMutex);
  d.status.bufferFrames = f.bufferFrames;
  d.status.inputLatencySeconds = f.inputLatencySeconds;
}

void CaptureHub::openLocked(Device& d, std::chrono::steady_clock::time_point now) {
  d.lastAttempt = now;
  if (disabled()) {
    d.setStatus(CaptureDeviceState::Disabled, "direct capture disabled by RACKBRIDGE_NO_DEVICE");
    return;
  }
  const auto fail = [&](CaptureDeviceState s, std::string why) {
    closeLocked(d);   // nothing left behind
    d.setStatus(s, std::move(why));
  };
  const CapturePermission perm = hal_->permission();
  if (perm == CapturePermission::Denied || perm == CapturePermission::Restricted)
    return fail(CaptureDeviceState::Denied, kMicrophoneDenied);
  // 19a-R2: not determined, nothing starts (while macOS's prompt is up the HAL delivers zeros, which the trim would
  // turn into its offset): macOS is asked once (its prompt, attributed to the host; no dialog of ours) and service()
  // opens the device at its first check after the grant.
  if (perm == CapturePermission::NotDetermined) {
    askLocked();
    return fail(CaptureDeviceState::Asking, kMicrophoneAsking);
  }
  permissionAsked_ = false;
  const CaptureDeviceFacts f = hal_->facts(d.uid);
  if (!f.found) return fail(CaptureDeviceState::Missing, "'" + d.name + "' is not connected");
  if (!f.error.empty()) return fail(CaptureDeviceState::Refused, "'" + d.name + "': " + f.error);
  if (f.hogPid != -1 && f.hogPid != getpid())
    return fail(CaptureDeviceState::Refused, "'" + d.name + "' is hogged by pid " + std::to_string(f.hogPid));
  const std::optional<CaptureLayout> layout = captureLayout(f.streamChannels);
  if (!layout) return fail(CaptureDeviceState::Refused, "the input streams of '" + d.name + "' cannot be captured");
  if (!f.float32) return fail(CaptureDeviceState::Refused, "unsupported input format on '" + d.name + "' (float32 only)");
  if (f.bufferFrames == 0 || f.bufferFrames > kMaxCaptureCycle)
    return fail(CaptureDeviceState::Refused, "the buffer of '" + d.name + "' is " + std::to_string(f.bufferFrames) +
                                               " frames (direct capture takes 1 to " + std::to_string(kMaxCaptureCycle) + ")");
  d.layout = *layout;
  d.openStreams = f.streamChannels;
  d.openStreamIds = f.streamIds;
  d.openRate = f.rate;
  d.device = f.device;
  const std::string procError = hal_->createProc(f, &CaptureHub::ioProc, &d, d.proc);
  if (!procError.empty()) return fail(CaptureDeviceState::Refused, procError);

  d.ring->open(layout->channels, f.rate, f.bufferFrames);   // no proc runs yet: a new generation, Running
  {
    std::lock_guard<std::mutex> g(d.statusMutex);
    d.status.state = CaptureDeviceState::Running;
    d.status.error.clear();
    d.status.rate = f.rate;
    d.status.bufferFrames = f.bufferFrames;
    d.status.inputLatencySeconds = f.inputLatencySeconds;
    d.status.channels = layout->channels;
  }
  // Listeners: a notification re-reads the facts and checks them, through this open's guard only.
  d.guard = std::make_shared<ListenerGuard>();
  d.guard->device = &d;
  const std::shared_ptr<ListenerGuard> guard = d.guard;
  CaptureHal* const hal = hal_.get();
  d.subscription = hal_->subscribe(f, [this, guard, hal](CaptureEvent) {
    std::lock_guard<std::mutex> g(guard->mutex);
    Device* const dev = guard->device;
    if (dev == nullptr) return;   // closed: a late notification
    checkLocked(*dev, hal->facts(dev->uid));
  });
  if (!d.subscription) return fail(CaptureDeviceState::Refused, "could not install the listeners of '" + d.name + "'");
  // A change between the reads above and the listeners' installation sent no notification: the same check once more.
  {
    std::lock_guard<std::mutex> g(d.guard->mutex);
    checkLocked(d, hal_->facts(d.uid));
  }
  if (d.state() != CaptureDeviceState::Running) {   // Lost already: closed with its reason; service() retries
    std::string why;
    {
      std::lock_guard<std::mutex> g(d.statusMutex);
      why = d.status.error;
    }
    fail(CaptureDeviceState::Lost, std::move(why));
    return;
  }
  const std::string startError = hal_->start(d.device, d.proc);
  if (!startError.empty()) return fail(CaptureDeviceState::Refused, startError);
  d.watchWritten = d.ring->written();   // the watchdog starts from here, in its start grace
  d.watchSince = now;
  d.delivered = false;
}

void CaptureHub::askLocked() {
  if (permissionAsked_) return;   // one prompt at a time, however many devices and retries wait on it
  permissionAsked_ = true;
  hal_->requestPermission();
}

void CaptureHub::closeLocked(Device& d) {
  if (d.proc) {
    hal_->destroyProc(d.device, d.proc);   // the proc does not run after this
    d.proc = nullptr;
  }
  if (d.subscription) {
    hal_->unsubscribe(d.subscription);
    d.subscription = nullptr;
  }
  if (d.guard) {   // a sink running now finishes first; a later one finds null
    std::lock_guard<std::mutex> g(d.guard->mutex);
    d.guard->device = nullptr;
  }
  d.guard.reset();
  d.device = kAudioObjectUnknown;
  d.ring->close();
  std::lock_guard<std::mutex> g(d.statusMutex);
  if (d.status.state == CaptureDeviceState::Running) d.status.state = CaptureDeviceState::Closed;
  d.status.rate = 0.0;
}

OSStatus CaptureHub::ioProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp*, AudioBufferList*,
                            const AudioTimeStamp*, void* device) noexcept RB_NONBLOCKING {
  Device* const d = static_cast<Device*>(device);
  captureCycle(in, d->layout, *d->ring);
  return noErr;
}

}  // namespace rackbridge::bridge
