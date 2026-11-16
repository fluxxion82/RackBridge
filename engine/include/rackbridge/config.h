#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/hardware_map.h"
#include "rackbridge/modulators.h"
#include "rackbridge/port_resolver.h"
#include "rackbridge/ports.h"
#include "rackbridge/role_types.h"
#include "rackbridge/routes.h"
#include "rackbridge/studio.h"

namespace rackbridge {

// Parsing/serialising contract (applies to both StudioConfig and InstanceState):
// Main thread only (allocates). `*FromJson` returns nullopt only when the text is not JSON or the
// root is not an object; every field falls back to its default individually when missing or of the
// wrong type. `toJson` never throws (invalid UTF-8 is replaced).
// Accepted ranges: version 0..1000, device channels 1..64 (integers only), trimMs finite, clamped.

// M4 (design §7): one ES-8 input's loopback trim, V = gain x sample + offset (sample: a fraction of full scale as the
// device delivers it), stored per device and input with the reference output it was measured against. The
// reference's own accuracy (its DMM trim) is the trim's limit, so its identity and trim are kept with it.
struct InputTrim {
  std::string deviceUid;            // kAudioDevicePropertyDeviceUID of the device whose input this is
  int input{1};                     // ES-8 input 1..4; M7: 0 for any other input port (written only for es8.in1..4)
  std::string inputPort;            // M7 (design §5.1): the input port's name, the identity in v3 ("es8.in1", "es9.in11");
                                    // "" in a trim made by M4-M6 code: putInputTrim() and the reader fill it from `input`
  double gain{10.0};                // volts per unit sample; made: inputTrimFits for its port; stored: kMinStoredGain..kMaxStoredGain
  double offset{0.0};               // volts; within +-kMaxTrimOffset
  std::string reference;            // the reference output, portName(): "es8.out2"
  double referenceScale{1.0};       // its output trim (StudioConfig::es8OutScale/es8OutOffset) when the run measured
  double referenceOffset{0.0};
  std::array<double, 2> checkMv{};  // the check residuals at -3 V and +3 V, millivolts
  std::string date;                 // ISO 8601, as the caller wrote it
  static constexpr double kMinTrimGain = 5.0, kMaxTrimGain = 20.0, kMaxTrimOffset = 1.0;
  // Decision 56 (Codex item 78): a stored trim's gain on a generic interface's input (kMinGenericVolts / 2 .. kMaxGenericVolts
  // x 2): kept by (deviceUid, inputPort) whatever its port's volts are now, applied only while it fits them (inputTrimFits).
  static constexpr double kMinStoredGain = kMinGenericVolts / 2.0, kMaxStoredGain = kMaxGenericVolts * 2.0;
};

// Decision 56: a trim fits an input whose volts at full scale are `voltsFs` (10 on Expert Sleepers modules, a generic
// interface's inVolts) when its gain is within voltsFs / 2 .. voltsFs x 2 (kMinTrimGain..kMaxTrimGain at 10 V) and its
// offset within kMaxTrimOffset. Untrimmed, the input reads full scale 1.0 as voltsFs.
bool inputTrimFits(double gain, double offset, double voltsFs);

// M7 (design §5.2): where the studio of a loaded config came from. Migrated: a file without "modules" (v1/v2, or a
// version 3 or later that an older build rewrote: read as v2, no special recovery), synthesised from its keys.
// Explicit: a v3 file's "modules".
enum class StudioOrigin : uint8_t { Migrated = 0, Explicit = 1 };

// Per-studio settings, stored in ~/Library/Application Support/RackBridge/config.json.
// M7, phase A: the studio (devices, modules, Live's device), the output trims by port name and the per-device trims
// join the v2 fields. The v2 fields stay the view the M1-M6 code reads until phase B moves it onto the studio: the
// reader sets them from the studio (v2View) when the studio is explicit and valid. A v3 file carries none of them (no
// legacy projection, design §5.3); a migrated studio is written as M6 wrote it until phase B writes every studio as v3.
// Phase H: the version config.json is written with (4: the wiring recorded, `migrateWiring`); a file before it has its
// wiring filled in once on reading.
inline constexpr int kConfigVersion = 4;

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
  // M4: the device inputs (1-based; 0 = not mapped) that carry ES-8 in 1..4 over the ADAT return, and the input trims.
  std::array<int, 4> es8InDeviceChannels{{13, 14, 15, 16}};
  std::vector<InputTrim> inputTrims;   // at most one per (deviceUid, input): putInputTrim() keeps it so
  // M4 (part 2): the Device page's inputs switch. Off, no instance turns the inputs on (and the switch turns a latch
  // that is on off); on, the first route that reads an input does (design §4). Studio-wide like the device: every
  // set and every instance sees it, and a set reload finds it as it was left.
  bool inputsAllowed{true};
  // M7 (design §4, §5): the studio, where it came from, and why a v3 studio was refused ("" when it was not: an explicit
  // studio that fails studioError() or does not parse is kept as read, and the bridge stays stopped with
  // "config.json: studio refused: <studioRefused>"). Defaults: the studio the v2 defaults migrate to.
  Studio studio{migratedStudio(LegacyKeys{})};
  StudioOrigin origin{StudioOrigin::Migrated};
  std::string studioRefused;
  // Review fix (Codex A1): the file's studio keys as written ("devices", "nextDeviceId", "modules", "liveDevice"; the whole
  // text of a config.json that does not parse but names "modules"), kept when the reader refused the studio for a reason
  // other than studioError() (a key it could not take into `studio`, "modules" under a version below 3): `studio` then
  // holds what was read up to the fault, and this the rest, for the Hardware page's display and recovery. Such a refusal
  // is never recomputed by an edit (studioEditRefusal, Bridge::setConfig); a refusal with this empty is studioError()'s
  // over the complete `studio`, and an edit that makes the studio valid clears it. Never written.
  std::string studioAsRead;
  OutputTrims outputTrims;                        // per level or Cv12 output by name; absent = 1 / 0 (v3 "outputTrims")
  std::map<std::string, double> deviceTrimMs;     // per studio device id, bounded like trimMs (v3 "deviceTrimMs", phase D)
  // M7 Task 15b: the IO buffer size (frames) the bridge sets on a studio device before opening it, in this process (v3
  // "deviceBufferFrames {devN: frames}", beside deviceTrimMs). Read leniently: an entry for a device id the studio has and
  // an integer within [kMinDeviceBufferFrames, kMaxDeviceBufferFrames]; anything else is ignored. Absent: the device is
  // left as it is. Written when non-empty.
  std::map<std::string, uint32_t> deviceBufferFrames;
  static constexpr int kMinDeviceBufferFrames = 16, kMaxDeviceBufferFrames = 4096;
  LegacyKeys legacyKeys() const;                  // the v2 fields above as LegacyKeys
  HardwareMap hardwareMap() const;
};

