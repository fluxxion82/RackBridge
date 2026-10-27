#pragma once
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/bridge/coreaudio_client.h"
#include "rackbridge/command.h"
#include "rackbridge/cycle_anchor.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/port_registry.h"
#include "rackbridge/renderer.h"
#include "rackbridge/spsc_ring.h"

namespace rackbridge::bridge {

enum class RenderOrder : uint8_t { Unknown = 0, AfterHost, BeforeHost };   // where our IOProc runs in the cycle relative to Live's
const char* renderOrderName(RenderOrder o);   // "unknown", "after-host", "before-host"
const char* clientStateName(ClientState s);   // "stopped", "running", "lost", "error"

// A claim the bridge released because a reservation took its port (es5Enabled changed): the UI says
// "your port was reserved for ES-5 data".
struct Eviction {
  PortId port;
  uint32_t instanceId{0};
  std::string label;
  std::string reason;   // the reservation that won, e.g. "ES-5 data"
};

struct BridgeStatus {
  ClientState state{ClientState::Stopped};   // Error also when the bridge itself could not start (lock, device lookup, map)
  std::string deviceName;                    // the device in use, else the configured name
  std::string error;
  double sampleRate{0};                      // 0 while not running
  uint32_t bufferFrames{0};                  // 0 while not running
  uint32_t generation{0};                    // 0 while not running
  int instances{0};                          // attached (live) instances
  uint32_t clockOwner{0};
  RenderOrder renderOrder{RenderOrder::Unknown};
  uint32_t late{0}, lateAnchors{0}, dropped{0}, overloads{0}, badCycles{0}, pushFailures{0}, zombies{0};
  uint64_t cycles{0};                        // IOProc cycles of the client (cumulative)
  uint32_t rejected{0};                      // ClockPorts commands refused on the io thread (aliased or invalid ports)
  uint32_t evicted{0};                       // claims released by a reservation since the process started
  std::optional<Eviction> lastEviction;
};

// Rule for a device map built from the config: every mapped ES-8 output on its own channel inside the device's
// output count, and ES-8 out 7 mapped when the ES-5 is enabled. Empty when valid, else the reason.
std::string hardwareMapError(const HardwareMap& m, uint32_t deviceOutputs);
// A ClockPorts command is valid when it has no unknown flag bits, every flagged port is a real port and the
// flagged ports are pairwise distinct. Ports whose flag is clear are ignored: PortId{} is es8.out1, never
// "no port". flags == 0 (release) is always valid. io-thread safe (no allocation).
bool clockPortsValid(const Command& c) noexcept;

using RenderRing = SpscRing<Command, 1024>;
using ControlRing = SpscRing<Command, 256>;

// One bridge per host process (leaked singleton). Threads: see each section. The io-thread path (render() and
// everything it calls) neither allocates, locks, logs nor touches Objective-C.
class Bridge {
public:
  static constexpr int kMaxInstances = 16;
  static constexpr size_t kRenderRingCapacity = 1023;   // usable capacity: the io thread drains at most this per cycle
  static constexpr size_t kControlRingCapacity = 255;
  // A reference to a Bridge that is never destroyed: no HAL call may run from a static destructor (it can hang
  // the host on quit). Reads RACKBRIDGE_NO_DEVICE and RACKBRIDGE_CONFIG_DIR once, at the first call.
  static Bridge& shared();

  // Main thread.
  uint32_t attach();                        // unique id, never reused: (sequence << 4) | slot; 0 if no slot is free. Opens no hardware.
  void requestHardware(uint32_t id);        // first real-time block seen: start the device unless RACKBRIDGE_NO_DEVICE
  void detach(uint32_t id);                 // releases ports, retires the slot through the io thread, frees it
  RenderRing& renderRing(uint32_t id) { assert(id != 0); return slots_[id & 15].render; }     // push from that instance's render thread only
  ControlRing& controlRing(uint32_t id) { assert(id != 0); return slots_[id & 15].control; }  // push from the main thread only
  void setSuspended(uint32_t id, bool on) { if (id != 0) slots_[id & 15].suspended.store(on, std::memory_order_relaxed); }   // any thread; id 0 is inert
  void countPushFailure(uint32_t) { pushFailures_.fetch_add(1, std::memory_order_relaxed); }
  template <typename F> auto withRegistry(F&& f) { std::lock_guard<std::mutex> g(mutex_); return f(registry_); }
  StudioConfig config() const;
  void setConfig(const StudioConfig& c);    // save; stop; remap; start
  void restart();                           // stop; start on the configured device
  BridgeStatus status() const;
  std::vector<DeviceInfo> devices() const;  // cached; refreshed on kAudioHardwarePropertyDevices (empty with RACKBRIDGE_NO_DEVICE)

