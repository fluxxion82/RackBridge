#pragma once

// The editor's snapshot (kMsgTagSnapshot, schema 3) as plain data and its JSON serialisation. RackBridge::BuildSnapshot
// (RackBridge.mm, main thread) fills SnapshotData from the instance, the bridge's status, config and registry;
// snapshotJson() is a pure function of it, so the golden test (tests/snapshot_golden.cpp, run by
// tests/run_snapshot_golden.sh from check.sh --plugin) pins the exact bytes the plug-in sends, and the Swift
// decoder's tests (tests/RackBridgeUICoreTests) decode the same fixture files. Every field here is a key of the
// JSON; the key name is the field name unless noted.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rackbridge::plugin {

struct SnapshotData {
  struct Owner {   // a port's claim (rackbridge::Claim)
    uint32_t instanceId{0};
    std::string label;
    std::string role;
    std::string signal;
  };
  struct Port {    // one entry of "ports" (rackbridge::PortStatus), in registry order
    std::string id;                        // portName(): "es8.out1" ... "es5.gate8"
    std::optional<Owner> owner;            // null when free
    std::optional<std::string> reserved;   // null unless reserved
  };
  struct Eviction {   // bridge.lastEviction (bridge::Eviction)
    std::string port;
    uint32_t instanceId{0};
    std::string label;
    std::string reason;
  };
  struct Instance {   // "instance": the persisted InstanceState plus labelFollowsTrack
    int version{2};
    std::string role{"clock"};                 // roleName(): "clock", "voice", "cv"
    std::string label;
    bool labelFollowsTrack{true};
    std::optional<std::string> clockPort, runPort, resetPort;   // instance.clock.*; null when none
    // table "" = Linear. tableOutput (schema 3): the port the table's sidecar says it was measured on ("es8.out3"),
    // null for Linear, an imported table (no sidecar) or a sidecar that names no output.
    struct VoiceSlot { std::optional<std::string> pitchPort, gatePort; std::string table; std::optional<std::string> tableOutput; };
    struct Voice {    // instance.voice
      std::string mode{"mono"};                // voiceModeName()
      bool legato{false};
      int voices{1};
      std::array<VoiceSlot, 4> slots{};
      std::optional<std::string> velocityPort;
      std::string velocityRange{"5v"};         // velocityRangeName()
      std::optional<std::string> modPort;
      std::string modSource{"modwheel"};       // modSourceName()
    } voice;
    struct CvSlot { std::optional<std::string> port; std::string range{"0to5"}; double slewMs{5.0}; };   // range: cvRangeName()
    std::array<CvSlot, 8> cv{};                // instance.cv.slots
  };
  struct Bridge {     // "bridge" (bridge::BridgeStatus)
    std::string state{"stopped"};          // clientStateName()
    std::string device;                    // BridgeStatus::deviceName
    std::string error;
    std::string warning;
    double sampleRate{0};
    uint32_t bufferFrames{0};
    uint32_t generation{0};
    int instances{0};
    int clocks{0};                         // live clock entries in the renderer (BridgeStatus::clocks)
    std::string renderOrder{"unknown"};    // renderOrderName()
    uint32_t late{0}, lateAnchors{0}, dropped{0}, overloads{0}, badCycles{0}, pushFailures{0}, zombies{0};
    uint64_t cycles{0};
    uint32_t rejected{0};
    uint32_t refused{0};                   // ClockPorts the renderer refused: a port already drives another instance's clock
    uint32_t fenced{0};                    // SetCv/SetGate/ClockPorts the leases refused; routine after every new grant
    // Clock role with ports claimed, and the renderer accepted the ClockPorts of the current claim
    // (Bridge::clockRevision(id) == the plug-in's claim revision). Not a BridgeStatus field: the plug-in derives it.
    bool clockActive{false};
    uint32_t evicted{0};
    std::optional<Eviction> lastEviction;  // null when none
    bool restartRequested{false};
    uint32_t rewinds{0};
    uint64_t registryRevision{0};          // PortRegistry::revision(): the plug-in re-tries failed claims when it moves
  };
  struct Config {     // "config": the studio config's user-facing fields
    std::string deviceName;
    bool es5Enabled{true};
    double trimMs{0};
    std::array<double, 8> es8OutScale{{1, 1, 1, 1, 1, 1, 1, 1}};    // the per-output trim (StudioConfig)
    std::array<double, 8> es8OutOffset{{0, 0, 0, 0, 0, 0, 0, 0}};   // fractions of full scale
  };
  struct Producer {   // "producer": the render thread's counters (since the plug-in loaded)
    uint32_t overflow{0};               // MIDI events or commands a block could not take
    int activeVoices{0};
    uint32_t settingsPushFailures{0};   // RoleSettings pushes the settings ring refused (retried from OnIdle)
  };
  // "test": the Calibrate page's test level; null when off. pending while the plug-in still owes the push.
  struct Test { int out{1}; double volts{0}; bool pending{false}; };

