#include "rackbridge/bridge/aggregate_watch.h"
#include "hal_props.h"
#include <Block.h>
#include <dispatch/dispatch.h>
#include <vector>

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

using namespace hal;   // addr, getProp, stringProp, channelCount, objectList (hal_props.h)

namespace {
bool classIs(AudioObjectID obj, AudioClassID cls) {
  AudioClassID c = 0;
  return getProp(obj, kAudioObjectPropertyClass, kAudioObjectPropertyScopeGlobal, c) == noErr && c == cls;
}
AudioObjectID deviceOfUid(const std::string& uid) {
  CFStringRef s = CFStringCreateWithCString(nullptr, uid.c_str(), kCFStringEncodingUTF8);
  if (!s) return kAudioObjectUnknown;
  AudioObjectID dev = kAudioObjectUnknown;
  AudioValueTranslation t{&s, sizeof s, &dev, sizeof dev};
  const AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyDeviceForUID);
  UInt32 size = sizeof t;
  const OSStatus st = AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, &t);
  CFRelease(s);
  return st == noErr ? dev : kAudioObjectUnknown;
}
// A CFString property read with its status (stringProp folds a failure into ""): false when the read failed.
bool stringRead(AudioObjectID obj, AudioObjectPropertySelector sel, std::string& out) {
  CFStringRef s = nullptr;
  if (getProp(obj, sel, kAudioObjectPropertyScopeGlobal, s) != noErr) return false;
  out = cfToStd(s);
  if (s) CFRelease(s);
  return true;
}
// A device's output channel count with its status (channelCount folds a failure into 0). Review round 2: the status of
// the data read itself, not only of the size query before it.
bool outputCount(AudioDeviceID dev, uint32_t& out) {
  const AudioObjectPropertyAddress a = addr(kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput);
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList)) return false;
  std::vector<std::max_align_t> raw((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
  auto* abl = reinterpret_cast<AudioBufferList*>(raw.data());
  if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, abl) != noErr) return false;
  uint32_t n = 0;
  for (UInt32 i = 0; i < abl->mNumberBuffers; ++i) n += abl->mBuffers[i].mNumberChannels;
  out = n;
  return true;
}
}  // namespace

bool readAggregateFacts(AudioDeviceID dev, AggregateFacts& out) {
  AggregateFacts f;
  AudioClassID cls = 0;
  if (getProp(dev, kAudioObjectPropertyClass, kAudioObjectPropertyScopeGlobal, cls) != noErr) return false;
  if (cls != kAudioAggregateDeviceClassID) { out = f; return true; }
  f.isAggregate = true;
  OSStatus st = noErr;
  const std::vector<AudioObjectID> subs = objectList(dev, kAudioAggregateDevicePropertyActiveSubDeviceList, kAudioObjectPropertyScopeGlobal, &st);
  // Review round 1: the main sub-device and the clock device are read with their status (a failure is not "none"); the
  // clock device, when set, overrides the main one (aggregate.h). An AudioSubDevice object has no IO path or streams
  // (AudioHardware.h): its channel count comes from the real device its UID names; its drift compensation is the
  // sub-device object's own property.
  const bool master = stringRead(dev, kAudioAggregateDevicePropertyMainSubDevice, f.clockMasterUid);
  const bool clock = stringRead(dev, kAudioAggregateDevicePropertyClockDevice, f.clockDeviceUid);
  // Phase D fixes B (Codex fixD #4): the aggregate's own output count, read now with its status (T14-1 compares it with
  // its sub-devices' sum; a notification compares it with the start's): an unreadable count is unreadable facts.
  uint32_t own = 0;
  const bool ownRead = outputCount(dev, own);
  f.outputs = ownRead ? int(own) : -1;
  f.readable = st == noErr && !subs.empty() && master && clock && ownRead;
  for (AudioObjectID sub : subs) {
    SubDeviceFacts sd;
    sd.uid = stringProp(sub, kAudioDevicePropertyDeviceUID);
    sd.name = stringProp(sub, kAudioObjectPropertyName);
    UInt32 drift = 0;
    const bool driftRead = getProp(sub, kAudioSubDevicePropertyDriftCompensation, kAudioObjectPropertyScopeGlobal, drift) == noErr;
    sd.driftCompensation = drift != 0;
    const AudioObjectID real = sd.uid.empty() ? kAudioObjectUnknown : deviceOfUid(sd.uid);
    const bool countRead = real != kAudioObjectUnknown && outputCount(real, sd.outputs);
    if (sd.name.empty() && real != kAudioObjectUnknown) sd.name = stringProp(real, kAudioObjectPropertyName);
    sd.readable = !sd.uid.empty() && driftRead && countRead;
    sd.isAggregate = real != kAudioObjectUnknown && classIs(real, kAudioAggregateDeviceClassID);
    sd.objectId = sub;   // phase D fixes C: the object the watch listens to
    f.subs.push_back(sd);
  }
  out = f;
  return true;
}

