#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include "rackbridge/hardware_map.h"
#include "rackbridge/ports.h"

namespace rackbridge {

// Parsing/serialising contract (applies to both StudioConfig and InstanceState):
// Main thread only (allocates). `*FromJson` returns nullopt only when the text is not JSON or the
// root is not an object; every field falls back to its default individually when missing or of the
// wrong type. `toJson` never throws (invalid UTF-8 is replaced).
// Accepted ranges: version 0..1000, device channels 1..64 (integers only), trimMs finite, clamped.

// Per-studio settings, stored in ~/Library/Application Support/RackBridge/config.json.
struct StudioConfig {
  int version{1};
  std::string deviceName{"Clarett"};                      // CoreAudio device name: exact (case-insensitive) match first, then case-insensitive substring
  std::array<int, 8> es8OutDeviceChannels{{11, 12, 13, 14, 15, 16, 17, 18}};   // 1-based device outputs
  bool es5Enabled{true};
  double trimMs{0.0};                                     // shifts everything RackBridge outputs relative to Live; may be negative.
                                                          // Bounded to [-kMaxTrimMs, kMaxTrimMs] on read and write; non-finite -> 0.
  static constexpr double kMaxTrimMs = 50.0;
  HardwareMap hardwareMap() const;
};

std::string toJson(const StudioConfig& c);
std::optional<StudioConfig> studioConfigFromJson(const std::string& text, std::string& error);

enum class Role : uint8_t { Clock = 0 };   // Voice, Triggers, Cv arrive in later milestones

struct ClockSettings {
  std::optional<PortId> clockPort, runPort, resetPort;
};

// Per-instance state, stored in the host's plug-in state chunk next to the host parameters.
struct InstanceState {
  int version{1};
  Role role{Role::Clock};
  std::string label;
  ClockSettings clock;
};

std::string toJson(const InstanceState& s);
std::optional<InstanceState> instanceStateFromJson(const std::string& text, std::string& error);

const char* roleName(Role r);
std::optional<Role> roleFromName(const std::string& name);

}  // namespace rackbridge
