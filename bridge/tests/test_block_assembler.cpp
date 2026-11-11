#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "rackbridge/bridge/block_assembler.h"
#include <cmath>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {
RoleSettings voiceSettings(uint32_t generation, uint32_t serial = 1) {
  RoleSettings s;
  s.serial = serial;
  s.generation = generation;
  s.role = Role::Voice;
  s.voice[0].pitchPort = out(1);
  s.voice[0].gatePort = out(2);
  return s;
}
RoleSettings cvSettings(uint32_t generation, uint32_t serial = 1) {
  RoleSettings s;
  s.serial = serial;
  s.generation = generation;
  s.role = Role::Cv;
  s.cv[0].port = out(3);
  s.cv[1].port = out(4);
  return s;
}
BlockAssembler::Input input(uint32_t id, const CycleInfo& c) {
  BlockAssembler::Input in;
  in.instanceId = id;
  in.generation = kGen;
  in.hostNanos = c.cycleStartNanos + 10;   // rendered during this cycle ...
  in.cycleOffset = 512;                     // ... for the device buffer after it (test_voice_producer's end-to-end case)
  in.cvValues[0] = 0.5; in.cvValues[1] = 1.0;
  return in;
}
}  // namespace

TEST_CASE("block assembler: settings, then a note, reach the device buffer as pitch and gate frames") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  REQUIRE(midi.push(MidiEvent{100, 0x90, 72, 100}));
  REQUIRE(midi.push(MidiEvent{300, 0x80, 72, 0}));
  const CycleInfo c1 = r.run();
  const BlockAssembler::Result res = a.process(input(id, c1), settings, midi, r.io->renderRing(id));
  CHECK(res.pushed == 3);   // pitch, gate on, gate off (no velocity port)
  CHECK(res.failed == 0);
  r.run();
  CHECK(r.at(0, 100) == doctest::Approx(0.1f));
  CHECK(r.at(1, 99) == 0.f);
  CHECK(r.at(1, 100) == 0.5f);
  CHECK(r.at(1, 300) == 0.f);
  CHECK(a.activeVoices() == 0);
  CHECK(a.midiOverflow() == 0);
}

TEST_CASE("block assembler: a bend delivered before the block's notes is sorted after them") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  REQUIRE(midi.push(MidiEvent{200, 0xe0, 0, 96}));   // bend up, at offset 200, arrives first (VST3 reconstructs it per block)
  REQUIRE(midi.push(MidiEvent{10, 0x90, 60, 100}));
  const CycleInfo c1 = r.run();
  a.process(input(id, c1), settings, midi, r.io->renderRing(id));
  r.run();
  CHECK(r.at(0, 10) == 0.f);                                    // note 60 at 10: 0 V
  CHECK(r.at(0, 200) == doctest::Approx(0.1f * 2.0f * (96.0f * 128.0f - 8192.0f) / 8192.0f / 12.0f).epsilon(0.01));   // then the bend
}

TEST_CASE("block assembler: a full render ring loses nothing of the CV role; the unsent slots go next block") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(cvSettings(kGen)));
  const CycleInfo c1 = r.run();                    // a cycle first, so the commands can be anchored
  RenderRing& ring = r.io->renderRing(id);
  int filler = 0;
  while (ring.push(setCv(id, 8, 0.f))) ++filler;   // out 8 is nobody's; the ring is full now
  BlockAssembler::Result res = a.process(input(id, c1), settings, midi, ring);
  CHECK(res.pushed == 0);
  CHECK(res.failed == 2);                          // both slots refused and marked unsent
  const CycleInfo c2 = r.run();                    // drains the whole ring (the drain bound is its capacity)
  res = a.process(input(id, c2), settings, midi, ring);
  CHECK(res.pushed == 2);                          // re-sent, the values unchanged
  CHECK(res.failed == 0);
  r.run(); r.run();
  CHECK(r.at(2, kFrames - 1) == doctest::Approx(0.25f));   // CV 1 at 50 % of 0..5 V
  CHECK(r.at(3, kFrames - 1) == doctest::Approx(0.5f));    // CV 2 at 100 %
  CHECK(filler > 100);
  CHECK(a.process(input(id, c2), settings, midi, ring).pushed == 0);   // nothing left to send
}

TEST_CASE("block assembler: the first block after a suspension pushes a Silence before its commands") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  REQUIRE(midi.push(MidiEvent{0, 0x90, 60, 100}));
  CycleInfo c = r.run();
  a.process(input(id, c), settings, midi, r.io->renderRing(id));
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);             // the gate is high
  BlockAssembler::Input off = input(id, c);        // an export shorter than a cycle: the io thread never saw it
  off.offline = true;
  CHECK(a.process(off, settings, midi, r.io->renderRing(id)).pushed == 0);
  BlockAssembler::Input lift = input(id, r.run());
  lift.lifted = true;
  const BlockAssembler::Result res = a.process(lift, settings, midi, r.io->renderRing(id));
  CHECK(res.pushed == 1);                          // the Silence only: the producers remember nothing
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.f);              // the gate went low with it
  CHECK(a.activeVoices() == 0);
}

