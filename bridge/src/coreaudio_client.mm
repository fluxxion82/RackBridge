// CoreAudio client: our own HAL IOProc on the studio device, inside the host's process.
// Objective-C++ only for blocks and dispatch queues; no Objective-C objects. Builds with or without
// ARC (the bridge's CMake build compiles it without; the Xcode project may enable it).
#include "rackbridge/bridge/coreaudio_client.h"
#include "rackbridge/bridge/io_cycle.h"
#include <Block.h>
#include <CoreAudio/HostTime.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <unistd.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <mutex>

#if __has_feature(objc_arc)
#define RB_BLOCK_COPY(b) (b)
#define RB_BLOCK_RELEASE(b) ((void)0)
#define RB_QUEUE_RELEASE(q) ((void)0)
#define RB_STRONG __strong
#else
#define RB_BLOCK_COPY(b) Block_copy(b)
#define RB_BLOCK_RELEASE(b) Block_release(b)
#define RB_QUEUE_RELEASE(q) dispatch_release(q)
#define RB_STRONG
#endif

namespace rackbridge::bridge {

namespace {

constexpr AudioObjectPropertyElement kMain = kAudioObjectPropertyElementMain;
constexpr int kMaxScratchFrames = 1 << 16;
char gQueueKey;   // dispatch_queue_set_specific key: "am I on a client's control queue?"

AudioObjectPropertyAddress addr(AudioObjectPropertySelector sel, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
                                AudioObjectPropertyElement el = kMain) {
  return AudioObjectPropertyAddress{sel, scope, el};
}

template <typename T>
OSStatus getProp(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, T& out,
                 AudioObjectPropertyElement el = kMain) {
  const AudioObjectPropertyAddress a = addr(sel, scope, el);
  UInt32 size = sizeof(T);
  return AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, &out);
}

std::string cfToStd(CFStringRef s) {
  if (!s) return {};
  if (const char* p = CFStringGetCStringPtr(s, kCFStringEncodingUTF8)) return p;
  const CFIndex len = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
  std::string buf(size_t(len), '\0');
  if (!CFStringGetCString(s, buf.data(), len, kCFStringEncodingUTF8)) return {};
  buf.resize(std::char_traits<char>::length(buf.c_str()));
  return buf;
}

std::string stringProp(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
                       AudioObjectPropertyElement el = kMain) {
  CFStringRef s = nullptr;
  if (getProp(obj, sel, scope, s, el) != noErr) return {};
  std::string r = cfToStd(s);
  if (s) CFRelease(s);
  return r;
}

uint32_t channelCount(AudioDeviceID dev, AudioObjectPropertyScope scope) {
  const AudioObjectPropertyAddress a = addr(kAudioDevicePropertyStreamConfiguration, scope);
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList)) return 0;
  std::vector<std::max_align_t> raw((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
  auto* abl = reinterpret_cast<AudioBufferList*>(raw.data());
  if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, abl) != noErr) return 0;
  uint32_t n = 0;
  for (UInt32 i = 0; i < abl->mNumberBuffers; ++i) n += abl->mBuffers[i].mNumberChannels;
  return n;
}

std::vector<AudioObjectID> objectList(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, OSStatus* status = nullptr) {
  const AudioObjectPropertyAddress a = addr(sel, scope);
  UInt32 size = 0;
  OSStatus st = AudioObjectGetPropertyDataSize(obj, &a, 0, nullptr, &size);
  std::vector<AudioObjectID> ids;
  if (st == noErr && size > 0) {
    ids.resize(size / sizeof(AudioObjectID));
    st = AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, ids.data());
    ids.resize(st == noErr ? size / sizeof(AudioObjectID) : 0);
  }
  if (status) *status = st;
  return ids;
}

std::string lowered(std::string s) {
  for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string statusText(const char* what, OSStatus st) {
  char buf[160];
  std::snprintf(buf, sizeof buf, "%s (status %d)", what, int(st));
  return buf;
}

}  // namespace