// The trim stored for that device and ES-8 input (1..4), or null.
const InputTrim* findInputTrim(const StudioConfig& c, const std::string& deviceUid, int input);
// M7: the trim stored for that device and input port ("es9.in11"), or null.
const InputTrim* findInputTrim(const StudioConfig& c, const std::string& deviceUid, const std::string& inputPort);
// Replaces the entry for t's (deviceUid, input port), or appends it. False (nothing changes) for an empty uid, no input
// (inputPort not an input port name, and input outside 1..4), or a gain or offset outside InputTrim's bounds or not
// finite. M7: an empty inputPort is filled from input ("es8.in<n>"), and input from an es8.in1..4 inputPort (else 0).
bool putInputTrim(StudioConfig& c, const InputTrim& t);
// Gate F fixes (review #1): a stored trim (one a reader already accepted: config.v2.json's in the refused studio's
// recovery) into `trims` by its (deviceUid, inputPort): replaces that entry or appends. Never checked against a studio:
// a stored trim is kept by device and port whatever its port's volts are now (Decision 56).
void storeInputTrim(std::vector<InputTrim>& trims, const InputTrim& t);
// Removes the entry for (deviceUid, input); false when there was none.
bool removeInputTrim(StudioConfig& c, const std::string& deviceUid, int input);
// M7 review fix: removes the entry for (deviceUid, inputPort); false when there was none.
bool removeInputTrim(StudioConfig& c, const std::string& deviceUid, const std::string& inputPort);

enum class Role : uint8_t { Clock = 0, Voice = 1, Cv = 2, Mixer = 3 };