  uint32_t instanceId{0};
  double hostSampleRate{0};
  int hostBlockSize{0};       // GetBlockSize() (VST3 maxSamplesPerBlock)
  int lastBlockFrames{0};     // nFrames of the last ProcessBlock (0 before the first)
  int lastCycleOffset{0};     // the cycle offset the last block was stamped with
  std::string commandError;   // why the last command was refused; "" is written as null
  Instance instance;
  std::vector<std::pair<std::string, std::string>> portErrors;   // signal -> reason ("portErrors" object)
  Bridge bridge;
  Config config;
  std::vector<Port> ports;
  std::vector<std::string> devices;   // output device names
  Producer producer;
  std::optional<Test> test;
  std::vector<std::string> calibrations;   // "calibrations": the library's names, sorted

  // "calibration" (schema 3, M3 design §5): the calibration panel of this instance, the process's run holder and the
  // library table the Calibrate page shows. Always an object; voice null while the panel is closed.
  struct Calibration {
    struct Input { std::string device; std::string uid; std::vector<std::string> channels; };   // an input device
    struct Listen {     // the chosen input while a capture runs (also during a sweep: level and hz then stay as last heard)
      std::string uid;
      int channel{1};                  // 1-based
      double level{0};                 // rms of the last 200 ms window, fraction of full scale
      std::vector<double> peaks;       // per input channel of the device since the last snapshot; -1 = not metered
      double hz{0};                    // 0 unless steady or clipping
      double clarity{0};
      std::string state{"silent"};     // listenStateName(): silent, steady, unsteady, clipping
    };
    struct Sweep {      // from the scout's first step on
      int step{0};
      int of{0};
      double volts{0};
      double hz{0};
      std::vector<std::pair<double, double>> points;   // [volts, cents against Linear 1 V/oct at A4], at most 140
      double drift{0};                                  // cents, the last reference against the first
    };
    struct Absent { int note{0}; std::string reason; double volts{0}; };   // absentReasonName()
    struct Result {
      int firstNote{-1}, lastNote{-1};
      double worstCents{0};
      double driftCents{0};
      double trackedLo{0}, trackedHi{0};   // volts
      std::vector<Absent> absent;
      std::vector<std::string> warnings;   // warningNames(): drift, clipping, fewNotes, overruns
    };
    struct Holder { uint32_t instanceId{0}; int voice{0}; std::string label; };   // Bridge::status().calibration
    struct Library {    // the table selected in the Calibrate page's list (selectCalibration)
      std::string name;
      bool imported{true};                 // no sidecar: the curve fields below stay at their defaults
      std::optional<std::string> outputPort;
      std::string date;
      double a4{440.0};
      double trackedLo{0}, trackedHi{0};
      double driftCents{0};
      double worstCents{0};
      int absent{0};
      std::vector<std::string> warnings;
      std::vector<std::pair<double, double>> points;   // as Sweep::points, from the sidecar's measurements
    };
    std::optional<int> voice;          // 1-based; null while the panel is closed
    std::string phase{"idle"};         // idle, listen, scout, fine, result, aborted
    bool asking{false};                // the microphone prompt is up (requestAccessForMediaType: pending)
    std::vector<Input> inputs;         // enumerated when the panel opened; empty while closed
    std::optional<Listen> listen;
    std::optional<Sweep> sweep;
    std::optional<Result> result;
    std::string error;                 // a code (permissionDenied, noSignal, portLost, ...); "" is written as null
    std::string errorDetail;           // captureFailed's message; "" is written as null
    std::optional<Holder> holder;      // any instance's run in this process, this one's included
    std::optional<Library> library;
  } calibration;
};

// UTF-8 JSON, keys sorted (nlohmann's default object), no whitespace, doubles with a fraction ("44100.0");
// invalid UTF-8 in a string is replaced (U+FFFD) instead of throwing. Adds "schema": 3.
std::string snapshotJson(const SnapshotData& s);

}  // namespace rackbridge::plugin
