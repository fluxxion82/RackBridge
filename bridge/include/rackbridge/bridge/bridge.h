#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/bridge/coreaudio_client.h"
#include "rackbridge/bridge/input_capture.h"
#include "rackbridge/bridge/io_core.h"   // RenderRing, ControlRing, RenderOrder, renderOrderName, clockPortsValid
#include "rackbridge/command.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/port_registry.h"

namespace rackbridge::bridge {

const char* clientStateName(ClientState s);   // "stopped", "running", "lost", "error"

// A claim the bridge released because a reservation took its port (es5Enabled changed): the UI says
// "your port was reserved for ES-5 data".
struct Eviction {
  PortId port;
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
// The trim a start applies, in device frames: config trimMs clamped to [-kMaxTrimMs, kMaxTrimMs], NaN or inf as 0.
int startTrimFrames(double trimMs, double sampleRate);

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
  uint32_t attach();                        // unique id ((sequence << 4) | slot, never 0); repeats only after 2^28 attaches; 0 if no slot is free. Opens no hardware.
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
  // Main thread (M3): a calibration run's abort calls invalidateCalibrationLevels(id) first, before it joins the
  // worker; every calibration level of the instance still on its control ring is then dropped at the io thread's
  // pop. Main stamps each level it pushes with calibrationInvalidations(id) (Command::invalidationStamp), next to
  // the suspension stamp (portMask). Id 0 is inert and reads 0. IoCore::invalidateCalibrationLevels says why.
  void invalidateCalibrationLevels(uint32_t id) { io_.invalidateCalibrationLevels(id); }
  uint32_t calibrationInvalidations(uint32_t id) const { return io_.calibrationInvalidations(id); }
  void countPushFailure(uint32_t) { pushFailures_.fetch_add(1, std::memory_order_relaxed); }   // any thread
  template <typename F> auto withRegistry(F&& f) { std::lock_guard<std::mutex> g(mutex_); return f(registry_); }
  void setConfig(const StudioConfig& c);    // save (a failed save keeps the new settings for this session); stop; remap; start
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
  // true and its hold updated. detach() gives back a hold its instance still has. endCalibration() of an id that
  // holds nothing does nothing.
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

  // Any non-real-time thread (they take the bridge's mutex: never from the io thread or a host render thread).
  StudioConfig config() const;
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

private:
  Bridge();
  ~Bridge();   // never runs (shared() leaks the bridge); kept correct for completeness, nothing else uses it
  Bridge(const Bridge&) = delete;
  Bridge& operator=(const Bridge&) = delete;
  void startLocked();
  void stopLocked();
  void cleanupStoppedLocked();              // after the client stopped (or never started): every io-owned object back to main
  void applyReservationsLocked();
  void onClientEvent(uint32_t token, ClientState st, const std::string& err);   // main thread, posted by onStateChange
  static void handleClientEvent(void* ctx);

  mutable std::mutex mutex_;                // registry, config, slot bookkeeping, status fields
  bool noDevice_{false};                    // RACKBRIDGE_NO_DEVICE=1: never open (or enumerate) hardware: smoke tests, auval
  ConfigStore store_{ConfigStore::defaultDir()};
  HardwareLock lock_{HardwareLock::defaultDir()};
  StudioConfig config_;
  PortRegistry registry_;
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
  std::unique_ptr<InputCapture> capture_;   // created in the constructor (disabled with RACKBRIDGE_NO_DEVICE), never null
  std::optional<CalibrationHold> calibration_;   // under mutex_
  void* devicesListener_{nullptr};          // the block and its queue (bridge.mm), removed in the destructor
};

}  // namespace rackbridge::bridge
