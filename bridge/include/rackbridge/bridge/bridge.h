#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "rackbridge/bridge/aggregate_watch.h"
#include "rackbridge/bridge/buffer_request.h"
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/bridge/coreaudio_client.h"
#include "rackbridge/bridge/input_capture.h"
#include "rackbridge/bridge/io_core.h"   // RenderRing, ControlRing, RenderOrder, renderOrderName, clockPortsValid
#include "rackbridge/bridge/live_anchor.h"
#include "rackbridge/bridge/timing_tap.h"
#include "rackbridge/command.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/port_registry.h"
#include "rackbridge/studio_table.h"

namespace rackbridge::bridge {

const char* clientStateName(ClientState s);   // "stopped", "running", "lost", "error"

// A claim the bridge released because a reservation took its port (es5Enabled changed): the UI says
// "your port was reserved for ES-5 data".
struct Eviction {
  PortId port;            // an ordinal of the studio epoch it happened in
  std::string portName;   // M7: its name ("es8.out7"), what the snapshot shows
  uint32_t instanceId{0};
  std::string label;
  std::string reason;   // the reservation that won, e.g. "ES-5 data"
};

// The process's one calibration run (M3 design §4.3): who holds it, for the other instances' "voice 2 of 'Bass' is
// calibrating".
struct CalibrationHold {
  uint32_t instanceId{0};
  int voice{0};           // 1-based
  std::string label;      // the holder's label when it began
};

// M7 Task 15c (GD-3): why an engine restarted. Every path that restarts the engine or opens a new epoch records an attempt
// before it acts: `cause` one of "buffer", "latency", "rate", "stream layout", "aggregate", "tap", "studio",
// "restart audio", "rewind", "start" (and "inputs": the inputs switch restarts the engine too); `device` the device whose
// fact changed (else the engine's); `detail` the fact, from the comparison that decided it ("buffer 128 -> 256",
// "safety offset 32 -> 48", "stream 2 latency 0 -> 12", "sub-device ES-8 object 22 -> 23", "unreadable"); `attempt` a
// cumulative sequence; `fromGeneration` the epoch's generation before it; `toGeneration` and `result` ("started",
// "refused: <error>", "stopped") written when that attempt's start returns. The client generations an attempt passes
// through (one ordinary restart: the stop, the pre-start stop barrier, the start: 2 -> 3 -> 4 -> 5) are observed, never
// counted as restarts.
struct RestartAttempt {
  uint32_t attempt{0};
  std::string cause;
  std::string device;
  std::string detail;
  uint32_t fromGeneration{0}, toGeneration{0};
  std::string result;
};
inline constexpr size_t kRestartsKept = 8;   // BridgeStatus::restarts: the newest, newest last
// The first fact that differs between two latency reads (Decision 31's comparison): cause "rate" (the rate or the rate
// scalar), "buffer", "latency" (the safety offset, the device latency, a stream's latency) or "stream layout" (the
// streams' count, first channel or channels), and the detail; an empty cause when nothing differs. Pure.
struct FactChange {
  std::string cause, detail;
  bool changed() const { return !cause.empty(); }
};
FactChange latencyChange(const DeviceLatency& was, const DeviceLatency& now);
// Gate F fixes (M2, Note 2): what a refused start's retry looks at: Live's device's rate, then its buffer size (the
// budget's inputs Live sets), in latencyChange's words; no change for anything else (a latency, a rate scalar). Pure.
FactChange liveRetryChange(const DeviceLatency& was, const DeviceLatency& now);
// The first fact that differs between two aggregate reads ("" when none): "unreadable", "aggregate yes -> no",
// "clock master A -> B", "clock device A -> B", "sub-devices 1 -> 2", "sub-device ES-8 object 22 -> 23" (also uid,
// outputs, drift correction, readable, aggregate), "watched yes -> no", "outputs 36 -> 32". Pure.
std::string aggregateChange(const AggregateFacts& was, const AggregateFacts& now);

struct BridgeStatus {
  // Error also when the bridge itself could not start (lock, device lookup, map). Between the client tearing
  // itself down (device lost, audio error, sample-rate change) and the main thread handling that event, state is
  // the client's (DeviceLost or Error) and error its lastError(): a rate change then restarts by itself.
  ClientState state{ClientState::Stopped};
  std::string deviceName;                    // the device in use, else the configured name
  std::string error;                         // why the bridge is not running; cleared by a clean stop or a successful start
  std::string warning;                       // e.g. "silence not confirmed before stop": the last stop could not confirm the outputs are at 0 V; cleared by the next successful start
  double sampleRate{0};                      // 0 while not running
  uint32_t bufferFrames{0};                  // 0 while not running
  uint32_t generation{0};                    // 0 while not running
  int instances{0};                          // attached (live) instances
  int clocks{0};                             // live clock entries in the renderer (Clock-role instances that hold ports)
  RenderOrder renderOrder{RenderOrder::Unknown};
  // dropped: the renderer's (queue full, due sample out of range) + hostNanos commands that could not be anchored
  // + commands whose instanceId did not match their ring's instance (IoCore::Counters::mismatched) + commands a
  // rewind cycle discarded (IoCore::Counters::rewindDropped).
  // The counters below, with cycles, rejected, refused and fenced, count since the last device start (a failed restart clears
  // nothing); zombies is cleared by a stop; rewinds is lifetime.
  uint32_t late{0}, lateAnchors{0}, dropped{0}, overloads{0}, badCycles{0}, pushFailures{0}, zombies{0};
  // M7 Task 15a (v9.12, Decision 61): instances cut on a destination anomaly (IoCore::Counters::cuts: one per cut instance)
  // and DueHost commands dropped by the cut-generation fence (IoCore::Counters::cutFenced). dropped includes only the
  // commands a cut discards as they are drained (unanchored), not the pending ones cutInstance removes, so a cut with
  // nothing newly drained moves cuts alone: Gate D requires both to stay 0, each on its own.
  uint32_t cuts{0}, cutFenced{0};
  // M7 Task 15c (S12-B): the io core's cut record (IoCore::cutRecord: every cut by cause, every drop, the undecided gauges;
  // one coherent publication, the last good one kept when a read meets a publication), and the commands counted
  // unanchored (its unanchored(): non-cut unanchored drops plus the cuts' discards). From Task 15c dropped, cuts, cutFenced
  // and unanchored come from that record, so per status dropped == cutRecord.dropped() and cuts == cutRecord.cuts().
  CutRecord cutRecord;
  uint32_t unanchored{0};
  std::vector<RestartAttempt> restarts;      // M7 Task 15c (GD-3): the newest kRestartsKept attempts, newest last
  uint64_t cycles{0};                        // IOProc cycles of the client since the last device start
  uint32_t rejected{0};                      // ClockPorts commands refused on the io thread (aliased or invalid ports)
  uint32_t refused{0};                       // ClockPorts the renderer refused: a port already driven by another instance's clock
  uint32_t fenced{0};                        // SetCv/SetGate/ClockPorts the leases refused; routine after every new grant
  uint32_t evicted{0};                       // claims released by a reservation since the process started
  std::optional<Eviction> lastEviction;
  // The io thread saw the device's sample time go backwards (an IO restart we did not trigger), dropped the old
  // timeline and closed the epoch (generation 0 while state is still Running); serviceRestart() restarts.
  bool restartRequested{false};
  uint32_t rewinds{0};                       // such rewinds since the process started
  // PortRegistry::revision(): counts every claim, release or reservation that changed the registry. An instance
  // waiting for a taken port re-tries its claims when this moves (the holder may have changed its port without
  // leaving: no generation, instance or eviction change).
  uint64_t registryRevision{0};
  std::optional<CalibrationHold> calibration;   // the run in progress in this process, if any
  // M4 (design §4): the inputs. inputsEnabled is the latch (setInputsEnabled); inputsOn, that the running client
  // reads the ES-8 inputs; inputError, why the latch is on and the running client reads none ("" otherwise).
  bool inputsEnabled{false};
  bool inputsOn{false};
  std::string inputError;
  // M7 Task 16 (v9.12, T15-1): while inputs are on, the first input the client's plan left out and why ("input 2: device
  // input 100 does not exist"); "" otherwise (inputError keeps the reason while they are off).
  std::string inputSkipped;
  uint32_t inputLost{0};     // cycles that delivered fewer inputs than mapped, since the last device start
  uint32_t nonFinite{0};     // input samples replaced by 0, since the last device start
  std::string deviceUid;     // the running device's UID ("" while stopped): the key of its input trims
  // M7 phase D (design §8.3): Live's device and how the engine follows it. foreign: the engine runs on another device
  // than Live's and maps Live's blocks through the timing tap; false while stopped and on Live's own device.
  std::string liveDevice;    // Live's device as resolved at the last start, else as configured
  bool foreign{false};
  std::string liveError;     // why Live's timeline is unknown while the engine runs ("" otherwise): the tap failed or stopped
  double liveRate{0};        // Live's device's nominal rate while the tap runs (0 otherwise)
  uint32_t liveBufferFrames{0};
  // M7 v9 (Decision 60): the device-timeline filters' cumulative counters (diagnostic: the HIL timing case and checklist T
  // record them; the Device page does not show them). live*: the timing tap's filter (Live's device; 0 until a tap ran),
  // device*: the engine's io core (DueHost conversions). Re-anchors after a first cycle; outliers: cycles whose stamp was
  // more than 100 us off the filtered line (a late HAL anchor; > 0 with Gate D's ship tier met is the filter working).
  // Task 15a (v9.7): liveLargeOutliers, the tap filter's outliers more than 1 ms off the line (TapPublisher::largeOutliers),
  // and tapEarlyStarts, the tap's cycles that started before its own previous IOProc returned (TapPublisher::earlyStarts):
  // cumulative over the tap's life, like the tap's other counters.
  // Gate D rerun (2026-11-11): livePeriodPpm, the tap filter's period in ppm from nominal (TapPublisher::periodPpm: a
  // healthy Clarett within about 10 ppm; a start-up that went wrong shows hundreds), and liveLastRestart, the rule that
  // started its newest line (timelineRestartName: "none" until a tap ran). Not counters: the newest values.
  struct TimelineFilterCounts {
    uint32_t liveReanchors{0}, liveOutliers{0}, deviceReanchors{0}, deviceOutliers{0};
    uint32_t liveLargeOutliers{0}, tapEarlyStarts{0};
    double livePeriodPpm{0};
    std::string liveLastRestart{"none"};
  } timelineFilter;
  // M7 phase D (design §8.4), while a foreign engine runs: how long after Live's audio the devices sound (commonDelay),
  // the Δ its commands carry, the Live blocks it may hold (at most kMaxLiveBlocksHeld), and the modules whose stream
  // latency differs from the engine's reference stream ("ES-3: +0.4 ms against ES-8"), shown, not compensated.
  double commonDelayMs{0};
  double deltaMs{0};
  int liveBlocksHeld{0};
  std::vector<std::string> residuals;
  // M7 (design §8.6): notices of the running engine's device (level ports on a drift-corrected sub-device of an aggregate).
  std::vector<std::string> deviceNotices;
};

// The image (the plug-in bundle's executable, or the executable that links the bridge statically) that holds the
// bridge's code, as the Bridge constructor pinned it: dlopen(RTLD_NODELETE), never dlclosed. Valid after the first
// Bridge::shared(); pinned is false (and error says why) if dladdr or dlopen failed.
struct ImagePin {
  bool pinned{false};
  std::string path;
  std::string error;
};
const ImagePin& bridgeImagePin();

// Rule for a device map built from the config: every mapped ES-8 output on its own channel inside the device's
// output count, and ES-8 out 7 mapped when the ES-5 is enabled. Empty when valid, else the reason.
std::string hardwareMapError(const HardwareMap& m, uint32_t deviceOutputs);
// M7 (design §4.1, Decision 18), pure: the CoreAudio device a studio device is, among `devices`: by its UID when it has
// one ('<name>' is not connected when that UID is absent: never replaced by another device of the same name); else by
// the name rule (matchDeviceName: exact, then substring), exactly one match (device '<name>' not found otherwise).
struct StudioDeviceLookup {
  std::optional<DeviceInfo> device;
  std::string error;   // why there is none
};
StudioDeviceLookup resolveStudioDevice(const std::vector<DeviceInfo>& devices, const StudioDevice& d);
// Phase D fixes (T13-3), pure: the HAL's latency read agrees with an accepted timing snapshot (buffer size and safety
// offset): the start's authoritative alignment uses the read only then (else it retries, as for a moved snapshot).
bool timingAgrees(const DeviceLatency& read, const DeviceTiming& accepted);
// The trim a start applies, in device frames: config trimMs clamped to [-kMaxTrimMs, kMaxTrimMs], NaN or inf as 0.
int startTrimFrames(double trimMs, double sampleRate);

// The errors of the calls that save config.json (setConfig, setInputsAllowed, saveInputTrim, removeInputTrim). Gate F #4:
// Failed, the file system refused the save and nothing changed (the caller keeps its edit for a retry); Withheld, the
// file of a refused studio (or one studioError() refuses) is never written and the change holds for this session only.
// Phase G review round 3: a Failed save whose store knows why (ConfigStore::failure(): no copy of an unreadable
// config.json could be kept) reports that text instead of kConfigSaveFailed; nothing changed either way.
inline constexpr const char* kConfigSaveFailed = "could not save config.json: nothing changed";
inline constexpr const char* kConfigWithheld = "could not save config.json";

// Task 15b, tests only: the step of the fake's BufferHal that fails (Bridge::fakeBufferFailure).
enum class FakeBufferStep { None, Range, Set, Get, Reports };

// One bridge per host process (leaked singleton). Threads: see each section. The io-thread path (IoCore::render()
// and everything it calls) neither allocates, locks, logs nor touches Objective-C.
class Bridge {
public:
  static constexpr int kMaxInstances = IoCore::kMaxInstances;
  static constexpr size_t kRenderRingCapacity = IoCore::kRenderDrainPerCycle;   // usable capacity: the io thread drains at most this per cycle
  static constexpr size_t kControlRingCapacity = IoCore::kControlDrainPerCycle;
  // A reference to a Bridge that is never destroyed: no HAL call may run from a static destructor (it can hang
  // the host on quit). Its image is pinned too (bridgeImagePin()): the leaked storage survives an unload, but the
  // devices listener, the client's listeners and queued main-queue continuations point into this image's code, so
  // it must never be unmapped. Reads RACKBRIDGE_NO_DEVICE, RACKBRIDGE_CONFIG_DIR and RACKBRIDGE_LOCK_DIR once, at the first
  // call. The hardware lock lives in the user's default config directory whatever RACKBRIDGE_CONFIG_DIR says
  // (HardwareLock::defaultDir()), so a custom config directory never bypasses it.
  static Bridge& shared();

