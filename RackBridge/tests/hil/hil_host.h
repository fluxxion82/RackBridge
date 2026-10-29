#pragma once
// Host-side VST3 objects for rb_hil, copied from tests/vst3_smoke.cpp (HOST_UNKNOWN, Stream) plus bundle loading.
// Objective-C++ / C++17, VST3 SDK headers only.
#include <CoreFoundation/CoreFoundation.h>
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include <algorithm>
#include <cstring>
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

}  // namespace rackbridge::hil
