#pragma once

// The editor's snapshot (kMsgTagSnapshot, schema 7) as plain data and its JSON serialisation. RackBridge::BuildSnapshot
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

#include "rackbridge/studio_table.h"

namespace rackbridge::plugin {

struct SnapshotData {
  struct Owner {   // a port's claim (rackbridge::Claim)
    uint32_t instanceId{0};
    std::string label;
    std::string role;
    std::string signal;
  };
  // M7 (schema 7, Decision 37): one entry of studio.ports, in ordinal order (the table's outputs, then its inputs).
  struct Port {
    std::string name, label;               // "es3.out2", "ES-3 out 2"
    std::string kind;                      // "level", "gate", "cv12", "input"
    std::string module, device;            // "es3", "dev1"
    int channel{0};                        // 1-based device channel; 0 for gates, Cv12 outputs and unmapped ports
    std::optional<double> voltsFs;         // Decision 56: level outputs and inputs (TableOutput/TableInput::voltsFs); null
                                           // for gate and Cv12 ports
    bool verified{true};                   // its module type's ModuleTypeInfo::verified
    bool available{true};
    std::optional<std::string> reserved;   // "ES-5 data", "not mapped", kAcCoupledReason; null unless reserved
    std::optional<Owner> owner;            // the registry's claim; null when free and for inputs
  };
  struct StudioDevice { std::string id, uid, name, status /* running, stopped, offline, error */, error; };
  struct Studio {
    std::string json;                      // studioJson(config.studio), embedded as an object (unparsable: null)
    std::vector<StudioDevice> devices;
    std::vector<Port> ports;
    std::vector<std::pair<std::string, std::string>> unresolved;   // this instance's references: name -> reason (an object)
    // The refused studio's recovery draft (Task 18 fills it; null until then), embedded as an object:
    // {"studio": studioJson(draft.studio), "outputTrims": {port: {scale, offset}}} (Codex item 87: the trims travel with it).
    std::optional<std::string> recovery;
    std::string refused;                   // StudioConfig::studioRefused; "" is written as null
    std::optional<std::pair<uint32_t, std::string>> check;   // checkStudio's {serial, error ("" = valid)}; null until Task 18
  };
  struct Live { std::string uid, name; int channel{1}; };   // "liveDevice": config.studio.liveDevice
  // A CoreAudio device; Phase H: its channels' names (bridge::DeviceInfo::channelNames, inputChannelNames).
  struct Detected {
    std::string uid, name;
    uint32_t outputs{0}, inputs{0};
    double rate{0};
    std::vector<std::string> outputNames, inputNames;
  };
  struct Eviction {   // bridge.lastEviction (bridge::Eviction)
    std::string port;
    uint32_t instanceId{0};
    std::string label;
    std::string reason;
  };
  // A route (schema 4, M4) as the instance state keeps it, with the state's stable names (config.h): source
  // "es8.in1".."es8.in4" and (schema 5, M5) "lfo1", "lfo2", "env1", "env2"; dest "pitch", "fine", "aux" (schema 5),
  // "cvLevel", "mixer"; mode "calibrated" or "raw".
  struct Route {
    int id{0};
    std::string source{"es8.in1"};
    std::string dest{"pitch"};
    int index{0};                              // voice 0..4 (0 = all voices; pitch, fine, aux), CV slot 1..8, ES-8 out 1..8
    std::string mode{"calibrated"};
    bool quantize{false};
    bool on{true};
    double amount{1.0};
    double offset{0.0};                        // in the destination's unit (design §3)
    double slewMs{0.0};
  };
  // A role's generators (schema 5, M5 design §4, §5), with the state's keys and names (config.cpp modJson): phase in
  // degrees, width and sustain in percent.
  struct Lfo {
    std::string shape{"sine"};                 // lfoShapeName()
    std::string rateMode{"free"};              // "free", "sync"
    double rateHz{1.0};
    std::string division{"1/4"};               // divisionBaseName()
    std::string divisionKind{"straight"};      // divisionKindName()
    double phase{0.0};
    std::string polarity{"bipolar"};           // "bipolar", "unipolar"
    double width{50.0};
    bool resetOnTransport{false};
    bool resetOnNote{false};
  };
  struct Env {
    std::string trigger{"loop"};               // envTriggerName()
    double attackMs{10.0}, decayMs{300.0}, releaseMs{300.0};
    double sustain{70.0};
    double curve{0.0};
    int input{1};                              // ES-8 in 1..4 (es8.in<n>'s n), else 0 (Codex item 89)
    std::string inputPort;                     // schema 7: EnvSettings::inputPort by name; "" is written as null
    double thresholdV{1.0};
    std::string division{"1/4"};
    std::string divisionKind{"straight"};
    bool resetOnTransport{false};
  };
  struct Modulators {                          // "mod" in instance.voice, .cv, .mixer
    std::array<Lfo, 2> lfo{};
    std::array<Env, 2> env{};
  };
  struct Instance {   // "instance": the persisted InstanceState plus labelFollowsTrack
    int version{2};
    std::string role{"clock"};                 // roleName(): "clock", "voice", "cv", "mixer"
    std::string label;
    bool labelFollowsTrack{true};
    std::optional<std::string> clockPort, runPort, resetPort;   // instance.clock.*; null when none
    // table "" = Linear. tableOutput (schema 3): the port the table's sidecar says it was measured on ("es8.out3"),
    // null for Linear, an imported table (no sidecar) or a sidecar that names no output. auxPort (schema 5): the voice's
    // Aux output, null when none is chosen.
    struct VoiceSlot {
      std::optional<std::string> pitchPort, gatePort;
      std::string table;
      std::optional<std::string> tableOutput;
      double tableVoltsFs{10};                 // schema 7: the table's sidecar voltsFs (Task 17a fills it; 10 until then)
      std::optional<std::string> auxPort;
    };
    struct Voice {    // instance.voice
      std::string mode{"mono"};                // voiceModeName()
      bool legato{false};
      int voices{1};
      std::array<VoiceSlot, 4> slots{};
      std::optional<std::string> velocityPort;
      std::string velocityRange{"5v"};         // velocityRangeName()
      std::optional<std::string> modPort;
      std::string modSource{"modwheel"};       // modSourceName()
      std::vector<Route> routes;               // schema 4
      Modulators mod;                          // schema 5
    } voice;
    struct CvSlot { std::optional<std::string> port; std::string range{"0to5"}; double slewMs{5.0}; };   // range: cvRangeName()
    std::array<CvSlot, 8> cv{};                // instance.cv.slots
    std::vector<Route> cvRoutes;               // instance.cv.routes (schema 4)
    Modulators cvMod;                          // instance.cv.mod (schema 5)
    struct Mixer {                             // instance.mixer (schema 4)
      std::array<std::string, 8> outputPorts{};   // schema 7: slot k's output port by name; "" is written as null
      std::vector<Route> routes;
      Modulators mod;                          // schema 5
    } mixer;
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
    // M7 Task 15a (additively in schema 6; Task 16 keeps them in schema 7): how a foreign engine follows Live
    // (BridgeStatus::foreign, commonDelayMs, deltaMs, liveBlocksHeld: 0 unless foreign), and (v9.12, Decision 61) the
    // instances cut on a destination anomaly and the commands the cut-generation fence dropped, since this start.
    bool foreign{false};
    double commonDelayMs{0};
    double deltaMs{0};
    int liveBlocksHeld{0};
    uint32_t cuts{0}, cutFenced{0};
    // M7 Task 15c (S12-B, additively in schema 7): the io core's cut record (bridge::CutRecord: every cut by cause, every
    // drop, the undecided gauges; BridgeStatus::cutRecord) and the commands counted unanchored (BridgeStatus::unanchored).
    // Per snapshot dropped == the record's total drops and cuts == its eligible + failing + undecided cuts.
    struct CutRecord {
      uint32_t eligibleCuts{0}, eligibleDiscards{0}, events{0}, failingCuts{0}, failingDiscards{0};
      struct FailingBy {
        uint32_t invalidContinuous{0}, invalidTimeout{0}, continuousReanchor{0}, pendingFull{0}, unplaceable{0}, overBound{0};
      } failingBy;
      uint32_t overBound{0}, unanchoredOther{0}, cutFenced{0}, rendererDropped{0}, mismatched{0}, rewindDropped{0};
      uint32_t undecidedCuts{0}, undecidedDiscards{0};
      uint32_t untrackedCuts{0}, untrackedDiscards{0};   // Task 15c fixes: cuts the undecided table had no room for
    } cutRecord;
    uint32_t unanchored{0};
    // M7 Task 15c (GD-3, additively in schema 7): the newest engine restart attempts with their causes, newest last
    // (bridge::RestartAttempt, BridgeStatus::restarts).
    struct Restart {
      uint32_t attempt{0};
      std::string cause, device, detail;
      uint32_t fromGeneration{0}, toGeneration{0};
      std::string result;
    };
    std::vector<Restart> restarts;
    // Schema 7 (Decision 37): Live's device as resolved (BridgeStatus::liveDevice), why its timeline is unknown, its rate
    // and buffer while the tap runs, the modules' stream-latency residuals and the device's notices.
    std::string liveDevice, liveError;
    double liveRate{0};
    uint32_t liveBufferFrames{0};
    std::vector<std::string> residuals, deviceNotices;
  };
  // "timeline" (M7 Task 15a; Gate D and the HIL timing case read it): this instance's place on Live's timeline while its
  // engine is foreign (FrameLock and the tap's newest record, render thread, mirrored in atomics), and the device-timeline
  // filters' counters (BridgeStatus::timelineFilter, the same in every instance's snapshot). Cumulative counts.
  struct Timeline {
    bool held{false};                      // the last real-time block was suspended for an unknown Live timeline
    std::string reason{"none"};            // frameLockUnlockName(FrameLock::lastUnlock())
    uint32_t locks{0}, losses{0};          // FrameLock::locks(), losses()
    uint32_t maxBlocksPerCycle{0};         // FrameLock::maxBlocksPerCycle()
    std::string lastLoss{"none"};          // v9.7: the last loss's reason (TimelineLossTally::last)
    struct LossesBy { uint32_t noRecord{0}, newTimeline{0}, rewind{0}, stale{0}, dropout{0}, mismatch{0}; } lossesBy;
    struct Tap { uint32_t before{0}, after{0}; } tap;   // v9.7: TapOrderTally (which side of Live's IOProc the tap runs on)
    uint32_t liveBreaks{0}, liveGeneration{0}, liveGaps{0};   // v9.7: the newest record's breaks, generation, gaps
    struct Filter {                        // v9 (Decision 60), v9.7: BridgeStatus::timelineFilter
      uint32_t liveReanchors{0}, liveOutliers{0}, deviceReanchors{0}, deviceOutliers{0};
      uint32_t liveLargeOutliers{0}, tapEarlyStarts{0};
      double livePeriodPpm{0};               // Gate D rerun: the tap filter's period, ppm from nominal (newest value)
      std::string liveLastRestart{"none"};   // Gate D rerun: the rule of the tap filter's newest line
    } filter;
  };
  struct Config {     // "config": the studio config's user-facing fields (schema 7: no per-index arrays)
    double trimMs{0};
    std::vector<std::pair<std::string, std::pair<double, double>>> outputTrims;   // port -> {scale, offset} (an object)
    std::vector<std::pair<std::string, double>> deviceTrimMs;                    // devN -> ms (an object)
    std::vector<std::pair<std::string, uint32_t>> deviceBufferFrames;            // M7 Task 18 (Task 15b's key): devN -> frames
  };
  struct Producer {   // "producer": the render thread's counters (since the plug-in loaded)
    uint32_t overflow{0};               // MIDI events or commands a block could not take
    int activeVoices{0};
    uint32_t settingsPushFailures{0};   // RoleSettings pushes the settings ring refused (retried from OnIdle)
  };
  // "test": the Calibrate page's test level; null when off. pending while the plug-in still owes the push.
  struct Test { std::string port; double volts{0}; bool pending{false}; };   // schema 7: the port by name

