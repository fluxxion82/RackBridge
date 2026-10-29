#include "rackbridge/voice_allocator.h"

namespace rackbridge {

int VoiceAllocator::activeVoices() const noexcept RB_NONBLOCKING {
  if (mode_ == VoiceMode::Mono) return v_[0].sounding ? 1 : 0;   // one note, however many pairs play it
  int n = 0;
  for (const Voice& v : v_) n += v.sounding ? 1 : 0;
  return n;
}

void VoiceAllocator::unhold(uint8_t note) noexcept RB_NONBLOCKING {
  int keep = 0;
  for (int i = 0; i < nHeld_; ++i) if (held_[size_t(i)] != note) held_[size_t(keep++)] = held_[size_t(i)];
  nHeld_ = keep;
}

int VoiceAllocator::allOff(VoiceEvent* out) noexcept RB_NONBLOCKING {
  int n = 0;
  for (int i = 0; i < kMaxVoices; ++i) {
    Voice& v = v_[size_t(i)];
    if (!v.sounding) continue;
    v.sounding = false;
    out[n++] = VoiceEvent{VoiceEvent::Kind::GateOff, uint8_t(i), v.note, v.velocity};
  }
  nHeld_ = 0;
  return n;
}

int VoiceAllocator::configure(int voices, VoiceMode mode, bool legato, VoiceEvent* out) noexcept RB_NONBLOCKING {
  const int n = voices < 1 ? 1 : (voices > kMaxVoices ? kMaxVoices : voices);
  legato_ = legato;
  if (n == n_ && mode == mode_) return 0;
  const int count = allOff(out);
  n_ = n;
  mode_ = mode;
  next_ = 0;
  return count;
}

int VoiceAllocator::noteOn(uint8_t note, uint8_t velocity, VoiceEvent* out) noexcept RB_NONBLOCKING {
  if (note > 127) return 0;
  if (mode_ == VoiceMode::Mono) {
    unhold(note);
    held_[size_t(nHeld_++)] = note;   // at most 128 distinct notes: never overflows
    const VoiceEvent::Kind kind = !v_[0].sounding ? VoiceEvent::Kind::GateOn
                                 : (legato_ ? VoiceEvent::Kind::PitchOnly : VoiceEvent::Kind::Retrigger);
    const uint64_t order = ++counter_;
    for (int i = 0; i < n_; ++i) {    // unison: every pair takes the same note
      Voice& v = v_[size_t(i)];
      v.sounding = true; v.note = note; v.velocity = velocity; v.order = order;
      out[i] = VoiceEvent{kind, uint8_t(i), note, velocity};
    }
    return n_;
  }
  for (int i = 0; i < n_; ++i) {                     // already sounding: retrigger that voice
    Voice& v = v_[size_t(i)];
    if (v.sounding && v.note == note) {
      v.velocity = velocity; v.order = ++counter_;
      out[0] = VoiceEvent{VoiceEvent::Kind::Retrigger, uint8_t(i), note, velocity};
      return 1;
    }
  }
  for (int k = 0; k < n_; ++k) {                     // a free voice, round-robin
    const int i = (next_ + k) % n_;
    Voice& v = v_[size_t(i)];
    if (v.sounding) continue;
    v.sounding = true; v.note = note; v.velocity = velocity; v.order = ++counter_;
    next_ = (i + 1) % n_;
    out[0] = VoiceEvent{VoiceEvent::Kind::GateOn, uint8_t(i), note, velocity};
    return 1;
  }
  int oldest = 0;                                    // none free: steal the oldest
  for (int i = 1; i < n_; ++i) if (v_[size_t(i)].order < v_[size_t(oldest)].order) oldest = i;
  Voice& v = v_[size_t(oldest)];
  v.note = note; v.velocity = velocity; v.order = ++counter_;
  out[0] = VoiceEvent{VoiceEvent::Kind::Retrigger, uint8_t(oldest), note, velocity};
  return 1;
}

int VoiceAllocator::noteOff(uint8_t note, VoiceEvent* out) noexcept RB_NONBLOCKING {
  if (mode_ == VoiceMode::Mono) {
    unhold(note);
    if (!v_[0].sounding || v_[0].note != note) return 0;   // every pair mirrors voice 0
    const bool back = nHeld_ > 0;
    const uint8_t next = back ? held_[size_t(nHeld_ - 1)] : note;
    const VoiceEvent::Kind kind = !back ? VoiceEvent::Kind::GateOff
                                 : (legato_ ? VoiceEvent::Kind::PitchOnly : VoiceEvent::Kind::Retrigger);
    for (int i = 0; i < n_; ++i) {
      Voice& v = v_[size_t(i)];
      if (back) v.note = next; else v.sounding = false;
      out[i] = VoiceEvent{kind, uint8_t(i), next, v.velocity};
    }
    return n_;
  }
  int n = 0;
  for (int i = 0; i < kMaxVoices; ++i) {
    Voice& v = v_[size_t(i)];
    if (!v.sounding || v.note != note) continue;
    v.sounding = false;
    out[n++] = VoiceEvent{VoiceEvent::Kind::GateOff, uint8_t(i), note, v.velocity};
  }
  return n;
}

}  // namespace rackbridge