  // Main thread.
  uint32_t attach();                        // unique id ((sequence << 4) | slot, never 0; M7: the bridge's one sequence, design §8.2); repeats only after 2^28 attaches; 0 if no slot is free. Opens no hardware.
  void requestHardware(uint32_t id);        // first real-time block seen: start the device unless RACKBRIDGE_NO_DEVICE
  void detach(uint32_t id);                 // releases ports and a calibration hold (never stops the input capture), retires the slot through the io thread, frees it
  // Producers stamp every command with their own id (Command::instanceId) and the current generation; the io
  // thread drops a command whose id is not the ring's instance (counted in status().dropped). Id 0 (a failed
  // attach) asserts in debug builds and gets an inert, permanently full ring in release builds.
  RenderRing& renderRing(uint32_t id) { return io_.renderRing(id); }     // push from that instance's render thread only
  ControlRing& controlRing(uint32_t id) { return io_.controlRing(id); }  // push from the main thread only
  void setSuspended(uint32_t id, bool on) { io_.setSuspended(id, on); }  // any thread; id 0 is inert
  bool suspended(uint32_t id) const { return io_.suspended(id); }          // any thread (M3: IoCore::suspended)
  uint32_t suspensions(uint32_t id) const { return io_.suspensions(id); }  // any thread (M3: IoCore::suspensions)
  // M7 Task 12a: a timeline hold's acknowledgement (IoCore::requestSuspendAck / suspendAck); render thread.
  void requestSuspendAck(uint32_t id, uint32_t seq) { io_.requestSuspendAck(id, seq); }
  void suspendTimeline(uint32_t id, uint32_t seq) { io_.suspendTimeline(id, seq); }   // M7 Task 12c: IoCore::suspendTimeline
  uint32_t cutsOf(uint32_t id) const { return io_.cuts(id); }   // phase D fixes D: IoCore::cuts (render thread, each block)
  uint32_t suspendAck(uint32_t id) const { return io_.suspendAck(id); }
  // Main thread (M3): a calibration run's abort calls invalidateCalibrationLevels(id) first, before it joins the
  // worker; every calibration level of the instance still on its control ring is then dropped at the io thread's
  // pop. Main stamps each level it pushes with calibrationInvalidations(id) (Command::invalidationStamp), next to
  // the suspension stamp (portMask). Id 0 is inert and reads 0. IoCore::invalidateCalibrationLevels says why.
  void invalidateCalibrationLevels(uint32_t id) { io_.invalidateCalibrationLevels(id); }
  uint32_t calibrationInvalidations(uint32_t id) const { return io_.calibrationInvalidations(id); }
  void countPushFailure(uint32_t) { pushFailures_.fetch_add(1, std::memory_order_relaxed); }   // any thread
  template <typename F> auto withRegistry(F&& f) { std::lock_guard<std::mutex> g(mutex_); return f(registry_); }
  // M7 (design §6.2): the registry and the studio it is sized for, under one lock: names and ordinals of one epoch.
  template <typename F> auto withStudio(F&& f) { std::lock_guard<std::mutex> g(mutex_); return f(registry_, *ports_); }
  // M7: the current studio's resolver for the instances' device (design §8.2's default, defaultInstanceDevice) and the
  // studio epoch it belongs to (moves at every rebuild of the table: setConfig). Any thread; immutable once published.
  std::shared_ptr<const StudioPortResolver> ports() const;
  uint32_t studioEpoch() const { return studioEpoch_.load(std::memory_order_acquire); }
  // Save; stop; remap; start. The input trims are not taken from `c`: they belong to saveInputTrim() and
  // removeInputTrim(), so a caller's older copy never wipes a newer trim. Nor is inputsAllowed (setInputsAllowed's).
  // M7 review fix: the refusal is recomputed (studioEditRefusal) and a studio that fails studioError() (or stays
  // refused) is applied for this session (the start then refuses it) but never saved. Gate F #4: a save the file system
  // refuses changes nothing (no stop, no epoch) and returns kConfigSaveFailed; "" otherwise. Gate F fixes (H6, Note 6):
  // withInputTrims true takes c's input trims after all, for the refused studio's recovery, whose Apply carries the
  // backup's trims (studio_commands.h recoveredInputTrims merges them into the bridge's own).
  std::string setConfig(const StudioConfig& c, bool withInputTrims = false);
  void restart();                           // stop; start on the configured device
  // Main thread, polled: the plug-in calls it from OnIdle, bridge_cli once per status period. When the io thread
  // requested a restart (status().restartRequested, after a sample-time rewind) it does what restart() does and
  // returns true; otherwise nothing (false). The sequence: io thread: renderer and anchor reset, epoch closed
  // (producers stop pushing, writeHead() is nullopt), flag raised -> main, here: stop (silence, client stop,
  // reclaim clears the flag), start with a new generation -> instances see the generation change and re-send their
  // configuration (ports, clock config), as after any restart. restart() itself is never called from the io or
  // control thread.
  bool serviceRestart();

