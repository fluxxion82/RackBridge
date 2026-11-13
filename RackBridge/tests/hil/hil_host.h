#pragma once
// Host-side VST3 objects for rb_hil, copied from tests/vst3_smoke.cpp (HOST_UNKNOWN, Stream) plus bundle loading.
// Objective-C++ / C++17, VST3 SDK headers only.
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "rackbridge/studio.h"
#include <csignal>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace rackbridge::hil {

using namespace Steinberg;
using namespace Steinberg::Vst;

// Stack-owned host objects: the plug-in may retain interfaces during the run.
#define HOST_UNKNOWN \
  tresult PLUGIN_API queryInterface(const TUID, void** p) override { *p = nullptr; return kNoInterface; } \
  uint32 PLUGIN_API addRef() override { return 1; } \
  uint32 PLUGIN_API release() override { return 1; }

struct Stream : IBStream {
  HOST_UNKNOWN
  std::vector<uint8> bytes;
  int64 pos = 0;
  tresult PLUGIN_API read(void* dst, int32 n, int32* count = nullptr) override {
    const int32 available = (int32)std::max<int64>(0, std::min<int64>(n, (int64)bytes.size() - pos));
    if (available > 0) std::memcpy(dst, bytes.data() + pos, available);
    pos += available;
    if (count) *count = available;
    return available > 0 ? kResultOk : kResultFalse;
  }
  tresult PLUGIN_API write(void* src, int32 n, int32* count = nullptr) override {
    bytes.resize((size_t)pos + n);
    std::memcpy(bytes.data() + pos, src, n);
    pos += n;
    if (count) *count = n;
    return kResultOk;
  }
  tresult PLUGIN_API seek(int64 offset, int32 mode, int64* result = nullptr) override {
    const int64 next = offset + (mode == kIBSeekCur ? pos : mode == kIBSeekEnd ? (int64)bytes.size() : 0);
    if (next < 0 || next > (int64)bytes.size()) return kResultFalse;
    pos = next;
    if (result) *result = pos;
    return kResultOk;
  }
  tresult PLUGIN_API tell(int64* result) override { *result = pos; return kResultOk; }
};

struct Plugin {
  CFBundleRef bundle = nullptr;
  IPluginFactory* factory = nullptr;
  IComponent* component = nullptr;
  IEditController* controller = nullptr;
  IAudioProcessor* processor = nullptr;
  bool (*leave)() = nullptr;   // bundleExit
};

// As vst3_smoke.cpp: load the bundle, bundleEntry, the factory's audio-effect class, initialize(nullptr), and the
// combined build's controller and processor interfaces. On failure everything loaded so far is unloaded.
inline void unloadPlugin(Plugin& p);
inline bool loadPlugin(const char* path, Plugin& p, std::string& err) {
  p = Plugin{};
  CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, (const UInt8*)path, (CFIndex)std::strlen(path), true);
  p.bundle = url ? CFBundleCreate(nullptr, url) : nullptr;
  if (url) CFRelease(url);
  if (!p.bundle || !CFBundleLoadExecutable(p.bundle)) { err = std::string("cannot load the bundle at ") + path; unloadPlugin(p); return false; }
  auto entry = (bool (*)(CFBundleRef))CFBundleGetFunctionPointerForName(p.bundle, CFSTR("bundleEntry"));
  auto leave = (bool (*)())CFBundleGetFunctionPointerForName(p.bundle, CFSTR("bundleExit"));
  auto getFactory = (IPluginFactory * (*)())CFBundleGetFunctionPointerForName(p.bundle, CFSTR("GetPluginFactory"));
  if (!entry || !leave || !getFactory) { err = "the bundle lacks bundleEntry/bundleExit/GetPluginFactory"; unloadPlugin(p); return false; }
  if (!entry(p.bundle)) { err = "bundleEntry failed"; unloadPlugin(p); return false; }
  p.leave = leave;
  p.factory = getFactory();
  if (!p.factory) { err = "GetPluginFactory returned null"; unloadPlugin(p); return false; }
  for (int32 i = 0; i < p.factory->countClasses(); ++i) {
    PClassInfo info{};
    p.factory->getClassInfo(i, &info);
    if (!std::strcmp(info.category, kVstAudioEffectClass) && !p.component)
      p.factory->createInstance(info.cid, IComponent::iid, (void**)&p.component);
  }
  if (!p.component) { err = "no audio effect class in the factory"; unloadPlugin(p); return false; }
  if (p.component->initialize(nullptr) != kResultOk) { err = "initialize failed"; p.component->release(); p.component = nullptr; unloadPlugin(p); return false; }
  if (p.component->queryInterface(IEditController::iid, (void**)&p.controller) != kResultOk ||
      p.component->queryInterface(IAudioProcessor::iid, (void**)&p.processor) != kResultOk) {
    err = "the component is not a combined controller and processor";
    unloadPlugin(p);
    return false;
  }
  return true;
}