// M7 (design §5.4, §6.1, §6.3): a port the instance state names, by its persisted name ("es8.out3"); "" = none. Names
// are kept whether or not the current studio has the port (an unresolved name stays, is not claimed and is shown red);
// main resolves them through a PortResolver.
using PortRef = std::string;
// A name the state may hold for an output ("<module>.out<n>", "<module>.gate<n>") or an input ("<module>.in<n>").
bool isOutputPortName(const std::string& name);
bool isInputPortName(const std::string& name);

struct ClockSettings { PortRef clockPort, runPort, resetPort; };

// M6 (owner decision 7, review A7): a role's generators as a new instance has them, and what a missing key reads. Every
// role: LFO 1 a 1 Hz sine, LFO 2 a 0.25 Hz triangle. Voice: Env 1 follows the voices' gates (A 10, D 300, S 70 %,
// R 300 ms), Env 2 loops at A 200 / D 800 ms. CV and Mixer: Env 1 loops at A 200 / D 800, Env 2 at A 500 / D 2000 ms.
// Clock: the settings' own defaults (it has no generators). A saved state keeps whatever it wrote.
inline ModSettings defaultModSettings(Role r) {
  ModSettings m;
  if (r == Role::Clock) return m;
  m.lfo[1].shape = LfoShape::Triangle;
  m.lfo[1].rateHz = 0.25f;
  const auto loop = [](EnvSettings& e, float attackMs, float decayMs) {
    e.trigger = EnvTrigger::Loop;
    e.attackMs = attackMs;
    e.decayMs = decayMs;
  };
  if (r == Role::Voice) {
    m.env[0].trigger = EnvTrigger::Gate;
    loop(m.env[1], 200.f, 800.f);
  } else {
    loop(m.env[0], 200.f, 800.f);
    loop(m.env[1], 500.f, 2000.f);
  }
  return m;
}

struct VoiceSlot {
  PortRef pitchPort, gatePort;
  std::string table;   // a calibration library name; "" = Linear 1 V/oct
  PortRef auxPort;     // M5 (design §1): the voice's Aux output ("aux<n>", a level output), the VoiceAux destination
};
struct VoiceSettings {
  static constexpr int kMaxVoices = 4;
  int voices{1};                     // 1..kMaxVoices
  VoiceMode mode{VoiceMode::Mono};
  bool legato{false};
  std::array<VoiceSlot, kMaxVoices> slots{};
  PortRef velocityPort;
  VelocityRange velocityRange{VelocityRange::V5};
  PortRef modPort;
  ModSource modSource{ModSource::ModWheel};
  std::vector<Route> routes;         // M4: VoicePitch and VoiceFine routes (M5: and VoiceAux), at most kMaxRoutesPerInstance (normaliseRoutes)
  ModSettings mod{defaultModSettings(Role::Voice)};   // M5: the instance's LFOs and envelopes (design §7); M6: the role's defaults
};
struct CvSlot {
  PortRef port;
  CvRangeMode range{CvRangeMode::Zero5};
  double slewMs{5.0};                // 0 = step; bounded to [0, CvSettings::kMaxSlewMs]
};
struct CvSettings {
  static constexpr int kSlots = 8;
  static constexpr double kMaxSlewMs = 10000.0;
  std::array<CvSlot, kSlots> slots{};
  std::vector<Route> routes;         // M4: CvLevel routes, at most kMaxRoutesPerInstance (normaliseRoutes)
  ModSettings mod{defaultModSettings(Role::Cv)};   // M5; M6: the role's defaults
};
// M4: the Mixer role (design §1, §3). Each claimed ES-8 output (signal "mix<n>", role "mixer") carries the sum of its
// routes: scale x sum / 10 + offset, clamped. It sends nothing on the render ring; the renderer writes its outputs from
// the instance's route bank alone. M7 (design §5.4, §11.2): up to eight outputs, each any level port, in slots 1..8: a
// Mixer route's index is its slot. A v0.1 state's outputs n (ES-8 out n) land in slot n, so its routes keep their index.
struct MixerSettings {
  static constexpr int kOutputs = kMixerOutputs;
  std::array<PortRef, kOutputs> outputPorts{};   // slot i+1's output port, "" = no output there
  std::vector<Route> routes;              // Mixer routes, at most kMaxRoutesPerMixerOutput per output (normaliseRoutes)
  ModSettings mod{defaultModSettings(Role::Mixer)};   // M5; M6: the role's defaults
};