  // Any thread, lock-free.
  struct Epoch { uint32_t generation; uint32_t bufferFrames; };   // both 0 while not running; bufferFrames is for the UI and status, not deadlines
  Epoch epoch() const { const uint64_t e = epoch_.load(std::memory_order_acquire); return Epoch{uint32_t(e >> 32), uint32_t(e)}; }
  uint32_t generation() const { return epoch().generation; }
  uint32_t clockOwner() const { return renderer_.clockOwner(); }
  // The write head, from one read of the client's latest valid snapshot of the current generation: sampleTime is
  // frame 0 of the buffer our IOProc wrote last and frames that buffer's length (the HAL's count), so the next
  // cycle writes from sampleTime + frames. Device-sample deadlines are stamped from this alone (bridge_cli:
  // sampleTime + 2 * frames), never from epoch().bufferFrames, which a buffer-size listener republishes later
  // than the IOProc sees the new size. nullopt while stopped, before the first cycle, or when frames == 0.
  struct WriteHead { int64_t sampleTime; uint32_t frames; };
  std::optional<WriteHead> writeHead() const;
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
  void render(const CycleInfo& cycle, float* const* chans, int nChans);       // io thread
  static void handleClientEvent(void* ctx);

  enum class Phase : uint32_t { Live = 0, Retiring, Retired };
  // id and phase live in one 64-bit word ((phase << 32) | id) so that the io thread observes both with a single
  // load and main changes both with a single store.
  struct Slot {
    std::atomic<uint64_t> state{0};       // id 0 = free. The io thread touches a slot only while id != 0 and phase is Live or Retiring.
    std::atomic<bool> suspended{false};   // host deactivated the instance or renders offline: the io thread keeps its clock stopped
    bool wantsHardware{false};            // main thread, under mutex_: this instance called requestHardware
    RenderRing render;
    ControlRing control;
    static uint64_t pack(Phase p, uint32_t id) { return (uint64_t(p) << 32) | id; }
    static uint32_t idOf(uint64_t st) { return uint32_t(st); }
    static Phase phaseOf(uint64_t st) { return Phase(st >> 32); }
  };
  Slot* liveSlotLocked(uint32_t id);

  mutable std::mutex mutex_;                // registry, config, slot bookkeeping, status fields
  bool noDevice_{false};                    // RACKBRIDGE_NO_DEVICE=1: never open (or enumerate) hardware: smoke tests, auval
  ConfigStore store_{ConfigStore::defaultDir()};
  HardwareLock lock_{ConfigStore::defaultDir()};
  StudioConfig config_;
  PortRegistry registry_;
  CoreAudioClient client_;
  Renderer renderer_;                       // io thread while running; main thread only while stopped
  CycleAnchor anchor_;                      // io thread while running; main thread only while stopped
  std::array<Slot, kMaxInstances> slots_;
  uint32_t nextSeq_{1};
  int wantHardware_{0};                     // instances that called requestHardware and are still attached
  std::atomic<uint32_t> startToken_{0};     // bumped before every start and by every stop; the client callback captures its value at installation
  std::optional<ClientState> effectiveState_;   // DeviceLost / Error kept for status after the resources are cleaned up
  std::shared_ptr<std::atomic<bool>> lifeline_{std::make_shared<std::atomic<bool>>(true)};   // main-thread blocks check it before touching *this
  std::string deviceName_, error_;
  std::vector<DeviceInfo> devices_;
  uint32_t evicted_{0};
  std::optional<Eviction> lastEviction_;
  std::atomic<uint64_t> epoch_{0};          // (generation << 32) | bufferFrames: one load is coherent
  // Copied at start so the io thread reads no mutex.
  std::atomic<int> trimFrames_{0};
  std::atomic<uint64_t> ioRateBits_{0};     // the device's nominal rate (double bits)
  std::atomic<uint32_t> ioSafetyOffset_{0}, ioOutputLatency_{0};
  std::atomic<uint64_t> silencePresentedNanos_{0};   // io thread sets it on the first cycle that took the silence branch
  std::atomic<uint8_t> renderOrder_{0};
  std::atomic<uint32_t> pushFailures_{0}, zombies_{0}, unanchored_{0}, rejected_{0};
  void* devicesListener_{nullptr};          // the block and its queue (bridge.mm), removed in the destructor
};

}  // namespace rackbridge::bridge
