#pragma once

// The editor's snapshot (kMsgTagSnapshot, schema 2) as plain data and its JSON serialisation. RackBridge::BuildSnapshot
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
    struct VoiceSlot { std::optional<std::string> pitchPort, gatePort; std::string table; };   // table "" = Linear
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
};

// UTF-8 JSON, keys sorted (nlohmann's default object), no whitespace, doubles with a fraction ("44100.0");
// invalid UTF-8 in a string is replaced (U+FFFD) instead of throwing. Adds "schema": 2.
std::string snapshotJson(const SnapshotData& s);

}  // namespace rackbridge::plugin