// terminate, the releases, bundleExit (the bridge stops the device when the instance detaches).
inline void unloadPlugin(Plugin& p) {
  if (p.processor) p.processor->release();
  if (p.controller) p.controller->release();
  if (p.component) { p.component->terminate(); p.component->release(); }
  if (p.factory) p.factory->release();
  if (p.leave) p.leave();
  if (p.bundle) CFRelease(p.bundle);
  p = Plugin{};
}

// ---- Block assembly (plan, Task 3 Step 4): fixed capacity, refilled every block, no allocation ----

struct EventList : IEventList {
  HOST_UNKNOWN
  static constexpr int kMax = 256;
  Event events[kMax]{};
  int32 count = 0;
  void clear() { count = 0; }
  bool add(const Event& e) {
    if (count >= kMax) return false;
    events[count++] = e;
    return true;
  }
  int32 PLUGIN_API getEventCount() override { return count; }
  tresult PLUGIN_API getEvent(int32 index, Event& e) override {
    if (index < 0 || index >= count) return kResultFalse;
    e = events[index];
    return kResultOk;
  }
  tresult PLUGIN_API addEvent(Event&) override { return kResultFalse; }
};

struct ParamQueue : IParamValueQueue {
  HOST_UNKNOWN
  static constexpr int kMax = 16;
  ParamID id = 0;
  int32 count = 0;
  int32 offsets[kMax]{};
  ParamValue values[kMax]{};
  ParamID PLUGIN_API getParameterId() override { return id; }
  int32 PLUGIN_API getPointCount() override { return count; }
  tresult PLUGIN_API getPoint(int32 index, int32& sampleOffset, ParamValue& value) override {
    if (index < 0 || index >= count) return kResultFalse;
    sampleOffset = offsets[index];
    value = values[index];
    return kResultOk;
  }
  tresult PLUGIN_API addPoint(int32 sampleOffset, ParamValue value, int32& index) override {
    if (count >= kMax) return kResultFalse;
    offsets[count] = sampleOffset;
    values[count] = value;
    index = count++;
    return kResultOk;
  }
};

struct ParamChanges : IParameterChanges {
  HOST_UNKNOWN
  static constexpr int kMax = 32;
  ParamQueue queues[kMax];
  int32 count = 0;
  void clear() { count = 0; }
  int32 PLUGIN_API getParameterCount() override { return count; }
  IParamValueQueue* PLUGIN_API getParameterData(int32 index) override { return index >= 0 && index < count ? &queues[index] : nullptr; }
  IParamValueQueue* PLUGIN_API addParameterData(const ParamID& pid, int32& index) override {
    for (int32 i = 0; i < count; ++i)
      if (queues[i].id == pid) { index = i; return &queues[i]; }
    if (count >= kMax) return nullptr;
    queues[count].id = pid;
    queues[count].count = 0;
    index = count;
    return &queues[count++];
  }
};

// Single producer (the block path), single consumer (main). Fixed capacity, no allocation after construction; a
// full queue drops the record and counts it.
template <typename T, size_t N>
class Spsc {
public:
  bool push(const T& v) {
    const size_t h = head_.load(std::memory_order_relaxed);
    if (h - tail_.load(std::memory_order_acquire) >= N) { dropped_.fetch_add(1, std::memory_order_relaxed); return false; }
    buf_[h % N] = v;
    head_.store(h + 1, std::memory_order_release);
    return true;
  }
  bool pop(T& v) {
    const size_t t = tail_.load(std::memory_order_relaxed);
    if (t == head_.load(std::memory_order_acquire)) return false;
    v = buf_[t % N];
    tail_.store(t + 1, std::memory_order_release);
    return true;
  }
  uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }
