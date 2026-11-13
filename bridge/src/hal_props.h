#pragma once
// Small HAL property helpers shared by coreaudio_client.mm and input_capture.mm (moved out of coreaudio_client.mm
// unchanged, plus streamChannels). Internal to bridge/src. Any non-real-time thread: they allocate and make HAL calls.
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace rackbridge::bridge::hal {

inline constexpr AudioObjectPropertyElement kMain = kAudioObjectPropertyElementMain;

inline AudioObjectPropertyAddress addr(AudioObjectPropertySelector sel, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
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

inline std::string cfToStd(CFStringRef s) {
  if (!s) return {};
  if (const char* p = CFStringGetCStringPtr(s, kCFStringEncodingUTF8)) return p;
  const CFIndex len = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
  std::string buf(size_t(len), '\0');
  if (!CFStringGetCString(s, buf.data(), len, kCFStringEncodingUTF8)) return {};
  buf.resize(std::char_traits<char>::length(buf.c_str()));
  return buf;
}

inline std::string stringProp(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
                              AudioObjectPropertyElement el = kMain) {
  CFStringRef s = nullptr;
  if (getProp(obj, sel, scope, s, el) != noErr) return {};
  std::string r = cfToStd(s);
  if (s) CFRelease(s);
  return r;
}

// kAudioDevicePropertyStreamConfiguration of one scope: the channel count of each stream, in stream order.
inline std::vector<uint32_t> streamChannels(AudioDeviceID dev, AudioObjectPropertyScope scope) {
  const AudioObjectPropertyAddress a = addr(kAudioDevicePropertyStreamConfiguration, scope);
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList)) return {};
  std::vector<std::max_align_t> raw((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
  auto* abl = reinterpret_cast<AudioBufferList*>(raw.data());
  if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, abl) != noErr) return {};
  std::vector<uint32_t> out;
  for (UInt32 i = 0; i < abl->mNumberBuffers; ++i) out.push_back(abl->mBuffers[i].mNumberChannels);
  return out;
}

inline uint32_t channelCount(AudioDeviceID dev, AudioObjectPropertyScope scope) {
  uint32_t n = 0;
  for (uint32_t c : streamChannels(dev, scope)) n += c;
  return n;
}

inline std::vector<AudioObjectID> objectList(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope,
                                             OSStatus* status = nullptr) {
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

// The input side's latency in seconds: buffer + safety offset + device and stream latency, over the rate (moved from
// input_capture.mm; the capture hub reports it too).
inline double inputLatency(AudioDeviceID dev, AudioStreamID stream, double rate) {
  UInt32 buffer = 0, safety = 0, latency = 0, streamLatency = 0;
  getProp(dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, buffer);
  getProp(dev, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeInput, safety);
  getProp(dev, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeInput, latency);
  getProp(stream, kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, streamLatency);
  return rate > 0.0 ? double(buffer + safety + latency + streamLatency) / rate : 0.0;
}

// The device whose kAudioDevicePropertyDeviceUID is `uid`, else kAudioObjectUnknown (moved from input_capture.mm).
inline AudioDeviceID deviceForUid(const std::string& uid) {
  for (AudioDeviceID id : objectList(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal))
    if (stringProp(id, kAudioDevicePropertyDeviceUID) == uid) return id;
  return kAudioObjectUnknown;
}

inline std::string statusText(const char* what, OSStatus st) {
  char buf[160];
  std::snprintf(buf, sizeof buf, "%s (status %d)", what, int(st));
  return buf;
}

}  // namespace rackbridge::bridge::hal
