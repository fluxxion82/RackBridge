#include "rackbridge/voice_allocator.h"

namespace rackbridge {

int VoiceAllocator::activeVoices() const noexcept RB_NONBLOCKING {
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
    Voice& v = v_[0];
    const VoiceEvent::Kind kind = !v.sounding ? VoiceEvent::Kind::GateOn
                                 : (legato_ ? VoiceEvent::Kind::PitchOnly : VoiceEvent::Kind::Retrigger);
    v.sounding = true; v.note = note; v.velocity = velocity; v.order = ++counter_;
    out[0] = VoiceEvent{kind, 0, note, velocity};
    return 1;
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
    Voice& v = v_[0];
    if (!v.sounding || v.note != note) return 0;
    if (nHeld_ > 0) {
      const uint8_t top = held_[size_t(nHeld_ - 1)];
      v.note = top;
      out[0] = VoiceEvent{legato_ ? VoiceEvent::Kind::PitchOnly : VoiceEvent::Kind::Retrigger, 0, top, v.velocity};
      return 1;
    }
    v.sounding = false;
    out[0] = VoiceEvent{VoiceEvent::Kind::GateOff, 0, note, v.velocity};
    return 1;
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
