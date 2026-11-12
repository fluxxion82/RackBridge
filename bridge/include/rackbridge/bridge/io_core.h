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
//
// M4, the inputs (design §4, §5, §7). render() takes the cycle's InputBlock (runIoCycle's raw ES-8 inputs, in the
// client's scratch) and, for each delivered input, in order: the trim-run statistics of the armed input (raw), the
// trim applied in place (V = gain x sample + offset; setInputTrim(), untrimmed 10 V per full scale), the meter (peak
// |V| held for kMeterHoldSeconds, mean V of the cycle, a clip count of the cycles with a raw sample at
// kTrimClipFraction). The volts go to the renderer with
// the delivered and held masks (the holds below). A cycle whose client runs with inputs on and
// delivers fewer than the mapped ones counts one inputLost; replaced non-finite samples count in nonFinite, and an input
// that had one is marked in RouteInputs::nonFinite for the cycle (M5: its Input envelopes read low; routes read the 0 V).
// Route banks: two buffers per slot. publishRoutes() (main) copies a bank into the buffer the io thread does not use and
// pushes a SetRoutes naming it; only one publication is in flight per slot (Busy until the io thread acknowledged the
// last). The io thread, at that SetRoutes' drain: of the epoch's generation, it hands the buffer to the renderer
// (Renderer::setRoutes) and makes it the active one; of another generation it drops it; either way it then acknowledges
// the sequence (release), after which main may write the other buffer. prepare(), reclaim() and freeSlot() forget the
// slot's banks (the renderer behind them was reset or dropped the instance) and settle the acknowledgement. M6, the
// fading removal (Codex gate 2 #2): each SetRoutes drained (taken or dropped) gets a deadline, the frames rendered before
// its cycle plus a route fade's (kRouteFadeMs) plus one; after each render the io thread publishes the newest sequence
// whose deadline passed (routeFadeSettled()), so main retires a switched-off route only once the renderer has faded it,
// however late the io thread took its bank and however soon the next bank followed. Two pending entries per slot: the
// front one's deadline is fixed and a newer sequence replaces the second (a delay, never a shortening), so a stream of
// banks never starves the first. prepare(), reclaim() and freeSlot() settle every sequence (nothing is left to fade). Every
// cycle, after the drains, the renderer holds a suspended slot's routes (holdRoutes); after the render each ES-8
// output whose routed value clamped counts one more clip, and the slot's route clip bits are or-ed into a sticky word
// its own instance takes (takeRouteClips()). Then the io thread publishes the meters and the clip counts in one
// seqlock write (readInputs()): a non-consuming read, so any number of instances' editors read the same values; a
// reader that wants "clipped since I last looked" compares the counts with its own last snapshot of the same
// generation (counts restart at every device start, with the generation).
//
// Holds, io-acknowledged (design §5, §7): a held input's routes (a trim run's input) and a held output's routes (a
// calibrating voice's pitch output) fade to zero over kRouteFadeMs. Main changes them with setInputHeld(),
// setOutputHeld() or holdFence(); each change takes a ticket (a 24-bit sequence, the fence frames, the two masks). M7
// (design §6.4): the publication is a seqlock of plain atomic words (a version, the sequence, the fence, the 32-bit input
// mask, the two words of the output PortSet), written under holdsMutex_ (any thread but the io thread) and read by the
// io thread with a bounded retry (a torn read renders the cycle with the last good one: a delay, never a shortening).
// The io thread reads the publication once per cycle (the bounded seqlock read), before the inputs, and renders the whole cycle with its masks. Each
// sequence it sees gets a deadline: the frames rendered before its first cycle, plus the fade's frames, plus its fence
// frames; the io thread acknowledges the latest sequence once it has rendered past every deadline it has seen (the
// largest). A fence published over by another change before the io thread saw it is not lost: every change carries
// the unseen word's fence frames as a max (holdSeenPub_: the last sequence the io thread saw). holdSettled(ticket) is
// then true: every route the change silenced is at zero, and has been for the fence's
// frames. A later change (another caller's mask update, a release with no fence) can delay an acknowledgement, never
// shorten an outstanding fence (Codex round 3 #2). prepare() and reclaim() clear every hold, every fence (an unseen
// one included: resetHolds(), Codex round 5) and every deadline.
// Changes faster than the fade (batch B, rev5): each seen sequence waits in a small FIFO with its deadline (the running
// maximum, so deadlines never decrease along it); after each render the io thread acknowledges the newest entry whose
// deadline has passed, so a steady stream of changes never starves an earlier ticket. A full FIFO merges the new sequence
// into its last entry (that entry's sequence is then acknowledged later: a delay, never a shortening); the front entry's
// deadline is fixed, so the FIFO drains and every ticket settles within a bounded time.
// A ticket taken before a reset (resetHolds() in prepare() or reclaim(); also one taken while stopped) never reads
// settled afterwards (batch B, rev5): its run ended with the start or stop and its hold was cleared. resetHolds()
// records its own sequence (holdBase_) and holdSettled() accepts only tickets after it; see holdSettled() for the
// interleavings.
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include "rackbridge/bridge/cycle_info.h"
#include "rackbridge/bridge/mod_publication.h"
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/command.h"
#include "rackbridge/cycle_anchor.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/input_trim.h"
#include "rackbridge/renderer.h"
#include "rackbridge/routes.h"
#include "rackbridge/spsc_ring.h"
#include "rackbridge/timeline_filter.h"