TEST_CASE("block assembler: a Silence the full ring refused stays owed: it goes first on the next block and nothing of the lift's block overtakes it") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  REQUIRE(midi.push(MidiEvent{0, 0x90, 60, 100}));
  a.process(input(id, r.run()), settings, midi, r.io->renderRing(id));
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);                                // the gate is high
  BlockAssembler::Input lift = input(id, r.run());                    // the cycle first: the io thread drains the ring every cycle
  lift.lifted = true;
  RenderRing& ring = r.io->renderRing(id);
  while (ring.push(cmd(id, CommandType::ClockConfig))) {}             // full (a ClockConfig without a clock entry is a no-op at the drain)
  REQUIRE(midi.push(MidiEvent{0, 0x90, 64, 100}));                    // a second note arrives with the lift
  BlockAssembler::Result res = a.process(lift, settings, midi, ring);
  CHECK(res.pushed == 0);
  CHECK(res.failed == 4);                                             // the Silence, the lift's gate-off of 60, 64's pitch and gate: nothing goes behind an owed Silence
  BlockAssembler::Input next = input(id, r.run());                    // the io thread drained the ring
  res = a.process(next, settings, midi, ring);
  Command first; REQUIRE(ring.peek(first));
  CHECK(first.type == CommandType::Silence);
  CHECK(res.pushed == 2);                                             // the owed Silence, then the resync's gate-off of 64 (redundant behind it)
  CHECK(a.activeVoices() == 0);                                       // the lost note is the counted limitation, and the producer forgot it
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.f);                                 // the first note's gate went low with it
}

TEST_CASE("block assembler: a voice command the full ring refused owes a Silence and a resync: the gate does not stay high") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  REQUIRE(midi.push(MidiEvent{0, 0x90, 60, 100}));
  a.process(input(id, r.run()), settings, midi, r.io->renderRing(id));
  r.run();
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);                              // the gate is high
  BlockAssembler::Input in = input(id, r.run());
  RenderRing& ring = r.io->renderRing(id);
  while (ring.push(cmd(id, CommandType::ClockConfig))) {}             // full
  REQUIRE(midi.push(MidiEvent{0, 0x80, 60, 0}));
  BlockAssembler::Result res = a.process(in, settings, midi, ring);
  CHECK(res.pushed == 0);
  CHECK(res.failed == 1);                                             // the note-off's SetGate 0, refused
  res = a.process(input(id, r.run()), settings, midi, ring);          // the io thread drained the ring
  Command first;
  CHECK(ring.peek(first));
  CHECK(first.type == CommandType::Silence);
  CHECK(res.pushed == 2);                                             // the owed Silence, then (phase D fixes C) the recovery's
  CHECK(res.failed == 0);                                             // statement of the configured gate: low
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.f);                                 // lowered by the Silence
  CHECK(a.activeVoices() == 0);
  CHECK(a.process(input(id, r.run()), settings, midi, ring).pushed == 0);   // nothing owed any more
}

TEST_CASE("block assembler: the notes of a block a refused Silence discarded are forgotten when the Silence lands") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  RoleSettings s = voiceSettings(kGen);
  s.legato = true;                                                    // Mono legato: a second held key is PitchOnly
  REQUIRE(settings.push(s));
  REQUIRE(midi.push(MidiEvent{0, 0x90, 60, 100}));
  a.process(input(id, r.run()), settings, midi, r.io->renderRing(id));
  REQUIRE(midi.push(MidiEvent{0, 0x80, 60, 0}));
  a.process(input(id, r.run()), settings, midi, r.io->renderRing(id));
  r.run();
  REQUIRE(r.at(1, kFrames - 1) == 0.f);
  BlockAssembler::Input lift = input(id, r.run());
  lift.lifted = true;
  lift.resetPending = true;                                           // an activation
  RenderRing& ring = r.io->renderRing(id);
  while (ring.push(cmd(id, CommandType::ClockConfig))) {}             // full
  REQUIRE(midi.push(MidiEvent{0, 0x90, 64, 100}));                    // pressed and held during the refused block
  BlockAssembler::Result res = a.process(lift, settings, midi, ring);
  CHECK(res.pushed == 0);
  CHECK(res.failed == 3);                                             // the Silence, 64's pitch and gate
  res = a.process(input(id, r.run()), settings, midi, ring);          // the Silence lands
  Command first; REQUIRE(ring.peek(first));
  CHECK(first.type == CommandType::Silence);
  CHECK(res.failed == 0);
  CHECK(a.activeVoices() == 0);                                       // 64 never reached the device: forgotten
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.f);
  REQUIRE(midi.push(MidiEvent{0, 0x90, 67, 100}));                    // a second key while 64 is still held
  res = a.process(input(id, r.run()), settings, midi, ring);
  CHECK(res.pushed == 2);                                             // pitch and gate on: a new note, not PitchOnly
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);
  CHECK(a.activeVoices() == 1);
}

TEST_CASE("block assembler: a note in the lift's block goes behind the Silence and sounds") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  BlockAssembler::Input lift = input(id, r.run());
  lift.lifted = true;
  REQUIRE(midi.push(MidiEvent{0, 0x90, 60, 100}));
  const BlockAssembler::Result res = a.process(lift, settings, midi, r.io->renderRing(id));
  Command first; REQUIRE(r.io->renderRing(id).peek(first));
  CHECK(first.type == CommandType::Silence);
  CHECK(res.pushed == 3);                                             // the Silence, then pitch and gate
  CHECK(res.failed == 0);
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);                                // a Silence behind the gate would have lowered it
}

