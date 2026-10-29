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
//  2. A resync (pending, resetPending, a new generation, a new settings serial): every sounding voice gets a SetGate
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
  int octave{0};                           // the Voice: Octave, Fine and Bend range parameters
  double fineCents{0.0};
  double bendRange{2.0};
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

class VoiceProducer {
public:
  VoiceBlockOutput process(const VoiceBlockInput& in) noexcept RB_NONBLOCKING;
  // Sounding notes, not pairs: 1 in Mono while a note sounds, even when Voices > 1 plays it on every pair (unison).
  int activeVoices() const noexcept RB_NONBLOCKING { return alloc_.activeVoices(); }

private:
  Command stamped(const VoiceBlockInput& in, int offset, CommandType t, PortId port) const noexcept RB_NONBLOCKING;
  void emit(VoiceBlockOutput& out, const Command& c) noexcept RB_NONBLOCKING;
  void pitch(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, int voice) noexcept RB_NONBLOCKING;
  void gate(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, int voice, bool on, bool retrigger) noexcept RB_NONBLOCKING;
  void velocity(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, uint8_t vel) noexcept RB_NONBLOCKING;
  void mod(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, uint8_t value) noexcept RB_NONBLOCKING;
  void handle(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, const VoiceEvent* ev, int n) noexcept RB_NONBLOCKING;
  void gateOffAll(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset) noexcept RB_NONBLOCKING;
  static bool names(const RoleSettings& s, PortId p) noexcept RB_NONBLOCKING;   // a Voice port of these settings
  void forget() noexcept RB_NONBLOCKING;   // no commands: nothing is remembered (see 1. above)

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
};

}  // namespace rackbridge::bridge