// Per-instance state, stored in the host's plug-in state chunk next to the host parameters. Every role's settings
// persist, so switching roles and back restores them.
struct InstanceState {
  int version{3};   // M7: 3 (names for the Mixer's outputs, its routes' outputs and the envelopes' inputs; older readers read the numbers)
  Role role{Role::Clock};
  std::string label;
  ClockSettings clock;
  VoiceSettings voice;
  CvSettings cv;
  MixerSettings mixer;   // M4
};

// M4 (part 2): the routes as the instance state keeps them (design §3). Main thread.
// The destinations a role's routes may name: Voice: VoicePitch, VoiceFine, VoiceAux (M5); Cv: CvLevel; Mixer: Mixer;
// Clock: none.
bool routeDestAllowed(Role r, RouteDest d);
// Each route normaliseRoute()d, then dropped, in order: one normaliseRoute refuses, one whose destination the role
// does not allow, one whose id repeats an earlier one's, one past the count (Voice and CV: kMaxRoutesPerInstance in
// all; Mixer: kMaxRoutesPerMixerOutput per output, claimed or not). The kept routes stay in order. Returns how many it
// dropped.
int normaliseRoutes(Role r, std::vector<Route>& routes);
// The active role's own list (Voice, CV, Mixer); an empty list for Clock.
const std::vector<Route>& roleRoutes(const InstanceState& s);
std::vector<Route>* mutableRoleRoutes(InstanceState& s);   // nullptr for Clock
// M5: the active role's generators (Voice, CV, Mixer); defaults for Clock, nullptr from the mutable one.
const ModSettings& roleMod(const InstanceState& s);
ModSettings* mutableRoleMod(InstanceState& s);
// M7: the input port a route reads ("" for a generator route): its name, or for a route made without one (a test, an
// M6 caller) with source 1..4, "es8.in<source>". And an envelope's: inputPort, else es8.in<input> for input 1..4.
std::string routeInputName(const Route& r);
std::string envInputName(const EnvSettings& e);
// M5: the inputs a list of routes reads, bit i = device-local input i (design §5: an Input envelope reads its input like
// a route and turns the input path on as an input route does): every route that is on and names an input, and every route
// that is on and names an envelope whose trigger is Input (that envelope's input). M7: resolved through `ports`; an
// unresolved name reads nothing.
uint32_t inputsReadBy(const std::vector<Route>& routes, const ModSettings& mod, const PortResolver& ports);
// M5: field by field (the structs have padding: never memcmp them). The plug-in's sameBank() compares a bank's generators
// with it, so an edit republishes the bank.
bool sameModSettings(const ModSettings& a, const ModSettings& b);
// Stable names in the state and the snapshot: "es8.in1".."es8.in4" and (M5) "lfo1", "lfo2", "env1", "env2" for the
// RouteSource values 1..8 ("" for any other value; 0 from any other name; M7: an input route's state name is
// routeInputName(), these numbers are the editor's wire); "pitch", "fine", "cvLevel", "mixer", "aux"
// (M5); "calibrated", "raw". An M4 build drops a route with an M5 name on load (design §7, accepted).
std::string routeSourceName(int source);
int routeSourceFromName(const std::string& name);
const char* routeDestName(RouteDest d);
std::optional<RouteDest> routeDestFromName(const std::string& name);
const char* pitchModeName(PitchMode m);
std::optional<PitchMode> pitchModeFromName(const std::string& name);