TEST_CASE("block assembler: a role change's lease shrink lowers the sounding gate, the resync leaves its port alone; settings of another generation are silence") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  const auto lease = [&](uint32_t revision, uint16_t mask) {
    Command l = cmd(id, CommandType::SetLease);
    l.revision = revision;
    l.ports = maskPorts(mask);
    REQUIRE(r.io->controlRing(id).push(l));
  };
  lease(2, 0x3);                         // outs 1 and 2
  RoleSettings v = voiceSettings(kGen);
  v.revision = 2;
  REQUIRE(settings.push(v));
  REQUIRE(midi.push(MidiEvent{0, 0x90, 60, 100}));
  CycleInfo c = r.run();
  a.process(input(id, c), settings, midi, r.io->renderRing(id));
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);   // gate high
  lease(3, 0);                           // the role change: the shrink first (out 2 goes to 0), then the CV grant
  lease(4, 0xc);                         // outs 3 and 4
  RoleSettings cv = cvSettings(kGen, 2);
  cv.revision = 4;
  REQUIRE(settings.push(cv));
  c = r.run();
  BlockAssembler::Result res = a.process(input(id, c), settings, midi, r.io->renderRing(id));
  CHECK(res.pushed == 2);                // two CV slots; no gate-off on a port the CV settings do not name
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.f);
  CHECK(r.io->counters().fenced == 0);
  BlockAssembler::Input stale = input(id, c);
  stale.generation = kGen + 1;           // the bridge restarted; main has not re-pushed for it
  res = a.process(stale, settings, midi, r.io->renderRing(id));
  CHECK(res.pushed == 0);
}

TEST_CASE("block assembler: more MIDI than a block holds is counted; the whole ring is popped in one block") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  int pushed = 0;
  for (int i = 0; i < 511; ++i) if (midi.push(MidiEvent{i % 512, 0xb0, 1, uint8_t(i & 0x7f)})) ++pushed;   // CC1, no mod port: no commands
  CHECK(pushed == 511);
  const CycleInfo c = r.run();
  a.process(input(id, c), settings, midi, r.io->renderRing(id));
  CHECK(a.midiOverflow() == uint32_t(511 - MidiBlock::kMaxEvents));
  MidiEvent e;
  CHECK_FALSE(midi.pop(e));   // everything was popped this block
}

TEST_CASE("block assembler: a mod zero the full ring refused is restored by the resync behind the owed Silence") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  RoleSettings s = voiceSettings(kGen);
  s.modPort = out(3);
  REQUIRE(settings.push(s));
  REQUIRE(midi.push(MidiEvent{0, 0xb0, 1, 100}));
  a.process(input(id, r.run()), settings, midi, r.io->renderRing(id));
  r.run();
  REQUIRE(r.at(2, kFrames - 1) == doctest::Approx(100.f / 127.f * 0.5f));   // the mod output is up
  BlockAssembler::Input in = input(id, r.run());
  RenderRing& ring = r.io->renderRing(id);
  while (ring.push(cmd(id, CommandType::ClockConfig))) {}             // full
  REQUIRE(midi.push(MidiEvent{0, 0xb0, 1, 0}));
  BlockAssembler::Result res = a.process(in, settings, midi, ring);
  CHECK(res.pushed == 0);
  CHECK(res.failed == 1);                                             // the zero, refused
  res = a.process(input(id, r.run()), settings, midi, ring);          // the io thread drained the ring
  CHECK(res.pushed == 3);                                             // the owed Silence (CV levels hold), the mod value again,
  CHECK(res.failed == 0);                                             // and (phase D fixes C) the gate stated low
  r.run(); r.run();
  CHECK(r.at(2, kFrames - 1) == 0.f);
}

namespace {
void checkRefusedNote(VoiceMode mode, size_t freeSlots, int commands) {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  RoleSettings s = voiceSettings(kGen);
  s.voices = 2;
  s.mode = mode;
  s.voice[1].pitchPort = out(3);
  s.voice[1].gatePort = out(4);
  s.velocityPort = out(5);
  REQUIRE(settings.push(s));
  RenderRing& ring = r.io->renderRing(id);
  REQUIRE(a.process(input(id, r.run()), settings, midi, ring).pushed == 0);   // initialise without a note
  const BlockAssembler::Input in = input(id, r.run());
  for (size_t i = 0; i < RenderRing::kCapacity - freeSlots; ++i)
    REQUIRE(ring.push(cmd(id, CommandType::ClockConfig)));   // no clock entry: harmless filler
  REQUIRE(midi.push(MidiEvent{0, 0x90, 72, 100}));
  BlockAssembler::Result res = a.process(in, settings, midi, ring);
  CHECK(res.pushed == 0);
  CHECK(res.failed == commands);
  const CycleInfo drained = r.run();
  CHECK(r.allZero(1));
  CHECK(r.allZero(3));
  CHECK(r.allZero(0));                             // even the note's pitch and velocity were refused
  CHECK(r.allZero(4));

  res = a.process(input(id, drained), settings, midi, ring);
  Command first;
  REQUIRE(ring.peek(first));
  CHECK(first.type == CommandType::Silence);       // a refused batch still owes the usual recovery
  CHECK(res.failed == 0);
  CHECK(a.activeVoices() == 0);
  r.run();
  CHECK(r.allZero(1));
  CHECK(r.allZero(3));

  REQUIRE(midi.push(MidiEvent{0, 0x90, 74, 100}));
  res = a.process(input(id, r.run()), settings, midi, ring);
  CHECK(res.pushed == commands);
  CHECK(res.failed == 0);
  r.run();
  // Poly may continue round-robin after the forgotten note; Mono starts both pairs again.
  CHECK(r.at(1, kFrames - 1) + r.at(3, kFrames - 1) == (mode == VoiceMode::Mono ? 1.f : 0.5f));
}
}  // namespace

