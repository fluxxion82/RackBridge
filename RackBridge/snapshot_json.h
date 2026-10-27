#pragma once

// The editor's snapshot (kMsgTagSnapshot, schema 1) as plain data and its JSON serialisation. RackBridge::BuildSnapshot
// (RackBridge.mm, main thread) fills SnapshotData from the instance, the bridge's status, config and registry;
// snapshotJson() is a pure function of it, so the golden test (tests/snapshot_golden.cpp, run by
// tests/run_snapshot_golden.sh from check.sh --plugin) pins the exact bytes the plug-in sends, and the Swift
// decoder's tests (tests/RackBridgeUICoreTests) decode the same fixture files. Every field here is a key of the
// JSON; the key name is the field name unless noted.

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
    int version{1};
    std::string role{"clock"};
    std::string label;
    bool labelFollowsTrack{true};
    std::optional<std::string> clockPort, runPort, resetPort;   // instance.clock.*; null when none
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
    uint32_t clockOwner{0};
    std::string renderOrder{"unknown"};    // renderOrderName()
    uint32_t late{0}, lateAnchors{0}, dropped{0}, overloads{0}, badCycles{0}, pushFailures{0}, zombies{0};
    uint64_t cycles{0};
    uint32_t rejected{0};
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
  };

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
};

// UTF-8 JSON, keys sorted (nlohmann's default object), no whitespace, doubles with a fraction ("44100.0");
// invalid UTF-8 in a string is replaced (U+FFFD) instead of throwing. Adds "schema": 1.
std::string snapshotJson(const SnapshotData& s);

}  // namespace rackbridge::plugin
