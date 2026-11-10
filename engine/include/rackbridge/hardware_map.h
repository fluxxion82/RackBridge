#pragma once
// M7: v0.1's fixed studio shape (eight ES-8 outputs, an ES-5 on out 7, four inputs), kept for the tests written against
// it and for v0.1's config keys; the renderer takes a DeviceOutputTable (v01OutputTable() builds the same one).
#include <array>
#include "rackbridge/device_output_table.h"

namespace rackbridge {

// Which device output channel (0-based) carries each ES-8 output (-1 = not mapped), and the per-output trim the
// renderer applies to every level that is not raw: out = clamp(level * scale + offset, -1, 1). ES-8 out 7 carries
// the ES-5 word untrimmed while es5Enabled.
struct HardwareMap {
  std::array<int, 8> es8OutChannel{{-1, -1, -1, -1, -1, -1, -1, -1}};
  std::array<float, 8> es8OutScale{{1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f}};
  std::array<float, 8> es8OutOffset{{0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f}};
  bool es5Enabled{true};         // ES-5 data on es8OutChannel[6] (ES-8 out 7); out 8 is always CV
  // M4: which device input channel (0-based) carries each ES-8 input (-1 = not mapped). The ES-8's ADAT return on the
  // Clarett: ES-8 in 1..4 = device inputs 13..16 (ADAT 1..4).
  std::array<int, 4> es8InChannel{{-1, -1, -1, -1}};
  int es5Channel() const { return es8OutChannel[6]; }
};

// The migrated studio's table for this shape: ES-8 out n is ordinal n-1 (a level on es8OutChannel[n-1] with its trim;
// out 7 written by the ES-5 encoder while es5Enabled), ES-5 gate n is ordinal 8+n-1 (header 1, bit n-1; ports only while
// es5Enabled), inputs 0..3 on es8InChannel.
DeviceOutputTable v01OutputTable(const HardwareMap& m);

}  // namespace rackbridge
