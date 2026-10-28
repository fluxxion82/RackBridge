#include "rackbridge/bridge/block_assembler.h"

namespace rackbridge::bridge {

BlockAssembler::Result BlockAssembler::process(const Input& in, SettingsRing& settings, MidiRing& midi, RenderRing& ring) noexcept RB_NONBLOCKING {
  {
    RoleSettings s;
    for (int n = 0; n < kMaxSettingsPops && settings.pop(s); ++n) { settings_ = s; haveSettings_ = true; }
  }
  midi_.count = 0;
  {
    MidiEvent e;
    for (int n = 0; n < kMaxMidiPops && midi.pop(e); ++n) {
      if (midi_.count < MidiBlock::kMaxEvents) midi_.events[size_t(midi_.count++)] = e;
      else midiOverflow_.fetch_add(1, std::memory_order_relaxed);
    }
  }
  sortByOffset(midi_);
  VoiceBlockInput vin;
  vin.instanceId = in.instanceId; vin.generation = in.generation; vin.hostNanos = in.hostNanos; vin.cycleOffset = in.cycleOffset;
  vin.offline = in.offline; vin.resetPending = in.resetPending;
  vin.settings = haveSettings_ ? &settings_ : nullptr; vin.midi = &midi_;
  vin.octave = in.octave; vin.fineCents = in.fineCents; vin.bendRange = in.bendRange;
  const VoiceBlockOutput vout = voice_.process(vin);
  if (vout.overflow) overflow_.fetch_add(uint32_t(vout.overflow), std::memory_order_relaxed);
  activeVoices_.store(voice_.activeVoices(), std::memory_order_relaxed);
  CvBlockInput cin;
  cin.instanceId = in.instanceId; cin.generation = in.generation; cin.hostNanos = in.hostNanos; cin.cycleOffset = in.cycleOffset;
  cin.offline = in.offline; cin.resetPending = in.resetPending; cin.settings = haveSettings_ ? &settings_ : nullptr;
  cin.values = in.cvValues;
  const CvBlockOutput cout = cv_.process(cin);
  Result res;
  if (in.lifted) silencePending_ = true;
  if (silencePending_ && in.instanceId != 0 && in.generation != 0 && !in.offline) {
    // Before anything of this block: a gate pushed before the suspension and still pending is dropped in ring order
    // (the io thread may never have seen the suspension when it lasted less than a cycle). A full ring keeps the
    // Silence owed: nothing of this block goes behind it (a command that landed before the retried Silence would be
    // lowered by it), the block's commands are counted as failed and its CV slots marked unsent, and the next block
    // tries the Silence first again. The io thread's own silencing of a suspended slot, when it saw one, stands.
    Command s;
    s.type = CommandType::Silence;
    s.instanceId = in.instanceId;
    s.generation = in.generation;
    if (ring.push(s)) { ++res.pushed; silencePending_ = false; }
    else {
      res.failed += 1 + vout.count + cout.count;
      for (int i = 0; i < cout.count; ++i) cv_.markUnsent(cout.slotOf[size_t(i)]);
      return res;
    }
  }
  for (int i = 0; i < vout.count; ++i) {
    if (ring.push(vout.commands[size_t(i)])) ++res.pushed;
    else ++res.failed;   // a lost voice command is counted; the next resync (settings change, reset) re-states the gates
  }
  for (int i = 0; i < cout.count; ++i) {
    if (ring.push(cout.commands[size_t(i)])) ++res.pushed;
    else { ++res.failed; cv_.markUnsent(cout.slotOf[size_t(i)]); }   // re-sent next block
  }
  return res;
}

}  // namespace rackbridge::bridge