TEST_CASE("block assembler: a five-command Mono unison note is refused whole with three ring slots free") {
  checkRefusedNote(VoiceMode::Mono, 3, 5);
}

TEST_CASE("block assembler: a three-command Poly note is refused whole with two ring slots free") {
  checkRefusedNote(VoiceMode::Poly, 2, 3);
}

TEST_CASE("block assembler: same-offset Poly notes are separate batches and the first fits exactly") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  RoleSettings s = voiceSettings(kGen);
  s.voices = 2;
  s.mode = VoiceMode::Poly;
  s.voice[1].pitchPort = out(3);
  s.voice[1].gatePort = out(4);
  s.velocityPort = out(5);
  REQUIRE(settings.push(s));
  RenderRing& ring = r.io->renderRing(id);
  a.process(input(id, r.run()), settings, midi, ring);
  const BlockAssembler::Input in = input(id, r.run());
  for (size_t i = 0; i < RenderRing::kCapacity - 3; ++i)
    REQUIRE(ring.push(cmd(id, CommandType::ClockConfig)));
  REQUIRE(midi.push(MidiEvent{0, 0x90, 72, 100}));
  REQUIRE(midi.push(MidiEvent{0, 0x90, 76, 90}));
  const BlockAssembler::Result res = a.process(in, settings, midi, ring);
  CHECK(res.pushed == 3);
  CHECK(res.failed == 3);
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);
  CHECK(r.allZero(3));
  CHECK(r.at(4, kFrames - 1) == doctest::Approx(100.f / 127.f * 0.5f));
}

TEST_CASE("block assembler: a mute and its end drained before one block keep the other voices sounding") {
  // M3 (Codex round 3): main pushes the mute's settings and its end's before this block runs; the assembler keeps only
  // the last, whose flags read as before. The producer decides on the voicing and the revision (handOver): no
  // gateOffAll, every held note keeps sounding and is stated again under the new revision.
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  RoleSettings s = voiceSettings(kGen);
  s.voices = 2;
  s.mode = VoiceMode::Poly;
  s.voice[1].pitchPort = out(3);
  s.voice[1].gatePort = out(4);
  REQUIRE(settings.push(s));
  REQUIRE(midi.push(MidiEvent{0, 0x90, 60, 100}));   // voice 0
  REQUIRE(midi.push(MidiEvent{0, 0x90, 64, 100}));   // voice 1
  const CycleInfo c1 = r.run();
  a.process(input(id, c1), settings, midi, r.io->renderRing(id));
  r.run();
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);   // both gates high
  REQUIRE(r.at(3, kFrames - 1) == 0.5f);
  RoleSettings muted = s;
  muted.serial = 2;
  muted.revision = 4;
  muted.voice[0].calibrating = true;
  RoleSettings back = muted;
  back.serial = 3;
  back.revision = 5;
  back.voice[0].calibrating = false;
  REQUIRE(settings.push(muted));
  REQUIRE(settings.push(back));             // both popped by the next block
  const CycleInfo c2 = r.run();
  a.process(input(id, c2), settings, midi, r.io->renderRing(id));
  r.run();
  CHECK(r.at(1, 0) == 0.5f);                // no gate-off from a resync: voice 0 ...
  CHECK(r.at(1, kFrames - 1) == 0.5f);
  CHECK(r.at(3, 0) == 0.5f);                // ... and voice 1 keep sounding
  CHECK(r.at(3, kFrames - 1) == 0.5f);
  CHECK(r.at(0, kFrames - 1) == 0.f);       // voice 0 at note 60 (0 V)
  CHECK(r.at(2, kFrames - 1) == doctest::Approx(0.1f * 4.0f / 12.0f));   // voice 1 at note 64
  CHECK(a.activeVoices() == 2);
  REQUIRE(midi.push(MidiEvent{0, 0x80, 64, 0}));
  const CycleInfo c3 = r.run();
  a.process(input(id, c3), settings, midi, r.io->renderRing(id));
  r.run();
  CHECK(r.at(3, kFrames - 1) == 0.f);       // the allocator kept voice 1's note: its note-off lands
  CHECK(r.at(1, kFrames - 1) == 0.5f);
}