namespace rackbridge::bridge {

enum class RenderOrder : uint8_t { Unknown = 0, AfterHost, BeforeHost };   // where our IOProc runs in the cycle relative to Live's
const char* renderOrderName(RenderOrder o);   // "unknown", "after-host", "before-host"

// A ClockPorts command is valid when it has no unknown flag bits, every flagged port is a real port and the
// flagged ports are pairwise distinct. Ports whose flag is clear are ignored, whatever they hold (PortId{} is "no port",
// kNoPortOrdinal, since Task 6). flags == 0 (release) is always valid. io-thread safe.
bool clockPortsValid(const Command& c) noexcept RB_NONBLOCKING;

// M7 (design §8.4, alignment.h): drained every destination cycle; it holds kMaxLiveBlocksHeld held blocks at the
// enforced budget (kHeldCommandsPerBlock) twice over, and an unheld instance's 27 blocks at the per-block maximum.
using RenderRing = SpscRing<Command, 2048>;
static_assert(RenderRing::kCapacity + 1 >= 2 * size_t(kMaxLiveBlocksHeld) * kHeldCommandsPerBlock,
              "the render ring holds the budget's blocks");
using ControlRing = SpscRing<Command, 256>;

// M4: one ES-8 input's meter, as the io thread last published it (readInputs()).
inline constexpr double kMeterHoldSeconds = 0.3;   // a peak stands this long unless a larger one replaces it
struct InputMeter {
  float peakVolts{0.f};    // the largest |V| of the last kMeterHoldSeconds (or since the input was last delivered)
  float volts{0.f};        // the mean V of the last cycle that delivered it
  uint32_t clips{0};       // cycles with a raw sample at kTrimClipFraction, since the last device start
  bool delivered{false};   // the last cycle delivered it
  bool trimmed{false};     // a stored trim is applied (setInputTrim with trimmed = true)
};
// M4: the inputs' meters and the outputs' clip counts of one io cycle, published together (readInputs()).
// generation 0 is not a running timeline's: the blank snapshot prepare() and reclaim() publish (stopped, or a start
// before its first cycle) and every cycle after a rewind closed the epoch (until the restart). A reader ignores a
// generation-0 snapshot for "clipped since I last looked" (its counts are not comparable with any earlier snapshot).
struct InputsSnapshot {
  uint32_t generation{0};                    // the epoch's generation when published; 0: see above
  uint64_t cycle{0};                         // io cycles published since the last device start (0: none yet)
  std::array<InputMeter, kMaxDeviceInputs> in{};   // M7: per device-local input
  std::array<uint32_t, kMaxPorts> outputClips{};   // per output ordinal (M7): cycles whose routed value clamped, since the last start
  // M6: per output ordinal (M7), the volts at the cycle's last frame (Renderer::outputVolts: the trim undone); NaN for a
  // port not written as a level, and in the blank snapshot (nothing rendered since the start).
  std::array<float, kMaxPorts> outputVolts{noOutputVolts()};
  static constexpr std::array<float, kMaxPorts> noOutputVolts() {
    std::array<float, kMaxPorts> a{};
    for (float& v : a) v = std::numeric_limits<float>::quiet_NaN();
    return a;
  }
};
// The single-writer seqlock behind readInputs() (TimingSeqLock's pattern): the io thread writes once per cycle (main
// while no render runs: prepare(), reclaim()); any thread reads, bounded.
class InputsSeqLock {
public:
  void write(const InputsSnapshot& s) noexcept RB_NONBLOCKING;
  bool tryRead(InputsSnapshot& out, int maxSpins = 64) const noexcept RB_NONBLOCKING;
private:
  struct In {
    std::atomic<float> peak{0.f}, volts{0.f};
    std::atomic<uint32_t> clips{0};
    std::atomic<uint8_t> flags{0};   // bit 0 delivered, bit 1 trimmed
  };
  std::atomic<uint32_t> seq_{0};
  std::atomic<uint32_t> generation_{0};
  std::atomic<uint64_t> cycle_{0};
  std::array<In, kMaxDeviceInputs> in_{};
  std::array<std::atomic<uint32_t>, kMaxPorts> outClips_{};
  std::array<std::atomic<float>, kMaxPorts> outVolts_{};   // M6; M7: per output ordinal
};
// M4: the armed input's raw statistics of one cycle (the trim run's stream, armTrimStats()).
struct InputCycleStats {
  SampleStats raw;         // frames: the cycle's frames, delivered or not
  bool delivered{false};
  uint32_t arm{0};         // the armTrimStats() sequence it was recorded under: a consumer drops another arm's records
  uint32_t generation{0};  // the epoch's generation of the cycle (0 after a rewind): a consumer drops another start's records
};
using TrimStatsRing = SpscRing<InputCycleStats, 1024>;
// M4: publishRoutes()'s answer. Pushed: the io thread will take it at its next drain; Busy: the previous publication
// is not yet acknowledged (try again next tick); Stale: the bank's generation is 0 or not the epoch's (nothing pushed);
// Full: the control ring is full (nothing pushed); NotLive: id 0 or not attached.
enum class RoutePublish : uint8_t { Pushed, Busy, Stale, Full, NotLive };
const char* routePublishName(RoutePublish r);   // "pushed", "busy", "stale", "full", "notLive"

// M7 Task 15c (S12-B; Codex rounds 1 and 2 on v9.14: causal, not temporal; the io thread decides, the evaluator only
// counts). Every cut (kRenderDrainPerCycle's comment) is classified on the io thread where it is decided:
//  - eligible, a break of the destination device itself: DestinationBreak (the cycle's line restart came from the
//    timeline filter's sample-time-discontinuity rule, TimelineFilter::Restart::Break) and InvalidThenBreak (a cut in a
//    cycle without valid timestamps whose stretch ends, at the next valid cycle, in the break rule);
//  - failing: InvalidContinuous (the stretch ends with the samples on the advanced line, or in another restart rule),
//    InvalidTimeout (no valid cycle within the renderer's liveness window, 0.25 s of the device's frames, after the
//    instance's oldest undecided cut), ContinuousReanchor (a line restart by fast-down, step, a new start or a new rate:
//    continuous samples), PendingFull (the pending list could not take a DueHost command), Unplaceable (sampleAtHost
//    failed in a valid cycle without an anomaly) and OverBound (below).
// An eligible break is an event (`events`, cumulative: the newest event's id) that exists only in the cycle that decides it
// (the break's cycle; for InvalidThenBreak the deciding valid cycle, where the stretch's undecided cuts join it), counted
// when at least one cut is eligible in it. Within an event at most one cut per instance (slot) and at most the engine's
// live instances are eligible; any further cut attributed to it is OverBound, at once. A cut in a cycle without timestamps
// is undecided until the next valid cycle (or its timeout): its cut and its discards sit in the gauges undecidedCuts and
// undecidedDiscards and move, in the same publication, into the classified counters. A cut's discards are the DueHost
// commands it discarded as they were drained (counted in Counters::unanchored); the pending ones cutInstance removes are
// counted nowhere, as before.
enum class CutCause : uint8_t {
  DestinationBreak = 0, InvalidThenBreak, InvalidContinuous, InvalidTimeout, ContinuousReanchor, PendingFull, Unplaceable,
  OverBound
};
const char* cutCauseName(CutCause c);   // "destinationBreak", "invalidThenBreak", "invalidContinuous", ...
// The record main reads (IoCore::cutRecord): monotonic since this start except the two gauges (current values). Its
// identities, per publication: dropped() is BridgeStatus::dropped and cuts() is BridgeStatus::cuts.
struct CutRecord {
  uint32_t eligibleCuts{0}, eligibleDiscards{0}, events{0};
  uint32_t failingCuts{0}, failingDiscards{0};
  struct FailingBy {   // failing cuts by cause (their sum is failingCuts)
    uint32_t invalidContinuous{0}, invalidTimeout{0}, continuousReanchor{0}, pendingFull{0}, unplaceable{0}, overBound{0};
    bool operator==(const FailingBy& o) const noexcept {
      return invalidContinuous == o.invalidContinuous && invalidTimeout == o.invalidTimeout &&
             continuousReanchor == o.continuousReanchor && pendingFull == o.pendingFull && unplaceable == o.unplaceable &&
             overBound == o.overBound;
    }
  } failingBy;
  uint32_t overBound{0};         // cuts classified OverBound (also in failingBy)
  uint32_t unanchoredOther{0};   // Cycle-timebase commands sampleFor() could not place (no cycle yet, too old): no cut
  uint32_t cutFenced{0};         // DueHost commands dropped by the cut-generation fence
  uint32_t rendererDropped{0};   // the renderer's own drops (Renderer::Stats::dropped: a full list, a due sample out of range)
  uint32_t mismatched{0};        // commands whose instanceId was not their slot's
  uint32_t rewindDropped{0};     // commands a rewind cycle discarded
  uint32_t undecidedCuts{0}, undecidedDiscards{0};   // gauges: cuts (and their discards) awaiting the next valid cycle
  // Task 15c fixes (Codex confirmation of 4870de7 #1): cuts without timestamps (and their discards) the undecided table
  // had no room for (more distinct instances cut in one stretch than it holds): never classified, never merged into
  // another instance's entry; monotonic. Any increment makes Gate D's evidence incomplete.
  uint32_t untrackedCuts{0}, untrackedDiscards{0};
  uint32_t unanchored() const noexcept {
    return unanchoredOther + eligibleDiscards + failingDiscards + undecidedDiscards + untrackedDiscards;
  }
  uint32_t dropped() const noexcept { return rendererDropped + mismatched + rewindDropped + unanchored(); }
  uint32_t cuts() const noexcept { return eligibleCuts + failingCuts + undecidedCuts + untrackedCuts; }
  bool operator==(const CutRecord& o) const noexcept {
    return eligibleCuts == o.eligibleCuts && eligibleDiscards == o.eligibleDiscards && events == o.events &&
           failingCuts == o.failingCuts && failingDiscards == o.failingDiscards && failingBy == o.failingBy &&
           overBound == o.overBound && unanchoredOther == o.unanchoredOther && cutFenced == o.cutFenced &&
           rendererDropped == o.rendererDropped && mismatched == o.mismatched && rewindDropped == o.rewindDropped &&
           undecidedCuts == o.undecidedCuts && undecidedDiscards == o.undecidedDiscards &&
           untrackedCuts == o.untrackedCuts && untrackedDiscards == o.untrackedDiscards;
  }
  bool operator!=(const CutRecord& o) const noexcept { return !(*this == o); }
};
// A sequence lock over CutRecord (TimelineRecordLock's pattern, timeline_hold.h): one writer (the io thread once at the end
// of every render(); main while no render runs: prepare()), readers on any thread. read() is bounded: false, `out`
// untouched, after maxSpins reads that each met a publication in flight (the caller keeps its last record).
class CutRecordLock {
public:
  void publish(const CutRecord& r) noexcept RB_NONBLOCKING { publishSteps(r, [] {}); }
  // The publication with a step between its halves (tests read there). The writer's only.
  template <class Between>
  void publishSteps(const CutRecord& r, Between&& between) noexcept {
    std::array<uint32_t, kWords> w{};
    pack(r, w);
    const uint32_t v = seq_.load(std::memory_order_relaxed);
    seq_.store(v + 1, std::memory_order_relaxed);   // odd: a publication is in flight
    std::atomic_thread_fence(std::memory_order_release);
    for (size_t i = 0; i < kWords / 2; ++i) words_[i].store(w[i], std::memory_order_relaxed);
    between();
    for (size_t i = kWords / 2; i < kWords; ++i) words_[i].store(w[i], std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    seq_.store(v + 2, std::memory_order_relaxed);
  }
  bool read(CutRecord& out, int maxSpins = 64) const noexcept {
    for (int spin = 0; spin < maxSpins; ++spin) {
      const uint32_t a = seq_.load(std::memory_order_acquire);
      if (a & 1u) continue;
      std::array<uint32_t, kWords> w{};
      for (size_t i = 0; i < kWords; ++i) w[i] = words_[i].load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (seq_.load(std::memory_order_relaxed) != a) continue;
      out = unpack(w);
      return true;
    }
    return false;
  }

private:
  static constexpr size_t kWords = 21;
  static void pack(const CutRecord& r, std::array<uint32_t, kWords>& w) noexcept {
    w = {r.eligibleCuts, r.eligibleDiscards, r.events, r.failingCuts, r.failingDiscards, r.failingBy.invalidContinuous,
         r.failingBy.invalidTimeout, r.failingBy.continuousReanchor, r.failingBy.pendingFull, r.failingBy.unplaceable,
         r.failingBy.overBound, r.overBound, r.unanchoredOther, r.cutFenced, r.rendererDropped, r.mismatched,
         r.rewindDropped, r.undecidedCuts, r.undecidedDiscards, r.untrackedCuts, r.untrackedDiscards};
  }
  static CutRecord unpack(const std::array<uint32_t, kWords>& w) noexcept {
    CutRecord r;
    r.eligibleCuts = w[0];
    r.eligibleDiscards = w[1];
    r.events = w[2];
    r.failingCuts = w[3];
    r.failingDiscards = w[4];
    r.failingBy = CutRecord::FailingBy{w[5], w[6], w[7], w[8], w[9], w[10]};
    r.overBound = w[11];
    r.unanchoredOther = w[12];
    r.cutFenced = w[13];
    r.rendererDropped = w[14];
    r.mismatched = w[15];
    r.rewindDropped = w[16];
    r.undecidedCuts = w[17];
    r.undecidedDiscards = w[18];
    r.untrackedCuts = w[19];
    r.untrackedDiscards = w[20];
    return r;
  }
  std::atomic<uint32_t> seq_{0};
  std::array<std::atomic<uint32_t>, kWords> words_{};
};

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
  // Phase D fixes D, cut on anomaly (T12-2; Decision 60 residual (10)). A foreign engine's DueHost command is converted
  // with this device's filtered line in the cycle that drains it, and is never kept across what makes that conversion
  // inconsistent: an anomaly is a cycle without a valid anchor (synthesised timestamps) or one in which the filtered line
  // restarted (TimelineFilter::lines(): any re-anchor, a new start). In an anomaly cycle every instance with a DueHost
  // command drained or pending is cut; so is one whose DueHost command the line cannot place or the pending list cannot
  // take. A cut (render(), Renderer::cutInstance): its drained and pending DueHost commands are discarded (counted in
  // unanchored), the ports its discarded gate commands name and every gate it set go low, its pending Transports go (its
  // clock runs on from its last applied anchor, as through a timeline hold), and cuts(id) moves, from which its producers
  // learn it (a Silence, then a resync that states every configured gate low). No command survives a cut, so none can be
  // applied out of order or after the anomaly it predates; a note is cut, a gate is never left high. The same-device
  // path has no DueHost command: unchanged.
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
    uint32_t unanchored{0};   // hostNanos commands with no cycle to map onto (no cycle yet, too old, or after an invalid cycle;
                              // phase D fixes D: and DueHost commands discarded by a cut)
    uint32_t cuts{0};         // phase D fixes D: instances cut on an anomaly (render()), since this start
    uint32_t cutFenced{0};    // phase D fixes E: DueHost commands dropped for an older cut generation (stamped before a cut)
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
    uint32_t inputLost{0};    // M4: cycles with inputs on that delivered fewer ES-8 inputs than mapped
    uint32_t nonFinite{0};    // M4: input samples replaced by 0
    uint32_t trimStatsOverruns{0};   // M4: trim-run records dropped (the ring was full); reset by prepare() like the others
    // M7 v9 (Decision 60): this device's timeline filter (DueHost conversions), lifetime like rewinds: re-anchors after
    // a first cycle, and cycles whose stamp was more than kClampNanos off the filtered line.
    uint32_t timelineReanchors{0}, timelineOutliers{0};
  };

