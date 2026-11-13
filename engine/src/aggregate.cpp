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
        const std::string check = " (restart RackBridge, or check the aggregate in Audio MIDI Setup)";
        if (!f.readable || (f.clockMasterUid.empty() && f.clockDeviceUid.empty())) {
          r.error = m.label + " data on " + deviceName + ": the aggregate's clock and drift settings cannot be read" + check;
          return r;
        }
        if (!f.watched) {
          r.error = m.label + " data on " + deviceName + ": the aggregate's changes cannot be watched" + check;
          return r;
        }
        if (f.outputs >= 0) {   // phase D fixes (T14-1): a stacked aggregate's count is not its sub-devices' sum
          int sum = 0;
          bool known = true;
          for (const SubDeviceFacts& sd : f.subs) {
            known = known && sd.readable;
            sum += int(sd.outputs);
          }
          if (known && sum != f.outputs) {
            r.error = m.label + " data on " + deviceName + ": its sub-devices' outputs (" + std::to_string(sum) +
                      ") do not add up to its own (" + std::to_string(f.outputs) + "): a multi-output aggregate cannot carry encoded data";
            return r;
          }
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
                    (unknown ? "the aggregate's clock and drift settings cannot be read" + check
                             : "channel " + std::to_string(c) +
                                   " is on none of its sub-devices (is one missing or unplugged? check the aggregate in Audio MIDI Setup)");
          return r;
        }
        if (resampled(f, *sd)) {   // phase D fixes (T14-4): a clock device drift-corrects every other sub-device
          r.error = m.label + " data on " + sd->name +
                    (!f.clockDeviceUid.empty() ? ": the aggregate's clock device resamples it: clear the clock device, or make " + sd->name + " the clock"
                                               : std::string(": turn drift correction off and lock its clock, or make it the clock source"));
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
