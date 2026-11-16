#pragma once
// M7 (design §4, §5.3): the studio as config.json describes it: CoreAudio devices (by UID, a name only for a migrated
// record), Expert Sleepers modules placed on their channels or on a host, and Live's device. studioError() is the one
// validation the reader, the bridge and (phase F) the editor's draft share. migratedStudio() synthesises the studio a
// v1/v2 file describes (v3 files carry none of v2's device keys: no legacy projection, owner 2026-11-09).
// Pure: main thread or tests (allocates), no file system, no CoreAudio.
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>
#include "rackbridge/module_catalogue.h"
#include "rackbridge/studio_limits.h"

namespace rackbridge {

struct StudioDevice {
  std::string id;     // "dev1", "dev2", ...: generated, never reused within a file
  std::string uid;    // the CoreAudio UID, the identity; "" only for a migrated record (name rule until resolved)
  std::string name;   // as last seen; matched (exact, case-insensitive, then substring, unique) only while uid is ""
};

struct LiveDevice {
  std::string uid;
  std::string name;
  int channel{1};     // Live's main output channel on it (1-based): the reference stream of phase D
};

struct StudioModule {
  std::string id;                       // generated: the type ("es3") or the type, a dash and 2..99 ("es3-2")
  ModuleType type{ModuleType::Es8};
  std::string label;                    // 1–24 characters, shown in the UI
  std::string device;                   // Placement::Device: the studio device id
  Es8Link link{Es8Link::Usb};           // ES-8 only
  std::vector<int> outs, ins;           // Placement::Device: 1-based device channels, one per jack, 0 = not mapped
  std::string host;                     // ES-5: an ES-8, ES-3 or ES-9 module id; ESX: an ES-5 module id; Phase H: an ES-6's
                                        // ES-8 or ES-3, whose header it is on (its clock)
  int pair{0};                          // ES-5 on an ES-8 or ES-3: 1–4 (the host's outs 1/2 … 7/8)
  std::vector<int> dataChannels;        // ES-5 on an ES-9: its two device channels (default 7, 8)
  int header{0};                        // ESX: the ES-5 header, 2–6
  CvRange range{CvRange::Calibrated};   // ESX-8CV only
  bool es7{false};                      // ES-6 only: an ES-7 adds inputs 7 and 8
  double outVolts{0.0};                 // generic only (design §4.5): volts at full scale +1.0 of its outputs, 1–20; 0 = not given
  double inVolts{0.0};                  // generic only: the same for its inputs
  bool inDc{false};                     // generic only: its inputs are DC-coupled; false = AC-coupled, unavailable for CV
  // Phase H ("Connected to", config v4): the ADAT port the lightpipe of an ES-3, an ES-8 over ADAT (standalone mode) or
  // an ES-6 goes to: "" an ADAT port of its own device (the interface record), else the id of an ES-8 on USB on that
  // device whose port it is (its ADAT out for an ES-3, its ADAT in for an ES-6, both for a standalone ES-8). "" is an
  // unspecified ADAT port of the interface and is never counted (any number on one device); an ES-8's port is named and
  // counted: one user per direction. A device's name never changes what "" means.
  std::string adatPort;
  bool wiringToConfirm{false};          // the v4 migration (or the editor's rewiring) chose this wiring: confirm it
  bool channelsToCheck{false};          // review round 2: its channels are a guess (a bank allocated, not measured) until
                                        // the user changes them or presses Channels checked; never refused
};

struct Studio {
  std::vector<StudioDevice> devices;
  std::vector<StudioModule> modules;   // the order of the port ordinals: module order, then jack order (StudioTable)
  LiveDevice liveDevice;
  // Review round 1: the device ids' high-water mark (config.json v3 "nextDeviceId"): every id below it was handed out
  // once in this file and is never handed out again, so a removed device's saved instance references cannot rebind to a
  // newer device. 0 = not recorded (one past the highest dev<n>, as freeDeviceId computes).
  int nextDeviceId{0};
};

const StudioModule* findModule(const Studio& s, std::string_view id);
const StudioDevice* findStudioDevice(const Studio& s, std::string_view id);
// The studio device a module's channels are on: its own (Device), its host's (an ES-5), its ES-5's host's (an ESX);
// "" when the chain is broken.
std::string moduleDevice(const Studio& s, const StudioModule& m);
// The device an instance plays on (design §8.2's default): the device of module es8, else the first device; "" none.
std::string defaultInstanceDevice(const Studio& s);
// Input jacks: the catalogue's, plus kEs7Inputs for an ES-6 with an ES-7.
int moduleInputs(const StudioModule& m);
// An ES-5's left and right data channels on its device (1-based, 0 = not mapped): the host's outs of its pair (ES-8,
// ES-3) or its dataChannels (ES-9). {0, 0} for anything else.
std::array<int, 2> es5DataChannels(const Studio& s, const StudioModule& es5);
// A generic interface (design §4.5): moduleInputs and moduleOutputs are its own ins and outs. Output jacks: the
// catalogue's, or a generic interface's outs.
int moduleOutputs(const StudioModule& m);
// Volts at full scale +1.0 of a module's level outputs and of its inputs (design §4.3, Decision 56): the catalogue's
// (10 V), a generic interface's outVolts / inVolts; 0 for gate and Cv12 jacks (they carry no level at full scale).
double moduleOutVolts(const StudioModule& m);
double moduleInVolts(const StudioModule& m);
// Its inputs can carry CV: true but for a generic interface whose inputs are AC-coupled (inDc false).
bool moduleInputsDc(const StudioModule& m);
// The ES-5's right word is in use: an ESX sits on one of its headers 4–6 (design §2, §4.2).
bool es5RightUsed(const Studio& s, const StudioModule& es5);
// The ESX module on an ES-5's header (2..6), or nullptr.
const StudioModule* moduleOnHeader(const Studio& s, std::string_view es5Id, int header);

// Ids (design §4.2): `type` or `type-N`, N 2..99 (generic: 2..kMaxGenericIdNumber), of the module's own type.
bool validModuleId(std::string_view id, ModuleType t);
// The first free id of a type: the type itself, then type-2, type-3, ...; "" when 2..99 are all taken.
std::string freeModuleId(const Studio& s, ModuleType t);
// The next device id: dev<n> with n = max(nextDeviceId, one past the highest dev<n>) (ids are never reused within a file);
// "" once dev999 was handed out (the mark is then kDeviceIdsExhausted: no further device can be added to this file).
std::string freeDeviceId(const Studio& s);
inline constexpr int kDeviceIdsExhausted = 1000;
// The high-water mark to record for `next`, replacing `previous` (an apply, a save): the largest of both marks and of one
// past either's highest dev<n>, so an id `previous` used stays burned even when `next` dropped that device. At most
// kDeviceIdsExhausted (every id up to dev999 burned).
int deviceIdMark(const Studio& next, const Studio* previous = nullptr);

// What the bridge knows about a studio device that is present (resolved by UID, or by the name rule): its CoreAudio
// UID, channel counts and nominal rate (0: unknown). studioError() checks channel ranges, rates and one CoreAudio
// device per studio device only for the devices it is given.
struct DeviceFacts {
  std::string deviceId;   // the studio device's id
  std::string uid;        // the CoreAudio device it resolved to
  uint32_t outputs{0};
  uint32_t inputs{0};
  double rate{0.0};
};

// "" when the studio is valid, else the first rule it breaks, in words (design §4.2): device ids, UIDs and names;
// Live's device named (Phase G: not while the studio has no device, a new install's empty setup);
// module count, ids, labels, types' placements, device and host references; channel ranges (1..kMaxDeviceChannel,
// and outputs against `present` counts: an input beyond the device is not delivered, never refused); channel ownership (one writer per output channel, the ES-5 alias, one module per
// input channel); hosts (an ES-5 only on an ES-8, ES-3 or ES-9, one per host, its data channels mapped; an ESX only on
// an ES-5, one per header 2–6; an ES-6 on a device with an ES-8 or ES-3); a generic interface's jack counts and its
// volts (present and 1–20 V for the jacks it has; volts and the DC flag on nothing else); limits (kMaxDevices, kMaxModules,
// kMaxPorts outputs, kMaxDeviceInputs inputs per device); Live's device; rates and one CoreAudio device per studio
// device for the devices in `present`.
std::string studioError(const Studio& s, const std::vector<DeviceFacts>& present = {});

// Phase H: the wiring a config.json before version 4 leaves unrecorded, filled in once (the rules the editor used to infer
// it): an ES-6 on the header of the first ES-8 or ES-3 on its device without an ES-6; an ES-3 or ES-6 on the ADAT port of
// an ES-8 on USB on its device whose port is free (an ES-6 its own header's ES-8 first), else on its interface's own; an
// ES-8 over ADAT on its interface's own. wiringToConfirm marks every module of a matching that had more than one answer
// (review round 2): every ES-6 on a device with two or more possible headers; every ES-3, ES-6 or standalone ES-8 beside
// an ES-8 on USB unless the device is exactly "ES-8" (one USB ES-8, no other ADAT port; a name that merely contains
// "ES-8" may be an aggregate) and every module of a direction had a free port. The name is only that hint: an ES-8's port
// is always written as its id, never given twice in one direction, and a module left on its interface's own port ("",
// not counted) is never a reason to refuse the file.
void migrateWiring(Studio& s);

// The rates a device allows (design §4.3): the intersection of its modules' (an ES-5 and its expanders count on their
// host's device), in ascending order, from 44100, 48000, 88200, 96000. A device without modules allows all four.
std::vector<double> deviceRates(const Studio& s, std::string_view deviceId);

// The CoreAudio name rule (design §4.1) over the names of the devices present: the indices whose name equals `want`
// (case-insensitive), else those that contain it. A record resolves only when exactly one index comes back.
std::vector<size_t> matchDeviceName(const std::vector<std::string>& names, std::string_view want);
// A CoreAudio device present, its UID and name: what the name rule runs over (RackBridge Input's source rule, Task 19a).
struct NamedDevice {
  std::string uid;
  std::string name;
};

// A port name's parts (design §4.4): "<moduleId>.<word><n>", word "out", "gate" or "in", n 1..99 without a leading
// zero, moduleId of the generated form's characters (a-z, 0-9, '-'). False for anything else. No studio needed: the
// state and config readers keep names they cannot resolve.
bool splitPortName(std::string_view name, std::string& module, std::string& word, int& jack);
// An input port's volts at full scale (Decision 56): its module's inVolts when the studio has that input and the volts
// are given, else 10 (an Expert Sleepers input, or a name the studio does not resolve).
double inputPortVolts(const Studio& s, std::string_view inputPort);

// ---- v2 keys: migration (design §5.2) -------------------------------------------------------------------------------

struct OutputTrim {
  double scale{1.0};
  double offset{0.0};
};
using OutputTrims = std::map<std::string, OutputTrim>;   // by port name ("es8.out1"); absent = 1 / 0
inline constexpr double kMinTrimScale = 0.9, kMaxTrimScale = 1.1, kMaxTrimOffsetFs = 0.05;

// The v0.1 view of a studio: exactly the keys a v2 file carries.
struct LegacyKeys {
  std::string deviceName{"Clarett"};
  std::array<int, 8> outs{{11, 12, 13, 14, 15, 16, 17, 18}};
  std::array<int, 4> ins{{13, 14, 15, 16}};
  bool es5Enabled{true};
  std::array<double, 8> scale{{1, 1, 1, 1, 1, 1, 1, 1}};
  std::array<double, 8> offset{{0, 0, 0, 0, 0, 0, 0, 0}};
};

// v1/v2 (design §5.2): device dev1 {uid "", name}, Live on the same; module es8 on those outs and ins, its link USB
// when the device name names an ES-8 itself (case-insensitive "ES-8": v0.1 played on the ES-8), else ADAT; module es5
// on es8 pair 4 when es5Enabled. Out-of-range channels are kept (studioError reports them).
Studio migratedStudio(const LegacyKeys& k);
// The output trims the v2 keys give: es8.out<n> for every output whose trim is not the identity.
OutputTrims migratedOutputTrims(const LegacyKeys& k);

// The editor's v0.1 view of a studio (Decision 6: in memory only, never written; it goes with the v2 fields in Task 16):
// the name of module es8's device (else the first device's, else ""), es8's outs and ins when it has 8 and 4 (else the
// v0.1 defaults), es5Enabled when an ES-5 sits on es8 pair 4 (out 7, as v0.1), and es8's output trims from `trims` (bounded).
LegacyKeys v2View(const Studio& s, const OutputTrims& trims);

}  // namespace rackbridge