  uint32_t instanceId{0};
  double hostSampleRate{0};
  int hostBlockSize{0};       // GetBlockSize() (VST3 maxSamplesPerBlock)
  int lastBlockFrames{0};     // nFrames of the last ProcessBlock (0 before the first)
  int lastCycleOffset{0};     // the cycle offset the last block was stamped with
  uint32_t stateLoads{0};     // M6: state loads and presets since the plug-in loaded (the editor's undo history ends at one)
  uint32_t restoreSerial{0};  // M6: the last restoreModulation's serial (applied or refused), read with the state it left
  std::string commandError;   // why the last command was refused; "" is written as null
  Instance instance;
  std::vector<std::pair<std::string, std::string>> portErrors;   // signal -> reason ("portErrors" object)
  Bridge bridge;
  Timeline timeline;   // "timeline" (Task 15a)
  Config config;
  Studio studio;                      // schema 7: "studio" (the top-level "ports" is studio.ports)
  std::string instanceDevice;         // schema 7: the studio device id the instance plays on
  Live liveDevice;                    // schema 7
  std::vector<Detected> devices;      // schema 7: the detected CoreAudio devices (were their names)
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

  // "inputs" (schema 4, M4 design §4, §8): the device's inputs as the Device page shows them. The same in every instance's
  // editor except notice and asking (this instance's microphone request).
  struct Inputs {
    struct Meter {
      double peak{0};                        // volts, the largest |V| of the last 0.3 s (InputMeter::peakVolts)
      double volts{0};                       // the last cycle's mean
      bool clip{false};                      // the clip count moved within the last second (routes::ClipHold)
      bool delivered{false};
      bool trimmed{false};
      std::vector<std::string> readers;      // the labels of the instances whose routes read this input
    };
    struct Trim {                            // the stored trim for the running device (InputTrim)
      double gain{10.0};
      double offset{0.0};
      std::string reference;                 // "es8.out2"
      std::string date;
      std::array<double, 2> checkMv{};
    };
    // Schema 7: one of the instance's device's input ports, in table order (device-local index).
    struct InputPort { std::string name, label; int channel{0}; Meter meter; std::optional<Trim> trim; };
    bool allowed{true};                      // StudioConfig::inputsAllowed: the Device page's switch
    bool enabled{false};                     // BridgeStatus::inputsEnabled: the latch
    bool on{false};                          // BridgeStatus::inputsOn: the running client reads them
    std::string error;                       // BridgeStatus::inputError; "" is written as null
    std::string skipped;                     // schema 7: BridgeStatus::inputSkipped; "" is written as null
    std::string notice;                      // routes::kMicNotice while this instance's permission was refused; "" null
    bool asking{false};                      // this instance's microphone prompt is up
    uint32_t lost{0}, nonFinite{0};          // BridgeStatus::inputLost, nonFinite
    std::vector<InputPort> ports;            // schema 7 (trim null: not trimmed, the input reads raw at its volts)
  } inputs;