std::vector<DeviceInfo> listOutputDevices() {
  std::vector<DeviceInfo> out;
  for (AudioDeviceID id : objectList(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal)) {
    DeviceInfo d;
    d.id = id;
    d.outputChannels = channelCount(id, kAudioObjectPropertyScopeOutput);
    if (d.outputChannels == 0) continue;
    d.inputChannels = channelCount(id, kAudioObjectPropertyScopeInput);
    d.uid = stringProp(id, kAudioDevicePropertyDeviceUID);
    d.name = stringProp(id, kAudioObjectPropertyName);
    if (d.name.empty()) d.name = d.uid.empty() ? "Device " + std::to_string(id) : d.uid;
    d.channelNames.reserve(d.outputChannels);
    for (uint32_t c = 1; c <= d.outputChannels; ++c) {
      std::string n = stringProp(id, kAudioObjectPropertyElementName, kAudioObjectPropertyScopeOutput, c);
      d.channelNames.push_back(n.empty() ? "Out " + std::to_string(c) : n);
    }
    out.push_back(std::move(d));
  }
  return out;
}

std::optional<DeviceInfo> findDevice(const std::vector<DeviceInfo>& devs, const std::string& nameSubstring) {
  // An exact name wins over a substring: the editor's device picker sends the full name it lists, and with "X"
  // and "X USB" both present, picking "X" must not open whichever of the two enumerates first. A partial name
  // (the config's default "Clarett") still finds the first device that contains it.
  const std::string want = lowered(nameSubstring);
  for (const auto& d : devs)
    if (lowered(d.name) == want) return d;
  for (const auto& d : devs)
    if (lowered(d.name).find(want) != std::string::npos) return d;
  return std::nullopt;
}