std::string toJson(const StudioConfig& c);
// M7 (snapshot schema 7, the editor's setStudio and checkStudio): a studio's keys ("devices", "nextDeviceId",
// "liveDevice", "modules") as one JSON object, exactly as config.json v3 writes them, and back through config.json's strict reader (a
// non-object entry, an unknown type, a key of the wrong type is an error, never repaired). studioError() is the caller's.
std::string studioJson(const Studio& s);
std::optional<Studio> studioFromJson(const std::string& text, std::string& error);
// M7 (design §5.2): c with the studio its v2 fields migrate to (origin Migrated, nothing refused, the output trims from
// the v2 arrays). The refused studio's recovery draft is ConfigStore::migratedDraft (the v2 fields of config.v2.json).
StudioConfig withMigratedStudio(StudioConfig c);
// Phase G (setup for anyone's rig): c with an empty explicit studio (no device, no module, Live's device empty), version
// 3, nothing refused; everything keyed by the old studio's devices or ports dropped (device trims, buffer sizes, output
// trims); its own settings kept (trimMs, input trims, the inputs switch). The v2 view follows the empty studio (no
// device name, no ES-5).
StudioConfig withEmptyStudio(StudioConfig c);
// Phase G: the config a new install starts with (ConfigStore::load for a missing or replaced file): withEmptyStudio of
// the defaults. It names no device; the user adds what RackBridge detects (Rack › Edit setup).
StudioConfig firstRunConfig();
// M7, phase B: a studio that is not explicit follows its v2 fields (the reader's, and the output trims the Calibrate page
// edits through setStudioOutputTrim): its studio and output trims re-migrated, its origin kept.
void syncMigratedStudio(StudioConfig& c);
// The refusal an edited config carries (Bridge::setConfig): a refusal the reader made for a reason other than
// studioError() (studioAsRead kept) stays; an explicit studio's is studioError() of the edited studio, so an edit that
// breaks it refuses it and one that mends it clears it; a migrated studio is never refused (it is v0.1's: its start
// reports what is wrong, and nothing writes it while studioError() fails).
std::string studioEditRefusal(const StudioConfig& c);
// The Calibrate page's output trim, by port name (bounded; the identity removes it), whatever the studio's origin, the v2
// view kept in step (an explicit studio's is v2View). M7 Task 18: the editor's device name and ES-5 switch went
// (setStudioDeviceName, setStudioEs5): the Hardware page edits the studio itself (setStudio, studio_apply.h).
void setStudioOutputTrim(StudioConfig& c, const std::string& port, double scale, double offset);
// See fileVersion below: same parameter and rule as instanceStateFromJson.
std::optional<StudioConfig> studioConfigFromJson(const std::string& text, std::string& error, int* fileVersion = nullptr);

std::string toJson(const InstanceState& s);
// fileVersion (optional) receives the "version" the text carried (1 when absent, not an integer, or outside 0..1000). A version below
// 2 is normalised to 2 in the returned struct, so the next save writes v2; 2 and above are kept as read (newer
// versions are accepted, as M1). studioConfigFromJson gains the same parameter and the same rule: ConfigStore::load()
// loads a v1 file as v2 in memory and leaves the file as it is (a rewrite at load would be a read-modify-write that can
// race another process's save); the next save writes v2.
std::optional<InstanceState> instanceStateFromJson(const std::string& text, std::string& error, int* fileVersion = nullptr);

const char* roleName(Role r);                               // "clock", "voice", "cv", "mixer"
std::optional<Role> roleFromName(const std::string& name);
const char* voiceModeName(VoiceMode m);                     // "mono", "poly"
std::optional<VoiceMode> voiceModeFromName(const std::string& name);
const char* velocityRangeName(VelocityRange r);             // "5v", "8v"
std::optional<VelocityRange> velocityRangeFromName(const std::string& name);
const char* modSourceName(ModSource s);                     // "modwheel", "aftertouch"
std::optional<ModSource> modSourceFromName(const std::string& name);
const char* cvRangeName(CvRangeMode m);                     // "pm5", "0to5", "0to10", "pm10"
std::optional<CvRangeMode> cvRangeFromName(const std::string& name);
// M5: the generators' names in the state, the snapshot and the commands. An unknown enum byte gets the default's name.
const char* lfoShapeName(LfoShape s);                       // "sine", "triangle", "sawUp", "sawDown", "square", "random", "smoothRandom"
std::optional<LfoShape> lfoShapeFromName(const std::string& name);
const char* lfoRateModeName(LfoRateMode m);                 // "free", "sync"
std::optional<LfoRateMode> lfoRateModeFromName(const std::string& name);
const char* lfoPolarityName(LfoPolarity p);                 // "bipolar", "unipolar"
std::optional<LfoPolarity> lfoPolarityFromName(const std::string& name);
const char* envTriggerName(EnvTrigger t);                   // "loop", "gate", "input", "grid"
std::optional<EnvTrigger> envTriggerFromName(const std::string& name);
const char* divisionBaseName(DivisionBase b);               // "8bars", "4bars", "2bars", "1bar", "1/2", "1/4", "1/8", "1/16", "1/32"
std::optional<DivisionBase> divisionBaseFromName(const std::string& name);
const char* divisionKindName(DivisionKind k);               // "straight", "dotted", "triplet"
std::optional<DivisionKind> divisionKindFromName(const std::string& name);

}  // namespace rackbridge