  // "mod" (schema 4): this instance's routes at run time.
  struct Mod {
    std::vector<int> routeClips;             // the ids of its routes that clamped an output within the last second
    std::vector<std::string> outputClips;    // schema 7: the outputs (by name) whose routed value clamped within the last second
    int dropped{0};                          // routes the last bank built left out (buildBank, normaliseBank),
                                             // published or not (Busy, the same bank)
    // Schema 5 (M5 design §8, the value bars): LFO 1, LFO 2, Env 1, Env 2 in volts at the io thread's last cycle
    // (Bridge::modulatorVolts; a Gate envelope shows its highest voice); null when the bridge has none (no bank: the
    // Clock role, no slot, the device stopped).
    std::optional<std::array<double, 4>> values;
    // Schema 6 (M6 design §6, the shape panels and the output readouts), from the same publication as `values`
    // (Bridge::modulatorFrame) and null with it: LFO 1 and LFO 2's output phase (0..1, the offset included), Env 1 and
    // Env 2's linear position u (0..1); the envelopes' stages ("idle", "attack", "decay", "sustain", "release"); LFO 1
    // and LFO 2's rates in cycles per second (free: the rate; synced: the tempo's; Codex plan round 1 #6: a synced LFO
    // can run whole cycles between two snapshots, which two phases cannot show).
    std::optional<std::array<double, 4>> phases;
    std::optional<std::array<std::string, 2>> stages;
    std::optional<std::array<double, 2>> rates;
    // The publication the positions were read from (ModFrame::seq): the same number again is the same io frame (Codex
    // plan round 2 #5: a stalled io thread), null with `values`.
    std::optional<uint32_t> seq;
    // Schema 7: each level or Cv12 output of the instance's device by name, its volts at the io thread's last cycle
    // (InputsSnapshot::outputVolts: the trim undone), the same in every instance's snapshot (an object); null for an
    // output not written as a level, or no cycle since the start.
    std::vector<std::pair<std::string, std::optional<double>>> outputVolts;
  } mod;

