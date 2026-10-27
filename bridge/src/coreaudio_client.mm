// CoreAudio client: our own HAL IOProc on the studio device, inside the host's process.
// Objective-C++ only for blocks and dispatch queues; no Objective-C objects. Builds with or without
// ARC (the bridge's CMake build compiles it without; the Xcode project may enable it).
#include "rackbridge/bridge/coreaudio_client.h"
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
  const std::string want = lowered(nameSubstring);
  for (const auto& d : devs)
    if (lowered(d.name).find(want) != std::string::npos) return d;
  return std::nullopt;
}

struct CoreAudioClient::Impl {
  explicit Impl(CoreAudioClient* s) : self(s) {
    queue = dispatch_queue_create("com.rackbridge.coreaudio", DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(queue, &gQueueKey, this, nullptr);
  }
  ~Impl() { RB_QUEUE_RELEASE(queue); }

  CoreAudioClient* self;
  dispatch_queue_t queue;

  // Control queue only.
  AudioDeviceID dev{kAudioObjectUnknown};
  AudioDeviceIOProcID procId{nullptr};
  bool started{false};
  bool overloadListener{false};
  AudioObjectPropertyListenerBlock aliveBlock{nullptr}, rateBlock{nullptr}, bufferBlock{nullptr};
  uint64_t startToken{0};
  std::vector<uint32_t> streamChannels;   // per output stream, in stream order

  // Written on the control queue before AudioDeviceStart, read by the IOProc until AudioDeviceStop.
  RenderFn render;
  std::vector<std::vector<float>> scratch;
  std::vector<float*> scratchPtrs;
  int nChans{0};
  int capacity{0};
  double sampleRate{48000.0};
  // io thread only.
  int64_t lastSample{0};
  int lastFrames{0};

  mutable std::mutex errMutex;
  std::string lastError;
  mutable std::mutex timingMutex;
  DeviceTiming timing;

  bool onQueue() const { return dispatch_get_specific(&gQueueKey) == this; }
  void runSync(void (^work)()) { if (onQueue()) work(); else dispatch_sync(queue, work); }

  void setError(const std::string& e) { std::lock_guard<std::mutex> l(errMutex); lastError = e; }
  void notify(ClientState s) { if (self->onStateChange) self->onStateChange(s); }

  OSStatus readTiming(AudioDeviceID d, DeviceTiming& t, uint32_t* maxFrames) const;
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
                         AudioBufferList* outData, const AudioTimeStamp* inOutputTime, void* clientData);
  static OSStatus overloadProc(AudioObjectID, UInt32, const AudioObjectPropertyAddress*, void* clientData) {
    static_cast<CoreAudioClient*>(clientData)->overloads_.fetch_add(1, std::memory_order_relaxed);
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
    AudioObjectRemovePropertyListener(dev, &a, &Impl::overloadProc, self);
    overloadListener = false;
  }
  if (procId) { AudioDeviceDestroyIOProcID(dev, procId); procId = nullptr; }
  // No IOProc of ours runs any more: the io-side members are ours again.
  render = nullptr;
  scratch.clear();
  scratchPtrs.clear();
  nChans = 0;
  capacity = 0;
  streamChannels.clear();
  dev = kAudioObjectUnknown;
  self->seq_.invalidate();
  self->generation_.fetch_add(1, std::memory_order_acq_rel);
  self->state_.store(next, std::memory_order_release);
}

OSStatus CoreAudioClient::Impl::readTiming(AudioDeviceID d, DeviceTiming& t, uint32_t* maxFrames) const {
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
    streamChannels.push_back(f.mChannelsPerFrame);
    chans += int(f.mChannelsPerFrame);
  }
  if (chans <= 0) return fail(error, "unsupported output format");

  // 4. Device timing.
  DeviceTiming t;
  uint32_t maxFrames = 0;
  st = readTiming(dev, t, &maxFrames);
  if (st != noErr) return fail(error, statusText("could not read device timing", st));
  { std::lock_guard<std::mutex> l(timingMutex); timing = t; }

  // 5. Scratch, sized once for the largest buffer the device allows.
  scratch.assign(size_t(chans), std::vector<float>(maxFrames, 0.f));
  scratchPtrs.resize(size_t(chans));
  for (int c = 0; c < chans; ++c) scratchPtrs[size_t(c)] = scratch[size_t(c)].data();
  nChans = chans;
  capacity = int(maxFrames);
  sampleRate = sr;
  lastSample = 0;
  lastFrames = 0;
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

  // 8. Listeners. Blocks run on the control queue; a stale block (token mismatch) does nothing.
  Impl* impl = this;
  const uint64_t token = ++startToken;
  const AudioDeviceID device = dev;
  st = addBlock(kAudioDevicePropertyDeviceIsAlive, aliveBlock, ^(UInt32, const AudioObjectPropertyAddress*) {
    if (impl->startToken != token) return;
    UInt32 alive = 1;
    if (getProp(device, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, alive) == noErr && alive) return;
    impl->setError("device lost");
    impl->teardownLocked(ClientState::DeviceLost);
    impl->notify(ClientState::DeviceLost);
  });
  if (st == noErr)
    st = addBlock(kAudioDevicePropertyNominalSampleRate, rateBlock, ^(UInt32, const AudioObjectPropertyAddress*) {
      if (impl->startToken != token) return;
      Float64 now = 0;
      if (getProp(device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, now) == noErr && now == impl->sampleRate)
        return;   // a notification without a change (a host re-applying the same rate)
      impl->setError("sample rate changed");
      impl->teardownLocked(ClientState::Error);
      impl->notify(ClientState::Error);
    });
  if (st == noErr)
    st = addBlock(kAudioDevicePropertyBufferFrameSize, bufferBlock, ^(UInt32, const AudioObjectPropertyAddress*) {
      if (impl->startToken != token) return;
      DeviceTiming nt;
      if (impl->readTiming(device, nt, nullptr) == noErr) {
        std::lock_guard<std::mutex> l(impl->timingMutex);
        impl->timing = nt;
      }
      impl->notify(ClientState::Running);
    });
  if (st != noErr) return fail(error, statusText("could not install device listener", st));
  {
    // The HAL calls this one synchronously on the io thread even when a queue is given: C listener, counter only.
    const AudioObjectPropertyAddress a = addr(kAudioDeviceProcessorOverload);
    st = AudioObjectAddPropertyListener(dev, &a, &Impl::overloadProc, self);
    if (st != noErr) return fail(error, statusText("could not install overload listener", st));
    overloadListener = true;
  }

  // 9. New generation, then start.
  self->seq_.invalidate();
  self->generation_.fetch_add(1, std::memory_order_acq_rel);
  st = AudioDeviceStart(dev, procId);
  if (st != noErr) return fail(error, statusText("AudioDeviceStart failed", st));
  started = true;
  self->state_.store(ClientState::Running, std::memory_order_release);
  return true;
}

