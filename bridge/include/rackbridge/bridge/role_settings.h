#pragma once
// What the main thread hands the render thread through the plug-in's settings ring (SpscRing<RoleSettings, 4>,
// RackBridge.mm, design §4.3): the role, the ports this instance HOLDS (a failed claim is "no port"), the Voice
// and CV settings and the chosen tables, filled in. Trivially copyable: the ring copies it on the render thread.
#include <array>
#include <cstdint>
#include <optional>
#include <type_traits>
#include "rackbridge/config.h"
#include "rackbridge/pitch.h"
#include "rackbridge/ports.h"
#include "rackbridge/role_types.h"

namespace rackbridge::bridge {

struct RoleSettings {
  uint32_t serial{0};                        // main increments it per push; the producers resync when it changes
  uint32_t generation{0};                    // the bridge generation the ports were claimed under: a block of another
                                             // generation treats these settings as none (silence until main re-pushes)
  uint32_t revision{0};                      // the lease these ports were granted under (command.h SetLease): stamped on every command
  Role role{Role::Clock};
  struct Voice {
    std::optional<PortId> pitchPort, gatePort;
    bool useTable{false};
    std::array<float, kTableNotes> table{};  // CalibrationTable::filled().cv when useTable
    bool calibrating{false};                 // M3: the calibrator drives the pitch port; the producer emits nothing
                                             // for this voice (voice_producer.h, "Calibrating voices")
    std::optional<PortId> auxPort;           // M5: the voice's Aux output as held ("aux<n>"). The producers never read
                                             // it; the route bank does (RackBridge PushRoutes, route_commands.h buildBank)
  };
  int voices{1};
  VoiceMode mode{VoiceMode::Mono};
  bool legato{false};
  std::array<Voice, VoiceSettings::kMaxVoices> voice{};
  std::optional<PortId> velocityPort, modPort;
  VelocityRange velocityRange{VelocityRange::V5};
  ModSource modSource{ModSource::ModWheel};
  struct Cv {
    std::optional<PortId> port;
    CvRangeMode range{CvRangeMode::Zero5};
    double slewMs{5.0};
  };
  std::array<Cv, CvSettings::kSlots> cv{};
};
static_assert(std::is_trivially_copyable_v<RoleSettings>, "RoleSettings rides an SpscRing");

// Field-wise equality except serial (main: push only what changed; Voice::calibrating and, M5, Voice::auxPort
// included). Not memcmp: the struct has padding and optionals.
bool sameSettings(const RoleSettings& a, const RoleSettings& b);

}  // namespace rackbridge::bridge
