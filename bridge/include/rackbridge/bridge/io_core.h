#pragma once
// The bridge's io-thread core: the instance slots (state words, rings, suspended flags), the renderer, the cycle
// anchor, the epoch word and the io-side counters, with render() as the IOProc body. Plain C++ (no CoreAudio type
// beyond CycleInfo), so it runs under test and TSan with fake cycles; Bridge owns one and keeps the device, the
// config, the registry and the lock.
//
// Threads:
//  - io thread (the consumer role while a device runs): render() only.
//  - producers: renderRing(id) from that instance's render thread, controlRing(id) from the main thread;
//    setSuspended() from any thread.
//  - main thread (the caller serialises these; Bridge holds its mutex): allocate(), isLive(), retire(), release(),
//    prepare(), reclaim(), setOutputTiming(), publishEpoch(), republishBufferFrames(), setSilenced().
//  - any thread: the read-only accessors (epoch(), clockCount(), leaseRevision(), clockRevision(), renderOrder(),
//    silencePresentedNanos(), counters(), liveInstances(), restartRequested()).
// While render() may run (between the device start and its stop), the main thread calls only retire(),
// setOutputTiming(), publishEpoch(), republishBufferFrames(), setSilenced() and the accessors. prepare(), release() and reclaim() touch the
// renderer and the anchor, so they run only while no render() can run: before the device starts, after it stopped
// (the device stop is the happens-before edge that hands the consumer role back to main).
//
// The epoch word: main publishes it (publishEpoch() at a start and a stop, republishBufferFrames() on a buffer-size
// change), with one documented exception: the io thread closes it (stores generation 0) when it sees an unexpected
// sample-time rewind (render(), step 1). It never opens one. republishBufferFrames() changes the word only while
// its generation is still the one main read, so a buffer-size republish cannot reopen an epoch the io thread closed.
//
// Sample-time rewind (an IO restart we did not trigger: a valid cycle whose outputSample is below the last valid
// cycle's; the ordinary buffer-size change does not rewind, measured in Task 12): the old timeline's levels,
// deadlines, clock and liveness window are meaningless on the new one, so the io thread drops all of it at once,
// raises restartRequested() and then closes the epoch (producers stop pushing; an observer of the closed epoch sees the request). Main (Bridge::serviceRestart(), polled
// from the plug-in's OnIdle and the CLI's status loop) then restarts: stop, new generation, instances re-send their
// configuration. reclaim() and prepare() clear the request.
//
// The render ring's ClockConfig is authoritative; ClockPorts only bootstraps. The two rings of a slot are not
// ordered against each other across cycles: main builds a ClockPorts (the claim) with the rate and pulse width it
// read from the parameters at that moment, while the render thread sends a ClockConfig whenever they change and
// records it as sent (BlockProducer::configSent()). A ClockPorts drained after a newer ClockConfig would restore the
// old values, and nothing would resend the newer ones. So every slot caches the rate and pulse width of the latest
// ClockConfig drained from its render ring (of the current epoch's generation, whether or not its clock entry exists, whether or not it
// could be anchored), and a ClockPorts drained from the control ring while that cache is valid takes the cached
// values in place of its own. Without a cached ClockConfig (the bootstrap: the claim arrives before the first
// block's ClockConfig) the ClockPorts keeps its own values. The cache belongs to the consumer (the io thread while
// running, main while stopped) and is cleared by prepare(), reclaim(), release() and a retirement (the io thread's
// acknowledgement, and freeSlot()).
//
// `SetLease` is a control command like `ClockPorts`: it applies at the cycle's first sample (design §9, §14). The
// plug-in pushes it before the registry release of the ports that leave the lease and after the claims of the ports
// that join it, then its `ClockPorts`, and its settings only once `leaseRevision(id)` reports the grant.
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include "rackbridge/bridge/cycle_info.h"
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/command.h"
#include "rackbridge/cycle_anchor.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/renderer.h"
#include "rackbridge/spsc_ring.h"