struct CoreAudioClient::Impl {
  explicit Impl(CoreAudioClient* s) : self(s), guard(std::make_shared<ListenerGuard>(this)) {
    queue = dispatch_queue_create("com.rackbridge.coreaudio", DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(queue, &gQueueKey, this, nullptr);
  }
  // The overload cell is deliberately not freed (see below).
  ~Impl() { RB_QUEUE_RELEASE(queue); }

  // Listener lifetime. The HAL keeps its own copies of our listener blocks and may enqueue one on the control
  // queue at any time until AudioObjectRemovePropertyListenerBlock has returned, so a block can run after the
  // destructor drained the queue. No block therefore captures the Impl: each captures a shared_ptr to this
  // guard (Block_copy copy-constructs C++ captures into the heap block, under ARC and MRC alike), loads the
  // Impl* from it first thing and returns when it is null. The destructor nulls it on the control queue, so a
  // block either runs entirely before that (the Impl is alive: the queue is serial) or finds null. The guard
  // itself lives as long as the last block copy.
  // The overload listener is a C function the HAL calls on the io thread, possibly while
  // AudioObjectRemovePropertyListener runs, so its client data must outlive any call we cannot see: an
  // OverloadCell allocated at the first start and intentionally leaked with the client (4 bytes per client
  // that was ever started). The proc only increments the cell's counter: no allocation, no blocking.
  struct ListenerGuard {
    explicit ListenerGuard(Impl* i) : impl(i) {}
    std::atomic<Impl*> impl;
  };
  struct OverloadCell { std::atomic<uint32_t> count{0}; };

  CoreAudioClient* self;
  dispatch_queue_t queue;
  const std::shared_ptr<ListenerGuard> guard;
  std::atomic<OverloadCell*> overloadCell{nullptr};   // written once on the control queue, read anywhere

  // Control queue only.
  AudioDeviceID dev{kAudioObjectUnknown};
  AudioDeviceIOProcID procId{nullptr};
  bool started{false};
  bool overloadListener{false};
  AudioObjectPropertyListenerBlock aliveBlock{nullptr}, rateBlock{nullptr}, bufferBlock{nullptr};
  uint64_t startToken{0};

  // Written on the control queue before AudioDeviceStart, used by the IOProc until AudioDeviceStop.
  RenderFn render;
  std::vector<std::vector<float>> scratch;
  std::vector<float*> scratchPtrs;
  IoCycleState io;

  mutable std::mutex errMutex;
  std::string lastError;
  mutable std::mutex timingMutex;
  DeviceTiming timing;

  bool onQueue() const { return dispatch_get_specific(&gQueueKey) == this; }
  void runSync(void (^work)()) { if (onQueue()) work(); else dispatch_sync(queue, work); }

  void setError(const std::string& e) { std::lock_guard<std::mutex> l(errMutex); lastError = e; }
  void notify(ClientState s) { if (self->onStateChange) self->onStateChange(s); }
  void newGeneration() {   // control queue; the seqlock and generation() carry the same number
    const uint32_t g = self->generation_.load(std::memory_order_relaxed) + 1;
    self->seq_.invalidate(g);
    self->generation_.store(g, std::memory_order_release);
  }

  OSStatus readTiming(AudioDeviceID d, DeviceTiming& t, uint32_t* maxFrames, uint32_t* deviceMaxFrames = nullptr) const;
  bool startLocked(AudioDeviceID d, RenderFn&& fn, std::string& error);
  bool fail(std::string& error, const std::string& msg) {
    error = msg;
    setError(msg);
    teardownLocked(ClientState::Error);
    return false;
  }
  void removeBlock(AudioObjectPropertySelector sel, AudioObjectPropertyListenerBlock RB_STRONG& b) {
    if (!b) return;
    const AudioObjectPropertyAddress a = addr(sel);
    AudioObjectRemovePropertyListenerBlock(dev, &a, queue, b);
    RB_BLOCK_RELEASE(b);
    b = nullptr;
  }
  OSStatus addBlock(AudioObjectPropertySelector sel, AudioObjectPropertyListenerBlock RB_STRONG& slot, AudioObjectPropertyListenerBlock b) {
    const AudioObjectPropertyAddress a = addr(sel);
    AudioObjectPropertyListenerBlock copy = RB_BLOCK_COPY(b);
    const OSStatus st = AudioObjectAddPropertyListenerBlock(dev, &a, queue, copy);
    if (st == noErr) slot = copy; else RB_BLOCK_RELEASE(copy);
    return st;
  }
  void teardownLocked(ClientState next);

  static OSStatus ioProc(AudioObjectID, const AudioTimeStamp* inNow, const AudioBufferList*, const AudioTimeStamp*,
                         AudioBufferList* outData, const AudioTimeStamp* inOutputTime, void* clientData) noexcept RB_NONBLOCKING;
  static OSStatus overloadProc(AudioObjectID, UInt32, const AudioObjectPropertyAddress*, void* clientData) noexcept RB_NONBLOCKING {
    static_cast<OverloadCell*>(clientData)->count.fetch_add(1, std::memory_order_relaxed);
    return noErr;
  }
};

void CoreAudioClient::Impl::teardownLocked(ClientState next) {
  ++startToken;   // a listener block already queued now does nothing
  if (started) { AudioDeviceStop(dev, procId); started = false; }
  removeBlock(kAudioDevicePropertyDeviceIsAlive, aliveBlock);
  removeBlock(kAudioDevicePropertyNominalSampleRate, rateBlock);
  removeBlock(kAudioDevicePropertyBufferFrameSize, bufferBlock);
  if (overloadListener) {
    const AudioObjectPropertyAddress a = addr(kAudioDeviceProcessorOverload);
    AudioObjectRemovePropertyListener(dev, &a, &Impl::overloadProc, overloadCell.load(std::memory_order_relaxed));
    overloadListener = false;
  }
  if (procId) { AudioDeviceDestroyIOProcID(dev, procId); procId = nullptr; }
  // No IOProc of ours runs any more: the io-side members are ours again.
  render = nullptr;
  scratch.clear();
  scratchPtrs.clear();
  io.scratch = nullptr;
  io.nChans = 0;
  io.capacity = 0;
  io.maxFrames = 0;
  dev = kAudioObjectUnknown;
  newGeneration();
  self->state_.store(next, std::memory_order_release);
}

OSStatus CoreAudioClient::Impl::readTiming(AudioDeviceID d, DeviceTiming& t, uint32_t* maxFrames, uint32_t* deviceMaxFrames) const {
  Float64 sr = 0;
  UInt32 buf = 0, safety = 0, devLatency = 0, streamLatency = 0;
  OSStatus st = getProp(d, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, sr);
  if (st == noErr) st = getProp(d, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, buf);
  if (st == noErr) st = getProp(d, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput, safety);
  if (st == noErr) st = getProp(d, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput, devLatency);
  if (st != noErr) return st;
  const auto outStreams = objectList(d, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput);
  if (!outStreams.empty() && getProp(outStreams[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, streamLatency) != noErr)
    streamLatency = 0;   // optional on some drivers
  if (maxFrames) {
    AudioValueRange range{0, 0};
    st = getProp(d, kAudioDevicePropertyBufferFrameSizeRange, kAudioObjectPropertyScopeGlobal, range);
    if (st != noErr) return st;
    *maxFrames = uint32_t(std::max<double>(buf, std::min<double>(range.mMaximum, kMaxScratchFrames)));
    if (deviceMaxFrames)   // the raw maximum from the same read: finite and >= 1, else 0 ("unknown")
      *deviceMaxFrames = (std::isfinite(range.mMaximum) && range.mMaximum >= 1.0)
                             ? uint32_t(std::min<double>(range.mMaximum, double(INT32_MAX))) : 0;
  }
  t.sampleRate = sr;
  t.bufferFrames = buf;
  t.safetyOffset = safety;
  t.outputLatency = devLatency + streamLatency;
  return noErr;
}

bool CoreAudioClient::Impl::startLocked(AudioDeviceID d, RenderFn&& fn, std::string& error) {
  if (self->state_.load(std::memory_order_acquire) == ClientState::Running) {
    error = "already running";   // the running client is left alone; lastError() is not touched
    return false;
  }
  setError({});
  dev = d;
  if (!fn) return fail(error, "no render callback");

  // 1. Hog mode. We never write kAudioHardwarePropertyHogModeIsAllowed: that is the host's policy.
  pid_t hog = -1;
  OSStatus st = getProp(dev, kAudioDevicePropertyHogMode, kAudioObjectPropertyScopeGlobal, hog);
  if (st != noErr) return fail(error, statusText("could not read hog mode", st));
  if (hog != -1 && hog != getpid()) return fail(error, "device is hogged by pid " + std::to_string(hog));

  // 2. Nominal sample rate.
  Float64 sr = 0;
  st = getProp(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, sr);
  if (st != noErr) return fail(error, statusText("could not read sample rate", st));
  if (sr != 44100.0 && sr != 48000.0) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "unsupported sample rate %.0f (ES-8 needs 44.1 or 48 kHz)", sr);
    return fail(error, buf);
  }

