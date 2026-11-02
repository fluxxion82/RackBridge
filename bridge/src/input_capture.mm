// Input capture: a second, input-only IOProc (design §4.1). Objective-C++ only for blocks and a dispatch queue (the
// device listeners); no Objective-C objects. Builds with or without ARC, as coreaudio_client.mm.
#include "rackbridge/bridge/input_capture.h"
#include <Block.h>
#include <dispatch/dispatch.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include "hal_props.h"

#if __has_feature(objc_arc)
#define RB_BLOCK_COPY(b) (b)
#define RB_BLOCK_RELEASE(b) ((void)0)
#define RB_QUEUE_RELEASE(q) ((void)0)
#else
#define RB_BLOCK_COPY(b) Block_copy(b)
#define RB_BLOCK_RELEASE(b) Block_release(b)
#define RB_QUEUE_RELEASE(q) dispatch_release(q)
#endif

namespace rackbridge::bridge {

using namespace hal;

namespace {

// The capture's device listeners, on their own serial queue: alive (device gone) and nominal rate (samples would no
// longer be what the calibrator thinks) mark the capture Lost, and stop() tears down; buffer size re-reads the input
// latency (the calibrator's settle uses it from its next step).
struct Listeners {
  dispatch_queue_t queue{nullptr};
  AudioDeviceID device{kAudioObjectUnknown};
  AudioObjectPropertyListenerBlock alive{nullptr};
  AudioObjectPropertyListenerBlock rate{nullptr};
  AudioObjectPropertyListenerBlock buffer{nullptr};
};

const AudioObjectPropertyAddress kAlive{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
const AudioObjectPropertyAddress kRate{kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
const AudioObjectPropertyAddress kBuffer{kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

// The input side's latency in seconds: buffer + safety offset + device and stream latency, over the rate.
double inputLatency(AudioDeviceID dev, AudioStreamID stream, double rate) {
  UInt32 buffer = 0, safety = 0, latency = 0, streamLatency = 0;
  getProp(dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, buffer);
  getProp(dev, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeInput, safety);
  getProp(dev, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeInput, latency);
  getProp(stream, kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, streamLatency);
  return rate > 0.0 ? double(buffer + safety + latency + streamLatency) / rate : 0.0;
}

AudioDeviceID deviceForUid(const std::string& uid) {
  for (AudioDeviceID id : objectList(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal))
    if (stringProp(id, kAudioDevicePropertyDeviceUID) == uid) return id;
  return kAudioObjectUnknown;
}

}  // namespace

OSStatus applyStreamUsage(AudioDeviceID dev, AudioObjectPropertyScope scope, AudioDeviceIOProcID proc, StreamUsage& usage) {
  const AudioObjectPropertyAddress a = addr(kAudioDevicePropertyIOProcStreamUsage, scope);
  OSStatus st = AudioObjectSetPropertyData(dev, &a, 0, nullptr, usage.size, usage.get());
  if (st != noErr) return st;
  StreamUsage back = streamUsage(reinterpret_cast<void*>(proc), usage.get()->mNumberStreams, -1);
  UInt32 backSize = back.size;
  st = AudioObjectGetPropertyData(dev, &a, 0, nullptr, &backSize, back.get());
  if (st != noErr) return st;
  return streamUsageMatches(usage, back.get(), backSize) ? noErr : kAudioHardwareUnspecifiedError;
}

std::optional<InputChannelLocation> locateInputChannel(const std::vector<uint32_t>& channelsPerStream, uint32_t channel) {
  if (channel == 0) return std::nullopt;
  uint32_t first = 0;
  for (uint32_t s = 0; s < channelsPerStream.size(); ++s) {
    const uint32_t n = channelsPerStream[s];
    if (channel - 1 < first + n) return InputChannelLocation{s, channel - 1 - first, n, first};
    first += n;
  }
  return std::nullopt;
}

StreamUsage streamUsage(void* proc, uint32_t streams, int on) {
  StreamUsage u;
  u.size = UInt32(offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + std::max<uint32_t>(streams, 1) * sizeof(UInt32));
  u.raw.assign((u.size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t), std::max_align_t{});
  u.size = UInt32(offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + streams * sizeof(UInt32));
  AudioHardwareIOProcStreamUsage* p = u.get();
  p->mIOProc = proc;
  p->mNumberStreams = streams;
  for (uint32_t k = 0; k < streams; ++k) p->mStreamIsOn[k] = (int(k) == on) ? 1 : 0;
  return u;
}

StreamUsage streamUsageMask(void* proc, uint32_t streams, uint64_t onMask) {
  StreamUsage u = streamUsage(proc, streams, -1);
  for (uint32_t k = 0; k < streams && k < 64; ++k) u.get()->mStreamIsOn[k] = (onMask >> k) & 1u ? 1 : 0;
  return u;
}

CaptureStreamUsage inputStreamUsage(void* proc, uint32_t inputStreams, uint32_t outputStreams, uint32_t chosenStream) {
  return CaptureStreamUsage{streamUsage(proc, inputStreams, chosenStream < inputStreams ? int(chosenStream) : -1),
                            streamUsage(proc, outputStreams, -1)};
}

bool streamUsageMatches(const StreamUsage& asked, const AudioHardwareIOProcStreamUsage* back, UInt32 backSize) {
  const AudioHardwareIOProcStreamUsage* a = asked.get();
  if (back == nullptr || backSize < offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn)) return false;
  if (back->mNumberStreams != a->mNumberStreams) return false;
  if (backSize < offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + back->mNumberStreams * sizeof(UInt32)) return false;
  for (UInt32 k = 0; k < a->mNumberStreams; ++k)
    if ((back->mStreamIsOn[k] != 0) != (a->mStreamIsOn[k] != 0)) return false;
  return true;
}

std::optional<CaptureTap> resolveTap(const AudioBufferList& list, uint32_t totalStreams, uint32_t totalChannels,
                                     const InputChannelLocation& loc) noexcept RB_NONBLOCKING {
  const UInt32 n = list.mNumberBuffers;
  if (n == totalStreams && loc.stream < n && list.mBuffers[loc.stream].mNumberChannels == loc.streamChannels)
    return CaptureTap{loc.stream, loc.offset};
  const uint32_t channel = loc.firstChannel + loc.offset;
  if (n == totalChannels && n != totalStreams && channel < n && list.mBuffers[channel].mNumberChannels == 1)
    return CaptureTap{channel, 0};
  if (n == 1 && list.mBuffers[0].mNumberChannels == loc.streamChannels) return CaptureTap{0, loc.offset};
  return std::nullopt;
}

CaptureCore::CaptureCore() { reset(); }

void CaptureCore::configure(const InputChannelLocation& loc, uint32_t totalStreams, uint32_t totalChannels) {
  loc_ = loc;
  totalStreams_ = totalStreams;
  totalChannels_ = totalChannels;
  for (int c = 0; c < kMaxMeterChannels; ++c) {
    const bool metered = uint32_t(c) >= loc.firstChannel && uint32_t(c) < loc.firstChannel + loc.streamChannels;
    peaks_[size_t(c)].store(metered ? 0.f : -1.f, std::memory_order_relaxed);
  }
  meterChannels_.store(std::min<uint32_t>(totalChannels, kMaxMeterChannels), std::memory_order_release);
}

void CaptureCore::reset() {
  meterChannels_.store(0, std::memory_order_release);
  loc_ = {};
  totalStreams_ = totalChannels_ = 0;
  for (auto& p : peaks_) p.store(-1.f, std::memory_order_relaxed);
}

void CaptureCore::process(const AudioBufferList* in) noexcept RB_NONBLOCKING {
  if (in == nullptr || totalStreams_ == 0) { badCycles_.fetch_add(1, std::memory_order_relaxed); return; }
  const std::optional<CaptureTap> tap = resolveTap(*in, totalStreams_, totalChannels_, loc_);
  if (!tap) { badCycles_.fetch_add(1, std::memory_order_relaxed); return; }
  const AudioBuffer& b = in->mBuffers[tap->buffer];
  const uint32_t stride = b.mNumberChannels;
  if (b.mData == nullptr || stride == 0) { badCycles_.fetch_add(1, std::memory_order_relaxed); return; }
  const float* data = static_cast<const float*>(b.mData);
  const size_t frames = b.mDataByteSize / (sizeof(float) * stride);
  // Meters: every channel of the enabled stream, as configure() marked them. The tapped buffer holds them all
  // (one buffer per stream, or the enabled stream alone), or, in the per-channel layout, each sits in its own
  // buffer: firstChannel + c, the mapping resolveTap uses.
  const bool perChannel = stride == 1 && loc_.streamChannels > 1;
  for (uint32_t c = 0; c < loc_.streamChannels && loc_.firstChannel + c < uint32_t(kMaxMeterChannels); ++c) {
    const float* src = data;
    uint32_t step = stride, at = c;
    size_t n = frames;
    if (perChannel) {
      const uint32_t buf = loc_.firstChannel + c;
      if (buf >= in->mNumberBuffers) break;
      const AudioBuffer& cb = in->mBuffers[buf];
      if (cb.mData == nullptr || cb.mNumberChannels != 1) continue;
      src = static_cast<const float*>(cb.mData);
      step = 1;
      at = 0;
      n = cb.mDataByteSize / sizeof(float);
    } else if (c >= stride) {
      break;
    }
    float peak = 0.f;
    for (size_t f = 0; f < n; ++f) peak = std::max(peak, std::fabs(src[f * step + at]));
    std::atomic<float>& cell = peaks_[loc_.firstChannel + c];
    float old = cell.load(std::memory_order_relaxed);
    while (old >= 0.f && peak > old && !cell.compare_exchange_weak(old, peak, std::memory_order_relaxed)) {}
  }
  // The channel into the ring: the whole cycle or, when it does not fit, nothing (one overrun).
  if (ring_.freeSpace() < frames) {
    overruns_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  for (size_t f = 0; f < frames; ++f) ring_.push(data[f * stride + tap->offset]);
  written_.fetch_add(frames, std::memory_order_release);
}

size_t CaptureCore::pop(float* out, size_t max) {
  size_t n = 0;
  while (n < max && ring_.pop(out[n])) ++n;
  read_.fetch_add(n, std::memory_order_release);
  return n;
}

std::vector<float> CaptureCore::takePeaks() {
  std::vector<float> out;
  const uint32_t n = meterChannels_.load(std::memory_order_acquire);   // a reset() off main may run meanwhile
  for (uint32_t c = 0; c < n; ++c) {
    float v = peaks_[c].load(std::memory_order_relaxed);
    while (v >= 0.f && !peaks_[c].compare_exchange_weak(v, 0.f, std::memory_order_relaxed)) {}   // a -1 stays -1
    out.push_back(v < 0.f ? -1.f : v);
  }
  return out;
}

InputCapture::InputCapture(bool disabled) : disabled_(disabled), core_(std::make_unique<CaptureCore>()) {}

InputCapture::~InputCapture() { stop(); }

std::string InputCapture::lastError() const {
  std::lock_guard<std::mutex> g(mutex_);
  return error_;
}

std::string InputCapture::deviceUid() const {
  std::lock_guard<std::mutex> g(mutex_);
  return uid_;
}

void InputCapture::setLost(const std::string& why) {
  {
    std::lock_guard<std::mutex> g(mutex_);
    error_ = why;
  }
  state_.store(State::Lost, std::memory_order_release);
}

std::vector<InputDeviceInfo> InputCapture::inputs() const {
  std::vector<InputDeviceInfo> out;
  if (disabled_) return out;
  for (AudioDeviceID id : objectList(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal)) {
    const uint32_t n = channelCount(id, kAudioObjectPropertyScopeInput);
    if (n == 0) continue;
    InputDeviceInfo d;
    d.uid = stringProp(id, kAudioDevicePropertyDeviceUID);
    if (d.uid.empty()) continue;   // start() finds devices by UID
    d.name = stringProp(id, kAudioObjectPropertyName);
    if (d.name.empty()) d.name = d.uid;
    for (uint32_t c = 1; c <= n; ++c) {
      std::string name = stringProp(id, kAudioObjectPropertyElementName, kAudioObjectPropertyScopeInput, c);
      d.channelNames.push_back(name.empty() ? "In " + std::to_string(c) : name);
    }
    out.push_back(std::move(d));
  }
  return out;
}

bool InputCapture::start(const std::string& deviceUid, uint32_t channel, std::string& error) {
  std::lock_guard<std::mutex> life(lifecycle_);
  stopLocked();
  const auto fail = [&](std::string why) {
    error = std::move(why);
    stopLocked();
    return false;
  };
  if (disabled_) return fail("device disabled by RACKBRIDGE_NO_DEVICE");
  const AudioDeviceID dev = deviceForUid(deviceUid);
  if (dev == kAudioObjectUnknown) return fail("no input device with that UID");
  pid_t hog = -1;
  if (getProp(dev, kAudioDevicePropertyHogMode, kAudioObjectPropertyScopeGlobal, hog) == noErr && hog != -1 && hog != getpid())
    return fail("device is hogged by pid " + std::to_string(hog));
  const std::vector<uint32_t> perStream = streamChannels(dev, kAudioObjectPropertyScopeInput);
  const auto inStreams = objectList(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
  const auto outStreams = objectList(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput);
  if (perStream.empty() || perStream.size() != inStreams.size()) return fail("the device's input streams cannot be read");
  const std::optional<InputChannelLocation> loc = locateInputChannel(perStream, channel);
  if (!loc) return fail("the device has no input " + std::to_string(channel));
  AudioStreamBasicDescription f{};
  if (getProp(inStreams[loc->stream], kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, f) != noErr ||
      f.mFormatID != kAudioFormatLinearPCM || !(f.mFormatFlags & kAudioFormatFlagIsFloat) || f.mBitsPerChannel != 32)
    return fail("unsupported input format (float32 only)");
  Float64 rate = 0;
  if (getProp(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rate) != noErr || !(rate > 0))
    return fail("could not read the input device's sample rate");
  const AudioStreamID stream = inStreams[loc->stream];

  uint32_t totalChannels = 0;
  for (uint32_t c : perStream) totalChannels += c;
  core_->configure(*loc, uint32_t(perStream.size()), totalChannels);
  device_ = dev;
  OSStatus st = AudioDeviceCreateIOProcID(dev, &InputCapture::ioProc, this, &proc_);
  if (st != noErr || !proc_) { proc_ = nullptr; return fail(statusText("AudioDeviceCreateIOProcID failed", st)); }
  CaptureStreamUsage usage = inputStreamUsage(reinterpret_cast<void*>(proc_), uint32_t(perStream.size()), uint32_t(outStreams.size()), loc->stream);
  st = applyStreamUsage(dev, kAudioObjectPropertyScopeInput, proc_, usage.input);
  if (st == noErr && !outStreams.empty()) st = applyStreamUsage(dev, kAudioObjectPropertyScopeOutput, proc_, usage.output);
  if (st != noErr) return fail(statusText("could not set the capture's stream usage", st));

  rate_.store(rate, std::memory_order_release);
  latency_.store(inputLatency(dev, stream, rate), std::memory_order_release);
  origin_.store(core_->written(), std::memory_order_release);   // no proc runs: the next sample written is the first
  channel_.store(channel, std::memory_order_release);
  {
    std::lock_guard<std::mutex> g(mutex_);
    error_.clear();
    uid_ = deviceUid;
  }
  // Running before the listeners go in, so a Lost they report from now on is never overwritten by this start.
  state_.store(State::Running, std::memory_order_release);

  const uint64_t token = startToken_.load(std::memory_order_acquire);   // stopLocked() moves it: a stale block returns
  auto* l = new Listeners;
  l->queue = dispatch_queue_create("com.rackbridge.capture", DISPATCH_QUEUE_SERIAL);
  l->device = dev;
  InputCapture* const self = this;
  const Float64 startRate = rate;
  AudioObjectPropertyListenerBlock alive = ^(UInt32, const AudioObjectPropertyAddress*) {
    if (self->startToken_.load(std::memory_order_acquire) != token) return;
    UInt32 isAlive = 1;
    if (getProp(dev, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, isAlive) == noErr && isAlive) return;
    self->setLost("input device lost");
  };
  AudioObjectPropertyListenerBlock rateChanged = ^(UInt32, const AudioObjectPropertyAddress*) {
    if (self->startToken_.load(std::memory_order_acquire) != token) return;
    Float64 now = 0;
    if (getProp(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, now) == noErr && now == startRate) return;
    self->setLost("input sample rate changed");
  };
  AudioObjectPropertyListenerBlock bufferChanged = ^(UInt32, const AudioObjectPropertyAddress*) {
    if (self->startToken_.load(std::memory_order_acquire) != token) return;
    self->latency_.store(inputLatency(dev, stream, startRate), std::memory_order_release);
  };
  l->alive = RB_BLOCK_COPY(alive);
  l->rate = RB_BLOCK_COPY(rateChanged);
  l->buffer = RB_BLOCK_COPY(bufferChanged);
  listeners_ = l;
  if (AudioObjectAddPropertyListenerBlock(dev, &kAlive, l->queue, l->alive) != noErr ||
      AudioObjectAddPropertyListenerBlock(dev, &kRate, l->queue, l->rate) != noErr ||
      AudioObjectAddPropertyListenerBlock(dev, &kBuffer, l->queue, l->buffer) != noErr)
    return fail("could not install the input device listeners");
  // A rate change between the read above and the listener's installation sent no notification: check once more.
  Float64 rateNow = 0;
  if (getProp(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rateNow) != noErr || rateNow != startRate)
    setLost("input sample rate changed");
  // Nor did a buffer-size change in that window: read the latency once more, on the listeners' serial queue, so a
  // notification that published a newer value is never overwritten by this read (it runs before or after it).
  dispatch_sync(l->queue, ^{
    if (self->startToken_.load(std::memory_order_acquire) != token) return;
    self->latency_.store(inputLatency(dev, stream, startRate), std::memory_order_release);
  });

  st = AudioDeviceStart(dev, proc_);
  if (st != noErr) return fail(statusText("AudioDeviceStart failed", st));
  error.clear();
  return true;
}

void InputCapture::removeListeners() {
  auto* l = static_cast<Listeners*>(listeners_);
  if (!l) return;
  if (l->alive) AudioObjectRemovePropertyListenerBlock(l->device, &kAlive, l->queue, l->alive);
  if (l->rate) AudioObjectRemovePropertyListenerBlock(l->device, &kRate, l->queue, l->rate);
  if (l->buffer) AudioObjectRemovePropertyListenerBlock(l->device, &kBuffer, l->queue, l->buffer);
  dispatch_sync(l->queue, ^{});   // a listener block already queued has run; none runs after this
  if (l->alive) RB_BLOCK_RELEASE(l->alive);
  if (l->rate) RB_BLOCK_RELEASE(l->rate);
  if (l->buffer) RB_BLOCK_RELEASE(l->buffer);
  RB_QUEUE_RELEASE(l->queue);
  delete l;
  listeners_ = nullptr;
}

void InputCapture::stop() {
  std::lock_guard<std::mutex> life(lifecycle_);
  stopLocked();
}

void InputCapture::stopLocked() {
  startToken_.fetch_add(1, std::memory_order_acq_rel);   // before the listeners go: a block still queued does nothing
  if (proc_) {
    AudioDeviceStop(device_, proc_);   // returns once the proc is not running
    AudioDeviceDestroyIOProcID(device_, proc_);
    proc_ = nullptr;
  }
  removeListeners();
  device_ = kAudioObjectUnknown;
  rate_.store(0.0, std::memory_order_release);
  latency_.store(0.0, std::memory_order_release);
  channel_.store(0, std::memory_order_release);
  core_->reset();
  {
    std::lock_guard<std::mutex> g(mutex_);
    uid_.clear();
  }
  state_.store(State::Stopped, std::memory_order_release);
}

OSStatus InputCapture::ioProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp*, AudioBufferList*,
                              const AudioTimeStamp*, void* ctx) noexcept RB_NONBLOCKING {
  static_cast<InputCapture*>(ctx)->core_->process(in);
  return noErr;
}

}  // namespace rackbridge::bridge
