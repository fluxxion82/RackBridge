#pragma once
// M7: v0.1's fixed studio shape for the tests (engine, bridge and plug-in): the migrated studio is that shape, so a test
// written against it keeps its meaning. Not for production code: the shape is the studio's, not a constant.
#include "rackbridge/routes.h"

namespace rackbridge {

// v0.1's Mixer mask in a route bank: bit i = ES-8 out i+1, in slot i+1 (a v0.1 state's Mixer reads that way: outputs n
// land in slot n, MixerSettings).
inline void mixWith(RouteBank& b, unsigned mask) {
  for (int i = 0; i < kMixerOutputs; ++i) b.mixerOutput[size_t(i)] = ((mask >> i) & 1u) ? int8_t(i) : int8_t(-1);
}

// The same mask as the per-slot claims buildBank takes (route_commands.h).
inline std::array<int8_t, kMixerOutputs> mixSlots(unsigned mask) {
  RouteBank b;
  mixWith(b, mask);
  return b.mixerOutput;
}

}  // namespace rackbridge
