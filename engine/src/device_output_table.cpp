#include "rackbridge/hardware_map.h"

namespace rackbridge {

DeviceOutputTable v01OutputTable(const HardwareMap& m) {
  DeviceOutputTable t;
  t.ports = 16;   // v0.1's sixteen: the gates exist (state) while the ES-5 is off, and are written nowhere
  for (int i = 0; i < 8; ++i) {
    DeviceOutputTable::Port& p = t.port[size_t(i)];
    p.kind = JackKind::Level;
    p.here = true;
    p.channel = m.es5Enabled && i == 6 ? int16_t(-1) : int16_t(m.es8OutChannel[size_t(i)]);
    p.scale = m.es8OutScale[size_t(i)];
    p.offset = m.es8OutOffset[size_t(i)];
    DeviceOutputTable::Port& g = t.port[size_t(8 + i)];
    g.kind = JackKind::Gate;
    g.here = m.es5Enabled;
    g.es5 = m.es5Enabled ? int8_t(0) : int8_t(-1);
    g.header = 1;
    g.bit = uint8_t(i);
  }
  if (m.es5Enabled) {
    t.es5Count = 1;
    t.es5[0].left = int16_t(m.es5Channel());
    t.es5[0].header[0] = HeaderKind::Gates;
  }
  t.inputs = 4;
  for (int i = 0; i < 4; ++i) t.inputChannel[size_t(i)] = int16_t(m.es8InChannel[size_t(i)]);
  return t;
}

}  // namespace rackbridge