  // "trim" (schema 4, design §7): this instance's input trim run on the Calibrate page.
  struct TrimRun {
    struct Result { double gain{10.0}; double offset{0.0}; std::array<double, 2> checkMv{}; };
    std::optional<std::string> inputPort;    // schema 7: the input's port name; null while idle
    std::optional<std::string> referencePort;   // schema 7: the reference output's port name; null while idle
    std::string phase{"idle"};               // idle, waiting (for the reference's claim), measuring, result (saved),
                                             // refused (the trimmer's check), aborted (ended by the plug-in or the user)
    int step{0};                             // 1-based, of `of` (five fit levels, two checks)
    int of{7};
    double volts{0};                         // the level being measured
    std::string error;                       // a code (trimRefusalName, or routes::kReferenceLost, kSaveFailed,
                                             // cal::kDeviceRestarted, ...); "" is written as null
    std::string errorDetail;                 // saveFailed's and sinkFailed's message, referenceLost's port error;
                                             // "" is written as null
    double atVolts{0};                       // the step that refused
    double residualMv{0};                    // checkFailed: the failed check's residual
    std::optional<Result> result;            // at result: what was stored
  } trim;
};

// UTF-8 JSON, keys sorted (nlohmann's default object), no whitespace, doubles with a fraction ("44100.0");
// invalid UTF-8 in a string is replaced (U+FFFD) instead of throwing. Adds "schema": 7.
std::string snapshotJson(const SnapshotData& s);

// Schema 7: studio.ports as the table gives them, before the registry: the table's outputs (ordinal order), then its
// inputs, each with its kind, module id, device, channel, volts at full scale (level outputs and inputs; null for gate and
// Cv12 ports), its module type's verified flag, availability and the table's reservation (an output carrying an ES-5's
// data, kEs5DataReason; an unavailable port, kNotMappedReason; an AC-coupled input, kAcCoupledReason). No owner:
// BuildSnapshot overlays the registry's claims and reservations by ordinal (the golden builders theirs by name).
std::vector<SnapshotData::Port> studioPorts(const Studio& studio, const StudioTable& table);

}  // namespace rackbridge::plugin
