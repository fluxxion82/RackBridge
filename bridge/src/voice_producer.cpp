#include "rackbridge/bridge/voice_producer.h"
#include <algorithm>
#include "rackbridge/pitch.h"

namespace rackbridge::bridge {

namespace {
// The most commands one event may need: a bend on four voices, an all-off, a Poly note (pitch, gate, velocity). The
// commands before the event loop (a resync: 4 gate-offs + 1 mod re-send; or a pitch change: 4 re-sends) do not
// enter: the guard looks at the count. A unison Mono note needs a pitch and a gate per voice and one velocity.
constexpr int kReserve = 4;
int reserveFor(VoiceMode mode, int voices) noexcept RB_NONBLOCKING {
  return mode == VoiceMode::Mono ? std::max(kReserve, 2 * voices + 1) : kReserve;
}
}

Command VoiceProducer::stamped(const VoiceBlockInput& in, int offset, CommandType t, PortId port) const noexcept RB_NONBLOCKING {
  Command c;
  c.type = t;
  c.instanceId = in.instanceId;
  c.generation = in.generation;
  c.revision = in.settings->revision;   // process() stamps only with settings in hand
  c.hostNanos = in.hostNanos;
  c.cycleOffset = in.cycleOffset + int32_t(offset < 0 ? 0 : offset);
  c.port = port;
  return c;
}

void VoiceProducer::emit(VoiceBlockOutput& out, const Command& c) noexcept RB_NONBLOCKING {
  if (out.count >= VoiceBlockOutput::kMaxCommands) { ++out.overflow; return; }
  out.commands[size_t(out.count++)] = c;
}

void VoiceProducer::pitch(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, int v) noexcept RB_NONBLOCKING {
  const RoleSettings::Voice& vs = in.settings->voice[size_t(v)];
  if (!vs.pitchPort) return;
  const double note = pitchNote(alloc_.noteOf(v), octave_, fine_, bendSemis_);
  Command c = stamped(in, offset, CommandType::SetCv, *vs.pitchPort);
  c.value = vs.useTable ? tableAt(vs.table, note) : linearPitch(note);
  if (vs.useTable) c.flags = kSetCvRaw;
  emit(out, c);
}

void VoiceProducer::gate(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, int v, bool on, bool retrigger) noexcept RB_NONBLOCKING {
  const RoleSettings::Voice& vs = in.settings->voice[size_t(v)];
  if (!vs.gatePort) { gateHigh_[size_t(v)] = false; gatePortUsed_[size_t(v)].reset(); return; }
  Command c = stamped(in, offset, CommandType::SetGate, *vs.gatePort);
  c.value = on ? 1.f : 0.f;
  if (on && retrigger) c.flags = kSetGateRetrigger;
  emit(out, c);
  gateHigh_[size_t(v)] = on;
  gatePortUsed_[size_t(v)] = on ? vs.gatePort : std::nullopt;
}

void VoiceProducer::velocity(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, uint8_t vel) noexcept RB_NONBLOCKING {
  if (!in.settings->velocityPort) return;
  Command c = stamped(in, offset, CommandType::SetCv, *in.settings->velocityPort);
  c.value = velocityCv(vel, in.settings->velocityRange);
  emit(out, c);
}

void VoiceProducer::mod(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, uint8_t value) noexcept RB_NONBLOCKING {
  if (!in.settings->modPort) return;
  Command c = stamped(in, offset, CommandType::SetCv, *in.settings->modPort);
  c.value = modCv(value);
  emit(out, c);
}

// One MIDI message's allocator events: pitch then gate per event, in event order, then the velocity once (a unison
// Mono note emits one event per voice, all with the same velocity, and there is a single velocity port).
void VoiceProducer::handle(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, const VoiceEvent* ev, int n) noexcept RB_NONBLOCKING {
  int vel = -1;
  for (int k = 0; k < n; ++k) {
    const VoiceEvent& e = ev[k];
    switch (e.kind) {
      case VoiceEvent::Kind::GateOn:
        pitch(out, in, offset, e.voice); gate(out, in, offset, e.voice, true, false); vel = e.velocity; break;
      case VoiceEvent::Kind::Retrigger:
        pitch(out, in, offset, e.voice); gate(out, in, offset, e.voice, true, true); vel = e.velocity; break;
      case VoiceEvent::Kind::PitchOnly:
        pitch(out, in, offset, e.voice); break;
      case VoiceEvent::Kind::GateOff:
        gate(out, in, offset, e.voice, false, false); break;
    }
  }
  if (vel >= 0) velocity(out, in, offset, uint8_t(vel));
}

// The settings name p as a Voice port: a voice's pitch or gate, the velocity or the mod port. Another role names none.
bool VoiceProducer::names(const RoleSettings& s, PortId p) noexcept RB_NONBLOCKING {
  if (s.role != Role::Voice) return false;
  for (const RoleSettings::Voice& v : s.voice)
    if (v.pitchPort == p || v.gatePort == p) return true;
  return s.velocityPort == p || s.modPort == p;
}

void VoiceProducer::gateOffAll(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset) noexcept RB_NONBLOCKING {
  for (int v = 0; v < VoiceAllocator::kMaxVoices; ++v) {
    if (gateHigh_[size_t(v)] && gatePortUsed_[size_t(v)] && names(*in.settings, *gatePortUsed_[size_t(v)])) {
      Command c = stamped(in, offset, CommandType::SetGate, *gatePortUsed_[size_t(v)]);
      c.value = 0.f;
      emit(out, c);
    }
    gateHigh_[size_t(v)] = false;
    gatePortUsed_[size_t(v)].reset();
  }
  VoiceEvent ev[VoiceAllocator::kMaxEvents];
  alloc_.allOff(ev);
}

void VoiceProducer::forget() noexcept RB_NONBLOCKING {
  VoiceEvent ev[VoiceAllocator::kMaxEvents];
  alloc_.allOff(ev);
  gateHigh_.fill(false);
  for (auto& p : gatePortUsed_) p.reset();
  pending_ = true;
}

bool sameSettings(const RoleSettings& a, const RoleSettings& b) {
  if (a.generation != b.generation || a.revision != b.revision || a.role != b.role) return false;
  if (a.voices != b.voices || a.mode != b.mode || a.legato != b.legato) return false;
  for (size_t v = 0; v < a.voice.size(); ++v) {
    const RoleSettings::Voice& x = a.voice[v];
    const RoleSettings::Voice& y = b.voice[v];
    if (x.pitchPort != y.pitchPort || x.gatePort != y.gatePort || x.useTable != y.useTable) return false;
    if (x.useTable && x.table != y.table) return false;
  }
  if (a.velocityPort != b.velocityPort || a.modPort != b.modPort) return false;
  if (a.velocityRange != b.velocityRange || a.modSource != b.modSource) return false;
  for (size_t i = 0; i < a.cv.size(); ++i)
    if (a.cv[i].port != b.cv[i].port || a.cv[i].range != b.cv[i].range || a.cv[i].slewMs != b.cv[i].slewMs) return false;
  return true;
}

void sortByOffset(MidiBlock& block) noexcept RB_NONBLOCKING {
  for (int i = 1; i < block.count; ++i) {
    const MidiEvent e = block.events[size_t(i)];
    int j = i;
    while (j > 0 && block.events[size_t(j - 1)].offset > e.offset) { block.events[size_t(j)] = block.events[size_t(j - 1)]; --j; }
    block.events[size_t(j)] = e;
  }
}

VoiceBlockOutput VoiceProducer::process(const VoiceBlockInput& in) noexcept RB_NONBLOCKING {
  VoiceBlockOutput out;
  if (in.instanceId == 0 || in.generation == 0 || in.offline || !in.settings || in.settings->generation != in.generation) {
    forget();   // settings of another generation are no settings: main re-pushes them after a restart
    return out;
  }
  const RoleSettings& s = *in.settings;
  if (pending_ || in.resetPending || in.generation != generation_ || s.serial != serial_) {
    gateOffAll(out, in, 0);
    if (s.role != role_ || in.generation != generation_) { bend14_ = 8192; modValue_ = 0; }   // not the same musical context
    role_ = s.role;
    generation_ = in.generation;
    serial_ = s.serial;
    pending_ = false;
    VoiceEvent ev[VoiceAllocator::kMaxEvents];
    alloc_.configure(s.voices, s.mode, s.legato, ev);   // nothing sounds: emits nothing
    octave_ = in.octave; fine_ = in.fineCents; bendRange_ = in.bendRange;
    bendSemis_ = double(bend14_ - 8192) / 8192.0 * bendRange_;
    if (s.role == Role::Voice) mod(out, in, 0, uint8_t(modValue_));   // 0 too: a refused zero must not stay at the old level
  }
  if (s.role != Role::Voice) return out;
  if (in.octave != octave_ || in.fineCents != fine_ || in.bendRange != bendRange_) {
    octave_ = in.octave; fine_ = in.fineCents; bendRange_ = in.bendRange;
    bendSemis_ = double(bend14_ - 8192) / 8192.0 * bendRange_;
    for (int v = 0; v < alloc_.voices(); ++v) pitch(out, in, 0, v);
  }
  if (out.count > 0) out.batchEnds[size_t(out.batchCount++)] = uint8_t(out.count);
  if (!in.midi) return out;
  const int count = std::clamp(in.midi->count, 0, int(MidiBlock::kMaxEvents));
  const int reserve = reserveFor(s.mode, alloc_.voices());
  for (int i = 0; i < count; ++i) {
    if (out.count > VoiceBlockOutput::kMaxCommands - reserve) { out.overflow += count - i; break; }
    const int start = out.count;
    const MidiEvent& m = in.midi->events[size_t(i)];
    const uint8_t type = uint8_t(m.status & 0xf0);
    const uint8_t d1 = uint8_t(m.data1 & 0x7f), d2 = uint8_t(m.data2 & 0x7f);
    VoiceEvent ev[VoiceAllocator::kMaxEvents];
    if (type == 0x90 && d2 > 0) {
      handle(out, in, m.offset, ev, alloc_.noteOn(d1, d2, ev));
    } else if (type == 0x80 || type == 0x90) {
      handle(out, in, m.offset, ev, alloc_.noteOff(d1, ev));
    } else if (type == 0xe0) {
      const int v14 = int(d1) | (int(d2) << 7);
      if (v14 == bend14_) continue;
      bend14_ = v14;
      bendSemis_ = double(v14 - 8192) / 8192.0 * bendRange_;
      for (int v = 0; v < alloc_.voices(); ++v) pitch(out, in, m.offset, v);
    } else if (type == 0xb0) {
      if (d1 == 1 && s.modSource == ModSource::ModWheel) { modValue_ = d2; mod(out, in, m.offset, d2); }
      else if (d1 == 120 || d1 == 123) gateOffAll(out, in, m.offset);
    } else if (type == 0xd0 && s.modSource == ModSource::Aftertouch) {
      modValue_ = d1;
      mod(out, in, m.offset, d1);
    }
    if (out.count > start) out.batchEnds[size_t(out.batchCount++)] = uint8_t(out.count);
  }
  return out;
}

}  // namespace rackbridge::bridge