  // Main thread. One calibration run per process (M3 design §4.3): an attached instance takes the hold before it
  // mutes the voice and opens the capture, and gives it back on close, save, cancel and every abort. False when
  // another instance holds it (`holder`, if given, says who) or when id is not attached; the holder asking again gets
  // true and its hold updated. detach() gives back a hold its instance still has, unless a trim run's input release
  // is still pending (below: the bridge keeps the hold until that cleanup completes; meanwhile every caller, the
  // holder's own instance included, is refused with the holder). While the holder's own trim run holds its input, the
  // holder asking for a voice (voice >= 1: an M3 calibration) is refused too: the trim's release would give that hold
  // back. endCalibration() of an id that holds nothing does nothing.
  bool tryBeginCalibration(uint32_t id, int voice, const std::string& label, CalibrationHold* holder = nullptr);
  void endCalibration(uint32_t id);
  uint32_t calibrating() const;             // the holder's id, or 0
  // The process's input capture (one run, one capture): main, and the AUv2's off-main disposal for stop(); its
  // start(), stop() and destructor are serialised by its own lifecycle mutex, so two instances' threads cannot
  // interleave them. The capture proc is independent of the output client: a device stop or restart does not touch
  // it (the plug-in's run ends on the new generation, and that end stops the capture). Call order (a contract, not
  // checked): only the calibration's holder starts or stops it, and stops it while still holding, before
  // endCalibration() or detach(); detach() gives the hold back but leaves a capture running.
  InputCapture& inputCapture() { return *capture_; }
  std::vector<InputDeviceInfo> inputDevices() const { return capture_->inputs(); }   // empty with RACKBRIDGE_NO_DEVICE
  // Seconds from a control-ring push to the voltage at the jack: the next io cycle, then the device's buffer, safety
  // offset and latency, (2 * buffer + safety offset + output latency) / rate; 0 while stopped. The calibrator's
  // settle uses it (LevelSink::latencySeconds()).
  double outputLatencySeconds() const;
  // M4: seconds from a voltage at an ES-8 input to the io cycle that delivers it, (buffer + input safety offset + input
  // latency) / rate; 0 while stopped. The input trim's settle adds it to the output's (InputStatsSource).
  double inputLatencySeconds() const;