namespace rackbridge::bridge {

enum class RenderOrder : uint8_t { Unknown = 0, AfterHost, BeforeHost };   // where our IOProc runs in the cycle relative to Live's
const char* renderOrderName(RenderOrder o);   // "unknown", "after-host", "before-host"

// A ClockPorts command is valid when it has no unknown flag bits, every flagged port is a real port and the
// flagged ports are pairwise distinct. Ports whose flag is clear are ignored: PortId{} is es8.out1, never
// "no port". flags == 0 (release) is always valid. io-thread safe.
bool clockPortsValid(const Command& c) noexcept RB_NONBLOCKING;

using RenderRing = SpscRing<Command, 1024>;
using ControlRing = SpscRing<Command, 256>;

// The instance-id sequence: 28 bits (the slot index rides in the low 4 bits of an id), starting at 1. Past
// 2^28 - 1 it wraps to 1, never to 0, so an id is never 0 (ids repeat only after 2^28 attaches).
constexpr uint32_t kInstanceSequenceMask = 0x0FFFFFFFu;
constexpr uint32_t nextInstanceSequence(uint32_t seq) noexcept {
  const uint32_t n = (seq + 1) & kInstanceSequenceMask;
  return n == 0 ? 1 : n;
}

class IoCore {
public:
  static constexpr int kMaxInstances = 16;
  // Per slot and cycle, the io thread pops at most this many commands from each ring, so a producer that
  // refills continuously cannot hold the cycle: the bound is the ring's usable capacity (one full ring).
  static constexpr size_t kControlDrainPerCycle = ControlRing::kCapacity;
  static constexpr size_t kRenderDrainPerCycle = RenderRing::kCapacity;
  static_assert(kControlDrainPerCycle >= 1 && kControlDrainPerCycle <= ControlRing::kCapacity, "control drain bound vs ring");
  static_assert(kRenderDrainPerCycle >= 1 && kRenderDrainPerCycle <= RenderRing::kCapacity, "render drain bound vs ring");
  static_assert((kMaxInstances & (kMaxInstances - 1)) == 0 && kMaxInstances <= 16, "the slot index rides in the id's low 4 bits");
  static_assert(Renderer::kMaxClocks == kMaxInstances, "one clock entry per slot: a live instance always finds a free one");

  struct Epoch { uint32_t generation; uint32_t bufferFrames; };   // both 0 while not running

  // Every counter counts since the last prepare() (the last device start), except rewinds (lifetime) and zombies
  // (cleared by reclaim()).
  struct Counters {
    uint32_t late{0}, lateAnchors{0}, dropped{0};   // the renderer's (Renderer::Stats)
    uint32_t unanchored{0};   // hostNanos commands with no cycle to map onto (no cycle yet, too old, or after an invalid cycle)
    uint32_t rejected{0};     // ClockPorts refused by clockPortsValid()
    uint32_t refused{0};      // ClockPorts the renderer refused: a flagged port already drives another instance's clock (Renderer::Stats::refused)
    uint32_t fenced{0};       // SetCv/SetGate/ClockPorts the leases refuse; routine after every new grant (Renderer::Stats::fenced)
    uint32_t mismatched{0};   // commands whose instanceId is not the id of the slot they were pushed to (a stale or wrong id)
    uint32_t zombies{0};      // slots detached without the io thread's acknowledgement, until the next reclaim()
    uint32_t rewinds{0};      // valid cycles whose outputSample went below the last valid one (timeline resets; lifetime, never reset)
    // Commands a rewind cycle popped and discarded (the epoch is closed for its drain). Commands already queued in
    // the renderer are dropped by its reset() too, but the renderer does not report how many.
    uint32_t rewindDropped{0};
    uint64_t drained{0};      // commands popped from every ring since the last prepare() (diagnostics, tests)
  };

  struct StartParams {
    double sampleRate{48000.0};   // the device's nominal rate
    HardwareMap map{};
    int trimFrames{0};            // device frames added to every render-ring command's due sample
  };

  // How long main waits for the io thread to acknowledge a retirement: three IO cycles, at least 100 ms
  // (a 4096-frame buffer at 44.1 kHz is a 93 ms cycle).
  static std::chrono::nanoseconds retireTimeout(uint32_t bufferFrames, double sampleRate);

  IoCore();
  IoCore(const IoCore&) = delete;
  IoCore& operator=(const IoCore&) = delete;

