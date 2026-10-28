#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include "rackbridge/hardware_map.h"
#include "rackbridge/ports.h"
#include "rackbridge/role_types.h"

namespace rackbridge {

// Parsing/serialising contract (applies to both StudioConfig and InstanceState):
// Main thread only (allocates). `*FromJson` returns nullopt only when the text is not JSON or the
// root is not an object; every field falls back to its default individually when missing or of the
// wrong type. `toJson` never throws (invalid UTF-8 is replaced).
// Accepted ranges: version 0..1000, device channels 1..64 (integers only), trimMs finite, clamped.

// Per-studio settings, stored in ~/Library/Application Support/RackBridge/config.json.
struct StudioConfig {
  int version{2};
  std::string deviceName{"Clarett"};                      // CoreAudio device name: exact (case-insensitive) match first, then case-insensitive substring
  std::array<int, 8> es8OutDeviceChannels{{11, 12, 13, 14, 15, 16, 17, 18}};   // 1-based device outputs
  bool es5Enabled{true};
  double trimMs{0.0};                                     // shifts everything RackBridge outputs relative to Live; may be negative.
                                                          // Bounded to [-kMaxTrimMs, kMaxTrimMs] on read and write; non-finite -> 0.
  // Per-output trim (design §6): applied by the renderer to every level that is not raw. Bounded on read and write.
  std::array<double, 8> es8OutScale{{1, 1, 1, 1, 1, 1, 1, 1}};
  std::array<double, 8> es8OutOffset{{0, 0, 0, 0, 0, 0, 0, 0}};   // fractions of full scale: 0.01 = 100 mV
  static constexpr double kMaxTrimMs = 50.0;
  static constexpr double kMinScale = 0.9, kMaxScale = 1.1, kMaxOffset = 0.05;
  HardwareMap hardwareMap() const;
};

enum class Role : uint8_t { Clock = 0, Voice = 1, Cv = 2 };

struct ClockSettings { std::optional<PortId> clockPort, runPort, resetPort; };

struct VoiceSlot {
  std::optional<PortId> pitchPort, gatePort;
  std::string table;   // a calibration library name; "" = Linear 1 V/oct
};
struct VoiceSettings {
  static constexpr int kMaxVoices = 4;
  int voices{1};                     // 1..kMaxVoices
  VoiceMode mode{VoiceMode::Mono};
  bool legato{false};
  std::array<VoiceSlot, kMaxVoices> slots{};
  std::optional<PortId> velocityPort;
  VelocityRange velocityRange{VelocityRange::V5};
  std::optional<PortId> modPort;
  ModSource modSource{ModSource::ModWheel};
};
struct CvSlot {
  std::optional<PortId> port;
  CvRangeMode range{CvRangeMode::Zero5};
  double slewMs{5.0};                // 0 = step; bounded to [0, CvSettings::kMaxSlewMs]
};
struct CvSettings {
  static constexpr int kSlots = 8;
  static constexpr double kMaxSlewMs = 10000.0;
  std::array<CvSlot, kSlots> slots{};
};

// Per-instance state, stored in the host's plug-in state chunk next to the host parameters. Every role's settings
// persist, so switching roles and back restores them.
struct InstanceState {
  int version{2};
  Role role{Role::Clock};
  std::string label;
  ClockSettings clock;
  VoiceSettings voice;
  CvSettings cv;
};

std::string toJson(const StudioConfig& c);
// See fileVersion below: same parameter and rule as instanceStateFromJson.
std::optional<StudioConfig> studioConfigFromJson(const std::string& text, std::string& error, int* fileVersion = nullptr);

std::string toJson(const InstanceState& s);
// fileVersion (optional) receives the "version" the text carried (1 when absent, not an integer, or outside 0..1000). A version below
// 2 is normalised to 2 in the returned struct, so the next save writes v2; 2 and above are kept as read (newer
// versions are accepted, as M1). studioConfigFromJson gains the same parameter and the same rule: ConfigStore::load()
// loads a v1 file as v2 in memory and leaves the file as it is (a rewrite at load would be a read-modify-write that can
// race another process's save); the next save writes v2.
std::optional<InstanceState> instanceStateFromJson(const std::string& text, std::string& error, int* fileVersion = nullptr);

const char* roleName(Role r);                               // "clock", "voice", "cv"
std::optional<Role> roleFromName(const std::string& name);
const char* voiceModeName(VoiceMode m);                     // "mono", "poly"
std::optional<VoiceMode> voiceModeFromName(const std::string& name);
const char* velocityRangeName(VelocityRange r);             // "5v", "8v"
std::optional<VelocityRange> velocityRangeFromName(const std::string& name);
const char* modSourceName(ModSource s);                     // "modwheel", "aftertouch"
std::optional<ModSource> modSourceFromName(const std::string& name);
const char* cvRangeName(CvRangeMode m);                     // "pm5", "0to5", "0to10", "pm10"
std::optional<CvRangeMode> cvRangeFromName(const std::string& name);

}  // namespace rackbridge