  // ---- M4, the inputs and the routes (design §3-§7) ----
  // Main. The enable latch (design §4): on, every start from now on asks the client for the ES-8 inputs (the config's
  // es8InDeviceChannels) and a running client without them restarts once (stop, start: a new generation, so every
  // instance re-sends its configuration and a running calibration aborts, as any restart); off (the Device page's
  // switch), a running client with them restarts without. True when it restarted. The last instance's detach turns
  // the latch off; a set reload sets it again (the plug-in). The microphone permission is the caller's to check first.
  // Part 2: while the config's inputsAllowed is false, on changes nothing (false).
  bool setInputsEnabled(bool on);
  bool inputsEnabled() const;
  // Main. Requested is not active: the latch can be on while the running client reads no input (a failed input plan or
  // stream-usage write starts it output-only; status().inputError says why). The Inputs section's Retry calls this:
  // one restart (stop, start: the inputs planned again), only while the latch is on, the client runs and reads none.
  // Never automatic, never a loop: one call, at most one restart. True when it restarted.
  bool retryInputs();
  // Main (part 2). The Device page's inputs switch (StudioConfig::inputsAllowed): stored and config.json saved without
  // a restart; off also turns the latch off (as setInputsEnabled(false): a running client with the inputs restarts once
  // without). True when it restarted. `error`: kConfigSaveFailed (the file system refused the save: nothing changed,
  // gate F #4) or kConfigWithheld (a refused studio's file is never written: the switch holds for this session).
  bool setInputsAllowed(bool allowed, std::string& error);
  // Main. Stores a trim (putInputTrim) in the config and saves config.json without a restart; when its device is the
  // running one, the io thread applies it from its next cycle. False with `error`: refused ("trim out of bounds": an
  // empty uid, an input outside 1..4, a gain or offset outside InputTrim's bounds), not stored (kConfigSaveFailed: the
  // file system refused the save, gate F #4: nothing changed), or kept for this session only (kConfigWithheld: a
  // refused studio's file is never written; it applies all the same). M7: a trim given by its input number n (no inputPort)
  // is stored by the port the instances' device's input n carries (es8.in<n> on the migrated studio), as it is applied;
  // removeInputTrim finds it the same way. removeInputTrim: the input reads untrimmed again.
  // removeInputTrim: false with `error` "no trim stored" or kConfigSaveFailed (nothing changed), or kConfigWithheld
  // (removed for this session, the input untrimmed all the same).
  bool saveInputTrim(const InputTrim& t, std::string& error);
  bool removeInputTrim(const std::string& deviceUid, int input, std::string& error);
  std::string deviceUid() const;            // the running device's UID, "" while stopped
  // Main. The instance's route bank (IoCore::publishRoutes): Busy while the previous one is in flight (retry from
  // OnIdle), Stale when the bank's generation is not the running one's. Under the mutex: another instance's off-main
  // AUv2 disposal may stop the device and reclaim() the slots meanwhile (IoCore's main-thread serialisation).
  // M6: `seq` receives the pushed bank's sequence; routeFadeSettled(id, seq) (any thread) is true once the io thread has
  // rendered that bank for a whole route fade (IoCore's class comment): the fading removal retires a route only then.
  RoutePublish publishRoutes(uint32_t id, const RouteBank& bank, uint32_t* seq = nullptr);
  bool routeFadeSettled(uint32_t id, uint32_t seq) const { return io_.routeFadeSettled(id, seq); }
  // Any thread. The inputs' meters and the outputs' clip counts, as the io thread last published them (IoCore::readInputs):
  // nothing is consumed, so every instance reads them; route clips are each instance's own word, taken by it alone.
  bool readInputs(InputsSnapshot& out) const { return io_.readInputs(out); }   // non-consuming: any instance, any thread
  uint32_t takeRouteClips(uint32_t id) { return io_.takeRouteClips(id); }
  // M5: the instance's generators as last rendered (IoCore::modulatorVolts): LFO 1, LFO 2, Env 1, Env 2 in volts.
  bool modulatorVolts(uint32_t id, std::array<float, kLfos + kEnvelopes>& out) const { return io_.modulatorVolts(id, out); }
  // M6: the same publication whole (IoCore::modulatorFrame): volts, phases and positions, the envelopes' stages.
  bool modulatorFrame(uint32_t id, ModFrame& out) const { return io_.modulatorFrame(id, out); }
  // The holds (IoCore's class comment, design §5, §7): a trim run holds its input, a calibration its voice's pitch
  // output; the routes there fade to zero, and holdSettled(ticket) says when the io thread acknowledged the fade (and a
  // fence's frames). The trim run's raw cycles are recorded while it is armed (IoCore::armTrimStats; the run's worker
  // pops trimStats()). Main arms and holds (the AUv2's off-main disposal too); any thread reads holdSettled, and any thread
  // but the io and render threads inputHeld/outputHeld (they take the io core's holds mutex).
  uint32_t setOutputHeld(PortId out, bool held) { return io_.setOutputHeld(out, held); }   // M7: an output port
  bool holdSettled(uint32_t ticket) const { return io_.holdSettled(ticket); }
  uint32_t inputHeld() const { return io_.inputHeld(); }
  PortSet outputHeld() const { return io_.outputHeld(); }
  // Main. The round trip from an ES-8 output's level to the io cycle that reads it back on an input, in device frames:
  // (output side + input side, as outputLatencySeconds() and inputLatencySeconds() count them) plus one buffer, with
  // every buffer term at the device's maximum buffer size (DeviceTiming::maxBufferFrames; unknown:
  // BlockProducer::kFallbackMaxFrames), never the current one; 0 while stopped. Never capped. Why the maximum: see
  // roundTripFramesLocked() in bridge.mm (Codex B gate: a buffer-size change during the release fence).
  uint64_t roundTripFrames() const;

  // ---- M4, a trim run's input hold, owned by identity (design §7 step 6, §13; Codex rounds 1 and 2) ----
  // The input hold belongs to one run: (instance, run token, generation, input). holdInput() sets it (the caller holds
  // the measurement hold: tryBeginCalibration(id, 0, ...)) and returns its ticket (0: refused: not the measurement
  // holder, not running, another hold on record, an input outside 1..4). releaseInputWhenClear() ends the run: the
  // cleanup becomes the bridge's, and the measurement hold stays taken until it completes. The cleanup lifts the input
  // only once (1) the reference no longer drives its output, which the plug-in reports with inputSourceGone() when its
  // shrink is granted, or detach() confirms when the io thread acknowledged the instance's retirement (at once, or later
  // for a zombie: IoCore::retirementAcknowledged), and (2) a fence of roundTripFrames() (posted as several when longer
  // than IoCore::kMaxFenceFrames) settled: no route reads the reference's last level. Every step checks the identity;
  // a confirmed stop (reclaim: every hold already cleared) or a generation change discards the cleanup without touching
  // anything newer, and gives the measurement hold back. Nothing releases on a timeout. After such a discard of a live
  // run, its late releaseInputWhenClear(id, run) gives the measurement hold back only when `run` is the run that last
  // called holdInput() under that hold (a holdInput() refused for "not running" counts): a newer run of the same
  // instance that took the hold again (tryBeginCalibration) keeps it. A run that never called holdInput() gives the
  // hold back with endCalibration().
  //  - serviceInputRelease(): one step (main: every instance's OnIdle; also inside tryBeginCalibration and detach);
  //    true when nothing is pending.
  //  - waitInputRelease(timeout): the destructor's bounded wait (1 ms polls, the mutex not held while sleeping): true
  //    once nothing is pending; false leaves the cleanup pending, the hold on.
  uint32_t holdInput(uint32_t id, uint64_t run, int input);
  void releaseInputWhenClear(uint32_t id, uint64_t run);
  void inputSourceGone(uint32_t id, uint64_t run);
  bool serviceInputRelease();
  bool waitInputRelease(std::chrono::milliseconds timeout);
  bool inputReleasePending() const;

