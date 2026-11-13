#pragma once
// M7: v0.1's fixed studio shape for the tests (engine, bridge and plug-in): the migrated studio is that shape, so a test
// written against it keeps its meaning. Not for production code: the shape is the studio's, not a constant.
#include "rackbridge/port_set.h"
#include "rackbridge/routes.h"
#include "rackbridge/studio_table.h"

namespace rackbridge {

// v0.1's Mixer mask in a route bank: bit i = ES-8 out i+1, in slot i+1 (a v0.1 state's Mixer reads that way: outputs n
// land in slot n, MixerSettings).
inline void mixWith(RouteBank& b, unsigned mask) {
  for (int i = 0; i < kMixerOutputs; ++i) b.mixerOutput[size_t(i)] = ((mask >> i) & 1u) ? int16_t(i) : int16_t(-1);
}

// The same mask as the per-slot claims buildBank takes (route_commands.h).
inline std::array<int16_t, kMixerOutputs> mixSlots(unsigned mask) {
  RouteBank b;
  mixWith(b, mask);
  return b.mixerOutput;
}

// A v0.1 16-bit lease mask (bit i = port ordinal i) as the PortSet a SetLease carries.
inline PortSet maskPorts(unsigned mask) {
  PortSet s;
  for (int i = 0; i < 32; ++i)
    if ((mask >> i) & 1u) s.set(i);
  return s;
}

// The migrated default studio's resolver (ES-8 on the device "Clarett", outs 11-18, ins 13-16, the ES-5 on out 7):
// v0.1's sixteen ports by their v0.1 names, the inputs es8.in1..4 as 0..3.
inline const StudioPortResolver& v01Ports() {
  static const StudioPortResolver r(migratedStudio(LegacyKeys{}), "dev1");
  return r;
}

}  // namespace rackbridge
