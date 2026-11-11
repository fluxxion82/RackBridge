#pragma once
// M7 (design §3 topology C, §8.6): aggregate devices. Pure, main thread: the bridge reads the facts from the HAL
// (readAggregateFacts) and checks them at every start of an engine on that device (and again after any change its
// listeners report, under a new epoch).
//  - An aggregate's output channels are its active sub-devices' output channels in list order (sub-device 1's first,
//    then sub-device 2's, ...): subDeviceOfChannel().
//  - Encoded data (an ES-5's data channels, hence its expanders) on a sub-device that is resampled is refused: drift
//    correction resamples, which destroys the words ("ES-5 data on ES-8: turn drift correction off and lock its
//    clock"). Review round 1: which sub-devices are resampled follows the effective clock. A clock device
//    (kAudioAggregateDevicePropertyClockDevice) overrides the main sub-device and enables drift correction for every
//    sub-device (AudioHardware.h), so then only the sub-device that is that clock is not resampled; without one, a
//    drift-compensated sub-device that is not the main one (the clock master) is. Facts that cannot be read (the list,
//    the main sub-device, the clock device, a sub-device's channel count or drift setting), a channel that is on none of
//    the sub-devices, and an aggregate whose changes cannot be watched refuse encoded data too. Level ports there work
//    and get a notice.
//  - Nested aggregates are refused.
//  - Phase D fixes (T14-1): a multi-output ("stacked") aggregate gives every sub-device the same channels, so its own
//    output count is not the sum of its sub-devices'; encoded data on it is refused (its level ports run).
//  - Phase D fixes (T14-4): each refusal says what to do (clear the clock device; drift correction off or the clock
//    source; restart or check the aggregate in Audio MIDI Setup).
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "rackbridge/studio.h"

namespace rackbridge {

struct SubDeviceFacts {
  std::string uid;
  std::string name;
  uint32_t outputs{0};         // the real device's output channels (review round 1: never the sub-device object's)
  bool driftCompensation{false};
  bool readable{true};         // its real device was found and its channel count and drift compensation were read
  bool isAggregate{false};
  // Phase D fixes C (Codex fixD2 #3): the sub-device object (an AudioObjectID) the facts were read from: one removed and
  // added again under the same UID is a new object, so a change (the watch listens to the objects).
  uint32_t objectId{0};
  bool operator==(const SubDeviceFacts& o) const {
    return uid == o.uid && name == o.name && outputs == o.outputs && driftCompensation == o.driftCompensation &&
           readable == o.readable && isAggregate == o.isAggregate && objectId == o.objectId;
  }
};

struct AggregateFacts {
  bool isAggregate{false};
  bool readable{true};        // the sub-device list, the main sub-device and the clock device were read
  std::string clockMasterUid; // kAudioAggregateDevicePropertyMainSubDevice
  std::vector<SubDeviceFacts> subs;
  std::string clockDeviceUid; // review round 1: kAudioAggregateDevicePropertyClockDevice ("" none); it overrides the main one
  bool watched{true};         // review round 1: every listener of AggregateWatch was installed
  int outputs{-1};            // phase D fixes (T14-1): the aggregate's own output channels, read with the facts (B: from the HAL
                              // each time, never a cached count); -1: not read (a pure test's facts: not checked)
  bool operator==(const AggregateFacts& o) const {
    return isAggregate == o.isAggregate && readable == o.readable && clockMasterUid == o.clockMasterUid && subs == o.subs &&
           clockDeviceUid == o.clockDeviceUid && watched == o.watched && outputs == o.outputs;
  }
  bool operator!=(const AggregateFacts& o) const { return !(*this == o); }
};
// Review round 1: the sub-device is resampled by the aggregate's drift correction under its effective clock (above).
bool resampled(const AggregateFacts& f, const SubDeviceFacts& sd);
// Phase D fixes B, C: the identity of each sub-device in list order (its UID and its object): what an aggregate watch must
// listen to for these facts to be watched.
using SubDeviceIdentities = std::vector<std::pair<std::string, uint32_t>>;
inline SubDeviceIdentities subDeviceIdentities(const AggregateFacts& f) {
  SubDeviceIdentities v;
  for (const SubDeviceFacts& sd : f.subs) v.push_back({sd.uid, sd.objectId});
  return v;
}

// The sub-device that carries aggregate output channel `channel` (1-based) and, through subChannel, its own channel
// there; nullptr past the last sub-device, and (review round 2) when a sub-device before it, or it, is unreadable: an
// unknown channel count makes every later channel's place unknown.
const SubDeviceFacts* subDeviceOfChannel(const AggregateFacts& f, int channel, int* subChannel = nullptr);

struct AggregateCheck {
  std::string error;                  // refused ("" when the engine may start)
  std::vector<std::string> notices;   // level ports on a resampled sub-device
};
AggregateCheck aggregateCheck(const Studio& s, const std::string& deviceId, const std::string& deviceName, const AggregateFacts& f);

}  // namespace rackbridge
