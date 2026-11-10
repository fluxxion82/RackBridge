#pragma once
// M7 (design §7.1): what one device's renderer writes, by output ordinal: each port's kind and physical address (a
// level's device channel, trim and volts at full scale; a gate's or DAC's ES-5 encoder, header and bit), the ES-5
// encoders (their data channels and what each header carries) and the device's input channels and their volts. Fixed size, trivially copyable: the bridge
// builds it on main (deviceOutputTable(), studio_table.h) and hands it to the renderer while the device is stopped.
#include <array>
#include <cstdint>
#include <type_traits>
#include "rackbridge/module_catalogue.h"
#include "rackbridge/studio_limits.h"

namespace rackbridge {

// What an ES-5 header byte is made of (design §7.2): nothing (an empty header: 0), eight gate ports (the ES-5's own
// jacks on header 1, an ESX-8GT), or an ESX-8CV's multiplexer byte (phase C).
enum class HeaderKind : uint8_t { None = 0, Gates = 1, Cv = 2 };

struct DeviceOutputTable {
  struct Port {
    JackKind kind{JackKind::Level};
    bool here{false};          // the port is on this device; a port of another device is written nowhere
    int16_t channel{-1};       // Level: the 0-based device channel; -1 not mapped (or not here)
    float scale{1.f};          // Level, Cv12: the output's trim (design §10), bounded
    float offset{0.f};
    float gain{1.f};           // Level: design §7.1's fsPerVolt (1 / voltsFs) over the engine's nominal kFsPerVolt, i.e.
                               // 10 / voltsFs; exactly 1 on every 10 V port (Decision 56)
    int8_t es5{-1};            // Gate, Cv12: the encoder, an index into es5; -1 none
    uint8_t header{0};         // Gate, Cv12: 1..6
    uint8_t bit{0};            // Gate: the bit (gate n in bit n-1); Cv12: the DAC 0..7
    uint8_t range{0};          // Cv12: CvRange
  };
  struct Es5 {
    int16_t left{-1};          // 0-based device channels of the data pair; the left is always written
    int16_t right{-1};         // written only while rightUsed (a header 4-6 in use: design §2)
    bool rightUsed{false};
    std::array<HeaderKind, 6> header{};   // [0] = header 1, the ES-5's own gates
  };
  int ports{0};                             // ordinals 0..ports-1 exist (every output port of the studio)
  std::array<Port, kMaxPorts> port{};
  int es5Count{0};
  std::array<Es5, kMaxModules> es5{};
  int inputs{0};                            // the device's input ports, in device-local order
  std::array<int16_t, kMaxDeviceInputs> inputChannel{};   // 0-based device input channels, -1 not mapped
  // Decision 56: each input's volts at full scale +1.0, its untrimmed gain (volts per unit sample): 10 on Expert
  // Sleepers inputs (kUntrimmedGain), a generic interface's inVolts.
  std::array<float, kMaxDeviceInputs> inputVolts = tenVolts();
  static constexpr std::array<float, kMaxDeviceInputs> tenVolts() {
    std::array<float, kMaxDeviceInputs> a{};
    for (float& v : a) v = 10.f;
    return a;
  }
};

static_assert(std::is_trivially_copyable_v<DeviceOutputTable>);

}  // namespace rackbridge
