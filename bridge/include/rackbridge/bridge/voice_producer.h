#pragma once
// The Voice role's per-block producer (design §4): one block's MIDI events in, commands out, stamped like
// BlockProducer's (instanceId, generation, hostNanos, cycleOffset + the event's offset). Pure: no callbacks, no
// allocation, no locks; noexcept RB_NONBLOCKING, verified with -Werror=function-effects. Thread: one per plug-in
// instance's render thread; the caller owns the RoleSettings copy and the MidiBlock it passes.
//
// process(), per block:
//  1. instanceId 0, generation 0, offline, no settings, or settings of another generation (main has not re-pushed
//     them since the bridge restarted): nothing may be pushed (the io thread drops it, or silences the slot). Every
//     voice is forgotten without commands and a resync is pending. What was high is lowered by others: the io thread
//     silences a suspended slot, the assembler pushes a Silence on the first block after one (Task 10), and a new
//     generation starts from a reset renderer; nothing from before is remembered, so a port that changed hands
//     meanwhile is never touched.
//  2. A resync (pending, resetPending, a new generation, a new settings serial; except a hand-over, see "Calibrating
//     voices" below): every sounding voice gets a SetGate
//     0 on the port it sounded on (a fresh renderer ignores it harmlessly; one that merely reset needs it), stamped
//     with the new settings' revision, but only when the new settings still name that port as a Voice port (any
//     voice's pitch or gate, the velocity or the mod port; a role other than Voice names none). A port they no
//     longer name is skipped: main's lease shrink already zeroed what left the grant, and the port may now be
//     another instance's, or this instance's clock run line, which a gate-off under the new grant would lower. The
//     held notes are forgotten and the allocator takes the settings' voices, mode and legato. A role other than the
//     last one's, or a new generation, also clears the remembered bend (centre) and mod value (0); a change within
//     the same role keeps both. The remembered mod value, 0 included, is sent again when the settings have a mod
//     port (one command): a zero the render ring refused leaves the old level standing (the owed Silence holds CV
//     levels), so a cleared value still needs its command. Role != Voice: that, and nothing else.
//  3. Octave, fine or bend range changed since the last block: every voice's pitch is re-sent at offset 0.
//  4. Every MIDI event, in order, at cycleOffset + its offset:
//     - note on (velocity > 0): each of the allocator's events -> pitch SetCv (kSetCvRaw with a table) then SetGate 1
//       (kSetGateRetrigger for Retrigger); PitchOnly: pitch alone; then one velocity SetCv when any was GateOn or
//       Retrigger. Mono with Voices > 1 is unison: the allocator emits one event per voice, so every pair's pitch
//       (through its own table) and gate move together, and the velocity is still sent once;
//     - note off, or note on with velocity 0: GateOff -> SetGate 0 (every pair in Mono); a mono return to a held
//       note: as its kind says;
//     - pitch bend: bendSemitones = (value - 8192) / 8192 * bendRange; the pitch of every voice is re-sent;
//     - CC1 (modSource ModWheel) or channel aftertouch (modSource Aftertouch): SetCv modCv() on the mod port;
//     - CC120, CC123: SetGate 0 for every sounding voice (on ports the settings name, as in 2.), the allocator
//       forgets everything;
//     - anything else is ignored (the channel too).
//  5. Before each event, a block that already holds more than kMaxCommands - reserve commands stops: the remaining
//     events are dropped and counted in overflow (the notes they carried are lost; the editor shows the count). The
//     reserve is the most one event may need, so no event is cut in half: 4 in Poly, 2 * Voices + 1 in Mono (at
//     least 4: a unison note is a pitch and a gate per voice plus one velocity, 9 on four voices).
// A timeline hold (M7 Task 12b): the caller calls follow() before every process(), with `held` true for a block held
// for Live's timeline (offline for everything else). While it was playing on these settings before the hold (no resync
// pending, the same generation and serial, Role Voice) the producer then keeps its notes and follows the block's MIDI
// (note ons and offs, bend, the mod value, all-notes-off) exactly as it would play it, but pushes nothing, and
// process()'s 1. forgets nothing; otherwise 1. applies. The lift that ends the hold (`resound`: the gate's Lift after a
// timeline hold, the assembler's Silence pushed first in the same block) has one emission path, whatever else the block
// brings, instead of 1., 2. and 4.: every state change first, emitting nothing (new settings taken; the notes from before
// the lift block forgotten unless they were followed through the hold on these settings and nothing forgets them,
// `in.forget`: a host reset, a gap, a new MIDI epoch, an owed resync; the lift block's own MIDI folded in at its first
// frame; the Octave, Fine and Bend range taken), then the final state alone: every voice's pitch at its note, every
// configured voice's gate as it ends (SetGate 1 once on a voice still sounding, no retrigger flag: the suspension lowered
// the gate, so the envelope starts again; SetGate 0 on the others, a calibrating voice too: the Silence lowered every
// output that was a gate, but a port newly named as a gate may still hold a CV level), the last velocity and the mod
// value. At most kMaxVoices + kMaxVoices + 1 + 1 = 10 commands for any layout and any MIDI.
// A host reset, a gap in the blocks or dropped MIDI (in.resetPending, passed to follow() too) forgets the notes before
// it: on a held block the producer then follows that block's own MIDI and the later blocks' from silence (a note struck
// after the discontinuity re-sounds at the lift); outside a hold 1. applies.
// A render-offline block (Live's freeze or an export), an engine restart or a new generation during the hold forget as
// in 1.: nothing re-sounds.
// Calibrating voices (M3, RoleSettings::Voice::calibrating, Role Voice only): main sets the flag while the
// calibrator pushes raw levels on that voice's pitch port from the control ring. While it is set the producer emits
// nothing for that voice: no pitch, no gate, and no velocity for a note the allocator gave it (the note is dropped;
// the other voices play as usual, and a bend or a trim change re-sends only their pitches).
// A new serial whose settings keep the voicing of the last ones and come with a new revision or a changed calibrating
// flag (handOver(): only the serial, the revision and the flags differ; main grants the mute and its end as leases of
// their own, so each comes with a new revision) is a hand-over, not a resync (2. above): nothing is forgotten, the
// allocator and the held notes stay. It is decided on the voicing and the revision, and each voice against the flag
// this producer last acted on, so settings the assembler coalesced (a mute and its end drained before one block: the
// flags read as before, the revision is new) need no history. The same settings under a new serial alone (no grant,
// nothing dropped) stay M2's resync. A calibrating voice, its flag new or set already, gets one SetGate 0 on its gate
// port; a voice whose flag just cleared gets its pitch at its note (the allocator's, 60 if it never sounded), so the
// port leaves the calibrator's last level at once, and its gate high if the allocator still has it sounding (a key
// held through the run), else low; every other active voice gets its pitch and its gate (high or low, as last
// commanded) again, and the last velocity and the mod value are re-sent: the renderer dropped this instance's
// pending commands of the old revision when it took the new grant (a gate-off due later included: the mute's own,
// while a positive timing trim holds it back, when Output-trim Test's grant follows the mute), so what every voice
// plays, the calibrating one's low gate included, is stated again under the new one. A change of the voicing is a
// resync as in 2., flags or not:
// there, a calibrating voice gets its gate lowered once on the port the new settings name (gateOffAll's own gate-off
// when it was high there, else one SetGate 0), and the voice whose flag clears gets its pitch at its note and its gate
// low.
// Pitch is pushed before the gate so the renderer applies it first at the same sample (its pending list is sorted
// stably by due sample). A voice without a pitch or gate port skips that command.
#include <array>
#include <cstdint>
#include <optional>
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/bridge/role_settings.h"
#include "rackbridge/command.h"
#include "rackbridge/voice_allocator.h"

