#pragma once
// M7 (design §2, §4.3, §4.5): what RackBridge knows about each module type (the Expert Sleepers modules, and a generic
// DC-coupled interface the user describes): its display name, jacks, what its outputs carry, where it may sit (a
// device's channels, a host's pair, an ES-5 header), its volts at full scale, whether the project has run it on a rig,
// its default channels and the sample rates it allows. Pure and constant: no allocation, any thread.
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace rackbridge {

enum class ModuleType : uint8_t { Es8 = 0, Es3, Es9, Es6, Es5, Esx8Gt, Esx8Cv, Ntx8Cv, Generic };
inline constexpr int kModuleTypes = 9;

// What an output jack carries (design §4.4's port kinds, without Input): any signal at the port's volts at full scale
// (voltsFs: ±10 V on every Expert Sleepers level jack); a gate bit of an ES-5 header byte (0 or 5 V); an ESX-8CV DAC
// (12-bit, one update per 24 samples).
enum class JackKind : uint8_t { Level = 0, Gate = 1, Cv12 = 2 };

enum class Es8Link : uint8_t { Usb = 0, Adat = 1 };          // StudioModule::link (ES-8 only)
enum class CvRange : uint8_t { Calibrated = 0, Wide = 1 };   // StudioModule::range (ESX-8CV only)

// Where a module sits. Device: on a studio device's channels (outs/ins). HostPair: an ES-5, on a stereo pair of its
// host (ES-8, ES-3: pair 1–4 of the host's outs; ES-9: two device channels, `dataChannels`). Header: an ESX, on an
// ES-5 header 2–6.
enum class Placement : uint8_t { Device = 0, HostPair = 1, Header = 2 };

struct ModuleTypeInfo {
  ModuleType type;
  const char* id;            // the type's key in config.json and its generated module ids: "es8", "esx8gt", ...
  const char* displayName;   // "ES-8", "ESX-8GT": the default label
  Placement placement;
  uint8_t outputs;           // output jacks (generic: the most it may have, kMaxGenericOuts; its own are its outs)
  uint8_t inputs;            // input jacks (ES-6: 6, plus 2 with an ES-7; generic: at most kMaxGenericIns)
  JackKind outputKind;       // what every output jack carries
  const char* outputWord;    // the jack word in port names: "out" (es8.out3) or "gate" (es5.gate2)
  bool highRates;            // 88.2/96 kHz allowed (ES-8 on USB, ES-9, NTX-8CV, generic; ES-8 over ADAT refused per module)
  double voltsFs;            // level outputs and inputs: volts at full scale +1.0 (10); 0 for gate and Cv12 jacks and for
                             // generic (the module's own outVolts / inVolts, design §4.5)
  bool verified;             // the project has run this type on a rig (design §4.3); the Hardware page marks the others
};

// The table, in ModuleType order.
const ModuleTypeInfo& moduleTypeInfo(ModuleType t) noexcept;
std::optional<ModuleType> moduleTypeFromId(std::string_view id) noexcept;

inline constexpr int kEs7Inputs = 2;   // an ES-7 on an ES-6 adds inputs 7 and 8

// A generic interface (design §4.5): 0–32 outputs and 0–24 inputs, at least one; volts at full scale 1–20 V, required
// for the jacks it has. Its ids stop at generic-9 (Decision 56: a port name stays within 15 characters, generic-9.out32).
inline constexpr int kMaxGenericOuts = 32, kMaxGenericIns = 24, kMaxGenericIdNumber = 9;
inline constexpr double kMinGenericVolts = 1.0, kMaxGenericVolts = 20.0;

// Rates (design §4.3, §8.7): every type allows 44.1 and 48 kHz; 88.2 and 96 kHz only the USB-native level and input
// types, an ES-8 on USB, an ES-9, an NTX-8CV and a generic interface (every ADAT path stays undecimated, every encoded
// stream one word per physical sample). Exact comparisons: CoreAudio reports nominal rates as these exact doubles.
bool moduleRateAllowed(ModuleType t, Es8Link link, double rate) noexcept;

// Default channels (design §4.3), 1-based device channels. ES-8 on USB: outs 1–8, ins 1–4. ES-8 over ADAT on a
// device whose name contains "Clarett": outs 11–18, ins 13–16 (the v0.1 default); elsewhere the caller picks the
// first free ones. ES-9: outs 9–16, ins 1–14. NTX-8CV: outs 1–8. ES-3 and ES-6: the caller picks the device's next
// free channels; a generic interface has none (the user gives its channels). `found` false: no fixed default.
struct DefaultChannels {
  bool found{false};
  std::array<int, 8> outs{};
  std::array<int, 14> ins{};
};
DefaultChannels defaultChannels(ModuleType t, Es8Link link, std::string_view deviceName) noexcept;

inline constexpr int kDefaultEs5Pair = 4;                              // an ES-5 on an ES-8 or ES-3: outs 7/8
inline constexpr std::array<int, 2> kDefaultEs9Es5Channels{{7, 8}};   // an ES-5 on an ES-9: its USB channels 7/8

// ESX-8CV ranges (design §2, §7.3): volts at code 0 and 4095 are ∓range. Calibrated ±5.333 V; wide ±9.3 V nominal.
inline constexpr double kCv12CalibratedVolts = 16.0 / 3.0;
inline constexpr double kCv12WideVolts = 9.3;
inline constexpr double cv12RangeVolts(CvRange r) noexcept { return r == CvRange::Wide ? kCv12WideVolts : kCv12CalibratedVolts; }

}  // namespace rackbridge