TEST_CASE("block assembler: a grant after the mute, before its gate-off is due under a positive trim, leaves the gate low") {
  // M3 (Codex round 4): the mute's gate-off waits for the timing trim; Output-trim Test armed meanwhile is a grant of
  // its own, whose SetLease drops that gate-off with the old revision. The hand-over under the Test's revision states
  // the calibrating voice's gate low again, so the gate does not stay high for the rest of the run.
  Rig r(3 * kFrames);   // every deadline lands three buffers later
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  const auto lease = [&](uint32_t revision, uint16_t mask) {
    Command c = cmd(id, CommandType::SetLease);
    c.revision = revision;
    c.ports = maskPorts(mask);
    REQUIRE(r.io->controlRing(id).push(c));
    r.run();   // the renderer takes the grant before any settings under it are pushed (PushRoleSettings' rule)
  };
  const auto block = [&](const RoleSettings* next) {
    if (next) REQUIRE(settings.push(*next));
    const CycleInfo c = r.run();
    a.process(input(id, c), settings, midi, r.io->renderRing(id));
  };
  lease(3, 0x000f);   // outs 1-4: voice 0 (pitch out 1, gate out 2), voice 1 (pitch out 3, gate out 4)
  RoleSettings s = voiceSettings(kGen);
  s.revision = 3;
  s.voices = 2;
  s.mode = VoiceMode::Poly;
  s.voice[1].pitchPort = out(3);
  s.voice[1].gatePort = out(4);
  REQUIRE(midi.push(MidiEvent{0, 0x90, 60, 100}));   // voice 0
  REQUIRE(midi.push(MidiEvent{0, 0x90, 64, 100}));   // voice 1
  block(&s);
  for (int i = 0; i < 6; ++i) r.run();
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);   // both gates high
  REQUIRE(r.at(3, kFrames - 1) == 0.5f);
  lease(4, 0x000f);                         // the mute's grant
  RoleSettings muted = s;
  muted.serial = 2;
  muted.revision = 4;
  muted.voice[0].calibrating = true;
  block(&muted);                            // its gate-off is due three buffers after the next cycle
  r.run();
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);   // still pending
  lease(5, 0x001f);                         // Output-trim Test on out 5: drops the pending gate-off of revision 4
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);
  RoleSettings test = muted;
  test.serial = 3;
  test.revision = 5;
  block(&test);
  for (int i = 0; i < 6; ++i) r.run();
  CHECK(r.at(1, kFrames - 1) == 0.f);       // the calibrating voice's gate ends low
  CHECK(r.at(3, kFrames - 1) == 0.5f);      // voice 1 keeps sounding
  CHECK(a.activeVoices() == 2);
}

TEST_CASE("M7: a foreign engine's block: every timed command is stamped on Live's timeline and lands by the io core's clock") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  REQUIRE(midi.push(MidiEvent{100, 0x90, 72, 100}));
  const CycleInfo c1 = r.run();   // the device's newest cycle: c1.outputSample plays at c1.outputHostNanos
  // Live: 44.1 kHz, its block's first frame plays at Live sample 9000, at host c1.outputHostNanos + 2 ms.
  LiveCycle live;
  live.generation = 1;
  live.frames = 256;
  live.rate = 44100.0;
  live.outputSample = 9000;
  live.outputHostNanos = c1.outputHostNanos + 2'000'000;
  BlockAssembler::Input in = input(id, c1);
  in.cycleOffset = 0;
  in.live = &live;
  in.liveSample = 9000;
  in.deltaNanos = 13'000'000;   // Δ: the engine plays 13 ms after Live's sample (past this device's writable horizon)
  const BlockAssembler::Result res = a.process(in, settings, midi, r.io->renderRing(id));
  CHECK(res.pushed == 2);   // pitch and gate on
  // The gate at Live frame 100: host c1.outputHostNanos + 2 ms + 100 / 44.1 kHz + 13 ms; on the device (48 kHz,
  // c1.outputSample at c1.outputHostNanos): c1.outputSample + round((15 ms + 2.2676 ms) * 48 kHz) = +829, frame 317 of c2.
  const int64_t due = c1.outputSample + int64_t(std::llround((15'000'000.0 + 100.0 * 1e9 / 44100.0) * 48000.0 / 1e9));
  const CycleInfo c2 = r.run();
  const int frame = int(due - c2.outputSample);
  REQUIRE(frame >= 0);
  REQUIRE(frame < kFrames);
  CHECK(r.at(1, frame - 1) == 0.f);
  CHECK(r.at(1, frame) == 0.5f);
  CHECK(r.io->counters().unanchored == 0);
}