  // ---- Tests only (RACKBRIDGE_NO_DEVICE): a device-free fake client ----
  // fakeStart(rate, frames, maxFrames): true once the fake mode is on, then a start without a device unless the studio is
  // refused (M7 review fix: then status().error says so and nothing starts) (io_.prepare, a new generation published; instances may
  // publish banks), device "fake-device" (its stored trims applied), maximum buffer size max(maxFrames, frames). Until
  // fakeStop() every start the bridge makes (setInputsEnabled, retryInputs, restart, serviceRestart, setConfig, a
  // requestHardware) starts the fake again, with the inputs on while the latch is on, unless fakeRefuseInputs(true) (then
  // output-only, inputError "fake inputs refused"). fakeCycle(frames, raw): the fake IOProc, one IoCore::render from
  // the caller's thread, frames up to the maximum; raw (optional): each ES-8 input's raw sample for every frame, NaN
  // for one not delivered, read only while the fake's inputs are on; false (nothing rendered) once stopped.
  // fakeRewind(): one valid cycle, then one whose sample time went backwards (the io thread closes the epoch). Every
  // stop path (stopLocked) first waits for a fake cycle in flight and stops further ones (the device stop's
  // happens-before edge), then reclaims, as with the real client. fakeStop(): stop, and the fake mode ends.
  bool fakeStart(double rate, uint32_t bufferFrames, uint32_t maxFrames = 0);
  bool fakeCycle(int frames, const std::array<float, 4>* raw = nullptr);   // raw: the device's first four inputs
  bool fakeRewind();
  void fakeStop();
  // Task 15c fixes (Codex review of 43aee1c #2), tests only: status()'s cut-record read fails (a torn read) while on.
  void fakeCutRecordReadFails(bool on);
  void fakeRefuseInputs(bool refuse);
  uint32_t armTrimStats(int input) { return io_.armTrimStats(input); }
  bool disarmTrimStats(uint32_t arm) { return io_.disarmTrimStats(arm); }   // IoCore::disarmTrimStats
  TrimStatsRing& trimStats() { return io_.trimStats(); }
  uint32_t trimStatsOverruns() const { return io_.counters().trimStatsOverruns; }

  // Any non-real-time thread (they take the bridge's mutex: never from the io thread or a host render thread).
  StudioConfig config() const;
  // M7 Task 18 (design §5.2, v8 F4): the refused studio's recovery draft, ConfigStore::migratedDraft(config) under the
  // mutex: config.v2.json's v2 keys migrated when that backup reads, else the v2 defaults'. Nothing is saved or applied.
  StudioConfig migratedDraft() const;
  BridgeStatus status() const;
  std::vector<DeviceInfo> devices() const;  // cached; refreshed on kAudioHardwarePropertyDevices (empty with RACKBRIDGE_NO_DEVICE)

  // Any thread, lock-free.
  using Epoch = IoCore::Epoch;   // both 0 while not running; bufferFrames is for the UI and status, not deadlines
  Epoch epoch() const { return io_.epoch(); }
  uint32_t generation() const { return epoch().generation; }
  // M3: the output client's invalidation token (CoreAudioClient::invalidations()). It moves as the client's teardown
  // begins: on its control queue at a device loss or a sample-rate change, before that teardown blocks in
  // AudioDeviceStop, and long before main's event stops the bridge and moves generation(). The plug-in's Save records
  // it when the panel opens and compares it at its commit point. Any thread.
  uint32_t clientInvalidations() const { return client_.invalidations(); }
  int clockCount() const { return io_.clockCount(); }
  // The renderer's lease and clock revisions of an instance, as the io thread published them after its last drain
  // (0: no grant, no entry). The plug-in's OnIdle holds its settings until the first reports its grant and retries
  // ClockPorts until the second does (Tasks 13 and 15).
  uint32_t leaseRevision(uint32_t id) const { return io_.leaseRevision(id); }
  uint32_t clockRevision(uint32_t id) const { return io_.clockRevision(id); }
  // M7 Task 12d: IoCore::clockTally (the host line; one coherent snapshot, bounded).
  bool clockTally(uint32_t id, ClockTally& out) const { return io_.clockTally(id, out); }
  // The write head, from one read of the client's latest valid snapshot of the current generation: sampleTime is
  // frame 0 of the buffer our IOProc wrote last and frames that buffer's length (the HAL's count), so the next
  // cycle writes from sampleTime + frames. Device-sample deadlines are stamped from this alone (bridge_cli:
  // sampleTime + 2 * frames), never from epoch().bufferFrames, which a buffer-size listener republishes later
  // than the IOProc sees the new size. nullopt while stopped, before the first cycle, or when frames == 0.
  struct WriteHead { int64_t sampleTime; uint32_t frames; };
  std::optional<WriteHead> writeHead() const;
  // The identity of the latest IO cycle our IOProc published: generation and sampleTime from one bounded read of
  // the client's timing snapshot (no locks, no allocation). Two failure kinds, kept apart: readOk = false when the
  // seqlock read gave up (a write was in flight for every bounded spin; valid is false too); readOk && !valid when
  // the read succeeded but the snapshot is invalid (device stopped, no IOProc cycle yet since the start, or the
  // snapshot invalidated at a stop). Unlike writeHead() it does not require the snapshot's
  // generation to match the epoch: identity is identity. Any thread, including a host render thread; the
  // plug-in reads it ONCE per block, right after its epoch() load (block_producer.h).
  // Why it identifies Live's cycle: Live's plug-in call and our IOProc are two IOProcs of one device in one
  // process; the HAL runs them one after the other in each cycle (creation order, renderOrder), and our IOProc
  // writes the snapshot exactly once per cycle, at its entry. Read from Live's render call, it shows the previous
  // cycle in after-host order and the current one in before-host order: either way it changes exactly once per IO
  // cycle, so blocks with the same stamp belong to the same cycle. (Not the engine's rackbridge::CycleStamp, the
  // io thread's per-cycle record for the anchor.)
  // maxFrames comes from the same read: the device's maximum buffer size (TimingSnapshot::maxFrames, constant for a
  // start), the bound of the plug-in's cycle-offset guard; 0 when unknown (the read failed, no valid snapshot, or the
  // client could not query it).
  struct CycleStamp { bool readOk; bool valid; uint32_t generation; int64_t sampleTime; uint32_t maxFrames; };
  CycleStamp cycleStamp() const noexcept RB_NONBLOCKING;
  std::optional<int64_t> deviceSampleNow() const { return client_.deviceSampleNow(); }   // diagnostics only: lags the write head

