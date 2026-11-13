#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include "rackbridge/alignment.h"   // M7: kMaxLiveBlocksHeld, kHeldCommandsPerBlock (kMaxPending)
#include "rackbridge/clock_generator.h"
#include "rackbridge/command.h"
#include "rackbridge/device_output_table.h"
#include "rackbridge/esx8cv.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/port_set.h"
#include "rackbridge/nonblocking.h"
#include "rackbridge/routes.h"

namespace rackbridge {

// One render call's inputs (M4, design §4): trimmed volts, nFrames per input, from the io core. An input is
// delivered when its valid bit is set and its pointer is not null; anything else is "input lost" for the cycle. M7: the
// device's input ports by device-local index (up to kRouteInputs), and the held outputs by ordinal.
struct RouteInputs {
  std::array<const float*, kRouteInputs> volts{};
  uint32_t valid{0};    // bit i: device input i delivered this cycle
  uint32_t held{0};     // bit i: a trim run measures input i: routes reading it fade to zero (design §7)
  PortSet heldOutputs{};   // the outputs whose routes fade to zero (a calibrating voice's pitch output, design §5)
  // M5: bit i: input i carried a non-finite sample this cycle (the io core hands it on as 0 V, which the routes read); an
  // Input envelope on it reads low for the whole cycle (decision 8: not finite reads low).
  uint32_t nonFinite{0};
};

// io-thread object. Threads, per public function:
//   IOProc only:                  queueCommand(), applyNow(), holdTransports(), render(), outputVolts() (M6),
//                                 leaseRevision(), clockRevision() (IoCore publishes both per slot, Task 7),
//                                 setRoutes(), holdRoutes(), routeClips(), outputClips() (M4), modValues() (M5)
//   IOProc, or any single thread while the device is stopped (Task 13 calls it from main):
//                                 dropInstance(), silenceInstance()
//   only while the device is stopped: setOutputTable() (M7; setHardwareMap(), v0.1's shape), setSampleRate(),
//                                 setLivenessFrames(), reset(), resetStats()
//   any thread:                   setSilenced(), stats(), clockCount()
//
// Levels (design §3.2). Every ES-8 output carries a level, a target and a per-frame step: SetCv sets the target
// and the step (full scale / (slewMs * sampleRate / 1000) per frame; slewMs <= 0 or non-finite: the level jumps).
// Level and step are doubles, because a float accumulator drifts over a long slew. Every rendered frame moves the
// level toward the target by at most one step. SetGate on an ES-8 output sets
// the level to 0.5 or 0 at once, no slew. writeFrame() writes clamp(level * scale[i] + offset[i], -1, 1)
// (HardwareMap::es8OutScale/Offset) unless the level is raw (SetCv with kSetCvRaw: a calibration fraction, written
// as is); ES-8 out 7 carries the ES-5 word untrimmed while the ES-5 is enabled. A SetGate with kSetGateRetrigger
// takes the gate low at its due sample and high again retriggerFrames later (1 ms at the device rate); a gate off,
// a plain gate on or a SetCv on that port meanwhile cancels the rise.
//
// Leases (command.h, design §9, §14): a leased port has one driver. An instance is unleased when it has no lease
// entry, or only the empty one (mask 0 and revision 0, from a SetLease(id, 0, 0)), and the two behave
// identically: its commands carry any revision and are refused only on ports another instance leases; otherwise it
// is leased, a mask of 0 with a real revision included. A SetLease(id, mask, revision) replaces the sender's lease. The ports that leave
// it (all ports outside mask when the sender was unleased: its unleased state is treated as a lease over everything)
// lose what the sender drove there: a level it still owns goes to 0 with its slew and pending rise, and its clock
// entry's flags there drop (the entry's revision reads 0). Every pending SetCv/SetGate of the sender from another
// revision is dropped. Every port in mask is taken from every unleased other instance: it leaves their clock entries'
// flags (revision 0), and a level or pending rise they own on it is cleared (a clock entry taking a port cancels a
// pending rise there too, setClockGate). A SetLease never modifies another leased instance's lease, clock flags or
// levels: two leases may overlap on a port, and then both are fenced there (a port leased to another instance is
// refused) until the earlier holder's own shrink removes it. The plug-in's registry order guarantees that shrink was
// pushed before the newer grant, so whichever ring the io thread drains first the overlap ends with the newer holder
// alone. Owner guard throughout: only what the instance in question still owns is cleared; the sender's levels on
// the ports it keeps or gains stay.
//
// Routes (M4, design §3, §5; routes.h). setRoutes() gives an instance's published bank to the renderer (the io core
// keeps it unchanged while it is in use). Each render binds every ES-8 output a bank names (a voice's pitch port, a
// CV slot's port, a Mixer output) to that bank, while the bank's revision leases the output to its instance
// (portFenced(), so a bank built under an older grant adds nothing) and no other bank names it (two banks on one
// output: neither binds), never ES-8 out 7 while it carries the ES-5 word. A re-grant that keeps the output (the lease
// still holds it, under a newer revision than the bank's) keeps the bank bound to fade its routes out over 10 ms; it adds
// nothing after that until main republishes it under the new revision, which fades in. M7 (review round 1): an ESX-8CV
// output (a Cv12 port of this renderer's encoders) binds like a level output; its routed value, through its trim, is
// evaluated every frame (the fade steps per frame) and becomes its DAC's code when the multiplexer reaches it (cvCode).
// A stale binding yields to the new
// grant's commands on its output: a stale voice pitch or CV slot fades its routes out on top of the new level only while
// that level is still of its kind (a note of its algebra, a plain CV level), else writes it as in M3; a stale Mixer writes
// the output's M3 level once a command of a grant after its bank's set it (the kind changed: its sum is dropped), and
// otherwise fades its sum to 0 and holds it there (a level of the bank's grant or older is a leftover, never written).
// Per frame, after the frame's
// commands, rises, slews and clocks, every route steps its chain (stepRoute: the target holds while its input is lost;
// a non-finite input sample reads 0 V) and its contribution is summed per bound output; then writeFrame() writes a
// bound output with design §3's algebra:
//  - a voice's pitch whose level came from a SetCv with kSetCvPitch: Level::note (the note the producer computed the
//    level from) plus the calibrated and fine sums through the bank's table (pitchThroughTable) or Linear
//    (pitchLinear), plus the raw sum; a pitch level of any other origin (a calibration level, a gate, a test level, or
//    none since the output was cleared), or a note level that disagrees with the bank's useTable (a table level is raw:
//    the settings and the bank arrive on separate rings), is written as before and its routes add nothing;
//  - a CV slot's port: cvSlotLevel() over the level (a raw or gate level is written as before);
//  - a Mixer output: mixerLevel() of its sum (its level is not used).
// With nothing reaching a bound pitch or CV output (no route, every route faded out, the output's own fade at zero)
// writeFrame() writes exactly what it wrote before, saturated notes and non-identity trims included (the tests pin it). Fades (10 ms):
// a route's gain falls to 0 while it is off, its instance is held (holdRoutes(): suspended, an export, a bypass), its
// input is not delivered or is held by a trim run, and rises again when that ends; a voice's pitch output fades the
// whole sum to 0 while the bank marks the voice calibrating or its level is not a note, and any bound output does
// while the render's RouteInputs::heldOutputs holds it, and in again (a new binding, of another instance, kind or slot,
// starts at 0). A clamp in the algebra with a nonzero sum sets the output's bit in outputClips() and, in routeClips()
// of the bank's instance, the bits of the routes that added something to that output in that frame (per render, the io
// core accumulates them).
//
// Generators (M5, design §6, §7; modulators.h). Every instance with a bank has its two LFOs and two envelopes here,
// stepped once per frame before the routes, from the bank's settings: a route whose source is a generator reads its
// volts (always delivered: it fades only for being off or held). Each route entry keeps its instance's transport: every
// Transport of the instance (the producer sends one per host block, whatever the role) is applied to it at its due
// sample, as to a clock entry, and a running one that no Transport refreshes for livenessFrames is stopped and held
// (M1's rule, as modTransportHold: Live stopped calling the device, it did not stop, so the first running Transport after
// it is not a start; the process watchdog's suspension comes after the window). The io core's stop for a suspended slot
// (kTransportHold: no host numbers) stops and holds it at its last numbers and tempo, and so does a running Transport
// still pending then, which holdTransports() stops and marks (Live did not stop). Only Live's own stop (a stopped
// Transport without the mark) ends a hold, and a running one applied after it in the same frame is still a start.
// A bank swap keeps the generators' state (an edit keeps phase and stage); a bank with resetState (a recall) restarts
// them (phase 0, the seed, envelopes idle), and so does a new entry (a first bank, a device restart). An Input envelope
// reads its ES-8 input's trimmed volts; an input that is not delivered, that a trim run holds, or that carried a
// non-finite sample this cycle (RouteInputs::nonFinite) reads low.
// Gates (M5, design §5, §7): a voice's gate is high at a frame when its port (the bank's gate ordinal) is an ES-8 output
// whose level is a gate at 5 V, or an ES-5 gate whose bit is set, and the instance owns that port's level; read after the
// frame's commands and rises, so an edge is seen at the sample its SetGate lands, and a retrigger's 1 ms low gap is a
// fall and a new rise. A Gate envelope runs one copy per voice on that voice's gate; a route reading it onto a voice
// destination (pitch, fine, aux) takes that voice's copy; onto any other destination it reads 0 V (no gates outside a
// voice). Any envelope route onto all voices' pitch, fine or aux runs one chain state per voice (a Gate envelope's voice
// copies, any other trigger's shared copy), so a trigger change keeps each voice's slew and fade. Any voice's gate rising restarts an
// LFO with resetOnNote. A voice's Aux port (the bank's aux) binds like a Mixer output and is written as one:
// mixerLevel() of its sum, the output's level unused, 0 V through its trim with nothing routed.
class Renderer {
public:
  // M7 (design §8.4): sixteen instances x kMaxLiveBlocksHeld Live blocks x kHeldCommandsPerBlock (alignment.h: the
  // per-block budget the assembler enforces while an instance's commands are held): a foreign engine holds commands up
  // to commonDelay plus one of its buffers ahead. Overflow counts in dropped.
  static constexpr int kMaxPending = 16 * kMaxLiveBlocksHeld * kHeldCommandsPerBlock;
  static_assert(kMaxPending == 16384 && kMaxPending <= 65536, "the pending order arrays are uint16_t indices");
  static constexpr int kMaxClocks = 16;      // one entry per bridge slot, so a live instance always finds a free one
  // Counted since the last resetStats() (the bridge calls it at every device start), not since construction.
  // late:        deadlines (SetCv/SetGate) whose due sample was already rendered; applied at the next buffer start.
  // dropped:     commands refused (queue full, due sample out of range).
  // lateAnchors: a Transport of an instance's clock entry applied after its anchor sample (dueSample < the buffer start) and
  //              accepted by the clock (one outside its operating domain is refused and not counted). Ticks in
  //              [dueSample, start) fire late at frame 0; later ticks land correctly. In the plug-in a late
  //              anchor means our IOProc ran before the host's: a diagnostic, not an error. Control commands
  //              (dueSample 0) are not Transports and never count.
  // refused:     ClockPorts refused because a flagged port already drives another instance's live clock (the registry
  //              prevents this between well-behaved instances; a stale claim can still race it). A problem.
  // fenced:      SetCv/SetGate/ClockPorts the leases refuse (command.h): the port is leased to another instance, or the
  //              sender's own grant is not the one the command was built from. Routine: after every new grant the
  //              commands built from the previous settings are fenced until main pushes new settings.
  struct Stats { uint32_t late{0}; uint32_t dropped{0}; uint32_t lateAnchors{0}; uint32_t refused{0}; uint32_t fenced{0}; };