  struct StartParams {
    double sampleRate{48000.0};   // the device's nominal rate
    DeviceOutputTable table{};    // M7: what the renderer writes (deviceOutputTable(); v01OutputTable() for v0.1's shape)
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
  //    rendered in that cycle is never mapped onto an older cycle (phase D fixes D: a foreign engine's DueHost commands
  //    across such a cycle, or a restart of the filtered line, are cut: kRenderDrainPerCycle's comment).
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
  //    held). M7 Task 12a: then, when the slot's requested hold sequence (requestSuspendAck(), loaded before
  //    the drains) is not yet acknowledged and its render ring is empty, its pending Transports are dropped
  //    (Renderer::dropTransports) and the sequence is echoed (suspendAck()).
  // 3. Render. 4. The first silenced buffer with valid timestamps sets silencePresentedNanos() (once).
  void render(const CycleInfo& cycle, float* const* chans, int nChans) noexcept RB_NONBLOCKING;   // no inputs
  // M4: the same with the cycle's inputs (see "the inputs" above); input.chans are trimmed in place.
  void render(const CycleInfo& cycle, const InputBlock& input, float* const* chans, int nChans) noexcept RB_NONBLOCKING;

  // ---- producers ----
  // Producers stamp Command::instanceId with their own id. Id 0 (a failed attach) is never valid: debug builds
  // assert; release builds return an inert ring that is permanently full (every push fails, nothing is consumed).
  RenderRing& renderRing(uint32_t id) noexcept;
  ControlRing& controlRing(uint32_t id) noexcept;
  void setSuspended(uint32_t id, bool on) noexcept;   // any thread; id 0 is inert; a seq_cst store (suspension_gate.h);
                                                       // `on` first counts one more suspension (suspensions(), M3)
  // M7 Task 12a (Decision 28): a timeline hold's acknowledgement. The plug-in's render thread, after its
  // setSuspended(id, true) for a block held for Live's timeline, publishes the gate's hold sequence (a release store;
  // the gate's holdSequence(), suspension_gate.h) and lifts only once suspendAck(id) (acquire) reads it back. The io
  // thread loads the request before the slot's drains and echoes it after a cycle in which it saw the slot suspended,
  // ran the suspended handling (the stop, the silence, the routes' fade), found the render ring empty and dropped the
  // instance's pending Transports: every command the instance pushed before its hold is then drained and gone, and the
  // render thread pushes nothing until it lifts. reclaim() (main, the consumer while stopped: rings cleared, renderer
  // reset) echoes it too, so a stop releases a wait; freeSlot() zeroes both. Id 0 is inert and reads 0.
  // M7 Task 12c: setSuspended(id, true) for a block held for Live's timeline (the plug-in's render thread), with the hold's
  // request (requestSuspendAck's store) published first: the slot is marked a timeline hold, so the io thread keeps its
  // clock running until the renderer's liveness window (0.25 s since its last applied Transport) runs out (render(), 2.;
  // the owner's decision). setSuspended(id, true) (every other suspension: an offline render, a deactivation, the
  // watchdog) counts a stop request first and clears the mark; the io thread stops the clock in a suspended cycle while a
  // request is not yet covered by a stop it made, so no timeline hold and no lift, overlapping or later, takes one back.
  // A lift (setSuspended(id, false)) touches neither the requests nor the mark. Each call's flag store comes last and
  // the io thread loads the flag with acquire before the request count and the mark (render(), 2.).
  void suspendTimeline(uint32_t id, uint32_t seq) noexcept { suspendTimelineSteps(id, seq, [] {}); }
  // The two suspension calls with a step between their counts and their flag stores: tests run another thread's call
  // there (forced interleavings); setSuspended() and suspendTimeline() pass nothing.
  template <class Between>
  void setSuspendedSteps(uint32_t id, bool on, Between&& between) noexcept {
    if (id == 0) return;
    Slot& s = slots_[slotIndex(id)];
    if (on) {
      s.suspensions.fetch_add(1, std::memory_order_seq_cst);    // M3: counted first (suspensions())
      s.stopRequests.fetch_add(1, std::memory_order_seq_cst);   // M7 Task 12c: a stop owed until the io thread makes one
    }
    between();
    if (on) s.timelineHold.store(false, std::memory_order_seq_cst);
    s.suspended.store(on, std::memory_order_seq_cst);
  }
  template <class Between>
  void suspendTimelineSteps(uint32_t id, uint32_t seq, Between&& between) noexcept {
    if (id == 0) return;
    Slot& s = slots_[slotIndex(id)];
    s.ackWanted.store(seq, std::memory_order_release);   // the hold's request (Task 12a), published with the suspension
    s.suspensions.fetch_add(1, std::memory_order_seq_cst);
    between();
    s.timelineHold.store(true, std::memory_order_seq_cst);
    s.suspended.store(true, std::memory_order_seq_cst);
  }
  void requestSuspendAck(uint32_t id, uint32_t seq) noexcept {
    if (id != 0) slots_[slotIndex(id)].ackWanted.store(seq, std::memory_order_release);
  }
  uint32_t suspendAck(uint32_t id) const noexcept {
    return id != 0 ? slots_[slotIndex(id)].ackDone.load(std::memory_order_acquire) : 0;
  }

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
  // M7 Task 12d (the host line, for Step 12s), for main: the instance's clock events by cause (Renderer::clockTally), one
  // coherent snapshot published after each drain (one cycle behind) under the slot's sequence lock, the jump's phase step
  // as the double's bits. Bounded: false, `out` untouched, after maxSpins reads that each met a publication in flight (the
  // caller keeps its last value). Id 0 and a stale id read a zero tally.
  bool clockTally(uint32_t id, ClockTally& out, int maxSpins = 64) const noexcept {
    const Slot& s = slots_[slotIndex(id)];
    if (id == 0 || idOf(s.state.load(std::memory_order_acquire)) != id) { out = ClockTally{}; return true; }
    for (int spin = 0; spin < maxSpins; ++spin) {
      const uint32_t a = s.clockSeq.load(std::memory_order_acquire);
      if (a & 1u) continue;
      ClockTally t;
      t.starts = s.clockStarts.load(std::memory_order_relaxed);
      t.jumps = s.clockJumps.load(std::memory_order_relaxed);
      t.stops = s.clockStops.load(std::memory_order_relaxed);
      t.timeouts = s.clockTimeouts.load(std::memory_order_relaxed);
      const uint64_t bits = s.clockJumpBits.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (s.clockSeq.load(std::memory_order_relaxed) != a) continue;
      std::memcpy(&t.lastJumpBeats, &bits, sizeof bits);
      out = t;
      return true;
    }
    return false;
  }
  // The publication with a step between its first and second halves: tests read there (an interrupted publication);
  // render() and the stop pass nothing. The io thread's (or, stopped, main's) only.
  template <class Between>
  void publishClockTallySteps(uint32_t id, const ClockTally& t, Between&& between) noexcept {
    if (id != 0) publishClockTally(slots_[slotIndex(id)], t, between);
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
  // M4: the last published meters and clip counts. Any thread, any number of readers, nothing consumed; bounded
  // (false when every spin met a write in flight: keep the previous snapshot).
  bool readInputs(InputsSnapshot& out) const noexcept { return inputsLock_.tryRead(out); }
  // M4: bit i = route i of the instance's bank clamped an output since the last take; the instance itself is the only
  // taker of its slot's word. 0 for id 0 and a stale id. The bits are bank indices, not route ids: bits the previous bank
  // set before the io thread installed a new one stay in the word, so the first take after routesAcknowledged() may
  // name the previous bank's routes by the new bank's indices (one take; a taker that reordered its routes discards it).
  uint32_t takeRouteClips(uint32_t id) noexcept;
  // M5: the instance's LFO 1, LFO 2, Env 1 and Env 2 in volts, as the io thread rendered them at its last cycle's last
  // frame (Renderer::modValues: a Gate envelope reads its highest voice). False, `out` untouched, for id 0, a stale id, a
  // slot that is retiring (a zombie keeps its id and last values) or an instance the renderer holds no bank for, and for
  // a read that overlapped the instance's release, retirement or its slot's reuse (a seqlock tagged with the instance's
  // id, mod_publication.h, validated across the read). Any thread, nothing consumed; the four come from one cycle (a
  // read that meets a cycle's write retries, bounded: false when every try met one).
  bool modulatorVolts(uint32_t id, std::array<float, kLfos + kEnvelopes>& out) const noexcept;
  // M6: the same publication whole: the volts, each LFO's output phase, each envelope's linear position and stage
  // (Renderer::ModValues), for the editor's shape panels. Same rules and threads as modulatorVolts.
  bool modulatorFrame(uint32_t id, ModFrame& out) const noexcept;
  // M4: input 1..4's trim, applied from the next cycle (any thread; out of range is ignored). A gain or offset that is
  // not finite reads as untrimmed (kUntrimmedGain, 0). trimmed: only for the meter (a stored trim, or the default).
  void setInputTrim(int input, double gain, double offset, bool trimmed) noexcept;
  // M4, the holds (the class comment). Any thread. Out of range changes nothing but still returns a new ticket.
  uint32_t setInputHeld(int input, bool held) noexcept;   // input 1..kRouteInputs (device-local, M7): the routes reading it fade to zero
  uint32_t setOutputHeld(PortId out, bool held) noexcept; // M7: an output port: the routes reaching it fade to zero
  // No change; settles `frames` after the fade's. A value above kMaxFenceFrames (5.8 min at 48 kHz) is clamped to it:
  // a caller that needs more posts several, each after the previous settled (Bridge's release does).
  static constexpr uint32_t kMaxFenceFrames = 0xFFFFFFu;
  uint32_t holdFence(uint32_t frames) noexcept;
  // 24-bit sequences, compared modulo 2^24 (a ticket more than 2^23 changes old reads wrongly, as before). True once
  // the io thread acknowledged the ticket's sequence and the ticket was taken after the last reset (holdBase_).
  // Interleavings with a reset (resetHolds() runs on main while no render() runs; holdSettled() on any thread):
  //  - the ack is loaded first, then the base: an ack the io thread stored after a reset was stored after the device
  //    start that followed it, so its acquire makes that reset's base visible; a new ack is never read with an old base.
  //  - an old ack with a new base: an old ticket is refused (the base), a new one is not yet acknowledged.
  //  - an old ack with an old base: the whole read happened before the reset (a pre-reset answer).
  //  - a change racing the reset's CAS: before it, its ticket precedes the base and never settles (the reset dropped
  //    its masks and fence); after it (also between the CAS and the base store), its ticket follows the base and
  //    settles normally once the io thread rendered it.
  bool holdSettled(uint32_t ticket) const noexcept {
    const uint32_t ack = holdAck_.load(std::memory_order_acquire);
    const uint32_t base = holdBase_.load(std::memory_order_acquire);
    if (((ticket - base) & 0xFFFFFFu) - 1u >= 0x7FFFFFu) return false;   // at or before the last reset
    return ((ack - ticket) & 0xFFFFFFu) < 0x800000u;
  }
  // M7: bit i = device input i+1. Both getters take holdsMutex_ (review fix Opus Task 6 #6): main or any thread but the
  // io and render threads.
  uint32_t inputHeld() const noexcept;
  PortSet outputHeld() const noexcept;
  // M4, the trim run's stream (main arms and disarms; the run's worker is the ring's only consumer). Arming input 1..4
  // (0 disarms) makes the io thread push one record per cycle for that input, stamped with the arm's sequence, which
  // the call returns (every call takes a new one, never 0): what the ring still holds from an earlier arm carries
  // another sequence and is dropped by the consumer unread. Records that do not fit are dropped and counted. Each record
  // also carries the cycle's generation: an arm survives a restart (nothing resets it), so the consumer drops records of
  // another start by that stamp. disarmTrimStats(arm) disarms only while `arm` is still the current arm (true), so an
  // earlier run's late disarm cannot cut off a newer run's stream (batch B, rev7). Both are CAS loops on one word: any
  // thread may call them.
  uint32_t armTrimStats(int input) noexcept;
  bool disarmTrimStats(uint32_t arm) noexcept;
  TrimStatsRing& trimStats() noexcept { return trimStats_; }
  RenderOrder renderOrder() const noexcept { return RenderOrder(renderOrder_.load(std::memory_order_relaxed)); }
  uint64_t silencePresentedNanos() const noexcept { return silencePresentedNanos_.load(std::memory_order_acquire); }
  Counters counters() const noexcept;
  // M7 v9.2 (Decision 60): true once this device's timeline filter is ready (1 s of valid cycles since prepare()); the
  // timing tap publishes nothing before (Bridge wires it), so no DueHost stamp meets a filter still starting. Any thread.
  const std::atomic<bool>& timelineReadyFlag() const noexcept { return timelineReady_; }
  int liveInstances() const noexcept;   // slots whose phase is Live
  // The io thread saw a rewind and closed the epoch: main must restart (Bridge::serviceRestart()). Cleared by
  // prepare() and reclaim(), so any stop satisfies it.
  bool restartRequested() const noexcept { return restartRequested_.load(std::memory_order_acquire); }

  // ---- main thread ----
  uint32_t allocate();                   // a free slot: unique id ((sequence << 4) | slot), Live; 0 when none is free
  // M7 (design §8.2): the same with the caller's sequence (the bridge's one process-wide sequence, so ids stay unique
  // across engines); `seq` is never 0 (nextInstanceSequence).
  uint32_t allocate(uint32_t seq);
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
  // M4, main (the caller serialises it with prepare(), reclaim(), retire() and release(): Bridge holds its mutex, so an
  // off-main AUv2 disposal's reclaim never meets a publication): the instance's route bank, published as the class comment says. The bank should be normalised
  // (normaliseBank); its generation and revision are the ones its ports were claimed and granted under.
  // M6: `seq`, when given, receives the pushed bank's sequence (routeFadeSettled()); untouched unless Pushed.
  RoutePublish publishRoutes(uint32_t id, const RouteBank& bank, uint32_t* seq = nullptr) noexcept;
  // M6 (Codex gate 2 #2, the class comment): true once the bank of sequence `seq` (publishRoutes()) has been rendered for a
  // whole route fade since the io thread took it, or once the renderer let every bank go (a start, a stop, the slot
  // freed); an earlier sequence settles with a later one. True for id 0 and a stale id: nothing renders the instance.
  // Any thread; sequences compared modulo 2^32.
  bool routeFadeSettled(uint32_t id, uint32_t seq) const noexcept {
    const Slot& s = slots_[slotIndex(id)];
    if (id == 0 || idOf(s.state.load(std::memory_order_acquire)) != id) return true;
    return int32_t(s.routeFaded.load(std::memory_order_acquire) - seq) >= 0;
  }
  // Tests and diagnostics: the buffer the io thread uses for the slot of `id` (-1: none), and whether the last
  // publication was acknowledged. activeRoutes(): any thread; routesAcknowledged(): main (it reads main's own count).
  int activeRoutes(uint32_t id) const noexcept { return slots_[slotIndex(id)].routeActive.load(std::memory_order_acquire); }
  // M4: a slot left a zombie by retire()'s timeout whose retirement the io thread acknowledged since (the device
  // resumed): the instance is dropped from the renderer, its outputs no longer driven. False otherwise. Any thread.
  bool retirementAcknowledged(uint32_t id) const noexcept {
    const uint64_t st = slots_[slotIndex(id)].state.load(std::memory_order_acquire);
    return id != 0 && st == pack(Phase::Retired, id);
  }
  bool routesAcknowledged(uint32_t id) const noexcept {
    const Slot& s = slots_[slotIndex(id)];
    return s.routeAck.load(std::memory_order_acquire) == s.routePushed;
  }
  // Tests and diagnostics: whether the slot of `id` (its low bits; that id may already be gone) holds a cached
  // ClockConfig. The cache is consumer-owned: call only while no render() runs, or once the io thread acknowledged
  // the slot's retirement (the acknowledgement's acq_rel CAS publishes its clear).
  bool configCached(uint32_t id) const noexcept { return slots_[slotIndex(id)].configCached; }
  // Phase D fixes D: how often the io thread cut the instance of `id`'s slot (kRenderDrainPerCycle's comment); cumulative,
  // never reset. Any thread (the render thread compares it with the last value it acted on: BlockAssembler::Input::cuts).
  // Phase D fixes E: it is also the instance's cut generation. The render thread reads it once at the start of each block,
  // before any producer runs, and stamps every command of that block with it (Command::cutGeneration); the io thread drops
  // a DueHost command of an older generation (counted in cutFenced): one stamped before a cut and pushed after it (a
  // producer paused between its stamp and its push) never acts after the cut. The fences nest and cross: the engine
  // generation (Epoch, a restart) contains the cut generation (one instance, within one engine generation); the MIDI epoch
  // (the plug-in's input side) and a timeline hold's sequence (ackWanted/ackDone: a handshake, not a fence) are orthogonal.
  uint32_t cuts(uint32_t id) const noexcept RB_NONBLOCKING { return slots_[slotIndex(id)].cuts.load(std::memory_order_acquire); }
  // M7 Task 15c (S12-B; CutRecord): the io thread's coherent record of every cut by cause and every drop, published once at
  // the end of every render() (prepare() publishes a zero record). Any thread; bounded: false, `out` untouched, when every
  // read met a publication in flight (the caller keeps its last good record).
  bool cutRecord(CutRecord& out, int maxSpins = 64) const noexcept { return cutRecordLock_.read(out, maxSpins); }

private:
  enum class Phase : uint32_t { Live = 0, Retiring, Retired };
  // id and phase live in one 64-bit word ((phase << 32) | id) so that the io thread observes both with a single
  // load and main changes both with a single store.
  struct Slot {
    std::atomic<uint64_t> state{0};       // id 0 = free. The io thread touches a slot only while id != 0 and phase is Live or Retiring.
    std::atomic<uint32_t> suspensions{0}; // M3: setSuspended(id, true) calls, ever (never reset: only compared for change)
    std::atomic<uint32_t> calibrationInvalidations{0};   // M3: invalidateCalibrationLevels() calls, ever (never reset)
    std::atomic<bool> suspended{false};   // host deactivated the instance or renders offline: the io thread keeps its clock stopped
    // M7 Task 12a: the timeline hold sequence the render thread waits on (ackWanted, its store) and the io
    // thread's echo of it (ackDone; reclaim() and freeSlot() write it while no consumer runs).
    std::atomic<uint32_t> ackWanted{0}, ackDone{0};
    // Phase D fixes D: the cuts of this slot's instance (io thread: release, after the cut; never reset, so a reader
    // compares two reads). cuts(id) reads it.
    std::atomic<uint32_t> cuts{0};
    // M7 Task 12c: the newest suspension is a timeline hold (suspendTimeline sets it, setSuspended(id, true) clears it, a
    // lift leaves it); setSuspended(id, true)'s count (each owes the io thread a clock stop); the io thread's own: the
    // count its last stop covered (reclaim() and freeSlot() write it while no consumer runs).
    std::atomic<bool> timelineHold{false};
    std::atomic<uint32_t> stopRequests{0}, stopsMade{0};
    RenderRing render;
    ControlRing control;
    // The latest ClockConfig drained from `render` (see the header comment). Consumer-owned, like the rings' tails.
    bool configCached{false};
    ClockRate cachedRate{ClockRate::Ppqn24};
    double cachedPulseWidthMs{5.0};
    // The renderer's lease and clock revisions for this slot's instance, published by the io thread after each
    // drain; zeroed by freeSlot(), prepare() and reclaim() (the renderer reset behind them dropped every grant and entry).
    std::atomic<uint32_t> leaseRevision{0}, clockRevision{0};
    // M7 Task 12d: the clock tally under a sequence lock (odd while a publication is in flight; clockTally()).
    std::atomic<uint32_t> clockSeq{0};
    std::atomic<uint32_t> clockStarts{0}, clockJumps{0}, clockStops{0}, clockTimeouts{0};
    std::atomic<uint64_t> clockJumpBits{0};   // the double's bits: any in-domain phase step, no conversion
    // M4: the route banks (the class comment). routePushed: main's sequence; routeAck: the io thread's last
    // acknowledged sequence; routeActive: the buffer the renderer reads (-1: none), written by the io thread.
    std::array<RouteBank, 2> banks{};
    uint32_t routePushed{0};
    std::atomic<uint32_t> routeAck{0};
    std::atomic<int8_t> routeActive{-1};
    std::atomic<uint32_t> routeClips{0};   // sticky, takeRouteClips()
    // M6 (the class comment): routeFaded, the newest sequence whose fade the io thread rendered (routeFadeSettled());
    // fadeQueue, the drained sequences awaiting their deadline (in holdRendered_ frames): the io thread's, main's only
    // where it is the consumer (forgetRoutes()).
    std::atomic<uint32_t> routeFaded{0};
    struct FadePending { uint32_t seq; uint64_t deadline; };
    std::array<FadePending, 2> fadeQueue{};
    uint8_t fadeCount{0};
    // M5: the generators' volts after the last render (modulatorVolts()), tagged with the instance's id. The io thread
    // writes it while it sees the slot Live; main clears it only where it is the consumer (forgetRoutes()), so the two
    // never write at once. Any thread reads.
    ModPublication mod;
  };
  static constexpr uint64_t pack(Phase p, uint32_t id) noexcept { return (uint64_t(p) << 32) | id; }
  static constexpr uint32_t idOf(uint64_t st) noexcept { return uint32_t(st); }
  static constexpr Phase phaseOf(uint64_t st) noexcept { return Phase(st >> 32); }
  static constexpr size_t slotIndex(uint32_t id) noexcept { return size_t(id) & size_t(kMaxInstances - 1); }
  void freeSlot(Slot& s);                // main, once no consumer touches the slot
  static void forgetRoutes(Slot& s) noexcept;   // main, no consumer: no bank in use, nothing in flight
  void applyInputs(const CycleInfo& cycle, const InputBlock& input, uint32_t generation, RouteInputs& out) noexcept RB_NONBLOCKING;
  static void clearConfigCache(Slot& s) noexcept RB_NONBLOCKING { s.configCached = false; }

  Renderer renderer_;                    // io thread while running; main thread only while stopped
  template <class Between>
  void publishClockTally(Slot& s, const ClockTally& t, Between&& between) noexcept {
    const uint32_t v = s.clockSeq.load(std::memory_order_relaxed);
    s.clockSeq.store(v + 1, std::memory_order_relaxed);   // odd: a publication is in flight
    std::atomic_thread_fence(std::memory_order_release);
    s.clockStarts.store(t.starts, std::memory_order_relaxed);
    s.clockJumps.store(t.jumps, std::memory_order_relaxed);
    between();
    s.clockStops.store(t.stops, std::memory_order_relaxed);
    s.clockTimeouts.store(t.timeouts, std::memory_order_relaxed);
    uint64_t bits;
    std::memcpy(&bits, &t.lastJumpBeats, sizeof bits);
    s.clockJumpBits.store(bits, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    s.clockSeq.store(v + 2, std::memory_order_relaxed);
  }
  CycleAnchor anchor_;                   // io thread while running; main thread only while stopped
  // M7 v9 (Decision 60): this device's timeline, filtered; only sampleAtHost (a foreign engine's DueHost commands)
  // converts with it; a cycle without valid timestamps advances it (gap). io thread while running; main thread only
  // while stopped (prepare() resets it).
  TimelineFilter timeline_;
  std::atomic<uint32_t> timelineReanchors_{0}, timelineOutliers_{0};   // its counters, for counters()
  std::atomic<bool> timelineReady_{false};   // v9.2: its `ready`, false from prepare() (the timing tap waits for it)
  int64_t lastValidSample_{0};           // the last valid cycle's outputSample; io thread while running, main while stopped
  bool haveLastValid_{false};            // lastValidSample_ is set (any int64 is a legal sample)
  uint32_t lines_{0};                    // phase D fixes D: timeline_.lines() as of the last cycle (io thread; prepare())
  // M7 Task 15c (S12-B): the cut record the io thread keeps and publishes (cutRec_), and per instance (by its id: Task 15c
  // fixes, Codex review of 43aee1c #3: a slot reused mid-stretch is another instance) its undecided cuts (cuts in cycles
  // without timestamps awaiting the next valid cycle): how many, the oldest one's discards and the rest's, and the frame
  // (holdRendered_) of the oldest. Twice the slots: an instance retired mid-stretch keeps its entry until it is decided;
  // a cut of a further distinct instance when every entry is taken is counted in CutRecord::untrackedCuts (never merged
  // into another instance's entry). io thread while running; main only while stopped (prepare()).
  struct Undecided {
    uint32_t id{0};
    uint32_t cuts{0};
    uint32_t firstDiscards{0}, restDiscards{0};
    uint64_t firstFrame{0};
  };
  static constexpr size_t kUndecidedEntries = 2 * size_t(kMaxInstances);
  std::array<Undecided, kUndecidedEntries> undecided_{};
  // One event's members (render()'s local): the instances with an eligible cut in it, at most `bound` (the distinct
  // instances live during the event's span: those live in the deciding cycle and those whose undecided cuts join it).
  struct EventMembers {
    std::array<uint32_t, kUndecidedEntries + size_t(kMaxInstances)> ids{};
    uint32_t n{0};
    uint32_t bound{0};
    bool admit(uint32_t id) noexcept RB_NONBLOCKING {   // false: already in the event, or the bound is full (OverBound)
      for (uint32_t k = 0; k < n; ++k)
        if (ids[k] == id) return false;
      if (n >= bound || n >= ids.size()) return false;
      ids[n++] = id;
      return true;
    }
  };
  CutRecord cutRec_{};
  CutRecordLock cutRecordLock_;
  void classifyCut(CutCause why, uint32_t discards) noexcept RB_NONBLOCKING;   // a decided cut into cutRec_
  void decideUndecided(size_t entry, CutCause cause, EventMembers& event) noexcept RB_NONBLOCKING;
  void addUndecided(uint32_t id, uint32_t discards) noexcept RB_NONBLOCKING;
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
  std::atomic<uint32_t> zombies_{0}, unanchored_{0}, rejected_{0}, mismatched_{0}, cuts_{0}, cutFenced_{0};
  std::atomic<uint32_t> rewinds_{0}, rewindDropped_{0};
  std::atomic<bool> restartRequested_{false};   // set by the io thread on a rewind; cleared by prepare() and reclaim()
  std::atomic<uint64_t> drained_{0};
  // M4, the inputs.
  struct InputCell {
    std::atomic<uint64_t> trim{0};          // float bits of gain (high) and offset (low); set in the constructor
    std::atomic<bool> trimmed{false};
  };
  std::array<InputCell, InputBlock::kInputs> inputs_{};
  // The meters' own state: io thread while running, main only while no render runs (resetMeters()).
  struct MeterState { float held{0.f}; int64_t heldFrames{0}; };
  std::array<MeterState, InputBlock::kInputs> meterState_{};
  InputsSnapshot meters_{};                 // what the next publication writes
  InputsSeqLock inputsLock_;
  void resetMeters() noexcept;              // main, no render: counts and holds restart, a blank snapshot is published
  // The holds (M7, design §6.4): the writers' state under holdsMutex_, published through the seqlock words below;
  // holdAck_, the last sequence the io thread acknowledged; holdBase_, the sequence of the last resetHolds()
  // (holdSettled()). holdSeen_, holdsRead_ (the last consistent read), holdRendered_ (frames rendered since the start),
  // holdDeadline_ (the largest deadline seen) and the FIFO of seen sequences awaiting their deadline: the io thread's
  // (main's while no render runs).
  struct HoldState {
    uint32_t seq{0};
    uint32_t fence{0};
    uint32_t inputs{0};
    PortSet outputs{};
  };
  mutable std::mutex holdsMutex_;
  HoldState holdsMain_{};
  std::atomic<uint32_t> holdsVer_{0};   // even: stable; odd: a write in progress
  std::atomic<uint32_t> holdsSeq_{0}, holdsFence_{0}, holdsInputs_{0};
  std::array<std::atomic<uint64_t>, 2> holdsOutputs_{};
  HoldState holdsRead_{};
  void publishHolds(const HoldState& h) noexcept;                     // under holdsMutex_
  bool readHolds(HoldState& out) const noexcept RB_NONBLOCKING;      // io thread: bounded
  std::atomic<uint32_t> holdAck_{0};
  std::atomic<uint32_t> holdBase_{0};
  uint32_t holdSeen_{0};
  uint64_t holdRendered_{0}, holdDeadline_{0};

  static constexpr size_t kHoldQueue = 16;
  struct HoldPending { uint32_t seq; uint64_t deadline; };
  std::array<HoldPending, kHoldQueue> holdQueue_{};
  size_t holdQueueHead_{0}, holdQueueCount_{0};
  void clearHoldTrack() noexcept;   // main, no render: nothing seen, nothing pending, nothing rendered
  std::atomic<uint32_t> holdSeenPub_{0};    // holdSeen_ as the io thread publishes it for changeHolds()' carry
  uint32_t changeHolds(uint32_t inSet, uint32_t inClear, const PortSet& outSet, const PortSet& outClear, uint32_t frames) noexcept;
  void resetHolds() noexcept;   // prepare(), reclaim(): no mask, no fence, a new sequence; never carries an unseen fence
  std::atomic<uint32_t> inputLost_{0}, nonFinite_{0}, trimStatsOverruns_{0};
  std::atomic<uint64_t> trimArm_{0};        // (sequence << 8) | input (1..4 armed, 0 off): one load is coherent
  TrimStatsRing trimStats_;
};

}  // namespace rackbridge::bridge