OSStatus CoreAudioClient::Impl::ioProc(AudioObjectID, const AudioTimeStamp* inNow, const AudioBufferList*, const AudioTimeStamp*,
                                       AudioBufferList* outData, const AudioTimeStamp* inOutputTime, void* clientData) {
  const uint64_t entry = hostNanosNow();
  CoreAudioClient& self = *static_cast<CoreAudioClient*>(clientData);
  Impl& m = *self.impl_;
  if (!outData || outData->mNumberBuffers == 0) return noErr;
  bool bad = false;

  // Frames from the first buffer (floor on odd sizes), clamped to the scratch capacity.
  const AudioBuffer& b0 = outData->mBuffers[0];
  const UInt32 frameBytes = UInt32((b0.mNumberChannels ? b0.mNumberChannels : 1) * sizeof(float));
  if (b0.mNumberChannels == 0 || b0.mDataByteSize % frameBytes != 0) bad = true;
  int frames = int(b0.mDataByteSize / frameBytes);
  if (frames > m.capacity) { frames = m.capacity; bad = true; }

  // Timestamps.
  bool valid = inOutputTime && inNow && (inOutputTime->mFlags & kAudioTimeStampSampleTimeValid) &&
               (inOutputTime->mFlags & kAudioTimeStampHostTimeValid) && std::isfinite(inOutputTime->mSampleTime) &&
               std::fabs(inOutputTime->mSampleTime) < 4.0e18 && (inNow->mFlags & kAudioTimeStampHostTimeValid);
  double rateScalar = 1.0;
  if (valid && (inOutputTime->mFlags & kAudioTimeStampRateScalarValid)) {
    const double r = inOutputTime->mRateScalar;
    if (std::isfinite(r) && r > 0.0) rateScalar = r; else valid = false;
  }
  CycleInfo cycle;
  cycle.entryNanos = entry;
  cycle.frames = frames;
  if (valid) {
    cycle.outputSample = int64_t(std::llround(inOutputTime->mSampleTime));
    cycle.outputHostNanos = AudioConvertHostTimeToNanos(inOutputTime->mHostTime);
    cycle.cycleStartNanos = AudioConvertHostTimeToNanos(inNow->mHostTime);
    cycle.timestampValid = true;
    TimingSnapshot s;
    s.valid = true;
    s.generation = self.generation_.load(std::memory_order_relaxed);
    s.sampleTime = cycle.outputSample;
    s.hostNanos = cycle.outputHostNanos;
    s.sampleRate = m.sampleRate;
    s.rateScalar = rateScalar;
    self.seq_.write(s);
  } else {
    bad = true;
    cycle.outputSample = m.lastSample + m.lastFrames;
    cycle.outputHostNanos = 0;
    cycle.cycleStartNanos = 0;
    cycle.timestampValid = false;
  }
  m.lastSample = cycle.outputSample;
  m.lastFrames = frames;

  if (frames > 0) {
    m.render(cycle, m.scratchPtrs.data(), m.nChans);
    // Interleave the scratch channels into the HAL's buffers, in buffer order.
    int base = 0;
    for (UInt32 i = 0; i < outData->mNumberBuffers; ++i) {
      AudioBuffer& b = outData->mBuffers[i];
      const int C = int(b.mNumberChannels);
      if (base + C > m.nChans) { bad = true; break; }
      if (b.mData && C > 0) {
        const int n = std::min(frames, int(b.mDataByteSize / (UInt32(C) * sizeof(float))));
        float* out = static_cast<float*>(b.mData);
        for (int c = 0; c < C; ++c) {
          const float* src = m.scratchPtrs[size_t(base + c)];
          for (int f = 0; f < n; ++f) out[f * C + c] = src[f];
        }
      }
      base += C;
    }
  } else {
    bad = true;
  }
  if (bad) self.badCycles_.fetch_add(1, std::memory_order_relaxed);
  self.cycles_.fetch_add(1, std::memory_order_relaxed);
  return noErr;
}

CoreAudioClient::CoreAudioClient() : impl_(new Impl(this)) {}

CoreAudioClient::~CoreAudioClient() {
  stop();
  if (!impl_->onQueue()) dispatch_sync(impl_->queue, ^{});   // drain blocks queued before the listeners went away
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