  Renderer();
  // M7 (design §7.1): what this device's renderer writes, by port ordinal: level ports on their channels with their trims,
  // the ES-5 encoders (header 1 gates: phase B), the device's inputs. Ports of other devices, and gates and levels the
  // table does not place here, are kept as state (a level, a gate bit) and written nowhere.
  void setOutputTable(const DeviceOutputTable& t);
  void setHardwareMap(const HardwareMap& m) { setOutputTable(v01OutputTable(m)); }   // v0.1's shape (tests)
  void setSampleRate(double sr);               // the device's rate: beats, pulse widths, slews and the retrigger gap are counted in its frames.
                                               // Clamped to [kMinSampleRate, kMaxSampleRate]; NaN, inf and <= 0 are ignored.
  void setLivenessFrames(int64_t frames);      // default 12000 (0.25 s at 48 kHz)
  // Both drop (dropped++) a command whose |dueSample| exceeds kMaxSampleMagnitude (2^53). queueCommand also drops
  // a Silence (the io thread applies it at the drain, through silenceInstance), a SetRoutes (through setRoutes) and a
  // ModTrigger (M6: a control command; applyNow holds the instance's envelopes' Trigger buttons as it says, while the
  // instance has a route entry; a Silence, a recall and a new entry let go of them).
  bool queueCommand(const Command& c) noexcept RB_NONBLOCKING;         // held until dueSample; false (and dropped++) when full or out of range
  // Phase D fixes D: the pending list holds kMaxPending: IoCore cuts an instance whose DueHost command it cannot queue
  // rather than have queueCommand drop it silently.
  bool pendingFull() const noexcept RB_NONBLOCKING { return nPending_ >= kMaxPending; }
  // Phase D fixes D: a command converted from a DueHost host time is pending for instance `id` (IoCore: such commands are
  // cut when the device's line restarts under them).
  bool hasPendingDueHost(uint32_t id) const noexcept RB_NONBLOCKING;
  // Phase D fixes F, tests and diagnostics: the instance that last set output ordinal o's level (0: none).
  uint32_t levelOwnerOf(int o) const noexcept RB_NONBLOCKING { return o >= 0 && o < kMaxPorts ? levelOwner_[size_t(o)] : 0; }
  void applyNow(const Command& c) noexcept RB_NONBLOCKING;             // control commands: take effect from the next rendered frame
  void dropInstance(uint32_t id) noexcept RB_NONBLOCKING;              // forget its queued commands, levels and lease; free its clock and route entries
  // Every gate the instance set goes low, its pending SetCv/SetGate are dropped and its pending rises cancelled;
  // its CV levels hold (a slew in flight freezes where it is), its clock entry (ports, config) stays, and it keeps
  // owning its ports. IoCore calls it every cycle for a suspended slot, next to holdTransports(): an export never
  // leaves a gate stuck high and never changes a CV level. Any single thread that may call dropInstance().
  // Phase D fixes D, the discard invariant: whenever commands of an instance are discarded (a Silence at a lift or
  // suspension, a hold's or a suspension's cycles, a cut), every port it drives as a gate ends low: the ones it set as
  // gates, and the ones its dropped gate commands name (a CV level its settings turned into a gate, whose low is among
  // them). The producer's next resync states every configured gate again, idle ones low (block_assembler.h, restate).
  void silenceInstance(uint32_t id) noexcept RB_NONBLOCKING;
  // Phase D fixes D: the cut of an instance on an anomaly (IoCore): its pending Transports dropped (its clock runs on from
  // its last applied anchor, as through a timeline hold: the next Transport re-anchors it by the jump rule, or the
  // liveness window stops it), then silenceInstance: every pending deadline dropped, its gates low.
  void cutInstance(uint32_t id) noexcept RB_NONBLOCKING;
  // Phase D fixes D (the discard invariant): a gate command discarded before it was queued (IoCore's cut): its port goes
  // low as a gate now, through the leases, unless the instance's clock drives that port.
  void lowerDiscardedGate(const Command& c) noexcept RB_NONBLOCKING;
  void holdTransports(uint32_t id) noexcept RB_NONBLOCKING;            // rewrite its pending Transports to stopped (they still anchor): the bridge calls it every cycle while the host has the instance suspended
                                                                       // M5: a running one is also marked kTransportHold (the clock ignores the mark; a route entry keeps its hold)
  // M7 Task 12a: forget its pending Transports (the stops holdTransports() made of them included). IoCore calls it
  // once per timeline hold, after a suspended cycle's stop, when it acknowledges the hold: nothing stamped before Live's
  // timeline was lost may act after the recovery (an old stop due after the recovery's first Transport would stop the
  // clock again). IOProc only.
  void dropTransports(uint32_t id) noexcept RB_NONBLOCKING;
  // Contract with the HAL caller: nFrames > 0. A broken call (nFrames <= 0) returns false and does nothing.
  // chans[i] points to nFrames floats for device output channel i. Every channel is written for
  // every frame: mapped ones with their level, unmapped ones with zero.
  // M7 (design §7.3): an ESX-8CV is never sent zero bytes: its multiplexer runs in every frame. Its outputs are levels
  // (SetCv, gates at 5 V, slews), each DAC's code computed from its level through the output's trim at its group's first
  // byte. While silenced (setSilenced, the engine's stop), the first silenced buffer starts the encoder shutdown: every
  // DAC is sent code 2048 until the round in progress has ended and two more complete rounds have gone out (the ES-5
  // words of those encoders, the gate headers at 0); render() returns true ("all zeros") only for a buffer that wrote no
  // such frame, so the io core's presentation wait (silencePresentedNanos) covers the flush.
  bool render(int64_t startSample, int nFrames, float* const* chans, int nChans) noexcept RB_NONBLOCKING;   // true: this buffer is all zeros (silenced)
  // M4: the same, with this cycle's ES-8 inputs (the overload above renders with none delivered).
  bool render(int64_t startSample, int nFrames, float* const* chans, int nChans, const RouteInputs& inputs) noexcept RB_NONBLOCKING;
  // M4, io thread. The instance's routes from now on: the bank is read until it is replaced, the instance is dropped or
  // the renderer is reset, so the caller keeps it unchanged until then. Null removes them (and the generators). A route
  // keeps its state (slew, quantizer, fade) across banks while its id, source, destination, index and mode stay the same
  // and the new bank does not ask resetState; any other route starts afresh at its first valid sample and fades in. M5:
  // the generators keep their state across banks unless the new bank asks resetState. One entry per instance, like the
  // clocks (kMaxClocks).
  void setRoutes(uint32_t id, const RouteBank* bank) noexcept RB_NONBLOCKING;
  void holdRoutes(uint32_t id, bool held) noexcept RB_NONBLOCKING;   // the io core, every cycle: the slot's suspension
  uint32_t routeClips(uint32_t id) const noexcept RB_NONBLOCKING;    // the last render's: bit i = the bank's route i
  // M5: the instance's generators at the last rendered frame, in volts (the editor's live value bars, through the io
  // core). A Gate envelope reads its highest voice copy. live: the instance has a bank (otherwise all zero).
  struct ModValues {
    std::array<float, kLfos> lfo{};
    std::array<float, kEnvelopes> env{};
    bool live{false};
    // M6: where each generator is, for the editor's shape panels (it interpolates between snapshots): an LFO's output
    // phase (0..1, the offset included, LfoState::y) and its rate in cycles per second (LfoState::hz: a synced LFO can
    // run several cycles between two snapshots), an envelope's stage and its linear position u (0..1; the volts are
    // 10 x envCurve(u, curve)), both of the voice copy `env` reads.
    std::array<float, kLfos> lfoPhase{};
    std::array<float, kLfos> lfoRate{};
    std::array<float, kEnvelopes> envPhase{};
    std::array<EnvStage, kEnvelopes> envStage{};
  };
  ModValues modValues(uint32_t id) const noexcept RB_NONBLOCKING;
  PortSet outputClips() const noexcept RB_NONBLOCKING { return outputClips_; }   // the last render's, by port ordinal
  // M6: each output at the last rendered frame, in volts (the editor's output readouts): the sample written with the
  // output's trim undone (a raw level, a calibration table's, as written), x 10 V; NaN for a port this renderer does not
  // write as a level (not mapped, another device's, an ES-5 data output, a gate). A silenced render reads the zeros it
  // wrote; reset() reads NaN. M7: by port ordinal.
  const std::array<float, kMaxPorts>& outputVolts() const noexcept RB_NONBLOCKING { return outputVolts_; }
  void setSilenced(bool on) noexcept { silenced_.store(on, std::memory_order_release); }
  void reset() noexcept RB_NONBLOCKING;           // forget clock entries, leases, pending commands, levels, slews and rises (and the volts)
  // Zeroes the statistics. Called between runs, with no render in flight (relaxed stores; reset() keeps them).
  void resetStats() noexcept {
    late_.store(0, std::memory_order_relaxed);
    dropped_.store(0, std::memory_order_relaxed);
    lateAnchors_.store(0, std::memory_order_relaxed);
    refused_.store(0, std::memory_order_relaxed);
    fenced_.store(0, std::memory_order_relaxed);
  }
  Stats stats() const noexcept RB_NONBLOCKING {   // M7 Task 15c: the io thread reads it for IoCore's cut record
    return Stats{late_.load(std::memory_order_relaxed), dropped_.load(std::memory_order_relaxed), lateAnchors_.load(std::memory_order_relaxed),
                 refused_.load(std::memory_order_relaxed), fenced_.load(std::memory_order_relaxed)};
  }
  int clockCount() const noexcept { return int(clockCountPublished_.load(std::memory_order_relaxed)); }   // live clock entries
  // io thread only (IoCore publishes both per slot after each drain): the revision of the instance's lease, 0 without
  // one; the revision of the last ClockPorts its clock entry accepted, 0 without an entry. Revision 0 means "no grant":
  // the plug-in's first grant is 2 (mClaimRevision starts at 1), so a real grant is never 0 (a SetLease with revision 0
  // is not refused, by convention only).
  uint32_t leaseRevision(uint32_t id) const noexcept RB_NONBLOCKING;
  uint32_t clockRevision(uint32_t id) const noexcept RB_NONBLOCKING;
  // M7 Task 12d (io thread; IoCore publishes them, for the smoke's readouts): the instance's clock since its entry was
  // made, by cause: starts and jumps (ClockGenerator), run-line falls from a stop Transport (Live's stop, a suspension's
  // stop) and from the liveness window (no Transport for 0.25 s), the newest jump's phase step in beats; zeros without an
  // entry.
  ClockTally clockTally(uint32_t id) const noexcept RB_NONBLOCKING;
  int32_t retriggerFrames() const noexcept { return retriggerFrames_; }   // tests

private:
  // source (M4): where the level came from: kNoLevel (cleared), kNoteLevel (a SetCv with kSetCvPitch: note is the note
  // it was computed from) or kOtherLevel (any other SetCv, a gate).
  static constexpr uint8_t kNoLevel = 0, kNoteLevel = 1, kOtherLevel = 2;
  struct Level { double level{0.0}; double target{0.0}; double step{0.0}; bool raw{false}; bool gate{false}; double note{0.0}; uint8_t source{kNoLevel}; };
  static constexpr int64_t kNoRise = std::numeric_limits<int64_t>::min();
  static PortId portOfOrdinal(int o) noexcept RB_NONBLOCKING { return PortId(o); }
  bool isGate(int o) const noexcept RB_NONBLOCKING { return o >= 0 && o < kMaxPorts && table_.port[size_t(o)].kind == PortKind::Gate; }
  bool apply(const Command& c, int64_t now) noexcept RB_NONBLOCKING;   // now: the sample being rendered (a retrigger rises now + retriggerFrames_); false: a command the leases fence, a Transport without a clock entry or one the clock refused
  void setGate(PortId p, bool on) noexcept RB_NONBLOCKING;
  void clearLevel(int ordinal) noexcept RB_NONBLOCKING;   // level 0 (a gate port: its bit low), no slew, no pending rise
  void writeFrame(int f, float* const* chans, int nChans) noexcept RB_NONBLOCKING;
  int32_t pulseFrames(double ms) const noexcept RB_NONBLOCKING;
  // Orders pending_ by due sample, stable (equal due samples keep queue order): a bottom-up merge sort over indices
  // (order_, orderScratch_), then the commands permuted in place. O(n log n), no allocation; skipped when already sorted.
  void sortPending() noexcept RB_NONBLOCKING;

