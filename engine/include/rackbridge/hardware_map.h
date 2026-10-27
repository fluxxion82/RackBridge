#pragma once
#include <array>

namespace rackbridge {

// Which device output channel (0-based) carries each ES-8 output. -1 = not mapped.
struct HardwareMap {
  std::array<int, 8> es8OutChannel{{-1, -1, -1, -1, -1, -1, -1, -1}};
  bool es5Enabled{true};         // ES-5 data on es8OutChannel[6] (ES-8 out 7); out 8 is always CV
  int es5Channel() const { return es8OutChannel[6]; }
};

}  // namespace rackbridge