  // ---- io thread ----
  // 0. Rewind: a valid cycle whose outputSample is below the last valid cycle's (lastValidOutputSample, kept here;
  //    invalid cycles neither trigger nor update it) resets the renderer (every level low, every pending command
  //    dropped: this cycle renders zeros), resets the anchor, closes the epoch (generation 0: this cycle's drain and
  //    every later one drops what it pops), sets restartRequested() and counts rewinds (rewindDropped for the drain).
  // 1. The anchor: a cycle with valid timestamps feeds it; one with synthesised timestamps resets it, so a block
  //    rendered in that cycle is never mapped onto an older cycle.
  // 2. Every slot: Retiring -> drop both rings and the instance, acknowledge (Retired). Live -> the control ring,
  //    then the render ring, each at most k*DrainPerCycle commands. A command whose instanceId is not the slot's
  //    id is dropped (mismatched); one of another generation, or any while the epoch is 0, is dropped; an invalid
  //    ClockPorts is rejected. A control-ring SetCv flagged kSetCvCalibration (M3's calibration level) is discarded
  //    while the slot is suspended, when its stamp (portMask) is not the slot's suspension count (a suspension
  //    since main stamped it, lifted or not), and when its invalidationStamp is not the slot's
  //    calibrationInvalidations() (an abort since main stamped it), all read at that pop. Control commands apply at the cycle's first sample,
  //    and so does every ClockConfig (anchored or not, never queued: an older queued one could otherwise land after a newer one;
  //    configuration is not timing-critical). Other render commands stamped with hostNanos map to anchor +
  //    cycleOffset (unanchored when there is no cycle to map onto); every other render command then gets
  //    + trimFrames (saturating; an overflow lands beyond 2^53 and the renderer drops it). A Transport with
  //    hostNanos publishes renderOrder. `Silence` applies at drain time like `ClockConfig`
  //    (`renderer_.silenceInstance(id)`), never queued: the render thread pushes it on the first block after a
  //    suspension, so a gate pushed before the suspension and still pending is dropped before that block's
  //    commands. After both drains the slot publishes its leaseRevision() and clockRevision(). A suspended slot
  //    (its flag read after both drains, so a Transport or a gate pushed after a lift is never held): its pending
  //    Transports become stops, a stop now, then `silenceInstance` (its gates low, its deadlines dropped, its CVs
  //    held).
  // 3. Render. 4. The first silenced buffer with valid timestamps sets silencePresentedNanos() (once).
  void render(const CycleInfo& cycle, float* const* chans, int nChans) noexcept RB_NONBLOCKING;

  // ---- producers ----
  // Producers stamp Command::instanceId with their own id. Id 0 (a failed attach) is never valid: debug builds
  // assert; release builds return an inert ring that is permanently full (every push fails, nothing is consumed).
  RenderRing& renderRing(uint32_t id) noexcept;
  ControlRing& controlRing(uint32_t id) noexcept;
  void setSuspended(uint32_t id, bool on) noexcept;   // any thread; id 0 is inert; a seq_cst store (suspension_gate.h);
                                                       // `on` first counts one more suspension (suspensions(), M3)