  // One clock per instance (design §3.2). ClockPorts with flags != 0 finds the sender's entry or takes a free one
  // (refused when a flagged port belongs to another live entry); flags 0 frees it. Transport and ClockConfig act
  // on the sender's entry and are ignored without one. The liveness timeout runs per entry.
  struct ClockEntry {
    uint32_t id{0};                    // 0: free
    ClockGenerator clock;
    ClockRate rate{ClockRate::Ppqn24};
    double pulseWidthMs{5.0};          // kept in ms so a rate change after a claim keeps the width
    PortId clockPort{}, runPort{}, resetPort{};
    uint8_t portFlags{0};
    uint32_t revision{0};              // of the last accepted ClockPorts (clockRevision())
    ClockOutputs last{};
    bool transportLive{false};         // runs on an accepted transport that the liveness window times out
    int64_t lastTransportSample{0};    // that transport's due sample; negative with a negative trim near sample 0
    uint32_t stops{0}, timeouts{0};    // M7 Task 12d: run-line falls from a stop Transport, from the liveness window
  };
  ClockEntry* entryOf(uint32_t id) noexcept RB_NONBLOCKING;
  bool collides(const Command& c, const ClockEntry& other) const noexcept RB_NONBLOCKING;
  void dropClockPorts(ClockEntry& e) noexcept RB_NONBLOCKING;   // its gates low, its last outputs forgotten
  void freeClock(ClockEntry& e) noexcept RB_NONBLOCKING;
  void publishClockCount() noexcept RB_NONBLOCKING;
  static double clampWidth(double ms) noexcept RB_NONBLOCKING { return std::isfinite(ms) ? std::min(1000.0, std::max(0.1, ms)) : 5.0; }
  // Leases (the rules are above the class): one per instance, like the clock entries; two masks overlap only until
  // the earlier holder shrinks, and both are fenced on the overlap meanwhile.
  // Phase D fixes E: gates = the grant's ports whose current role is a gate (SetGatePorts of the grant's revision; none
  // when it sent none): what every discard cleanup lowers (silenceInstance). nextGates: a SetGatePorts awaiting its SetLease.
  // Phase D fixes F, G: owedLows = gate ports of grant `revision` whose cleanup low an overlapping earlier holder's lease
  // fenced. Settled (settleOwedLows: applied where the fence opened) at every point a fence can open: after each SetLease
  // (a shrink, a grant replacing a grant) and after dropInstance (a retirement); reset() and a slot's new instance start
  // with none. Obsolete, and cleared, as soon as the instance's own later SetGate or SetCv for that port is accepted
  // (apply), or a newer grant of it replaces the one it was owed under: a debt never fires after a fresh note.
  struct Lease { uint32_t id{0}; uint32_t revision{0}; PortSet mask{}; PortSet gates{}; PortSet nextGates{}; uint32_t nextGatesRevision{0};
                 PortSet owedLows{}; };
  // Phase D fixes F: the cleanup's one way to lower a gate: the ordinary SetGate(low) of the instance's current grant
  // revision through apply() (the lease fence, the owner, the level's revision, the pending rise), never a direct write;
  // fenced by another instance's overlapping lease, it is owed (Lease::owedLows) until that holder's shrink drains.
  void lowerGate(uint32_t id, int o) noexcept RB_NONBLOCKING;
  void settleOwedLows() noexcept RB_NONBLOCKING;   // after any SetLease: owed lows whose fence opened are applied
  Lease* leaseOf(uint32_t id) noexcept RB_NONBLOCKING;   // nullptr without one
  const Lease* effectiveLease(uint32_t id) const noexcept RB_NONBLOCKING;   // nullptr for no entry or the empty 0/0 one: both are "no lease" to every check
  bool unleased(uint32_t id) const noexcept RB_NONBLOCKING;   // no effective lease: no lease entry, or the empty one (mask 0, revision 0)
  bool portFenced(uint32_t sender, uint32_t revision, PortId p) const noexcept RB_NONBLOCKING;
  bool fenced(const Command& c) const noexcept RB_NONBLOCKING;   // a SetCv/SetGate/ClockPorts the leases refuse (a ClockPorts from a leased sender names its grant, flags 0 included)
  void dropClockPortsIn(ClockEntry& e, const PortSet& mask) noexcept RB_NONBLOCKING;   // the flags (and owned gates) on these ports go
  void setClockGate(ClockEntry& e, PortId p, bool on) noexcept RB_NONBLOCKING;   // setGate, and the entry owns the port
  bool drivenBy(const ClockEntry& e, PortId p) const noexcept RB_NONBLOCKING;    // p is one of the entry's flagged clock/run/reset ports