namespace rackbridge::bridge {

// One MIDI event as ProcessMidiMsg sees it: the status byte with its channel, two data bytes, the sample offset.
struct MidiEvent {
  int32_t offset{0};
  uint8_t status{0};
  uint8_t data1{0};
  uint8_t data2{0};
  uint64_t epoch{0};   // M7 Task 12b: the plug-in's MIDI epoch when it was queued (every dropped event starts a new one)
};

struct MidiBlock {
  static constexpr int kMaxEvents = 256;
  std::array<MidiEvent, kMaxEvents> events{};
  int count{0};
};

struct VoiceBlockInput {
  uint32_t instanceId{0};
  uint32_t generation{0};
  uint64_t hostNanos{0};
  int32_t cycleOffset{0};
  bool offline{false};
  bool resetPending{false};
  const RoleSettings* settings{nullptr};   // the newest the render thread popped; null before the first
  const MidiBlock* midi{nullptr};          // this block's events, offsets in [0, nFrames); null = none
  bool resound{false};                     // M7 Task 12b: the lift that ends a timeline hold: held notes sound again
  bool forget{false};                      // M7 Task 12b: with resound: the notes from before this block are forgotten
  bool lossy{false};                       // M7 Task 12e: this block's MIDI batch was truncated or reordered (the assembler's)
  // Phase D fixes C, D: with resetPending, the assembler's every resync (a lift, a recovery after a refused push or a cut,
  // dropped MIDI, a host reset): what this producer emitted may have been discarded although it recorded it, so the
  // resync states every configured voice's gate low (a port these settings made a gate may still hold a CV level).
  bool restate{false};
  int octave{0};                           // the Voice: Octave, Fine and Bend range parameters
  double fineCents{0.0};
  double bendRange{2.0};
  // Review round 1: this block's command cap (1..VoiceBlockOutput::kMaxCommands): rule 5 and every emit use it. The
  // assembler lowers it to kHeldVoiceCommands while the instance's commands are held for a foreign timeline.
  int maxCommands{64};
};

struct VoiceBlockOutput {
  static constexpr int kMaxCommands = 64;
  std::array<Command, kMaxCommands> commands{};
  // Exclusive command ends: the resync/settings prefix (if any), then each nonempty MIDI message.
  // The assembler admits each batch to the render ring whole, including the note's single velocity.
  std::array<uint8_t, kMaxCommands> batchEnds{};
  int batchCount{0};
  int count{0};
  int overflow{0};   // events (or commands) this block could not fit
};

// Stable insertion sort of a block's events by offset. iPlug2's VST3 wrapper hands ProcessMidiMsg the block's
// reconstructed CC/bend/aftertouch messages (one per parameter, the queue's last point) before its note events, and
// the AU wrapper's events may arrive in any order: the caller sorts the drained block before process().
void sortByOffset(MidiBlock& block) noexcept RB_NONBLOCKING;

// `to` keeps the voicing of `from` (it differs in nothing but the serial, the revision and the voices' calibrating
// flags) and comes with a new revision or a changed flag: a mute, its end, both coalesced, or a new grant alone.
// VoiceProducer::process() then hands over without a resync ("Calibrating voices" above).
bool handOver(const RoleSettings& from, const RoleSettings& to) noexcept RB_NONBLOCKING;

// M7 Task 12e: the re-sound after a timeline hold (Task 12b) is switched off pending Task 12f, which re-sounds only when
// nothing can have been lost (the plan's Task 12f lists the open stuck-note findings). Off, a timeline hold forgets the
// notes as on the Task 12a tree: follow() follows nothing, a held block forgets the notes, and the lift's single emission
// path states only what its own block's MIDI leaves sounding. The one switch; tests turn it on for a producer through
// VoiceProducerTestAccess (tests only, no production setter). Whatever the switch, a lift block whose MIDI batch was
// truncated or reordered (VoiceBlockInput::lossy) creates no sounding state: it forgets the notes and takes nothing from
// that batch, so every configured gate ends low (the player strikes again).
inline constexpr bool kResoundAtLift = false;

class VoiceProducer {
public:
  VoiceBlockOutput process(const VoiceBlockInput& in) noexcept RB_NONBLOCKING;
  // M7 Task 12b: before every process(): held, a block held for Live's timeline (in.offline true): follow its MIDI
  // without pushing, and keep the notes through process() (see above). False: nothing.
  void follow(const VoiceBlockInput& in, bool held) noexcept RB_NONBLOCKING;
  // Sounding notes, not pairs: 1 in Mono while a note sounds, even when Voices > 1 plays it on every pair (unison).
  int activeVoices() const noexcept RB_NONBLOCKING { return alloc_.activeVoices(); }

private:
  Command stamped(const VoiceBlockInput& in, int offset, CommandType t, PortId port) const noexcept RB_NONBLOCKING;
  void emit(VoiceBlockOutput& out, const Command& c) noexcept RB_NONBLOCKING;
  int cap_{VoiceBlockOutput::kMaxCommands};   // this block's VoiceBlockInput::maxCommands, clamped (review round 1)
  void pitch(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, int voice) noexcept RB_NONBLOCKING;
  void gate(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, int voice, bool on, bool retrigger) noexcept RB_NONBLOCKING;
  void velocity(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, uint8_t vel) noexcept RB_NONBLOCKING;
  void mod(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, uint8_t value) noexcept RB_NONBLOCKING;
  void handle(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, const VoiceEvent* ev, int n) noexcept RB_NONBLOCKING;
  void gateOffAll(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset) noexcept RB_NONBLOCKING;
  void calibrationHandover(VoiceBlockOutput& out, const VoiceBlockInput& in) noexcept RB_NONBLOCKING;   // handOver()
  void event(VoiceBlockOutput& out, const VoiceBlockInput& in, const MidiEvent& m) noexcept RB_NONBLOCKING;   // follow()'s 4.
  void resoundHeld(VoiceBlockOutput& out, const VoiceBlockInput& in) noexcept RB_NONBLOCKING;   // Task 12b's lift
  bool sameVoicing(const VoiceBlockInput& in) const noexcept RB_NONBLOCKING;   // playing on these settings, no resync due
  static bool names(const RoleSettings& s, PortId p) noexcept RB_NONBLOCKING;   // a Voice port of these settings
  void forget() noexcept RB_NONBLOCKING;   // no commands: nothing is remembered (see 1. above)
  void adopt(const VoiceBlockInput& in) noexcept RB_NONBLOCKING;   // Task 12b's lift: new settings taken, emitting nothing

