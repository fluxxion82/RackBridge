#include "rackbridge/bridge/voice_producer.h"
#include <algorithm>
#include "rackbridge/pitch.h"

namespace rackbridge::bridge {

namespace {
// The most commands one event may need: a bend on four voices, an all-off, a Poly note (pitch, gate, velocity). The
// commands before the event loop (a hand-over: pitch and gate x 4, the velocity and the mod value, 10 in all; a
// resync: gate-offs, the extra gate-offs of calibrating voices, the mod value, the gate lows of ports taken over from
// this instance's CV levels and the pitch and gate of voices back from the calibrator, about 17; plus a pitch change's 4 re-sends) do not enter: the guard looks at the count.
// A unison Mono note needs a pitch and a gate per voice and one velocity.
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
  if (out.count >= cap_) { ++out.overflow; return; }
  out.commands[size_t(out.count++)] = c;
}

void VoiceProducer::pitch(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, int v) noexcept RB_NONBLOCKING {
  const RoleSettings::Voice& vs = in.settings->voice[size_t(v)];
  if (!vs.pitchPort || vs.calibrating) return;
  const double note = pitchNote(alloc_.noteOf(v), octave_, fine_, bendSemis_);
  Command c = stamped(in, offset, CommandType::SetCv, *vs.pitchPort);
  c.value = vs.useTable ? tableAt(vs.table, note) : linearPitch(note);
  c.flags = vs.useTable ? uint8_t(kSetCvRaw | kSetCvPitch) : kSetCvPitch;
  c.ppq = note;   // M4: the renderer adds calibrated route semitones to the note, before the table (command.h)
  emit(out, c);
}

void VoiceProducer::gate(VoiceBlockOutput& out, const VoiceBlockInput& in, int offset, int v, bool on, bool retrigger) noexcept RB_NONBLOCKING {
  const RoleSettings::Voice& vs = in.settings->voice[size_t(v)];
  if (!vs.gatePort || vs.calibrating) { gateHigh_[size_t(v)] = false; gatePortUsed_[size_t(v)].reset(); return; }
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
    const bool calibrating = in.settings->voice[size_t(e.voice)].calibrating;   // its note is dropped, velocity too
    switch (e.kind) {
      case VoiceEvent::Kind::GateOn:
        pitch(out, in, offset, e.voice); gate(out, in, offset, e.voice, true, false); if (!calibrating) vel = e.velocity; break;
      case VoiceEvent::Kind::Retrigger:
        pitch(out, in, offset, e.voice); gate(out, in, offset, e.voice, true, true); if (!calibrating) vel = e.velocity; break;
      case VoiceEvent::Kind::PitchOnly:
        pitch(out, in, offset, e.voice); break;
      case VoiceEvent::Kind::GateOff:
        gate(out, in, offset, e.voice, false, false); break;
    }
  }
  if (vel >= 0) { lastVelocity_ = vel; velocity(out, in, offset, uint8_t(vel)); }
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

// The voicing kept under a new grant or a changed flag (handOver; the header's "Calibrating voices"), perhaps over
// several coalesced settings. Nothing is forgotten; each voice is handed over against the
// flag this producer last acted on (calibrating_). The renderer dropped this instance's pending deadlines of the old
// revision when it took the new grant, so every voice's gate is stated again under the new revision: a calibrating
// voice's low, every other active voice's pitch and gate as the producer last commanded them.
void VoiceProducer::calibrationHandover(VoiceBlockOutput& out, const VoiceBlockInput& in) noexcept RB_NONBLOCKING {
  const RoleSettings& s = *in.settings;
  for (int v = 0; v < VoiceAllocator::kMaxVoices; ++v) {
    const RoleSettings::Voice& vs = s.voice[size_t(v)];
    const bool was = calibrating_[size_t(v)];
    calibrating_[size_t(v)] = vs.calibrating;
    if (vs.calibrating) {
      // Low under the new revision, whether the flag appears now or was set already: the grant that came with these
      // settings dropped this instance's pending commands of the old revision, the mute's own gate-off included while
      // a positive timing trim still holds it back (Codex round 4: Output-trim Test armed right after the mute).
      // pitch() and gate() skip the voice, so its notes are dropped while the allocator keeps it.
      if (vs.gatePort) {
        Command c = stamped(in, 0, CommandType::SetGate, *vs.gatePort);
        c.value = 0.f;
        emit(out, c);
      }
      gateHigh_[size_t(v)] = false;
      gatePortUsed_[size_t(v)].reset();
      continue;
    }
    if (v >= alloc_.voices()) continue;
    pitch(out, in, 0, v);
    if (was) {
      // Back from the calibrator: its pitch at its note (above), its gate high when a key still holds it, else low
      // again (the end's grant may have dropped the mute's gate-off, still pending under a positive trim).
      if (alloc_.sounding(v)) {
        gate(out, in, 0, v, true, false);
      } else if (vs.gatePort) {
        Command c = stamped(in, 0, CommandType::SetGate, *vs.gatePort);
        c.value = 0.f;
        emit(out, c);
      }
      continue;
    }
    if (!vs.gatePort) continue;
    const bool high = gateHigh_[size_t(v)] && gatePortUsed_[size_t(v)];
    Command c = stamped(in, 0, CommandType::SetGate, high ? *gatePortUsed_[size_t(v)] : *vs.gatePort);
    c.value = high ? 1.f : 0.f;
    emit(out, c);
  }
  if (lastVelocity_ >= 0) velocity(out, in, 0, uint8_t(lastVelocity_));   // a note struck in the fenced block
  mod(out, in, 0, uint8_t(modValue_));
}

// M7 Task 12b: the lift block's settings, taken as the resync of process() takes them, but emitting nothing: the lift's
// Silence lowered every gate of the instance, and the final state that follows states every pitch and gate.
void VoiceProducer::adopt(const VoiceBlockInput& in) noexcept RB_NONBLOCKING {
  const RoleSettings& s = *in.settings;
  if (s.role != role_ || in.generation != generation_) { bend14_ = 8192; modValue_ = 0; lastVelocity_ = -1; }
  role_ = s.role;
  generation_ = in.generation;
  serial_ = s.serial;
  pending_ = false;
  VoiceEvent ev[VoiceAllocator::kMaxEvents];
  alloc_.configure(s.voices, s.mode, s.legato, ev);
  for (int v = 0; v < VoiceAllocator::kMaxVoices; ++v) calibrating_[size_t(v)] = s.role == Role::Voice && s.voice[size_t(v)].calibrating;
  gateHigh_.fill(false);
  for (auto& p : gatePortUsed_) p.reset();
  last_ = s;
  haveLast_ = true;
}

void VoiceProducer::forget() noexcept RB_NONBLOCKING {
  if (holding_) return;   // M7 Task 12b: a followed timeline hold keeps its notes
  tracking_ = false;
  VoiceEvent ev[VoiceAllocator::kMaxEvents];
  alloc_.allOff(ev);
  gateHigh_.fill(false);
  for (auto& p : gatePortUsed_) p.reset();
  pending_ = true;
}

namespace {
// Field-wise equality except the serial, the revision and the voices' calibrating flags.
bool sameExceptFlags(const RoleSettings& a, const RoleSettings& b) noexcept RB_NONBLOCKING {
  if (a.generation != b.generation || a.role != b.role) return false;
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
// Phase D fixes: p is a level (CV) output these settings drive: a voice's pitch, the velocity or the mod port, a CV slot.
bool levelOf(const RoleSettings& s, PortId p) noexcept RB_NONBLOCKING {
  if (s.role == Role::Voice) {
    for (const RoleSettings::Voice& v : s.voice)
      if (v.pitchPort == p) return true;
    return s.velocityPort == p || s.modPort == p;
  }
  if (s.role == Role::Cv)
    for (const RoleSettings::Cv& c : s.cv)
      if (c.port == p) return true;
  return false;
}
bool sameFlags(const RoleSettings& a, const RoleSettings& b) noexcept RB_NONBLOCKING {
  for (size_t v = 0; v < a.voice.size(); ++v)
    if (a.voice[v].calibrating != b.voice[v].calibrating) return false;
  return true;
}
// M5: the Aux ports, which only the route bank reads. Not part of sameExceptFlags: a new Aux claim (always a new grant)
// hands the voices over like a revision change, without the resync that lowers every gate.
bool sameAux(const RoleSettings& a, const RoleSettings& b) {
  for (size_t v = 0; v < a.voice.size(); ++v)
    if (a.voice[v].auxPort != b.voice[v].auxPort) return false;
  return true;
}
}  // namespace

bool sameSettings(const RoleSettings& a, const RoleSettings& b) {
  return a.revision == b.revision && sameExceptFlags(a, b) && sameFlags(a, b) && sameAux(a, b);
}

bool handOver(const RoleSettings& from, const RoleSettings& to) noexcept RB_NONBLOCKING {
  return sameExceptFlags(from, to) && (from.revision != to.revision || !sameFlags(from, to));
}

void sortByOffset(MidiBlock& block) noexcept RB_NONBLOCKING {
  for (int i = 1; i < block.count; ++i) {
    const MidiEvent e = block.events[size_t(i)];
    int j = i;
    while (j > 0 && block.events[size_t(j - 1)].offset > e.offset) { block.events[size_t(j)] = block.events[size_t(j - 1)]; --j; }
    block.events[size_t(j)] = e;
  }
}

bool VoiceProducer::sameVoicing(const VoiceBlockInput& in) const noexcept RB_NONBLOCKING {
  return !pending_ && in.instanceId != 0 && in.generation != 0 && in.settings && in.settings->generation == in.generation &&
         in.generation == generation_ && in.settings->serial == serial_ && in.settings->role == Role::Voice &&
         role_ == Role::Voice;
}

// One MIDI event as process()'s 4. plays it (follow() runs it into a scratch output).
void VoiceProducer::event(VoiceBlockOutput& out, const VoiceBlockInput& in, const MidiEvent& m) noexcept RB_NONBLOCKING {
  const RoleSettings& s = *in.settings;
  const uint8_t type = uint8_t(m.status & 0xf0);
  const uint8_t d1 = uint8_t(m.data1 & 0x7f), d2 = uint8_t(m.data2 & 0x7f);
  VoiceEvent ev[VoiceAllocator::kMaxEvents];
  if (type == 0x90 && d2 > 0) {
    handle(out, in, m.offset, ev, alloc_.noteOn(d1, d2, ev));
  } else if (type == 0x80 || type == 0x90) {
    handle(out, in, m.offset, ev, alloc_.noteOff(d1, ev));
  } else if (type == 0xe0) {
    const int v14 = int(d1) | (int(d2) << 7);
    if (v14 == bend14_) return;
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
}

void VoiceProducer::follow(const VoiceBlockInput& in, bool held) noexcept RB_NONBLOCKING {
  if (!resoundAtLift_) {   // M7 Task 12e: switched off: a hold keeps nothing (process() forgets on a held block)
    holding_ = false;
    tracking_ = false;
    return;
  }
  // A host reset (OnReset, an activation), a gap in the blocks or a bypass's dropped MIDI: no note before it re-sounds.
  if (in.resetPending) tracking_ = false;
  holding_ = held && in.offline && sameVoicing(in);
  if (!holding_) return;
  if (in.resetPending) {   // held: the notes are forgotten, and the block's own MIDI (after the discontinuity) followed
    VoiceEvent ev[VoiceAllocator::kMaxEvents];
    alloc_.allOff(ev);
  }
  tracking_ = true;
  if (!in.midi) return;
  const int count = std::clamp(in.midi->count, 0, int(MidiBlock::kMaxEvents));
  for (int i = 0; i < count; ++i) {
    VoiceBlockOutput scratch;   // one per event: no reserve guard drops one, the state moves exactly as when playing
    event(scratch, in, in.midi->events[size_t(i)]);
  }
}

// M7 Task 12b: the lift that ends a timeline hold: the final state. The voices' pitches, then every configured voice's
// gate as it ends, high for a sounding voice and low for the others (a calibrating voice too): the assembler's Silence
// lowered every output that was a gate, but a port these settings newly name as a gate may hold a CV level (a pitch
// output reassigned during the hold), so a low gate is stated too; then the velocity and the mod value.
void VoiceProducer::resoundHeld(VoiceBlockOutput& out, const VoiceBlockInput& in) noexcept RB_NONBLOCKING {
  for (int v = 0; v < alloc_.voices(); ++v) pitch(out, in, 0, v);
  for (int v = 0; v < VoiceAllocator::kMaxVoices; ++v) {
    const RoleSettings::Voice& vs = in.settings->voice[size_t(v)];
    if (v < alloc_.voices() && alloc_.sounding(v) && !vs.calibrating) {
      gate(out, in, 0, v, true, false);
      continue;
    }
    gateHigh_[size_t(v)] = false;
    gatePortUsed_[size_t(v)].reset();
    if (v < alloc_.voices() && vs.gatePort) {
      Command c = stamped(in, 0, CommandType::SetGate, *vs.gatePort);
      c.value = 0.f;
      emit(out, c);
    }
  }
  if (lastVelocity_ >= 0) velocity(out, in, 0, uint8_t(lastVelocity_));
  mod(out, in, 0, uint8_t(modValue_));
}

VoiceBlockOutput VoiceProducer::process(const VoiceBlockInput& in) noexcept RB_NONBLOCKING {
  VoiceBlockOutput out;
  cap_ = std::clamp(in.maxCommands, 1, VoiceBlockOutput::kMaxCommands);
  if (in.instanceId == 0 || in.generation == 0 || in.offline || !in.settings || in.settings->generation != in.generation) {
    forget();   // settings of another generation are no settings: main re-pushes them after a restart
    return out;
  }
  const RoleSettings& s = *in.settings;
  const bool keep = tracking_ && !in.forget && sameVoicing(in);   // M7 Task 12b: the notes followed through the hold
  tracking_ = false;
  holding_ = false;
  if (in.resound) {
    // M7 Task 12b: the lift that ends a timeline hold, one emission path whatever else this block brings (voice_producer.h):
    // every state change first, emitting nothing (the settings, the notes kept or forgotten, the block's own MIDI folded
    // in at its first frame: at most one Live block early, the pitch parameters), then the final state alone: at most
    // kMaxVoices pitches + kMaxVoices gate values (high or low) + the velocity + the mod value (10), so no budget can
    // drop one.
    if (!sameVoicing(in)) adopt(in);
    if (!keep || in.lossy) {   // M7 Task 12e: a truncated or reordered lift batch keeps nothing either
      VoiceEvent ev[VoiceAllocator::kMaxEvents];
      alloc_.allOff(ev);
    }
    octave_ = in.octave; fine_ = in.fineCents; bendRange_ = in.bendRange;
    bendSemis_ = double(bend14_ - 8192) / 8192.0 * bendRange_;
    if (s.role != Role::Voice) return out;
    if (in.midi && !in.lossy) {   // M7 Task 12e: nothing taken from a truncated or reordered batch
      const int count = std::clamp(in.midi->count, 0, int(MidiBlock::kMaxEvents));
      for (int i = 0; i < count; ++i) {
        VoiceBlockOutput scratch;
        event(scratch, in, in.midi->events[size_t(i)]);
      }
    }
    resoundHeld(out, in);
    if (out.count > 0) out.batchEnds[size_t(out.batchCount++)] = uint8_t(out.count);
    return out;
  } else if (!pending_ && !in.resetPending && in.generation == generation_ && s.serial != serial_ && haveLast_ &&
      s.role == Role::Voice && role_ == Role::Voice && handOver(last_, s)) {
    // A calibration's mute or its end (or both, coalesced), or a new grant alone: the voicing is unchanged, so the
    // voices are handed over and keep their notes; no gateOffAll, no allocator reset.
    calibrationHandover(out, in);
    serial_ = s.serial;
    last_ = s;
  } else if (pending_ || in.resetPending || in.generation != generation_ || s.serial != serial_) {
    const auto wasHigh = gateHigh_;
    const auto wasOn = gatePortUsed_;
    gateOffAll(out, in, 0);
    // A calibrating voice, its flag new or not: its gate goes low on the port these settings name, once (gateOffAll
    // already lowered it when it was high there; a new grant may have dropped the mute's pending gate-off).
    for (int v = 0; v < VoiceAllocator::kMaxVoices; ++v) {
      const RoleSettings::Voice& vs = s.voice[size_t(v)];
      if (s.role != Role::Voice || !vs.calibrating || !vs.gatePort) continue;
      if (wasHigh[size_t(v)] && wasOn[size_t(v)] == vs.gatePort) continue;
      Command c = stamped(in, 0, CommandType::SetGate, *vs.gatePort);
      c.value = 0.f;
      emit(out, c);
    }
    if (s.role != role_ || in.generation != generation_) { bend14_ = 8192; modValue_ = 0; lastVelocity_ = -1; }   // not the same musical context
    role_ = s.role;
    generation_ = in.generation;
    serial_ = s.serial;
    pending_ = false;
    VoiceEvent ev[VoiceAllocator::kMaxEvents];
    alloc_.configure(s.voices, s.mode, s.legato, ev);   // nothing sounds: emits nothing
    octave_ = in.octave; fine_ = in.fineCents; bendRange_ = in.bendRange;
    bendSemis_ = double(bend14_ - 8192) / 8192.0 * bendRange_;
    if (s.role == Role::Voice) mod(out, in, 0, uint8_t(modValue_));   // 0 too: a refused zero must not stay at the old level
    // Phase D fixes (found while writing Task 12b): a gate port these settings take over from one of this instance's own
    // CV levels (a CV slot, a pitch, the velocity or the mod port of the settings before) would keep that level until
    // its voice plays: nothing sounds after a resync, so it is stated low once (a calibrating voice's was, above).
    // Phase D fixes C (Codex fixD2 #1): a recovery after a refused push (in.restate) states every configured gate low:
    // what this producer emitted before may never have entered the ring, while it advanced its state (last_ included).
    if (s.role == Role::Voice && (haveLast_ || in.restate))
      for (int v = 0; v < alloc_.voices(); ++v) {
        const RoleSettings::Voice& vs = s.voice[size_t(v)];
        if (!vs.gatePort || vs.calibrating) continue;   // a calibrating voice's low went out above
        if (wasHigh[size_t(v)] && wasOn[size_t(v)] == vs.gatePort) continue;   // gateOffAll lowered it
        if (!in.restate && !levelOf(last_, *vs.gatePort)) continue;
        Command c = stamped(in, 0, CommandType::SetGate, *vs.gatePort);
        c.value = 0.f;
        emit(out, c);
      }
    for (int v = 0; v < VoiceAllocator::kMaxVoices; ++v) {
      const bool now = s.role == Role::Voice && s.voice[size_t(v)].calibrating;
      if (calibrating_[size_t(v)] && !now && s.role == Role::Voice && v < alloc_.voices()) {   // back from the calibrator
        pitch(out, in, 0, v);
        if (const std::optional<PortId>& g = s.voice[size_t(v)].gatePort) {   // nothing sounds after a resync: low
          Command c = stamped(in, 0, CommandType::SetGate, *g);
          c.value = 0.f;
          emit(out, c);
        }
      }
      calibrating_[size_t(v)] = now;
    }
    last_ = s;
    haveLast_ = true;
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
    if (out.count > cap_ - reserve) { out.overflow += count - i; break; }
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
