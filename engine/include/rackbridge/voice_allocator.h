#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include "rackbridge/nonblocking.h"
#include "rackbridge/role_types.h"

namespace rackbridge {

struct VoiceEvent {
  // GateOn: a silent voice starts (pitch, velocity, gate high). Retrigger: a sounding voice takes a new note (pitch,
  // velocity, gate low for 1 ms then high). PitchOnly: legato (pitch, no gate edge). GateOff: the voice stops.
  enum class Kind : uint8_t { GateOn, GateOff, Retrigger, PitchOnly };
  Kind kind{Kind::GateOn};
  uint8_t voice{0};
  uint8_t note{0};
  uint8_t velocity{0};
};

// Render-thread object: no allocation, no locks. Mono plays one note with last-note priority over the notes still
// held (releasing the sounding note returns to the newest held one); legato turns the pitch changes of overlapping
// notes into PitchOnly instead of Retrigger. Poly hands notes to free voices round-robin, steals the oldest sounding
// voice when none is free, and retriggers the voice that already plays the note.
// Mono with Voices > 1 is unison: every Mono event is emitted once per voice 0..voices()-1, in voice order, with the
// same kind, note and velocity, so every pitch/gate pair carries the same note and the gates rise and fall together
// (one held stack; legato and retrigger rules as with one voice). Voices beyond voices() stay idle.
// An idle voice reports note 60 until it first sounds; afterwards it keeps its last note (its release tail keeps pitch).
// Velocity 0 in noteOn is the caller's note-off: the producer filters it before calling. Returning to a held note in
// Mono legato keeps the last note's velocity (the held stack stores notes only; deliberate).
class VoiceAllocator {
public:
  static constexpr int kMaxVoices = 4;
  // The most events one call emits: allOff / configure on four voices, and every Mono noteOn / noteOff (one per
  // voice, voices() <= kMaxVoices). A Poly noteOn or noteOff emits at most one (a note is on at most one voice).
  static constexpr int kMaxEvents = kMaxVoices;
  // Voices (clamped to 1..kMaxVoices) or mode changed: every sounding voice is gated off first (the events are
  // returned, count <= kMaxEvents) and the held stack cleared. A legato-only change emits nothing.
  int configure(int voices, VoiceMode mode, bool legato, VoiceEvent* out) noexcept RB_NONBLOCKING;
  int noteOn(uint8_t note, uint8_t velocity, VoiceEvent* out) noexcept RB_NONBLOCKING;   // Poly: 1 event; Mono: voices()
  int noteOff(uint8_t note, VoiceEvent* out) noexcept RB_NONBLOCKING;                     // Poly: 0 or 1; Mono: 0 or voices()
  int allOff(VoiceEvent* out) noexcept RB_NONBLOCKING;                                    // GateOff per sounding voice
  int voices() const noexcept RB_NONBLOCKING { return n_; }
  // v in 0..kMaxVoices-1, unchecked.
  bool sounding(int v) const noexcept RB_NONBLOCKING { return v_[size_t(v)].sounding; }
  uint8_t noteOf(int v) const noexcept RB_NONBLOCKING { return v_[size_t(v)].note; }
  // Sounding notes, not sounding pairs: Mono reports 1 while its note sounds, whatever voices() is.
  int activeVoices() const noexcept RB_NONBLOCKING;

private:
  struct Voice { bool sounding{false}; uint8_t note{60}; uint8_t velocity{0}; uint64_t order{0}; };
  void unhold(uint8_t note) noexcept RB_NONBLOCKING;
  int n_{1};
  VoiceMode mode_{VoiceMode::Mono};
  bool legato_{false};
  std::array<Voice, kMaxVoices> v_{};
  std::array<uint8_t, 128> held_{};   // mono: held notes in press order, each at most once
  int nHeld_{0};
  uint64_t counter_{0};               // note-on order, for the steal
  int next_{0};                       // poly: where the round-robin search starts
};

}  // namespace rackbridge