  // Routes (M4). An entry per instance with a bank; its states follow the bank's routes by index.
  struct RouteEntry {
    uint32_t id{0};                                            // 0: free
    const RouteBank* bank{nullptr};
    bool held{false};
    uint32_t clips{0};                                         // this render's
    std::array<RouteState, kRouteBankCapacity> state{};
    std::array<uint64_t, kRouteBankCapacity> key{};            // the route each state belongs to (routeKey())
    // M5: voices 2..4 of a route that takes an envelope (any trigger) onto all voices' pitch, fine or aux (voice 1 uses
    // `state`). Only a Voice bank has such routes; it has no Mixer routes, so its at most kMaxRoutesPerInstance routes
    // sit at indices 0..kMaxRoutesPerInstance-1 (normaliseBank keeps the routes in order).
    std::array<std::array<RouteState, kRouteVoices - 1>, kMaxRoutesPerInstance> voiceState{};
    uint8_t gates{0};                                          // M5: bit v = voice v+1's gate at the previous frame
    uint8_t manual{0};                                         // M6: bit n = envelope n+1's Trigger button held (ModTrigger)
    // M5: the instance's transport and generators, and the generators' volts this frame (stepModulators()).
    ModTransport transport{};
    std::array<LfoState, kLfos> lfo{};
    std::array<std::array<EnvState, kRouteVoices>, kEnvelopes> env{};      // [n][0]: the shared copy
    std::array<double, kLfos> lfoVolts{};
    std::array<std::array<double, kRouteVoices>, kEnvelopes> envVolts{};
  };
  enum class Bind : uint8_t { None = 0, Pitch, Cv, Mixer, Aux };   // Aux (M5): a voice's Aux port, slot = the voice
  // slot: the voice or CV slot (0-based). stale: the bank was built under an older grant of the lease that still holds
  // the output (a re-grant that kept the port): it stays bound only to fade out, until main republishes it.
  struct Binding { int8_t entry{-1}; Bind kind{Bind::None}; uint8_t slot{0}; bool stale{false}; };
  static uint64_t routeKey(const Route& r) noexcept RB_NONBLOCKING;
  RouteEntry* routeEntryOf(uint32_t id) noexcept RB_NONBLOCKING;
  void bindRoutes() noexcept RB_NONBLOCKING;                   // once per render: bindings_, the routes' outputs and steps
  void tryBind(int out, int entry, Bind kind, int slot, PortSet& conflicts) noexcept RB_NONBLOCKING;
  void stepRoutes(int f, const RouteInputs& in) noexcept RB_NONBLOCKING;   // every route one frame; sums_ per output
  void resetModulators(RouteEntry& e) noexcept RB_NONBLOCKING;           // M5: generators restarted (phase 0, seeds, idle)
  void stepModulators(int64_t s, int f, const RouteInputs& in) noexcept RB_NONBLOCKING;   // M5: every bank's generators one frame
  bool gateHigh(uint32_t id, int ordinal) const noexcept RB_NONBLOCKING;   // M5: the instance's gate on that port is high
  // A bound output through the algebra; raw (M6): the value is a raw fraction (a calibration table's), written untrimmed.
  float routedLevel(int i, const Level& L, bool& clipped, bool& raw) noexcept RB_NONBLOCKING;
  std::array<RouteEntry, kMaxClocks> routes_{};
  std::array<RouteState, kRouteBankCapacity> stateScratch_{};   // setRoutes()'s copy of the old states (not on the stack)
  std::array<uint64_t, kRouteBankCapacity> keyScratch_{};
  std::array<std::array<RouteState, kRouteVoices - 1>, kMaxRoutesPerInstance> voiceScratch_{};
  // M7: per port ordinal (kMaxPorts); the loops run over the table's ports_ only.
  std::array<Binding, kMaxPorts> bindings_{};
  std::array<uint64_t, kMaxPorts> bindingOwner_{};             // the binding of the last render (instance, kind, slot): a change restarts outFade_
  std::array<uint32_t, kMaxPorts> liveTo_{};                   // this frame: bits of the bound entry's routes that add to the output (c != 0)
  std::array<std::array<PortSet, kRouteBankCapacity>, kMaxClocks> routeOuts_{};   // per entry and route: the outputs it reaches
  std::array<std::array<double, kRouteBankCapacity>, kMaxClocks> routeSlew_{};    // per entry and route: its slew step
  std::array<OutputSums, kMaxPorts> sums_{};
  std::array<double, kMaxPorts> outFade_{};
  double fadeStep_{1.0 / 480.0};
  PortSet outputClips_{};
  std::array<float, kMaxPorts> outputVolts_{};                 // M6: the last frame's volts per output (outputVolts())
  PortSet heldOutputs_{};                                      // this render's RouteInputs::heldOutputs