  // 3. Output stream formats: float32 linear PCM; the IOProc's buffer list follows the stream order.
  const auto outStreams = objectList(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, &st);
  if (st != noErr) return fail(error, statusText("could not read output streams", st));
  if (outStreams.empty()) return fail(error, "device has no output streams");
  int chans = 0;
  for (AudioStreamID s : outStreams) {
    AudioStreamBasicDescription f{};
    st = getProp(s, kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, f);
    if (st != noErr || f.mFormatID != kAudioFormatLinearPCM || !(f.mFormatFlags & kAudioFormatFlagIsFloat) || f.mBitsPerChannel != 32)
      return fail(error, "unsupported output format");
    chans += int(f.mChannelsPerFrame);
  }
  if (chans <= 0) return fail(error, "unsupported output format");

  // 4. Device timing.
  DeviceTiming t;
  uint32_t maxFrames = 0, deviceMaxFrames = 0;
  st = readTiming(dev, t, &maxFrames, &deviceMaxFrames);
  if (st != noErr) return fail(error, statusText("could not read device timing", st));
  { std::lock_guard<std::mutex> l(timingMutex); timing = t; }
  // The device's maximum buffer size, published in every timing snapshot (TimingSnapshot::maxFrames): it bounds
  // the plug-in's cycle-offset guard and, unlike bufferFrames, cannot lag a buffer-size change. It comes from the
  // same BufferFrameSizeRange read as the scratch size, but unclamped (the scratch clamp is ours, not the device's).
  // A maximum that reads as 0 publishes "unknown" and the guard falls back to its own bound.

  // 5. Scratch, sized once for the largest buffer the device allows.
  scratch.assign(size_t(chans), std::vector<float>(maxFrames, 0.f));
  scratchPtrs.resize(size_t(chans));
  for (int c = 0; c < chans; ++c) scratchPtrs[size_t(c)] = scratch[size_t(c)].data();
  io.scratch = scratchPtrs.data();
  io.nChans = chans;
  io.capacity = int(maxFrames);
  io.sampleRate = sr;
  io.maxFrames = deviceMaxFrames;
  io.lastSample = 0;
  io.lastFrames = 0;
  render = std::move(fn);