TEST_CASE("review round 1: a failed anchor read after the lock stamps from the last accepted cycle, not an empty record") {
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceSettings(kGen)));
  const CycleInfo c1 = r.run();
  // Live (48 kHz, 256-frame cycles) locks over three records; the fourth block's read fails (a torn seqlock read).
  LiveCycle rec;
  rec.generation = 1;
  rec.frames = 256;
  rec.rate = 48000.0;
  FrameLock lock;
  FrameLock::Result res;
  for (int64_t k = 0; k < 4; ++k) {
    rec.startNanos = c1.outputHostNanos + uint64_t(k) * 5'333'333;
    rec.outputSample = 9000 + k * 256;
    rec.outputHostNanos = rec.startNanos + 4'000'000;
    res = lock.onBlock(rec.startNanos + 100'000, 256, &rec);
  }
  REQUIRE(res.locked);
  const FrameLock::Result failed = lock.onBlock(rec.startNanos + 5'433'333, 256, nullptr);
  REQUIRE(failed.locked);
  REQUIRE(midi.push(MidiEvent{0, 0x90, 72, 100}));
  BlockAssembler::Input in = input(id, c1);
  in.cycleOffset = 0;
  in.live = &failed.cycle;   // what ProcessBlock passes (RackBridge.mm)
  in.liveSample = failed.liveSample;
  in.deltaNanos = 13'000'000;
  REQUIRE(a.process(in, settings, midi, r.io->renderRing(id)).pushed == 2);
  Command c;
  REQUIRE(r.io->renderRing(id).pop(c));
  CHECK(c.timeBase == TimeBase::DueHost);
  // Due at the block's Live sample through the last good record, plus Δ: far from 0 (an empty record would give ~Δ).
  CHECK(c.hostNanos == liveSampleToHost(rec, failed.liveSample) + 13'000'000);
  CHECK(c.hostNanos > c1.outputHostNanos);
}

TEST_CASE("review round 1: a held block's push is bounded by the enforced budget; the excess is counted, never silent") {
  for (bool held : {false, true}) {
    CAPTURE(held);
    Rig r;
    const uint32_t id = r.io->allocate();
    BlockAssembler a;
    SettingsRing settings;
    MidiRing midi;
    REQUIRE(settings.push(voiceSettings(kGen)));
    for (int n = 0; n < 60; ++n) REQUIRE(midi.push(MidiEvent{n, uint8_t(n % 2 ? 0x80 : 0x90), uint8_t(60 + n / 2), 100}));
    const CycleInfo c1 = r.run();
    LiveCycle live;
    live.generation = 1;
    live.frames = 256;
    live.rate = 48000.0;
    live.outputSample = 9000;
    live.outputHostNanos = c1.outputHostNanos + 2'000'000;
    BlockAssembler::Input in = input(id, c1);
    if (held) {
      in.live = &live;
      in.liveSample = 9000;
      in.deltaNanos = 13'000'000;
    }
    const BlockAssembler::Result res = a.process(in, settings, midi, r.io->renderRing(id));
    if (held) {
      CHECK(res.pushed <= kHeldVoiceCommands);
      CHECK(res.pushed + 2 + 1 + 8 <= kHeldCommandsPerBlock);   // with the producer's 2, a Silence and the CV slots
      CHECK(a.overflow() > 0);                                   // the events past the cap are counted
    } else {
      CHECK(res.pushed > kHeldVoiceCommands);                    // Live's own device: v0.1's cap of 64
    }
    CHECK(res.failed == 0);
  }
}

TEST_CASE("review rounds 2-3: sixteen held instances at the full budget, loop-split blocks, the largest admitted lead: nothing dropped") {
  // The destination: 512-frame cycles at 48 kHz, global trimMs 32 ms (1536 frames on every due sample: the largest the
  // admission takes here, 32 of 32 blocks; 42 ms before phase D fixes counted Live's output lead, T13-1). Live: 256-frame
  // cycles at 48 kHz, its jack 10 ms later than the destination's. The admission (alignment.h) must accept this lead.
  DeviceLatency dev, liveLat;
  dev.rate = 48000.0;
  dev.bufferFrames = 512;
  dev.streams = {StreamLatency{1, 8, 0}};
  liveLat.rate = 48000.0;
  liveLat.bufferFrames = 256;
  liveLat.deviceLatency = 480;
  liveLat.streams = {StreamLatency{1, 8, 0}};
  const int64_t jackLive = jackLatencyNanos(liveLat, 1), jackDev = jackLatencyNanos(dev, 1);
  const int64_t cd = commonDelayNanos(liveLat, 1, {ForeignEngine{dev, 1}});
  const int64_t delta = alignmentDelta(jackLive, jackDev, cd, 0.0, 50.0);
  const int64_t lead = commandLeadNanos(cd, jackLive, jackDev, 0.0, 32.0, 50.0);
  REQUIRE(liveBlocksHeld(dev, liveLat, lead) == kMaxLiveBlocksHeld);                                    // admitted, at the bound
  REQUIRE(liveBlocksHeld(dev, liveLat, commandLeadNanos(cd, jackLive, jackDev, 0.0, 33.0, 50.0)) > kMaxLiveBlocksHeld);   // refused
  Rig r(1536);
  std::array<uint32_t, 16> ids{};
  for (uint32_t& id : ids) { id = r.io->allocate(); REQUIRE(id != 0); }
  const uint64_t base = r.nanos;
  const uint64_t liveCycleNanos = kCycleNanos / 2;   // 256 frames
  int failed = 0;
  for (int j = 0; j < 150; ++j) {           // 150 destination cycles = 300 Live blocks, well past the lead
    for (int half = 0; half < 2; ++half) {
      const int64_t k = 2 * j + half;
      LiveCycle live;
      live.generation = 3;
      live.frames = 256;
      live.rate = 48000.0;
      live.startNanos = base + uint64_t(k) * liveCycleNanos;
      live.outputSample = 1000 + k * 256;
      live.outputHostNanos = live.startNanos + 2 * liveCycleNanos;
      // Review round 3: every Live cycle in two 128-frame blocks (a loop split: the doubling the admission allows for),
      // each instance at its whole held budget in each block.
      for (int blk = 0; blk < 2; ++blk) {
        for (uint32_t id : ids) {
          for (int i = 0; i < kHeldCommandsPerBlock; ++i) {
            Command c;
            c.type = CommandType::SetCv;
            c.instanceId = id;
            c.generation = kGen;
            c.port = out(1 + i % 8);
            c.value = 0.01f * float(i % 8);
            c.hostNanos = live.startNanos + 200'000 + uint64_t(blk) * 50'000;
            c.cycleOffset = i * 4;   // inside the 128-frame block
            stampAtHost(c, live, live.outputSample + 128 * blk, delta);
            if (!r.io->renderRing(id).push(c)) ++failed;
          }
        }
      }
    }
    r.run();
  }
  CHECK(failed == 0);
  const IoCore::Counters n = r.io->counters();
  CHECK(n.dropped == 0);       // the pending list never overflowed
  CHECK(n.unanchored == 0);
  CHECK(n.drained == uint64_t(150) * 2 * 2 * 16 * kHeldCommandsPerBlock);
}

