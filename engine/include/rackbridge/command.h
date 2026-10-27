#pragma once
#include <cstdint>
#include "rackbridge/ports.h"

namespace rackbridge {

// Render-ring commands (producer: the host's audio thread) are stamped either with a device sample
// (dueSample, when hostNanos == 0) or with the wall-clock time at which the host rendered the block
// (hostNanos + cycleOffset); the bridge turns the latter into a device sample on the io thread
// (Task 7). Transport is an anchor: applied in due order, never "late". SetCv/SetGate are deadlines:
// a due sample already rendered applies at the next buffer start and counts as late. Control-ring
// commands (producer: the main thread; ClockPorts, and a stop Transport on deactivation) have no
// due time: they apply at the start of the next IO buffer.
enum class CommandType : uint8_t { None = 0, Transport, ClockConfig, ClockPorts, SetCv, SetGate };

enum class ClockRate : uint8_t { Quarter = 1, Eighth = 2, Sixteenth = 4, ThirtySecond = 8, Ppqn24 = 24, Ppqn48 = 48 };

constexpr bool isDeadline(CommandType t) { return t == CommandType::SetCv || t == CommandType::SetGate; }

// POD. The bridge fills instanceId when it moves a command from an instance's ring to the renderer
// and drops a command whose generation is not the device's current one (a restart changed the timeline).
struct Command {
  CommandType type{CommandType::None};
  uint8_t flags{0};          // ClockPorts: bit0 clock valid, bit1 run valid, bit2 reset valid
  uint8_t running{0};        // Transport
  ClockRate rate{ClockRate::Ppqn24};   // ClockConfig, ClockPorts
  int32_t cycleOffset{0};    // frames from the IO cycle's first sample to this block's first sample (with hostNanos)
  uint32_t instanceId{0};
  uint32_t generation{0};    // bridge generation the producer saw
  PortId port{};             // SetCv / SetGate target; ClockPorts: clock port
  PortId port2{};            // ClockPorts: run port
  PortId port3{};            // ClockPorts: reset port
  int64_t dueSample{0};      // device sample (used when hostNanos == 0)
  uint64_t hostNanos{0};     // AudioConvertHostTimeToNanos(mach time) when the host rendered the block; 0 = use dueSample
  double ppq{0};             // Transport
  double tempo{120.0};       // Transport
  double pulseWidthMs{5.0};  // ClockConfig, ClockPorts; the renderer converts to frames at the device rate
  float value{0.f};          // SetCv: fraction of full scale; SetGate: 0 or 1
};

}  // namespace rackbridge
