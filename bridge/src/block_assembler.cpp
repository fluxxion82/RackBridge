#include "rackbridge/bridge/block_assembler.h"
#include <climits>

namespace rackbridge::bridge {

namespace {
// M7: a foreign engine's command is stamped on Live's timeline before it is pushed (stampAtHost).
bool pushStamped(RenderRing& ring, const Command& c, const BlockAssembler::Input& in) noexcept RB_NONBLOCKING {
  Command s = c;
  s.cutGeneration = uint16_t(in.cuts);   // phase D fixes E: the block's one read of the cut generation
  if (!in.live) return ring.push(s);
  stampAtHost(s, *in.live, in.liveSample, in.deltaNanos);
  return ring.push(s);
}
}  // namespace

BlockAssembler::Result BlockAssembler::process(const Input& in, SettingsRing& settings, MidiRing& midi, RenderRing& ring) noexcept RB_NONBLOCKING {
  for (int n = 0; n < kMaxSettingsPops && settings.pop(settings_); ++n) haveSettings_ = true;   // pop writes only on success
  midi_.count = 0;
  // M7 Task 12b: the block's MIDI epoch (block_assembler.h); an epoch newer than the one last applied resyncs below.
  uint64_t epoch = in.midiEpoch > midiEpoch_ ? in.midiEpoch : midiEpoch_;   // 64-bit: never wraps
  // M7 Task 12e: a batch the block truncated (more than it holds) or that the sort by offset reorders (events of several
  // host blocks drained together): a lift block takes nothing from it (voice_producer.h); a normal block plays it as before.
  bool lossy = false;
  {
    MidiEvent e;
    int32_t lastOffset = INT32_MIN;
    for (int n = 0; n < kMaxMidiPops && midi.pop(e); ++n) {
      if (e.epoch < epoch) continue;   // M7 Task 12b: queued before a drop
      if (e.epoch > epoch) { epoch = e.epoch; midi_.count = 0; lastOffset = INT32_MIN; }   // a drop during the drain: the events before it go too
      if (e.offset < lastOffset) lossy = true;
      lastOffset = e.offset;
      if (midi_.count < MidiBlock::kMaxEvents) midi_.events[size_t(midi_.count++)] = e;
      else { midiOverflow_.fetch_add(1, std::memory_order_relaxed); lossy = true; }
    }
  }
  sortByOffset(midi_);
  const bool dropped = epoch != midiEpoch_;   // M7 Task 12b: a new epoch applied: the producers resync, as for a gap
  midiEpoch_ = epoch;
  Result res;
  if (in.lifted) silencePending_ = true;
  if (in.cuts != cutsSeen_) {   // phase D fixes D: the io thread cut this instance: a Silence and a restating resync
    cutsSeen_ = in.cuts;
    silencePending_ = true;
    resyncOwed_ = true;
  }
  // The producers re-state everything behind the Silence: the gate-offs are redundant after it, the CV re-sends replace
  // the pending SetCv deadlines it dropped, and the allocator forgets notes the device never heard.
  // M7 Task 12b: dropped MIDI (a new epoch) resyncs the producers too (the voices' gates lowered, the notes forgotten: a
  // note-off was lost), on a normal block as on a held one. M7 Task 12d: a gap in the instance's blocks does not: it ends a
  // timeline hold's following only (follow() and the lift's forget below), so a pause outside a hold keeps the notes.
  const bool resync = in.resetPending || in.lifted || resyncOwed_ || dropped;
  // Phase D fixes C, D (the discard invariant, renderer.h): every resync (a lift, a recovery after a refused push or a cut,
  // dropped MIDI, a host reset) states every configured gate's value again, idle ones low.
  const bool restate = resync;
  const bool resound = in.resound && in.lifted;   // M7 Task 12b: the lift ending a hold: one emission path (voice_producer.h)
  const bool forgetHeld = in.resetPending || in.gap || dropped || resyncOwed_;   // its notes from before it forgotten
  bool silenceRefused = false;
  if (silencePending_ && in.instanceId != 0 && in.generation != 0 && !in.offline) {
    // Before anything of this block: a gate pushed before the suspension (or before a refused command) and still
    // pending is dropped in ring order (the io thread may never have seen a suspension shorter than a cycle). A full
    // ring keeps the Silence and the resync owed: nothing of this block goes behind it (a command that landed before
    // the retried Silence would be lowered by it), the block's commands are counted as failed and its CV slots marked
    // unsent, and the next block tries the Silence first again. The io thread's own silencing of a suspended slot,
    // when it saw one, stands.
    Command s;
    s.type = CommandType::Silence;
    s.instanceId = in.instanceId;
    s.generation = in.generation;
    s.cutGeneration = uint16_t(in.cuts);
    if (ring.push(s)) { ++res.pushed; silencePending_ = false; resyncOwed_ = false; }   // this block's resync settles it
    else { silenceRefused = true; resyncOwed_ = true; }   // both stay owed: the next block retries them
  }
  {   // M7 Task 12b: a timeline hold's block: the voice producer follows its MIDI before process() (voice_producer.h)
    VoiceBlockInput fin;
    fin.instanceId = in.instanceId; fin.generation = in.generation; fin.offline = in.offline; fin.resetPending = in.resetPending || in.gap || dropped;
    fin.settings = haveSettings_ ? &settings_ : nullptr; fin.midi = &midi_;
    voice_.follow(fin, in.held);
  }
  VoiceBlockInput vin;
  vin.resound = resound;
  vin.forget = forgetHeld;
  vin.lossy = lossy;   // M7 Task 12e
  vin.restate = restate;
  vin.instanceId = in.instanceId; vin.generation = in.generation; vin.hostNanos = in.hostNanos; vin.cycleOffset = in.cycleOffset;
  vin.offline = in.offline; vin.resetPending = resync;
  vin.settings = haveSettings_ ? &settings_ : nullptr; vin.midi = &midi_;
  vin.octave = in.octave; vin.fineCents = in.fineCents; vin.bendRange = in.bendRange;
  // Review round 1 (alignment.h, the enforced budget): a block held for a foreign timeline pushes at most
  // kHeldCommandsPerBlock; the voice producer's share is capped, the events past it dropped and counted (overflow).
  if (in.live) vin.maxCommands = kHeldVoiceCommands;
  const VoiceBlockOutput vout = voice_.process(vin);
  if (vout.overflow) overflow_.fetch_add(uint32_t(vout.overflow), std::memory_order_relaxed);
  activeVoices_.store(voice_.activeVoices(), std::memory_order_relaxed);
  CvBlockInput cin;
  cin.instanceId = in.instanceId; cin.generation = in.generation; cin.hostNanos = in.hostNanos; cin.cycleOffset = in.cycleOffset;
  cin.offline = in.offline; cin.resetPending = resync; cin.settings = haveSettings_ ? &settings_ : nullptr;
  cin.values = in.cvValues;
  const CvBlockOutput cout = cv_.process(cin);
  if (silenceRefused) {
    res.failed += 1 + vout.count + cout.count;
    for (int i = 0; i < cout.count; ++i) cv_.markUnsent(cout.slotOf[size_t(i)]);
    return res;
  }
  int start = 0;
  for (int b = 0; b < vout.batchCount; ++b) {
    const int end = vout.batchEnds[size_t(b)];
    const int count = end - start;
    if (ring.freeSpace() >= size_t(count)) {
      // This is the ring's sole producer: the consumer can only free more space during these pushes.
      for (int i = start; i < end; ++i) pushStamped(ring, vout.commands[size_t(i)], in);
      res.pushed += count;
    } else {
      // The producer already believes the command landed (a gate it recorded low, a note it holds): owe a Silence,
      // which lowers the instance's gates in ring order, and a resync behind it, which makes the producer forget.
      res.failed += count;
      silencePending_ = true;
      resyncOwed_ = true;
    }
    start = end;
  }
  for (int i = 0; i < cout.count; ++i) {
    if (pushStamped(ring, cout.commands[size_t(i)], in)) ++res.pushed;
    else { ++res.failed; cv_.markUnsent(cout.slotOf[size_t(i)]); }   // re-sent next block
  }
  return res;
}

}  // namespace rackbridge::bridge