private:
  T buf_[N]{};
  std::atomic<size_t> head_{0}, tail_{0};
  std::atomic<uint64_t> dropped_{0};
};

// ---- CoreAudio (rb_hil sets nothing on a device but its own IOProc's input-stream usage, and, only when the timing
// case asks for them (M7 Task 15a: --engine-buffer, --live-buffer, --device-rate), the IO buffer size of its own process
// and the devices' nominal rate) ----

template <typename T>
OSStatus getProp(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, T& out,
                 AudioObjectPropertyElement el = kAudioObjectPropertyElementMain) {
  const AudioObjectPropertyAddress a{sel, scope, el};
  UInt32 size = sizeof(T);
  return AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, &out);
}

// An object-list property. noErr with an empty list means none; any other status means the list is unknown (a
// caller must not read "no input streams" into a failed query).
inline OSStatus objectList(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope,
                           std::vector<AudioObjectID>& ids) {
  const AudioObjectPropertyAddress a{sel, scope, kAudioObjectPropertyElementMain};
  ids.clear();
  UInt32 size = 0;
  OSStatus st = AudioObjectGetPropertyDataSize(obj, &a, 0, nullptr, &size);
  if (st != noErr || size == 0) return st;
  ids.resize(size / sizeof(AudioObjectID));
  st = AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, ids.data());
  if (st != noErr) ids.clear();
  else ids.resize(size / sizeof(AudioObjectID));
  return st;
}

inline std::string deviceName(AudioObjectID id) {
  CFStringRef s = nullptr;
  if (getProp(id, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, s) != noErr || !s) return {};
  char buf[512];
  std::string r = CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8) ? std::string(buf) : std::string();
  CFRelease(s);
  return r;
}

inline uint32_t outputChannels(AudioDeviceID dev) {
  const AudioObjectPropertyAddress a{kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList)) return 0;
  std::vector<std::max_align_t> raw((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
  auto* abl = reinterpret_cast<AudioBufferList*>(raw.data());
  if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, abl) != noErr) return 0;
  uint32_t n = 0;
  for (UInt32 i = 0; i < abl->mNumberBuffers; ++i) n += abl->mBuffers[i].mNumberChannels;
  return n;
}

struct Device { AudioDeviceID id = kAudioObjectUnknown; std::string name; };

// M7 Task 15a: a device's CoreAudio UID ("" when unreadable).
inline std::string deviceUid(AudioObjectID id) {
  CFStringRef s = nullptr;
  if (getProp(id, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, s) != noErr || !s) return {};
  char buf[512];
  std::string r = CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8) ? std::string(buf) : std::string();
  CFRelease(s);
  return r;
}

// M7 Task 15a: the devices with output channels, in HAL order, with their UIDs and names (what the studio's name rule and
// UIDs resolve against). False when the device list cannot be read.
inline bool outputDevicesNamed(std::vector<AudioDeviceID>& ids, std::vector<NamedDevice>& named) {
  ids.clear();
  named.clear();
  std::vector<AudioObjectID> all;
  if (objectList(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, all) != noErr) return false;
  for (AudioDeviceID id : all)
    if (outputChannels(id) > 0) {
      ids.push_back(id);
      named.push_back(NamedDevice{deviceUid(id), deviceName(id)});
    }
  return true;
}

template <typename T>
OSStatus setProp(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, const T& value) {
  const AudioObjectPropertyAddress a{sel, scope, kAudioObjectPropertyElementMain};
  return AudioObjectSetPropertyData(obj, &a, 0, nullptr, sizeof(T), &value);
}

// M7 Task 15a: the IO buffer size of this process on `dev` (a per-process HAL setting: the plug-in's bridge, loaded later
// in this process, opens the device at it), read back. "" or the error.
inline std::string setBufferFrames(AudioDeviceID dev, uint32_t frames) {
  const UInt32 want = frames;
  if (const OSStatus st = setProp(dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, want); st != noErr)
    return "cannot set the buffer size of '" + deviceName(dev) + "' to " + std::to_string(frames) + " (status " + std::to_string(st) + ")";
  UInt32 got = 0;
  if (getProp(dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, got) != noErr || got != want)
    return "'" + deviceName(dev) + "' runs at " + std::to_string(got) + " frames, not " + std::to_string(frames);
  return {};
}

