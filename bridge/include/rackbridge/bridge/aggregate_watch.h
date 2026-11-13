#pragma once
// M7 (design §8.6, "changes"): the HAL facts of an aggregate device, and listeners on the properties they come from.
// readAggregateFacts(): main thread, HAL reads (isAggregate false for a plain device). AggregateWatch: listener blocks
// on the aggregate (its active sub-device list, its clock master, its clock device, its output stream configuration)
// and on each sub-device object (its drift compensation), on a serial queue of its own; `changed` runs there and
// should only post to main (the bridge restarts the engine under a new epoch, which re-reads and re-checks the facts).
#include <CoreAudio/CoreAudio.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "rackbridge/aggregate.h"

namespace rackbridge::bridge {

bool readAggregateFacts(AudioDeviceID dev, AggregateFacts& out);   // false only when the device's class cannot be read

class AggregateWatch {
public:
  AggregateWatch();
  ~AggregateWatch();
  AggregateWatch(const AggregateWatch&) = delete;
  AggregateWatch& operator=(const AggregateWatch&) = delete;
  // main; replaces an earlier watch. False when a listener could not be installed (review round 1: the bridge then
  // refuses encoded data on the aggregate; the listeners that were installed stay until stop()).
  bool start(AudioDeviceID aggregate, std::function<void()> changed);
  void stop();   // main; every listener removed, and once it returns no callback is running
  // Phase D fixes B, C (Codex fixD #5, fixD2 #3): the sub-devices whose drift compensation this watch listens to (the
  // active list at start(): UID and AudioObjectID); empty when stopped. The bridge accepts facts only for these objects.
  SubDeviceIdentities subs() const;
private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace rackbridge::bridge