  // ---- M7 phase D: Live's timeline (design §8.3) ----
  // Any thread, lock-free (a bounded seqlock read): the newest cycle of Live's device the timing tap published;
  // generation 0 while no tap runs. The plug-in's FrameLock reads it once per block.
  bool liveCycle(LiveCycle& out) const noexcept RB_NONBLOCKING { return liveAnchor_.tryRead(out); }
  // Any thread, lock-free: how the running engine's instances stamp their commands. foreign false: today's path
  // (sample stamps through the cycle identity, Live and the engine on one device); true: host time from Live's
  // timeline plus deltaNanos (design §8.4's Δ). Published by main before the epoch opens, read by the render thread
  // after its epoch() load: a value newer than the epoch it read belongs to a newer generation, whose commands the io
  // thread drops anyway.
  struct Timeline { bool foreign; int64_t deltaNanos; };
  Timeline timeline() const noexcept RB_NONBLOCKING {
    const int64_t d = foreignDelta_.load(std::memory_order_acquire);
    return d == kSameDevice ? Timeline{false, 0} : Timeline{true, d};
  }
  static constexpr int64_t kSameDevice = INT64_MIN;
  // Tests only (RACKBRIDGE_NO_DEVICE): the fake's CoreAudio devices (each start resolves the studio's device and Live's
  // device among them, by UID or by the name rule, as with hardware; an empty list keeps the single "fake-device"), and
  // the cycles a timing tap would publish (the caller is then the lock's writer; generation 0 invalidates).
  void fakeDevices(std::vector<DeviceInfo> devs);
  void fakeLiveCycle(const LiveCycle& c) { liveAnchor_.write(c); }
  // Review round 1, tests only: the rate the fake device opens at, when it moved after the start's preflight read (0: the
  // fakeStart rate); and a timing change (buffer or latency) of Live's device (liveDevice) or of the engine's, as the
  // client's or the tap's Running event reports one.
  void fakeRateAtOpen(double rate);
  // Task 15b: bufferFrames != 0 first moves that device's buffer to it (another client in this process, or Live on its own
  // device), as the event would announce.
  void fakeTimingChanged(bool liveDevice, uint32_t bufferFrames = 0);
  void fakeTapFailed();   // review round 2: the fake's tap is lost, through the handler a real tap's failure reaches
  // Gate F fixes (M2, Note 2), tests only: the refused start's listener on Live's device fired (its rate or buffer, as
  // fakeLatency left them), through the handler a real notification reaches with the listener's token. Nothing while no
  // refusal armed one.
  void fakeLiveDeviceChanged();
  // Review #2, tests only: Live's device reports `d` (as fakeLatency) from the moment the next refusal's listener is being
  // registered, with no notification (the change fell between the refusal's read and the registration). Once.
  void fakeLiveChangeBeforeWatch(const DeviceLatency& d);
  // Review #2, tests only: the retries the registration's read queued for main (a real one posts them to the main queue),
  // delivered now through the handler; how many there were.
  size_t fakeDeliverLiveRetryPosts();
  // Confirmation #1, tests only: the registered listener's callback fires and posts its event to main (queued with the
  // posts above, delivered by fakeDeliverLiveRetryPosts); nothing while no listener is registered.
  void fakeLiveListenerFires();
  // Confirmation #3, tests only: the next fake start finds Live's device (this UID) gone from the HAL after resolving it,
  // as a tap start on an unplugged device fails ("Live's device '<name>': device lost"); the cached device list keeps it
  // (the list's listener is still waiting for the mutex) until the next fakeDevices.
  void fakeUnplugDuringNextStart(const std::string& uid);
  // Review #3, tests only: the device object the refusal's listener is registered on; nullopt while none is.
  std::optional<AudioObjectID> fakeLiveWatch() const;
  void fakeLatency(const std::string& uid, const DeviceLatency& d);   // a fake device's HAL latencies (bufferFrames 0: the buffers)
  // Review round 2: the latencies a fake device reports once opened (a change between the preliminary alignment and the
  // listeners' installation); the next start recomputes its alignment from them, then keeps them as fakeLatency.
  void fakeLatencyAtOpen(const std::string& uid, const DeviceLatency& d);
  // Task 15b: likewise for the first `attempts` authoritative reads of the next start (Decision 31's two-attempt loop):
  // each such read finds the device at `d` (another client in this process changed it after the bridge's setting).
  // fakeLatencyAtOpen(uid, d) is fakeLatencyAtOpenFor(uid, d, 1).
  void fakeLatencyAtOpenFor(const std::string& uid, const DeviceLatency& d, int attempts);
  // Task 15b, tests only: the fake's BufferHal (requestBufferFrames) for a device UID honours a request (the device's
  // buffer becomes the size; its range 16-4096) unless a step is made to fail: the range query, the setter, the read-back,
  // or the read-back reporting `reports` instead. None clears it. fakeBufferSets: the setter's calls for that UID so far.
  void fakeBufferFailure(const std::string& uid, FakeBufferStep step, uint32_t reports = 0);
  int fakeBufferSets(const std::string& uid) const;
  // Tests only: the aggregate facts the fake reports for a device UID (absent: a plain device).
  void fakeAggregate(const std::string& uid, const AggregateFacts& facts);
  // Review round 1: the facts become `facts` after `afterReads` more reads (1: between the first read and the read after
  // the subscription; 2: between the check and the re-read before the epoch opens); and the watch's installation fails.
  void fakeAggregateChange(const std::string& uid, const AggregateFacts& facts, int afterReads);
  void fakeAggregateWatchFails(bool fails);
  // Phase D fixes (T14-5), tests only: a notification of the running engine's aggregate watch, through the real handler
  // (onAggregateEvent, with the watch's current token).
  void fakeAggregateEvent();
  // Phase D fixes B (Codex fixD #5), tests only: the sub-devices (UIDs) the fake's aggregate watch subscribed to.
  std::vector<std::string> fakeWatchedSubs() const;

private:
  Bridge();
  ~Bridge();   // never runs (shared() leaks the bridge); kept correct for completeness, nothing else uses it
  Bridge(const Bridge&) = delete;
  Bridge& operator=(const Bridge&) = delete;
  void startLocked(bool retried = false);   // retried: the one retry after the rate moved during the start (review round 1)
  void stopLocked();
  void cleanupStoppedLocked();              // after the client stopped (or never started): every io-owned object back to main
  void applyReservationsLocked();
  // M7 (design §6.2): a new table from config_.studio: a new epoch, the registry re-sized and the old claims re-taken
  // by name in instance order (a claim whose name the new studio does not have, or now reserves, is dropped; a
  // reserved one counts as an eviction), then the reservations.
  void rebuildStudioLocked();
  std::string deviceInputNameLocked(int input) const;   // the port the instances' device's input n (1-based) carries; "" none
  void applyInputTrimsLocked();             // M4: the config's trims for the running device into the io core
  bool runningLocked() const;               // the client runs, or the fake does
  bool inputsOnLocked() const;              // the running client (or the fake) reads the ES-8 inputs
  void fakeStartLocked(bool retried = false);   // tests: the fake device's start (fakeStart's parameters)
  // Review round 1: "config: <rule>" when the studio's rate rule refuses `rate` on that device, else "".
  std::string rateRuleErrorLocked(const std::string& device, const DeviceInfo& dev, double rate) const;
  std::vector<int> moduleChannelsLocked(const StudioModule& m) const;   // review round 1: every channel a module writes
  // Review round 1: the output latency the stop's silence wait uses (IoCore::setOutputTiming): the slowest written stream.
  uint32_t flushLatencyLocked(const std::string& device, AudioDeviceID dev, const DeviceTiming& t) const;
  void tapFailedLocked(ClientState st, const std::string& err);   // review round 2: a lost or failed tap
  DeviceTiming timingLocked() const;        // the client's, or the fake's (frames, rate, no latency)
  uint64_t roundTripFramesLocked() const;
  bool serviceInputReleaseLocked();         // one step of the input release (above); true when nothing is pending
  void dropInputReleaseLocked();            // discard it: the hold is already gone (a stop); the measurement hold goes back
  void onClientEvent(uint32_t token, ClientState st, const std::string& err);   // main thread, posted by onStateChange
  void onTapEvent(uint32_t token, ClientState st, const std::string& err);      // M7: the timing tap's, likewise
  void onAggregateEvent(uint32_t token);                                         // M7: an aggregate property changed
  // M7 (design §8.6): the engine device's aggregate facts against the studio; false with error_ set. Fills the notices.
  bool checkAggregateLocked(const std::string& device, const std::string& name, const AggregateFacts& facts);
  // Review round 1 (design §8.6): the facts (HAL, or the fake's), the gate (watch first, then the authoritative read
  // and the check) and the re-read before the epoch opens.
  AggregateFacts readAggregateLocked(const DeviceInfo& dev);
  bool aggregateGateLocked(const std::string& device, const DeviceInfo& dev, AggregateFacts& facts);
  bool revalidateAggregateLocked(const std::string& device, const DeviceInfo& dev, const AggregateFacts& checked);
  static void handleTapEvent(void* ctx);
  // Gate F fixes (M2, Note 2): a start the alignment refused (alignLocked's budget: Live's block size and rate are its
  // inputs) is tried again when Live's device's rate or buffer size changes, once per change, by restartEngineLocked (the
  // restart path, with its record: cause "rate" or "buffer", Live's device, the change), never on the audio thread and
  // never in a loop: a listener on Live's device for those two properties posts to main; the change is judged against the
  // facts the refusal read (liveRetryChange), and a retry refused again arms afresh at the new facts. Armed by the start
  // paths after such a refusal; disarmed by every start attempt and every stop (a detach, Restart audio, a new studio).
  // Review #2: the listener is registered first, then Live's rate and buffer are read again; a change since the refusal's
  // read queues one retry (postLiveRetryLocked), so a change before the registration is never lost. Review #3: the
  // registration follows Live's device by UID whenever the device list changes (reconcileLiveRetryLocked): retired while
  // it is absent, registered again (and read again) on its new object when it comes back.
  void armLiveRetryLocked(const DeviceInfo& live, const DeviceLatency& refusedAt);
  void disarmLiveRetryLocked();
  void watchLiveRetryLocked();     // register on liveRetry_->live.id, then the authoritative read
  void unwatchLiveRetryLocked();   // the listener removed (the refusal stays armed)
  void reconcileLiveRetryLocked();
  void postLiveRetryLocked(uint32_t token);
  void onLiveRetryEvent(uint32_t token);   // main thread
  static void handleLiveRetryEvent(void* ctx);
  void onDevicesChanged();                 // main thread: the device list moved (review #3)
  static void handleDevicesEvent(void* ctx);
  bool readLiveLatencyLocked(const DeviceInfo& live, DeviceLatency& out);   // the HAL's (or the fake's) latencies of Live's device
  // M7: a CoreAudio device by UID, else (no UID) by the name rule with exactly one match (devices_; with hardware the
  // list is refreshed once when nothing matches). nullopt when it is not there.
  std::optional<DeviceInfo> findDeviceLocked(const std::string& uid, const std::string& name);
  // M7: Live's device for this start (design §4.1's rules, a missing UID recorded); false with error_ set.
  bool resolveLiveLocked(const DeviceInfo& engineDevice, std::optional<DeviceInfo>& live);
  // M7 phase D (design §8.4): a foreign engine's alignment from both devices' latencies: commonDelay, Δ (deviceTrimMs
  // of `device` included), the budget (false with error_ "<name> buffer too large for Live's block") and the residuals.
  bool alignLocked(const std::string& device, const std::string& deviceName, const DeviceLatency& dev, const DeviceLatency& live);
  // Phase D fixes (T11-4, T13-2, T14-3): one mechanism for every device notification of a running engine. The facts a
  // start checked are kept (the alignment's latency pair, the aggregate's facts); a notification re-reads them and
  // restarts the engine only on a difference (unreadable facts count as one: the start then says why).
  bool readLatencyPairLocked(const DeviceInfo& dev, const DeviceInfo& live, DeviceLatency& devLat, DeviceLatency& liveLat);
  // Task 15c (GD-3): which fact changed (latencyChange), the event's own device compared first (Live's for a tap event);
  // `device` names it. An unreadable pair is cause `unreadable` (the caller names it), detail "unreadable".
  FactChange foreignTimingChangedLocked(bool liveFirst, std::string& device);
  // Task 15b: the buffer size config.json asks for the engine's device id (deviceBufferFrames), if any; and that request
  // through the HAL's BufferHal for the device (or the fake's): requestBufferFrames' text, "" when it took.
  std::optional<uint32_t> requestedBufferLocked(const std::string& device) const;
  std::string requestBufferLocked(const DeviceInfo& dev, uint32_t frames);
  // The notice of a same-device engine whose id has an entry (Live sets its device's buffer in its process).
  void bufferNoticeLocked(const std::string& device, const DeviceInfo& dev);
  BufferHal fakeBufferHalLocked(const std::string& uid);   // tests: the fake device's buffer (fakeBufferFailure)
  uint32_t fakeBufferLocked(const std::string& uid) const;    // tests: a fake device's buffer: its fakeLatency record's, else
                                                              // the engine's (fakeFrames_) or Live's (liveTiming_)
  void setFakeBufferLocked(const std::string& uid, uint32_t frames);
  std::string aggregateChangedLocked();   // Task 15c (GD-3): the fact that changed (aggregateChange), "" when none
  // Task 15c (GD-3): the attempt recorded before a restart (restarts_), then its outcome once its start returned; and the
  // restart itself (stop; start while wanted) between the two. The engine device's name for an attempt (the running one,
  // else the studio's).
  uint32_t beginRestartLocked(const std::string& cause, const std::string& device, const std::string& detail);
  void endRestartLocked(uint32_t attempt);
  void restartEngineLocked(const std::string& cause, const std::string& device, const std::string& detail);
  std::string engineDeviceNameLocked() const;
  SubDeviceIdentities watchedSubsLocked() const;   // phase D fixes B, C: the aggregate watch's (or the fake's) sub-devices
  static void handleClientEvent(void* ctx);