struct AggregateWatch::Impl {
  dispatch_queue_t queue{nullptr};
  AudioObjectPropertyListenerBlock block{nullptr};
  std::vector<std::pair<AudioObjectID, AudioObjectPropertyAddress>> installed;
  SubDeviceIdentities subs;   // phase D fixes B, C: the sub-devices listened to (UID and object)
};

AggregateWatch::AggregateWatch() : impl_(std::make_unique<Impl>()) {
  impl_->queue = dispatch_queue_create("com.rackbridge.aggregate", DISPATCH_QUEUE_SERIAL);
}

AggregateWatch::~AggregateWatch() {
  stop();
  RB_QUEUE_RELEASE(impl_->queue);
}

bool AggregateWatch::start(AudioDeviceID aggregate, std::function<void()> changed) {
  stop();
  auto fn = std::make_shared<std::function<void()>>(std::move(changed));
  AudioObjectPropertyListenerBlock b = ^(UInt32, const AudioObjectPropertyAddress*) { (*fn)(); };
  impl_->block = RB_BLOCK_COPY(b);
  const AudioObjectPropertySelector onAggregate[] = {kAudioAggregateDevicePropertyActiveSubDeviceList,
                                                      kAudioAggregateDevicePropertyMainSubDevice,
                                                      kAudioAggregateDevicePropertyClockDevice};
  // Review round 1: every listener must be in place (the bridge refuses encoded data otherwise: a change would go unseen).
  bool ok = true;
  const auto add = [&](AudioObjectID obj, const AudioObjectPropertyAddress& a) {
    if (AudioObjectAddPropertyListenerBlock(obj, &a, impl_->queue, impl_->block) == noErr) impl_->installed.push_back({obj, a});
    else ok = false;
  };
  for (AudioObjectPropertySelector sel : onAggregate) add(aggregate, addr(sel));
  add(aggregate, addr(kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput));
  OSStatus st = noErr;
  for (AudioObjectID sub : objectList(aggregate, kAudioAggregateDevicePropertyActiveSubDeviceList, kAudioObjectPropertyScopeGlobal, &st)) {
    add(sub, addr(kAudioSubDevicePropertyDriftCompensation));
    impl_->subs.push_back({stringProp(sub, kAudioDevicePropertyDeviceUID), sub});
  }
  return ok && st == noErr;
}

SubDeviceIdentities AggregateWatch::subs() const { return impl_->subs; }

void AggregateWatch::stop() {
  if (!impl_->block) return;
  for (const auto& [obj, a] : impl_->installed) AudioObjectRemovePropertyListenerBlock(obj, &a, impl_->queue, impl_->block);
  impl_->installed.clear();
  impl_->subs.clear();
  dispatch_sync(impl_->queue, ^{});   // a callback already running finishes before the block goes
  RB_BLOCK_RELEASE(impl_->block);
  impl_->block = nullptr;
}

}  // namespace rackbridge::bridge