TEST_CASE("phase D fixes (T13-1): sixteen held instances at the largest admitted lead with a destination buffer below Live's: nothing dropped") {
  // Task 13's review: a destination of 64 frames under Live's 256-frame cycles (loop-split into 2 x 128), Live's output
  // one buffer after its cycle's start, the commands spread over each block. Admitted at 32 blocks with the budget that
  // left out Live's output lead, 16 instances at their full budget overflowed the pending list (8412 dropped). With the
  // lead counted, the largest admitted trim keeps every command.
  DeviceLatency dev, liveLat;
  dev.rate = 48000.0;
  dev.bufferFrames = 64;
  dev.streams = {StreamLatency{1, 8, 0}};
  liveLat.rate = 48000.0;
  liveLat.bufferFrames = 256;
  liveLat.streams = {StreamLatency{1, 8, 0}};
  const int64_t cd = commonDelayNanos(liveLat, 1, {ForeignEngine{dev, 1}});
  const double deviceTrim = 28.8;
  const int64_t delta = alignmentDelta(0, 0, cd, deviceTrim, 50.0);
  double trimMs = -1.0;   // the largest global trim the admission takes (0.1 ms steps)
  for (int t = 0; t <= 500; ++t)
    if (liveBlocksHeld(dev, liveLat, commandLeadNanos(cd, 0, 0, deviceTrim, t / 10.0, 50.0)) <= kMaxLiveBlocksHeld) trimMs = t / 10.0;
  REQUIRE(trimMs >= 0.0);
  CHECK(liveBlocksHeld(dev, liveLat, commandLeadNanos(cd, 0, 0, deviceTrim, 50.0, 50.0)) > kMaxLiveBlocksHeld);   // the review's case
  constexpr int kF = 64;
  Rig r(int(std::llround(trimMs * 48.0)));
  std::array<uint32_t, 16> ids{};
  for (uint32_t& id : ids) { id = r.io->allocate(); REQUIRE(id != 0); }
  const uint64_t destNanos = kCycleNanos * kF / kFrames;
  const uint64_t liveCycleNanos = 4 * destNanos;   // 256 frames
  const uint64_t base = r.nanos;
  int failed = 0;
  for (int d = 0; d < 800; ++d) {               // 200 Live cycles, well past the lead
    if (d % 4 == 0) {                           // Live cycle k starts with this destination cycle and renders both blocks
      const int64_t k = d / 4;
      LiveCycle live;
      live.generation = 3;
      live.frames = 256;
      live.rate = 48000.0;
      live.startNanos = base + uint64_t(k) * liveCycleNanos;
      live.outputSample = 1000 + k * 256;
      live.outputHostNanos = live.startNanos + liveCycleNanos;
      for (int blk = 0; blk < 2; ++blk)
        for (uint32_t id : ids)
          for (int i = 0; i < kHeldCommandsPerBlock; ++i) {
            Command c;
            c.type = CommandType::SetCv;
            c.instanceId = id;
            c.generation = kGen;
            c.port = out(1 + i % 8);
            c.value = 0.01f * float(i % 8);
            c.hostNanos = live.startNanos + 100'000;
            c.cycleOffset = i * 4;              // over the 128-frame block
            stampAtHost(c, live, live.outputSample + 128 * blk, delta);
            if (!r.io->renderRing(id).push(c)) ++failed;
          }
    }
    r.run(true, kF);
  }
  CHECK(failed == 0);
  const IoCore::Counters n = r.io->counters();
  CHECK(n.dropped == 0);
  CHECK(n.unanchored == 0);
  CHECK(n.drained == uint64_t(200) * 2 * 16 * kHeldCommandsPerBlock);
}