  mutable std::mutex mutex_;                // registry, config, slot bookkeeping, status fields
  bool noDevice_{false};                    // RACKBRIDGE_NO_DEVICE=1: never open (or enumerate) hardware: smoke tests, auval
  ConfigStore store_{ConfigStore::defaultDir()};
  HardwareLock lock_{HardwareLock::defaultDir()};
  StudioConfig config_;
  PortRegistry registry_;
  std::shared_ptr<const StudioPortResolver> ports_;   // M7: under mutex_ (rebuildStudioLocked), read by ports()
  std::atomic<uint32_t> studioEpoch_{0};
  uint32_t nextInstanceSeq_{1};                       // M7: the process-wide instance sequence (attach), under mutex_
  CoreAudioClient client_;
  IoCore io_;                               // slots, rings, renderer, anchor, epoch: see io_core.h for its threads
  std::array<bool, kMaxInstances> wantsHardware_{};   // per slot, under mutex_: that slot's instance called requestHardware
  int wantHardware_{0};                     // instances that called requestHardware and are still attached
  std::atomic<uint32_t> startToken_{0};     // bumped before every start and by every stop; the client callback captures its value at installation
  std::optional<ClientState> effectiveState_;   // DeviceLost / Error kept for status after the resources are cleaned up; cleared by every start attempt and every stop
  std::shared_ptr<std::atomic<bool>> lifeline_{std::make_shared<std::atomic<bool>>(true)};   // main-thread blocks check it before touching *this
  std::string deviceName_, error_, warning_;
  double sampleRate_{0};                    // the running device's nominal rate (0 while stopped), for status
  std::vector<DeviceInfo> devices_;
  uint32_t evicted_{0};
  std::optional<Eviction> lastEviction_;
  std::atomic<uint32_t> pushFailures_{0};
  mutable CutRecord cutRecordSeen_;         // Task 15c: status()'s last good cut record (under mutex_; zeroed at every prepare())
  bool fakeCutRecordTorn_{false};           // tests: every cut-record read meets a publication (fakeCutRecordReadFails)
  std::vector<RestartAttempt> restarts_;    // Task 15c (GD-3): the newest kRestartsKept attempts (under mutex_)
  uint32_t restartSeq_{0};                  // the last attempt's number
  // M4: the trim run's input hold and its pending release (under mutex_).
  struct InputHold {
    uint32_t instanceId{0};
    uint64_t run{0};
    uint32_t generation{0};
    int input{0};
    bool releasing{false};      // releaseInputWhenClear() came: the bridge's cleanup
    bool sourceGone{false};     // the reference no longer drives its output
    bool detached{false};       // the instance left (its retirement may still be unacknowledged)
    uint64_t fenceLeft{0};      // round-trip frames still to fence once the source is gone
    bool fencePosted{false};
    uint32_t fence{0};
  };
  std::optional<InputHold> inputHold_;
  // The run that last called holdInput() under the current measurement hold (voice 0); reset when tryBeginCalibration()
  // grants the hold (under mutex_), except to its holder asking again while that run's input hold is live. releaseInputWhenClear() with no hold on record gives the measurement hold back only
  // for this run.
  std::optional<uint64_t> measurementRun_;
  // Tests only: the fake client (fakeStart). fakeRunning_ is written under both mutex_ and fakeIo_, read under either.
  std::mutex fakeIo_;
  bool fakeRunning_{false};
  bool fakeMode_{false};                    // under mutex_: between fakeStart() and fakeStop(), startLocked() starts the fake
  bool fakeRefuseInputs_{false};            // under mutex_
  bool fakeInputsOn_{false};                // written under both mutexes like fakeRunning_
  std::string fakeInputSkipped_;            // Task 16: the fake device's plan's first left-out input (status().inputSkipped)
  uint32_t fakeGeneration_{0x40000000};
  uint32_t fakeFrames_{0};
  uint32_t fakeMaxFrames_{0};
  std::array<std::vector<float>, InputBlock::kInputs> fakeIn_;
  double fakeRate_{0.0};
  double fakeOpenedRate_{0.0};             // review round 1 (fakeRateAtOpen)
  std::map<std::string, DeviceLatency> fakeLatencies_;   // review round 1 (fakeLatency), by UID
  // Review round 2 (fakeLatencyAtOpen), by UID; Task 15b: with the authoritative reads it still applies to.
  std::map<std::string, std::pair<DeviceLatency, int>> fakeLatencyAtOpen_;
  struct FakeBufferFault {
    FakeBufferStep step{FakeBufferStep::None};
    uint32_t reports{0};
  };
  std::map<std::string, FakeBufferFault> fakeBufferFaults_;   // Task 15b (fakeBufferFailure), by UID
  std::map<std::string, int> fakeBufferSets_;                 // Task 15b: the fake setter's calls, by UID
  int64_t fakeSample_{0};
  std::vector<std::vector<float>> fakeBuf_;
  std::vector<float*> fakePtrs_;
  std::unique_ptr<InputCapture> capture_;   // created in the constructor (disabled with RACKBRIDGE_NO_DEVICE), never null
  std::optional<CalibrationHold> calibration_;   // under mutex_
  bool inputsEnabled_{false};               // M4: the enable latch, under mutex_
  std::string deviceUid_;                   // M4: the running device's UID, under mutex_
  AudioDeviceID engineDevice_{kAudioObjectUnknown};   // review round 1: the running engine's device (flushLatencyLocked)
  void* devicesListener_{nullptr};          // the block and its queue (bridge.mm), removed in the destructor
  // M7 phase D: Live's timeline. The tap writes liveAnchor_ while it runs (main invalidates it when stopped);
  // foreignDelta_ is kSameDevice unless the running engine is foreign.
  LiveAnchorLock liveAnchor_;
  std::unique_ptr<TimingTap> tap_{std::make_unique<TimingTap>(liveAnchor_)};
  bool tapRunning_{false};                  // under mutex_
  std::atomic<uint32_t> tapToken_{0};       // like startToken_, for the tap's events
  // Gate F fixes (M2, Note 2): the refused start's retry (armLiveRetryLocked): Live's device and the facts the refusal
  // read (under mutex_), the listener's token (moved by every disarm) and its block, queue and device (bridge.mm).
  struct LiveRetry {
    DeviceInfo live;
    DeviceLatency refusedAt;
  };
  std::optional<LiveRetry> liveRetry_;
  std::atomic<uint32_t> liveRetryToken_{0};
  void* liveRetryListener_{nullptr};
  bool liveRetryWatching_{false};                    // the listener is registered on liveRetry_->live.id
  std::optional<DeviceLatency> fakeLiveChangeBeforeWatch_;   // tests (fakeLiveChangeBeforeWatch)
  std::vector<uint32_t> fakeLiveRetryPosts_;                 // tests: the retries queued for main
  std::string fakeUnplugDuringStart_;                        // tests (fakeUnplugDuringNextStart)
  std::optional<std::vector<DeviceInfo>> fakeHalDevices_;    // tests: the HAL's list while the cache lags behind it
  std::atomic<int64_t> foreignDelta_{kSameDevice};
  std::string liveDeviceName_, liveError_;  // under mutex_
  DeviceTiming liveTiming_{};               // under mutex_: the tap's timing at the start (the fake's: Live's rate, 256 frames)
  bool foreign_{false};                     // under mutex_: the running engine is foreign
  int64_t delta_{0}, commonDelay_{0};       // under mutex_: the running foreign engine's alignment (alignLocked)
  int liveBlocksHeld_{0};
  std::vector<std::string> residuals_;
  // M7 (design §8.6): the running engine's aggregate notices and the watch that restarts it on a change.
  std::vector<std::string> deviceNotices_;
  // Phase D fixes: under mutex_, the running engine's checked facts (cleared by cleanupStoppedLocked).
  std::optional<DeviceInfo> engineInfo_, liveInfo_;   // its device and Live's, as the start resolved them
  DeviceLatency alignedDev_, alignedLive_;            // the latency pair alignLocked last accepted
  AggregateFacts checkedAggregate_;                   // the facts checkAggregateLocked last accepted
  SubDeviceIdentities fakeWatchedSubs_;               // tests: the sub-devices the fake's watch subscribed to
  std::unique_ptr<AggregateWatch> aggregateWatch_{std::make_unique<AggregateWatch>()};
  std::atomic<uint32_t> aggregateToken_{0};
  std::map<std::string, AggregateFacts> fakeAggregates_;   // under mutex_ (tests)
  struct FakeAggregateNext { AggregateFacts facts; int reads; };
  std::map<std::string, FakeAggregateNext> fakeAggregateNext_;   // review round 1 (fakeAggregateChange)
  bool fakeAggregateWatchFails_{false};                         // review round 1 (fakeAggregateWatchFails)
};

}  // namespace rackbridge::bridge