  VoiceAllocator alloc_;
  bool pending_{true};                     // a resync is due before the next commands
  uint32_t serial_{0};
  uint32_t generation_{0};
  int bend14_{8192};
  int modValue_{0};                        // the last 7-bit CC1 / aftertouch value of the settings' mod source
  Role role_{Role::Voice};
  double bendSemis_{0.0};
  int octave_{0};
  double fine_{0.0};
  double bendRange_{2.0};
  std::array<bool, VoiceAllocator::kMaxVoices> gateHigh_{};                   // what we last commanded per voice
  std::array<std::optional<PortId>, VoiceAllocator::kMaxVoices> gatePortUsed_{};   // the port a high gate is on
  std::array<bool, VoiceAllocator::kMaxVoices> calibrating_{};                // the flags of the last settings taken
  RoleSettings last_{};                    // the last settings taken (handOver() compares the next ones with them)
  int lastVelocity_{-1};                   // the last note's velocity (-1: none since a role or generation change);
                                           // calibrationHandover() states it again
  bool haveLast_{false};
  bool holding_{false};                    // M7 Task 12b: this block is a followed timeline hold (forget() keeps the notes)
  bool tracking_{false};                   // M7 Task 12b: followed since the hold opened (a resound may come at its lift)
  bool resoundAtLift_{kResoundAtLift};     // M7 Task 12e: the switch, per producer (tests: VoiceProducerTestAccess)
  friend struct VoiceProducerTestAccess;
};

}  // namespace rackbridge::bridge