  // ---- any thread ----
  Epoch epoch() const noexcept { const uint64_t e = epoch_.load(std::memory_order_acquire); return Epoch{uint32_t(e >> 32), uint32_t(e)}; }
  int clockCount() const noexcept { return renderer_.clockCount(); }   // live clock entries
  // For the plug-in's main thread: the renderer's lease for this instance (Renderer::leaseRevision), published after
  // each drain; 0 without one. Likewise the revision of the last ClockPorts its clock entry accepted
  // (Renderer::clockRevision); 0 without an entry.
  // Id 0 (a failed attach) and a stale id (its slot was freed or reused under another id) read 0.
  uint32_t leaseRevision(uint32_t id) const noexcept {
    const Slot& s = slots_[slotIndex(id)];
    if (id == 0 || idOf(s.state.load(std::memory_order_acquire)) != id) return 0;
    return s.leaseRevision.load(std::memory_order_relaxed);
  }
  uint32_t clockRevision(uint32_t id) const noexcept {
    const Slot& s = slots_[slotIndex(id)];
    if (id == 0 || idOf(s.state.load(std::memory_order_acquire)) != id) return 0;
    return s.clockRevision.load(std::memory_order_relaxed);
  }
  // For the plug-in's main thread (M3): the slot's suspension flag as setSuspended() left it (relaxed); false for
  // id 0 and a stale id. A calibration run is refused, and ended, while it reads true: the io thread discards a
  // calibration level popped for a suspended slot (render(), 2.).
  bool suspended(uint32_t id) const noexcept {
    const Slot& s = slots_[slotIndex(id)];
    if (id == 0 || idOf(s.state.load(std::memory_order_acquire)) != id) return false;
    return s.suspended.load(std::memory_order_relaxed);
  }
  // For the plug-in's main thread (M3): how many times setSuspended(id, true) was called for the slot (it counts
  // before it stores the flag, seq_cst); 0 for id 0 and a stale id. Main stamps a calibration level with it
  // (Command::portMask, low 16 bits) before it checks the run, and the io thread discards a level whose stamp is not
  // the count at its pop: a suspension shorter than an io cycle, lifted before the drain, still ends the level.
  uint32_t suspensions(uint32_t id) const noexcept {
    const Slot& s = slots_[slotIndex(id)];
    if (id == 0 || idOf(s.state.load(std::memory_order_acquire)) != id) return 0;
    return s.suspensions.load(std::memory_order_acquire);
  }
  // For the plug-in's main thread (M3): how many times main invalidated the slot's queued calibration levels
  // (invalidateCalibrationLevels()); 0 for id 0 and a stale id. Main stamps a calibration level with it
  // (Command::invalidationStamp) and the io thread discards one whose stamp is not the count at its pop.
  uint32_t calibrationInvalidations(uint32_t id) const noexcept {
    const Slot& s = slots_[slotIndex(id)];
    if (id == 0 || idOf(s.state.load(std::memory_order_acquire)) != id) return 0;
    return s.calibrationInvalidations.load(std::memory_order_acquire);
  }
  RenderOrder renderOrder() const noexcept { return RenderOrder(renderOrder_.load(std::memory_order_relaxed)); }
  uint64_t silencePresentedNanos() const noexcept { return silencePresentedNanos_.load(std::memory_order_acquire); }
  Counters counters() const noexcept;
  int liveInstances() const noexcept;   // slots whose phase is Live
  // The io thread saw a rewind and closed the epoch: main must restart (Bridge::serviceRestart()). Cleared by
  // prepare() and reclaim(), so any stop satisfies it.
  bool restartRequested() const noexcept { return restartRequested_.load(std::memory_order_acquire); }

