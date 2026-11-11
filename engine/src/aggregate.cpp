#include "rackbridge/aggregate.h"

namespace rackbridge {

const SubDeviceFacts* subDeviceOfChannel(const AggregateFacts& f, int channel, int* subChannel) {
  if (channel < 1) return nullptr;
  int base = 0;
  for (const SubDeviceFacts& sd : f.subs) {
    if (!sd.readable) return nullptr;   // review round 2: its count is unknown, so is this channel's place
    if (channel <= base + int(sd.outputs)) {
      if (subChannel) *subChannel = channel - base;
      return &sd;
    }
    base += int(sd.outputs);
  }
  return nullptr;
}

bool resampled(const AggregateFacts& f, const SubDeviceFacts& sd) {
  if (!f.clockDeviceUid.empty()) return sd.uid != f.clockDeviceUid;   // the clock device drives them all
  return sd.driftCompensation && sd.uid != f.clockMasterUid;
}

AggregateCheck aggregateCheck(const Studio& s, const std::string& deviceId, const std::string& deviceName, const AggregateFacts& f) {
  AggregateCheck r;
  if (!f.isAggregate) return r;
  for (const SubDeviceFacts& sd : f.subs)
    if (sd.isAggregate) {
      r.error = "nested aggregate devices are not supported ('" + sd.name + "' inside '" + deviceName + "')";
      return r;
    }
  for (const StudioModule& m : s.modules) {
    if (moduleDevice(s, m) != deviceId) continue;
    if (m.type == ModuleType::Es5) {
      const std::array<int, 2> ch = es5DataChannels(s, m);
      const int used[2] = {ch[0], es5RightUsed(s, m) ? ch[1] : 0};
      for (int c : used) {
        if (c <= 0) continue;
        if (!f.readable || (f.clockMasterUid.empty() && f.clockDeviceUid.empty())) {
          r.error = m.label + " data on " + deviceName + ": the aggregate's clock and drift settings cannot be read";
          return r;
        }
        if (!f.watched) {
          r.error = m.label + " data on " + deviceName + ": the aggregate's changes cannot be watched";
          return r;
        }
        const SubDeviceFacts* sd = subDeviceOfChannel(f, c);
        if (!sd) {
          bool unknown = false;   // review round 2: an unreadable sub-device up to this channel hides where it is
          int base = 0;
          for (const SubDeviceFacts& s2 : f.subs) {
            if (c <= base) break;
            unknown = unknown || !s2.readable;
            base += int(s2.outputs);
          }
          r.error = m.label + " data on " + deviceName + ": " +
                    (unknown ? std::string("the aggregate's clock and drift settings cannot be read")
                             : "channel " + std::to_string(c) + " is on none of its sub-devices");
          return r;
        }
        if (resampled(f, *sd)) {
          r.error = m.label + " data on " + sd->name + ": turn drift correction off and lock its clock";
          return r;
        }
      }
      continue;
    }
    for (int c : m.outs) {
      const SubDeviceFacts* sd = c > 0 && f.readable ? subDeviceOfChannel(f, c) : nullptr;
      if (sd && resampled(f, *sd)) {
        r.notices.push_back(m.label + " on " + sd->name + ": drift correction resamples its outputs");
        break;
      }
    }
  }
  return r;
}

}  // namespace rackbridge