TEST_CASE("phase D fixes B (Codex fixD #2): after 170.7 ms without timestamps, sixteen instances' waiting commands never overflow the pending list") {
  // Codex's capacity case: 16 instances, Live 256 at 48 kHz in two blocks per cycle, 20 commands per block, a 512-frame
  // destination: 16 cycles (170.7 ms) without timestamps leave 1280 commands in each ring (below its 2047) and 20480 in
  // all, more than the shared pending list's 16384. Before: 4096 dropped at the recovery, no Silence owed. Now the drain
  // takes from a ring only what the list can hold this cycle: the rest waits in order; nothing is dropped.
  DeviceLatency dev, liveLat;
  dev.rate = 48000.0;
  dev.bufferFrames = 512;
  dev.streams = {StreamLatency{1, 8, 0}};
  liveLat.rate = 48000.0;
  liveLat.bufferFrames = 256;
  liveLat.streams = {StreamLatency{1, 8, 0}};
  const int64_t cd = commonDelayNanos(liveLat, 1, {ForeignEngine{dev, 1}});
  const int64_t delta = alignmentDelta(0, 0, cd, 0.0, 50.0);
  Rig r;
  std::array<uint32_t, 16> ids{};
  for (uint32_t& id : ids) { id = r.io->allocate(); REQUIRE(id != 0); }
  const uint64_t liveCycleNanos = kCycleNanos / 2;
  const uint64_t base = r.nanos;
  int failed = 0;
  uint64_t pushed = 0;
  for (int d = 0; d < 120; ++d) {
    for (int half = 0; half < 2; ++half) {
      const int64_t k = 2 * d + half;
      LiveCycle live;
      live.generation = 3;
      live.frames = 256;
      live.rate = 48000.0;
      live.startNanos = base + uint64_t(k) * liveCycleNanos;
      live.outputSample = 1000 + k * 256;
      live.outputHostNanos = live.startNanos + liveCycleNanos;
      for (int blk = 0; blk < 2; ++blk)
        for (uint32_t id : ids)
          for (int i = 0; i < 20; ++i) {
            Command c;
            c.type = CommandType::SetCv;
            c.instanceId = id;
            c.generation = kGen;
            c.port = out(1 + i % 8);
            c.value = 0.01f * float(i % 8);
            c.hostNanos = live.startNanos + 100'000;
            c.cycleOffset = i * 6;
            stampAtHost(c, live, live.outputSample + 128 * blk, delta);
            if (r.io->renderRing(id).push(c)) ++pushed; else ++failed;
          }
    }
    r.run(!(d >= 40 && d < 56));   // cycles 40-55 without timestamps: 170.7 ms
  }
  for (int d = 0; d < 20; ++d) r.run();   // the rest drains
  CHECK(failed == 0);
  const IoCore::Counters n = r.io->counters();
  CHECK(n.dropped == 0);
  CHECK(n.unanchored == 0);
  CHECK(n.drained == pushed);
}

TEST_CASE("phase D fixes C (Codex fixD2 #1): a gate taken over from a CV level whose low the full ring refused is low after the recovery") {
  // The instance drives out 2 as a CV at 5 V; new settings make out 2 a voice gate. The resync's one gate-low cannot
  // enter the full ring (the producer has recorded the new settings all the same); the recovery's Silence holds CV
  // levels. Before: out 2 stayed at 5 V until a note. Now every recovery after a refused push states every configured
  // gate low.
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  RoleSettings cv = cvSettings(kGen);
  cv.cv[0].port = out(2);
  REQUIRE(settings.push(cv));
  BlockAssembler::Input in = input(id, r.run());
  in.cvValues[0] = 1.0;                                        // 5 V (0..5 V range)
  a.process(in, settings, midi, r.io->renderRing(id));
  r.run();
  r.run();
  REQUIRE(r.at(1, kFrames - 1) == doctest::Approx(0.5f));
  RenderRing& ring = r.io->renderRing(id);
  const BlockAssembler::Input next = input(id, r.run());
  while (ring.push(cmd(id, CommandType::ClockConfig))) {}     // full
  REQUIRE(settings.push(voiceSettings(kGen, 2)));               // out 2 is voice 1's gate now
  BlockAssembler::Result res = a.process(next, settings, midi, ring);
  CHECK(res.failed >= 1);                                       // the gate-low, refused
  a.process(input(id, r.run()), settings, midi, ring);          // drained: the Silence and the recovery
  r.run();
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.f);
}

TEST_CASE("phase D fixes C (audit): the CV producer re-sends a settings change's levels that the full ring refused") {
  // CvProducer records a level as sent when it emits it; the assembler marks every refused one unsent (markUnsent), so
  // the next block sends it again: nothing is believed sent that did not enter the ring.
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(cvSettings(kGen)));
  a.process(input(id, r.run()), settings, midi, r.io->renderRing(id));
  RoleSettings moved = cvSettings(kGen, 2);
  moved.cv[0].port = out(5);                                    // a settings change: the levels go to the new ports
  RenderRing& ring = r.io->renderRing(id);
  r.run();
  const BlockAssembler::Input next = input(id, r.run());
  while (ring.push(cmd(id, CommandType::ClockConfig))) {}
  REQUIRE(settings.push(moved));
  BlockAssembler::Result res = a.process(next, settings, midi, ring);
  CHECK(res.failed == 2);
  res = a.process(input(id, r.run()), settings, midi, ring);
  CHECK(res.pushed == 2);
  r.run();
  r.run();
  CHECK(r.at(4, kFrames - 1) == doctest::Approx(0.25f));       // out 5 at 2.5 V
}