  DeviceOutputTable table_{};         // M7: what this renderer writes (setOutputTable)
  int ports_{0};                      // table_.ports: the ordinals the per-frame loops visit
  std::array<uint16_t, kMaxPorts> levelPorts_{};   // the level ports written to a channel, in ordinal order
  int nLevelPorts_{0};
  std::array<std::array<std::array<int16_t, 8>, 6>, kMaxModules> es5Gates_{};   // per encoder, header and bit: the gate port's ordinal, -1 none
  std::array<bool, kMaxDeviceChannel> ownedChannel_{};   // the device channels this renderer writes (the rest are zeros)
  // M7, the ESX-8CVs (design §7.3): per encoder, header and DAC the Cv12 port (-1 none); one multiplexer per header.
  std::array<std::array<std::array<int16_t, kCv12Dacs>, 6>, kMaxModules> cvPorts_{};
  std::array<std::array<Cv12Mux, 6>, kMaxModules> mux_{};
  std::array<uint16_t, kMaxPorts> cv12Ports_{};   // the Cv12 ports of this renderer's encoders, in ordinal order
  int nCv12Ports_{0};
  std::array<float, kMaxPorts> cv12Routed_{};     // per bound Cv12 port: this frame's routed level, trimmed (cvCode)
  bool anyCv_{false};
  bool wasSilenced_{false};           // the last render was silenced: the encoder shutdown has begun
  int flushLeft_{0};                  // frames of the shutdown's flush still to write
  uint16_t cvCode(int e, int h, int dac) const noexcept RB_NONBLOCKING;   // the DAC's code from its port's level
  void writeEncoders(int f, float* const* chans, int nChans, bool flushing) noexcept RB_NONBLOCKING;
  double sampleRate_{48000.0};
  int32_t retriggerFrames_{48};       // 1 ms at sampleRate_
  std::array<Level, kMaxPorts> out_{};   // per level port, fractions of full scale (a gate port's entry is unused)
  PortSet gateBits_{};                // per gate port (an ES-5 header bit): high
  std::array<uint32_t, kMaxPorts> levelOwner_{};   // per port ordinal: the instance that last set it, by command or through its clock entry
  std::array<uint32_t, kMaxPorts> levelRevision_{};  // per level port: the grant revision of the command (or ClockPorts) that last set it; a stale binding yields to a newer one
  std::array<int64_t, kMaxPorts> riseAt_{};  // per port ordinal: the sample a retriggered gate rises at; kNoRise when none
  std::array<Command, kMaxPending> pending_{};
  int nPending_{0};
  std::array<uint16_t, kMaxPending> order_{}, orderScratch_{};   // sortPending()'s index arrays: members, so the io thread's stack stays small
  std::array<ClockEntry, kMaxClocks> clocks_{};
  std::array<Lease, kMaxClocks> leases_{};
  int64_t livenessFrames_{12000};     // per clock entry
  std::atomic<bool> silenced_{false};
  std::atomic<uint32_t> late_{0}, dropped_{0}, lateAnchors_{0}, refused_{0}, fenced_{0};
  std::atomic<uint32_t> clockCountPublished_{0};
};

}  // namespace rackbridge