  // 6. IOProc.
  st = AudioDeviceCreateIOProcID(dev, &Impl::ioProc, self, &procId);
  if (st != noErr || !procId) { procId = nullptr; return fail(error, statusText("AudioDeviceCreateIOProcID failed", st)); }

  // 7. Input streams off for our IOProc: output-only IO, so the host is never asked for microphone access on our behalf.
  const auto inStreams = objectList(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
  if (!inStreams.empty()) {
    const AudioObjectPropertyAddress a = addr(kAudioDevicePropertyIOProcStreamUsage, kAudioObjectPropertyScopeInput);
    const UInt32 size = UInt32(offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + inStreams.size() * sizeof(UInt32));
    std::vector<std::max_align_t> raw((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
    auto* u = reinterpret_cast<AudioHardwareIOProcStreamUsage*>(raw.data());
    u->mIOProc = reinterpret_cast<void*>(procId);
    u->mNumberStreams = UInt32(inStreams.size());
    for (UInt32 k = 0; k < u->mNumberStreams; ++k) u->mStreamIsOn[k] = 0;
    st = AudioObjectSetPropertyData(dev, &a, 0, nullptr, size, u);
    if (st != noErr) return fail(error, statusText("could not disable input streams", st));
    std::vector<std::max_align_t> back(raw.size());
    auto* r = reinterpret_cast<AudioHardwareIOProcStreamUsage*>(back.data());
    r->mIOProc = reinterpret_cast<void*>(procId);
    UInt32 backSize = size;
    st = AudioObjectGetPropertyData(dev, &a, 0, nullptr, &backSize, r);
    if (st == noErr && (backSize < offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) || r->mNumberStreams != u->mNumberStreams))
      st = kAudioHardwareBadPropertySizeError;
    for (UInt32 k = 0; st == noErr && k < r->mNumberStreams; ++k)
      if (r->mStreamIsOn[k] != 0) st = kAudioHardwareUnspecifiedError;
    if (st != noErr) return fail(error, statusText("could not disable input streams", st));
  }

  // 8. Listeners. Blocks run on the control queue and reach the Impl only through the guard (see Impl); a stale
  // block (token mismatch: queued before a stop or restart) does nothing.
  const uint64_t token = ++startToken;
  const AudioDeviceID device = dev;
  const std::shared_ptr<ListenerGuard> g = guard;
  st = addBlock(kAudioDevicePropertyDeviceIsAlive, aliveBlock, ^(UInt32, const AudioObjectPropertyAddress*) {
    // Captures into locals first: teardownLocked() releases our copy of this block.
    Impl* const impl = g->impl.load(std::memory_order_acquire);
    const uint64_t tok = token;
    const AudioDeviceID devId = device;
    if (!impl || impl->startToken != tok) return;
    UInt32 alive = 1;
    if (getProp(devId, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, alive) == noErr && alive) return;
    impl->setError("device lost");
    impl->teardownLocked(ClientState::DeviceLost);
    impl->notify(ClientState::DeviceLost);
  });
  if (st == noErr)
    st = addBlock(kAudioDevicePropertyNominalSampleRate, rateBlock, ^(UInt32, const AudioObjectPropertyAddress*) {
      Impl* const impl = g->impl.load(std::memory_order_acquire);
      const uint64_t tok = token;
      const AudioDeviceID devId = device;
      if (!impl || impl->startToken != tok) return;
      Float64 now = 0;
      if (getProp(devId, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, now) == noErr && now == impl->io.sampleRate)
        return;   // a notification without a change (a host re-applying the same rate)
      impl->setError("sample rate changed");
      impl->teardownLocked(ClientState::Error);
      impl->notify(ClientState::Error);
    });
  if (st == noErr)
    st = addBlock(kAudioDevicePropertyBufferFrameSize, bufferBlock, ^(UInt32, const AudioObjectPropertyAddress*) {
      Impl* const impl = g->impl.load(std::memory_order_acquire);
      const uint64_t tok = token;
      const AudioDeviceID devId = device;
      if (!impl || impl->startToken != tok) return;
      DeviceTiming nt;
      if (impl->readTiming(devId, nt, nullptr) != noErr) return;   // nothing we can report; the old timing stands
      {
        std::lock_guard<std::mutex> l(impl->timingMutex);
        nt.sampleRate = impl->timing.sampleRate;   // rate changes belong to the rate listener (it tears down)
        impl->timing = nt;
      }
      impl->notify(ClientState::Running);
    });
  if (st != noErr) return fail(error, statusText("could not install device listener", st));
  {
    // The HAL calls this one synchronously on the io thread even when a queue is given: C listener, counter only,
    // on a cell that outlives the client (see Impl).
    if (!overloadCell.load(std::memory_order_relaxed)) overloadCell.store(new OverloadCell, std::memory_order_release);
    const AudioObjectPropertyAddress a = addr(kAudioDeviceProcessorOverload);
    st = AudioObjectAddPropertyListener(dev, &a, &Impl::overloadProc, overloadCell.load(std::memory_order_relaxed));
    if (st != noErr) return fail(error, statusText("could not install overload listener", st));
    overloadListener = true;
  }

  // 9. New generation, then start.
  newGeneration();
  st = AudioDeviceStart(dev, procId);
  if (st != noErr) return fail(error, statusText("AudioDeviceStart failed", st));
  started = true;
  self->state_.store(ClientState::Running, std::memory_order_release);
  return true;
}

OSStatus CoreAudioClient::Impl::ioProc(AudioObjectID, const AudioTimeStamp* inNow, const AudioBufferList*, const AudioTimeStamp*,
                                       AudioBufferList* outData, const AudioTimeStamp* inOutputTime, void* clientData) noexcept RB_NONBLOCKING {
  const uint64_t entry = hostNanosNow();
  CoreAudioClient& self = *static_cast<CoreAudioClient*>(clientData);
  Impl& m = *self.impl_;
  const IoCycleResult r = runIoCycle(inNow, inOutputTime, outData, entry, self.generation_.load(std::memory_order_relaxed), m.io,
                                     m.render, self.seq_);
  if (r.bad) self.badCycles_.fetch_add(1, std::memory_order_relaxed);
  self.cycles_.fetch_add(1, std::memory_order_relaxed);
  return noErr;
}

CoreAudioClient::CoreAudioClient() : impl_(new Impl(this)) {}

CoreAudioClient::~CoreAudioClient() {
  stop();
  // Cut every listener block off from the Impl, on the control queue: a block the HAL enqueues from now on
  // (even one it was still delivering while stop() removed the listeners) finds a null Impl and returns.
  Impl* impl = impl_;
  impl->runSync(^{ impl->guard->impl.store(nullptr, std::memory_order_release); });
  delete impl_;
}

bool CoreAudioClient::start(AudioDeviceID dev, RenderFn render, std::string& error) {
  __block bool ok = false;
  Impl* impl = impl_;
  RenderFn* fn = &render;
  std::string* err = &error;
  impl->runSync(^{ ok = impl->startLocked(dev, std::move(*fn), *err); });
  return ok;
}

void CoreAudioClient::stop() {
  Impl* impl = impl_;
  impl->runSync(^{ impl->teardownLocked(ClientState::Stopped); });
}

uint32_t CoreAudioClient::overloads() const {
  const Impl::OverloadCell* c = impl_->overloadCell.load(std::memory_order_acquire);
  return c ? c->count.load(std::memory_order_relaxed) : 0;
}

void CoreAudioClient::resetCounters() {
  if (Impl::OverloadCell* c = impl_->overloadCell.load(std::memory_order_acquire)) c->count.store(0, std::memory_order_relaxed);
  badCycles_.store(0, std::memory_order_relaxed);
  cycles_.store(0, std::memory_order_relaxed);
}

std::string CoreAudioClient::lastError() const {
  std::lock_guard<std::mutex> l(impl_->errMutex);
  return impl_->lastError;
}

DeviceTiming CoreAudioClient::deviceTiming() const {
  std::lock_guard<std::mutex> l(impl_->timingMutex);
  return impl_->timing;
}

std::optional<int64_t> CoreAudioClient::deviceSampleNow() const {
  TimingSnapshot s;
  if (!tryTiming(s) || !s.valid || !(s.sampleRate > 0.0) || !(s.rateScalar > 0.0)) return std::nullopt;
  return sampleAtHostNanos(s, hostNanosNow());
}

}  // namespace rackbridge::bridge