// M7 Task 15a: a device's nominal rate (a device-wide setting; Live must be closed, as for every hardware run), waited for
// up to 3 s (the HAL applies it asynchronously). "" or the error.
// `stop` (optional): a signal flag that ends the wait early ("interrupted"; the restore path runs without one).
inline std::string setNominalRate(AudioDeviceID dev, double rate, const volatile sig_atomic_t* stop = nullptr) {
  Float64 now = 0;
  if (getProp(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, now) == noErr && now == rate) return {};
  const Float64 want = rate;
  if (const OSStatus st = setProp(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, want); st != noErr)
    return "cannot set '" + deviceName(dev) + "' to " + std::to_string(int(rate)) + " Hz (status " + std::to_string(st) + ")";
  for (int i = 0; i < 300; ++i) {
    if (getProp(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, now) == noErr && now == rate) return {};
    if (stop && *stop) return "interrupted while '" + deviceName(dev) + "' changed to " + std::to_string(int(rate)) + " Hz";
    usleep(10000);
  }
  return "'" + deviceName(dev) + "' did not change to " + std::to_string(int(rate)) + " Hz";
}

// The bridge's rule, copied from bridge/src/coreaudio_client.mm:131-140 (findDevice over listOutputDevices): among
// the devices with output channels, in HAL order, an exact (case-insensitive) name wins over a substring.
inline std::optional<Device> findDevice(const std::string& nameSubstring) {
  std::vector<Device> devs;
  std::vector<AudioObjectID> ids;
  if (objectList(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, ids) != noErr) return std::nullopt;
  for (AudioDeviceID id : ids)
    if (outputChannels(id) > 0) devs.push_back({id, deviceName(id)});
  auto lowered = [](std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  const std::string want = lowered(nameSubstring);
  for (const auto& d : devs)
    if (lowered(d.name) == want) return d;
  for (const auto& d : devs)
    if (lowered(d.name).find(want) != std::string::npos) return d;
  return std::nullopt;
}

// Input streams off for this IOProc, read back and checked: copied from bridge/src/coreaudio_client.mm:354-376. An
// IOProc with input on would make macOS ask for microphone access. Returns noErr when off (or the device reports no
// input streams); a failed stream query returns its status, so the caller refuses to start.
inline OSStatus disableInputStreams(AudioDeviceID dev, AudioDeviceIOProcID procId) {
  std::vector<AudioObjectID> inStreams;
  if (const OSStatus st = objectList(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, inStreams); st != noErr) return st;
  if (inStreams.empty()) return noErr;
  const AudioObjectPropertyAddress a{kAudioDevicePropertyIOProcStreamUsage, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain};
  const UInt32 size = UInt32(offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + inStreams.size() * sizeof(UInt32));
  std::vector<std::max_align_t> raw((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
  auto* u = reinterpret_cast<AudioHardwareIOProcStreamUsage*>(raw.data());
  u->mIOProc = reinterpret_cast<void*>(procId);
  u->mNumberStreams = UInt32(inStreams.size());
  for (UInt32 k = 0; k < u->mNumberStreams; ++k) u->mStreamIsOn[k] = 0;
  OSStatus st = AudioObjectSetPropertyData(dev, &a, 0, nullptr, size, u);
  if (st != noErr) return st;
  std::vector<std::max_align_t> back(raw.size());
  auto* r = reinterpret_cast<AudioHardwareIOProcStreamUsage*>(back.data());
  r->mIOProc = reinterpret_cast<void*>(procId);
  UInt32 backSize = size;
  st = AudioObjectGetPropertyData(dev, &a, 0, nullptr, &backSize, r);
  if (st == noErr && (backSize < offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) || r->mNumberStreams != u->mNumberStreams))
    st = kAudioHardwareBadPropertySizeError;
  for (UInt32 k = 0; st == noErr && k < r->mNumberStreams; ++k)
    if (r->mStreamIsOn[k] != 0) st = kAudioHardwareUnspecifiedError;
  return st;
}

}  // namespace rackbridge::hil