  // ---- main thread ----
  uint32_t allocate();                   // a free slot: unique id ((sequence << 4) | slot), Live; 0 when none is free
  bool isLive(uint32_t id) const;        // id != 0 and its slot is Live under exactly this id
  // While render() runs: mark the slot Retiring and wait up to `timeout` (1 ms polls) for the io thread to
  // acknowledge; then clear its rings and free it (true). No acknowledgement: the slot stays a zombie, never
  // reused until reclaim() (false, zombies + 1). Ignores an id that is not live.
  bool retire(uint32_t id, std::chrono::nanoseconds timeout);
  void release(uint32_t id);             // no render() runs: main is the consumer; drops the instance and frees the slot at once
  void prepare(const StartParams& p);    // no render() runs: fresh renderer, anchor, rings, trim, rate; silence and order reset
  void reclaim();                        // no render() runs (after a stop or a failed start): epoch 0, everything io-owned reset, zombies freed
  void setOutputTiming(uint32_t safetyOffset, uint32_t outputLatency);   // for the silence timestamp
  void publishEpoch(uint32_t generation, uint32_t bufferFrames);         // (0, 0) = stopped: producers stop pushing
  // A buffer-size change: sets bufferFrames only while the epoch's generation is still `generation` (!= 0); false
  // (nothing changes) when it is not, e.g. the io thread closed the epoch after a rewind.
  bool republishBufferFrames(uint32_t generation, uint32_t bufferFrames);
  void setSilenced(bool on) noexcept { renderer_.setSilenced(on); }
  // M3, a calibration run's abort, first (before the worker is joined): every calibration level of the instance
  // already on its control ring is dropped at its pop, whatever its generation, revision and suspension stamp say,
  // and nothing clears the ring from here (the io thread stays its only consumer). A level stamped after this call
  // carries the new count and lands. One seq_cst RMW on the slot's count (the instance's main role is its only
  // writer; the AUv2's off-main disposal reaches it under the plug-in's lifeline mutex, and an RMW loses no bump
  // even unserialised); never reset, not by prepare(), reclaim() or a freed slot, so an old stamp cannot match again.
  // Id 0 is inert; a stale id bumps the count of the slot its low bits name, which only discards more (the slot's
  // live instance, if any, re-reads the count for every level it stamps). Callable while render() runs.
  void invalidateCalibrationLevels(uint32_t id) noexcept;
  // Tests and diagnostics: whether the slot of `id` (its low bits; that id may already be gone) holds a cached
  // ClockConfig. The cache is consumer-owned: call only while no render() runs, or once the io thread acknowledged
  // the slot's retirement (the acknowledgement's acq_rel CAS publishes its clear).
  bool configCached(uint32_t id) const noexcept { return slots_[slotIndex(id)].configCached; }

private:
  enum class Phase : uint32_t { Live = 0, Retiring, Retired };
  // id and phase live in one 64-bit word ((phase << 32) | id) so that the io thread observes both with a single
  // load and main changes both with a single store.
  struct Slot {
    std::atomic<uint64_t> state{0};       // id 0 = free. The io thread touches a slot only while id != 0 and phase is Live or Retiring.
    std::atomic<uint32_t> suspensions{0}; // M3: setSuspended(id, true) calls, ever (never reset: only compared for change)
    std::atomic<uint32_t> calibrationInvalidations{0};   // M3: invalidateCalibrationLevels() calls, ever (never reset)
    std::atomic<bool> suspended{false};   // host deactivated the instance or renders offline: the io thread keeps its clock stopped
    RenderRing render;
    ControlRing control;
    // The latest ClockConfig drained from `render` (see the header comment). Consumer-owned, like the rings' tails.
    bool configCached{false};
    ClockRate cachedRate{ClockRate::Ppqn24};
    double cachedPulseWidthMs{5.0};
    // The renderer's lease and clock revisions for this slot's instance, published by the io thread after each
    // drain; zeroed by freeSlot(), prepare() and reclaim() (the renderer reset behind them dropped every grant and entry).
    std::atomic<uint32_t> leaseRevision{0}, clockRevision{0};
  };
  static constexpr uint64_t pack(Phase p, uint32_t id) noexcept { return (uint64_t(p) << 32) | id; }
  static constexpr uint32_t idOf(uint64_t st) noexcept { return uint32_t(st); }
  static constexpr Phase phaseOf(uint64_t st) noexcept { return Phase(st >> 32); }
  static constexpr size_t slotIndex(uint32_t id) noexcept { return size_t(id) & size_t(kMaxInstances - 1); }
  void freeSlot(Slot& s);                // main, once no consumer touches the slot
  static void clearConfigCache(Slot& s) noexcept RB_NONBLOCKING { s.configCached = false; }

  Renderer renderer_;                    // io thread while running; main thread only while stopped
  CycleAnchor anchor_;                   // io thread while running; main thread only while stopped
  int64_t lastValidSample_{0};           // the last valid cycle's outputSample; io thread while running, main while stopped
  bool haveLastValid_{false};            // lastValidSample_ is set (any int64 is a legal sample)
  std::array<Slot, kMaxInstances> slots_;
  RenderRing inertRender_;               // permanently full: what id 0 gets in release builds
  ControlRing inertControl_;
  uint32_t nextSeq_{1};                  // main
  std::atomic<uint64_t> epoch_{0};       // (generation << 32) | bufferFrames: one load is coherent
  // Copied at start so the io thread reads no mutex.
  std::atomic<int> trimFrames_{0};
  std::atomic<uint64_t> rateBits_{0};    // the device's nominal rate (double bits)
  std::atomic<uint32_t> safetyOffset_{0}, outputLatency_{0};
  std::atomic<uint64_t> silencePresentedNanos_{0};   // set by the first cycle that took the silence branch with valid timestamps
  std::atomic<uint8_t> renderOrder_{0};
  std::atomic<uint32_t> zombies_{0}, unanchored_{0}, rejected_{0}, mismatched_{0};
  std::atomic<uint32_t> rewinds_{0}, rewindDropped_{0};
  std::atomic<bool> restartRequested_{false};   // set by the io thread on a rewind; cleared by prepare() and reclaim()
  std::atomic<uint64_t> drained_{0};
};

}  // namespace rackbridge::bridge
