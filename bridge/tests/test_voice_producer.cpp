// VoiceProducer: MIDI events of a block to commands, then end to end through IoCore with the fake cycles.
#include "doctest/doctest.h"
#include "io_core_fixture.h"
#include "rackbridge/bridge/voice_producer.h"
#include "rackbridge/pitch.h"
#include <initializer_list>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {

constexpr uint32_t kId = 0x21;
constexpr uint32_t kGeneration = 5;

RoleSettings voiceSettings(int voices = 1, VoiceMode mode = VoiceMode::Mono, bool legato = false) {
  RoleSettings s;
  s.serial = 1;
  s.generation = kGeneration;
  s.revision = 3;
  s.role = Role::Voice;
  s.voices = voices;
  s.mode = mode;
  s.legato = legato;
  for (int v = 0; v < VoiceSettings::kMaxVoices; ++v) {
    s.voice[size_t(v)].pitchPort = out(1 + v);
    s.voice[size_t(v)].gatePort = PortId{PortKind::Es5Gate, uint8_t(1 + v)};
  }
  s.velocityPort = out(5);
  s.modPort = out(6);
  return s;
}

VoiceBlockInput input(const RoleSettings& s, const MidiBlock& m) {
  VoiceBlockInput in;
  in.instanceId = kId;
  in.generation = kGeneration;
  in.hostNanos = 1'000'000;
  in.cycleOffset = 256;
  in.settings = &s;
  in.midi = &m;
  return in;
}

MidiEvent noteOn(int offset, int note, int vel) { return MidiEvent{offset, 0x90, uint8_t(note), uint8_t(vel)}; }
MidiEvent noteOff(int offset, int note) { return MidiEvent{offset, 0x80, uint8_t(note), 0}; }
MidiEvent bend(int offset, int v14) { return MidiEvent{offset, 0xe0, uint8_t(v14 & 0x7f), uint8_t(v14 >> 7)}; }
MidiEvent cc(int offset, int num, int val) { return MidiEvent{offset, 0xb0, uint8_t(num), uint8_t(val)}; }
MidiEvent aftertouch(int offset, int val) { return MidiEvent{offset, 0xd0, uint8_t(val), 0}; }
MidiBlock block(std::initializer_list<MidiEvent> evs) {
  MidiBlock m;
  for (const MidiEvent& e : evs) m.events[size_t(m.count++)] = e;
  return m;
}

}  // namespace

TEST_CASE("voice producer: a note on sends pitch, gate and velocity at the event's offset; the note off sends the gate low") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings();
  const MidiBlock m = block({noteOn(10, 72, 100), noteOff(200, 72)});
  const VoiceBlockOutput o = p.process(input(s, m));
  REQUIRE(o.count == 4);
  CHECK(o.commands[0].revision == 3);   // every command carries the settings' lease revision
  CHECK(o.commands[0].type == CommandType::SetCv);
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[0].value == doctest::Approx(0.1f));
  CHECK(o.commands[0].cycleOffset == 266);
  CHECK(o.commands[0].flags == 0);
  CHECK(o.commands[0].slewMs == 0.0);
  CHECK(o.commands[1].type == CommandType::SetGate);
  CHECK(o.commands[1].port == PortId{PortKind::Es5Gate, 1});
  CHECK(o.commands[1].value == 1.f);
  CHECK(o.commands[1].flags == 0);
  CHECK(o.commands[2].type == CommandType::SetCv);
  CHECK(o.commands[2].port == out(5));
  CHECK(o.commands[2].value == doctest::Approx(100.f / 127.f * 0.5f));
  CHECK(o.commands[3].type == CommandType::SetGate);
  CHECK(o.commands[3].value == 0.f);
  CHECK(o.commands[3].cycleOffset == 456);
  for (int i = 0; i < o.count; ++i) {
    CHECK(o.commands[i].instanceId == kId);
    CHECK(o.commands[i].generation == kGeneration);
    CHECK(o.commands[i].hostNanos == 1'000'000);
  }
  CHECK(p.activeVoices() == 0);
}

TEST_CASE("voice producer: a table voice sends the raw fraction at the fractional note; octave, fine and bend range move every voice") {
  VoiceProducer p;
  RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  CalibrationTable t;
  t.cv[60] = 0.0f; t.present[60] = true;
  t.cv[72] = 0.12f; t.present[72] = true;
  for (int v = 0; v < 2; ++v) {
    s.voice[size_t(v)].useTable = true;
    s.voice[size_t(v)].table = t.filled().cv;
  }
  const MidiBlock m = block({noteOn(0, 66, 100), noteOn(0, 72, 100)});
  const MidiBlock none;
  VoiceBlockInput in = input(s, m);
  VoiceBlockOutput o = p.process(in);
  REQUIRE(o.count == 6);   // two voices: pitch, gate, velocity each
  CHECK(o.commands[0].flags == kSetCvRaw);
  CHECK(o.commands[0].value == doctest::Approx(0.06f));
  in.midi = &none;
  in.octave = 1;
  in.fineCents = 50.0;   // voice 0: note 78.5: 0.12 + 6.5 * 0.01 (the top segment's slope continues); voice 1: 84.5
  o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[0].value == doctest::Approx(0.185f));
  CHECK(o.commands[0].cycleOffset == 256);
  CHECK(o.commands[1].port == out(2));
  CHECK(o.commands[1].value == doctest::Approx(0.245f));
  const MidiBlock bent = block({bend(0, 16383)});
  in.midi = &bent;
  o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[1].port == out(2));
  in.midi = &none;
  in.bendRange = 12.0;   // only the bend range changes, after a nonzero bend: both voices move
  o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[0].value == doctest::Approx(0.185f + 0.01f * 12.0f * 8191.0f / 8192.0f).epsilon(0.001));
  CHECK(o.commands[1].port == out(2));
  CHECK(o.commands[1].value == doctest::Approx(0.245f + 0.01f * 12.0f * 8191.0f / 8192.0f).epsilon(0.001));
}

TEST_CASE("voice producer: mono retrigger carries the flag; legato sends pitch only; a release returns to the held note") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings();
  const MidiBlock m = block({noteOn(0, 60, 100), noteOn(10, 64, 90), noteOff(20, 64)});
  VoiceBlockOutput o = p.process(input(s, m));
  REQUIRE(o.count == 9);   // on: 3; retrigger: 3; return to 60: 3
  CHECK(o.commands[4].type == CommandType::SetGate);
  CHECK(o.commands[4].flags == kSetGateRetrigger);
  CHECK(o.commands[4].value == 1.f);
  CHECK(o.commands[6].type == CommandType::SetCv);
  CHECK(o.commands[6].value == 0.f);   // pitch back to 60
  CHECK(o.commands[7].flags == kSetGateRetrigger);
  CHECK(o.commands[8].value == doctest::Approx(90.f / 127.f * 0.5f));   // the sounding note's velocity
  VoiceProducer q;
  const RoleSettings l = voiceSettings(1, VoiceMode::Mono, true);
  o = q.process(input(l, m));
  REQUIRE(o.count == 5);   // on: 3; pitch only; pitch only
  CHECK(o.commands[3].type == CommandType::SetCv);
  CHECK(o.commands[3].port == out(1));
  CHECK(o.commands[4].value == 0.f);
}

TEST_CASE("voice producer: bend re-sends every voice's pitch; CC1 or aftertouch drives the mod port per source") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const MidiBlock m = block({noteOn(0, 60, 100), bend(5, 16383), cc(6, 1, 127), aftertouch(7, 64)});
  VoiceBlockInput in = input(s, m);
  in.bendRange = 2.0;
  VoiceBlockOutput o = p.process(in);
  REQUIRE(o.count == 6);   // on: 3; bend: two pitches; CC1: mod
  CHECK(o.commands[3].port == out(1));
  CHECK(o.commands[3].value == doctest::Approx(linearPitch(60.0 + 2.0 * 8191.0 / 8192.0)));
  CHECK(o.commands[3].cycleOffset == 261);
  CHECK(o.commands[4].port == out(2));
  CHECK(o.commands[5].port == out(6));
  CHECK(o.commands[5].value == doctest::Approx(0.5f));
  RoleSettings a = s;
  a.serial = 2;
  a.modSource = ModSource::Aftertouch;
  in.settings = &a;
  o = p.process(in);   // the serial change gates voice 0 off first; the note plays again; the bend is unchanged
  REQUIRE(o.count == 6);   // GateOff; the remembered mod value again; on: 3; aftertouch: mod (CC1 is ignored now)
  CHECK(o.commands[0].type == CommandType::SetGate);
  CHECK(o.commands[0].value == 0.f);
  CHECK(o.commands[0].cycleOffset == 256);
  CHECK(o.commands[1].port == out(6));
  CHECK(o.commands[1].value == doctest::Approx(0.5f));
  CHECK(o.commands[5].port == out(6));
  CHECK(o.commands[5].value == doctest::Approx(64.f / 127.f * 0.5f));
}

TEST_CASE("voice producer: CC123, a reset and a new generation gate the sounding voices off; offline pushes nothing and ends the notes") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const MidiBlock on = block({noteOn(0, 60, 100), noteOn(0, 64, 100)});
  const MidiBlock none;
  const MidiBlock all = block({cc(3, 123, 0)});
  p.process(input(s, on));
  CHECK(p.activeVoices() == 2);
  VoiceBlockOutput o = p.process(input(s, all));
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].type == CommandType::SetGate);
  CHECK(o.commands[0].value == 0.f);
  CHECK(o.commands[0].cycleOffset == 259);
  CHECK(o.commands[1].port == PortId{PortKind::Es5Gate, 2});
  CHECK(p.activeVoices() == 0);

  p.process(input(s, on));
  VoiceBlockInput reset = input(s, none);
  reset.resetPending = true;
  o = p.process(reset);
  REQUIRE(o.count == 2);
  CHECK(p.activeVoices() == 0);

  p.process(input(s, on));
  VoiceBlockInput stale = input(s, none);
  stale.generation = kGeneration + 1;   // the bridge restarted; main has not re-pushed settings for it yet
  o = p.process(stale);
  CHECK(o.count == 0);                  // settings of another generation are no settings: silent, notes forgotten
  CHECK(p.activeVoices() == 0);
  RoleSettings s2 = s;
  s2.generation = kGeneration + 1;
  s2.serial = 2;
  VoiceBlockInput fresh = input(s2, none);
  fresh.generation = kGeneration + 1;
  o = p.process(fresh);
  CHECK(o.count == 0);     // nothing is remembered across a generation: the renderer was reset, and a port may have changed hands

  VoiceBlockInput onFresh = input(s2, on);
  onFresh.generation = kGeneration + 1;
  p.process(onFresh);
  CHECK(p.activeVoices() == 2);
  VoiceBlockInput offline = input(s2, none);
  offline.generation = kGeneration + 1;
  offline.offline = true;
  o = p.process(offline);
  CHECK(o.count == 0);
  CHECK(p.activeVoices() == 0);
  VoiceBlockInput lift = input(s2, none);
  lift.generation = kGeneration + 1;
  o = p.process(lift);     // the first real-time block after: a resync with nothing sounding (the io thread, or the
  CHECK(o.count == 0);     // assembler's Silence, lowered what was high)
}

TEST_CASE("sameSettings compares every field but the serial") {
  RoleSettings a = voiceSettings(2);
  RoleSettings b = a;
  b.serial = 99;
  CHECK(sameSettings(a, b));
  const auto differs = [&](auto change) {
    RoleSettings c = a;
    change(c);
    return !sameSettings(a, c) && !sameSettings(c, a);
  };
  CHECK(differs([](RoleSettings& c) { c.generation += 1; }));
  CHECK(differs([](RoleSettings& c) { c.revision += 1; }));
  CHECK(differs([](RoleSettings& c) { c.role = Role::Cv; }));
  CHECK(differs([](RoleSettings& c) { c.voices = 3; }));
  CHECK(differs([](RoleSettings& c) { c.mode = VoiceMode::Poly; }));
  CHECK(differs([](RoleSettings& c) { c.legato = true; }));
  for (size_t v = 0; v < a.voice.size(); ++v) {
    CHECK(differs([v](RoleSettings& c) { c.voice[v].gatePort = out(7); }));
    CHECK(differs([v](RoleSettings& c) { c.voice[v].gatePort.reset(); }));
    CHECK(differs([v](RoleSettings& c) { c.voice[v].pitchPort = out(8); }));
    CHECK(differs([v](RoleSettings& c) { c.voice[v].pitchPort.reset(); }));
    CHECK(differs([v](RoleSettings& c) { c.voice[v].useTable = true; }));
  }
  CHECK(differs([](RoleSettings& c) { c.velocityPort = out(7); }));
  CHECK(differs([](RoleSettings& c) { c.velocityRange = VelocityRange::V8; }));
  CHECK(differs([](RoleSettings& c) { c.modPort = out(7); }));
  CHECK(differs([](RoleSettings& c) { c.modSource = ModSource::Aftertouch; }));
  for (size_t i = 0; i < a.cv.size(); ++i) {
    CHECK(differs([i](RoleSettings& c) { c.cv[i].port = out(7); }));
    CHECK(differs([i](RoleSettings& c) { c.cv[i].range = CvRangeMode::Pm10; }));
    CHECK(differs([i](RoleSettings& c) { c.cv[i].slewMs = 1.0; }));
  }
  b = a; b.voice[0].table[60] = 0.5f;   // useTable false: the table is not compared
  CHECK(sameSettings(a, b));
  a.voice[0].useTable = b.voice[0].useTable = true;
  CHECK_FALSE(sameSettings(a, b));
}

TEST_CASE("sortByOffset orders a block's events stably; a bend delivered before the block's notes lands after them") {
  MidiBlock m = block({bend(200, 9000), noteOn(10, 60, 100), noteOn(10, 64, 100), noteOff(150, 60)});
  sortByOffset(m);
  REQUIRE(m.count == 4);
  CHECK(m.events[0].offset == 10); CHECK(m.events[0].data1 == 60);
  CHECK(m.events[1].offset == 10); CHECK(m.events[1].data1 == 64);   // stable: 60 before 64
  CHECK(m.events[2].offset == 150);
  CHECK(m.events[3].status == 0xe0);
  VoiceProducer p;
  const RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const VoiceBlockOutput o = p.process(input(s, m));
  REQUIRE(o.count == 9);   // on: 3 + 3, off: 1 (note 60 sits on voice 0), bend: 2 pitches (the released voice's pitch still moves)
  CHECK(o.commands[0].cycleOffset == 266);          // the note at offset 10 first
  CHECK(o.commands[o.count - 1].cycleOffset == 456);   // the bend at 200 last
}

TEST_CASE("voice producer: a settings change gates the sounding voices off on their old ports; another role ends everything") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings();
  const MidiBlock on = block({noteOn(0, 60, 100)});
  const MidiBlock none;
  p.process(input(s, on));
  RoleSettings moved = s;
  moved.serial = 2;
  moved.voice[0].gatePort = PortId{PortKind::Es5Gate, 7};
  VoiceBlockOutput o = p.process(input(moved, none));
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].port == PortId{PortKind::Es5Gate, 1});   // the old gate port
  CHECK(o.commands[0].value == 0.f);
  p.process(input(moved, on));
  RoleSettings cv = moved;
  cv.serial = 3;
  cv.role = Role::Cv;
  o = p.process(input(cv, on));   // notes while the role is CV are ignored
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].port == PortId{PortKind::Es5Gate, 7});
  CHECK(o.commands[0].value == 0.f);
  CHECK(p.activeVoices() == 0);
}

TEST_CASE("voice producer: a voice without a port skips that command; no settings yet means no commands") {
  VoiceProducer p;
  RoleSettings s = voiceSettings();
  s.voice[0].gatePort.reset();
  s.velocityPort.reset();
  const MidiBlock on = block({noteOn(0, 60, 100)});
  VoiceBlockInput in = input(s, on);
  in.settings = nullptr;
  CHECK(p.process(in).count == 0);
  in.settings = &s;
  const VoiceBlockOutput o = p.process(in);
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].type == CommandType::SetCv);
}

TEST_CASE("voice producer: a block that needs more than 64 commands drops its remaining events and counts them") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings(4, VoiceMode::Poly);
  MidiBlock m;
  for (int i = 0; i < 40; ++i) m.events[size_t(m.count++)] = noteOn(i, 40 + i, 100);   // three commands each
  const VoiceBlockOutput o = p.process(input(s, m));
  CHECK(o.count == 63);      // 21 events; the 22nd would pass 60 + the reserve
  CHECK(o.overflow == 19);   // the events that were not handled
}

TEST_CASE("voice producer: end to end, a note at offset 100 of the block lands on that frame of the next device buffer") {
  Rig r;
  const uint32_t id = r.io->allocate();
  RoleSettings s;
  s.serial = 1;
  s.generation = kGen;
  s.role = Role::Voice;
  s.voice[0].pitchPort = out(1);
  s.voice[0].gatePort = out(2);
  VoiceProducer p;
  const CycleInfo c1 = r.run();
  const MidiBlock m = block({noteOn(100, 72, 100)});
  VoiceBlockInput in;
  in.instanceId = id;
  in.generation = kGen;
  in.hostNanos = c1.cycleStartNanos + 10;   // the host rendered this block during cycle 1 ...
  in.cycleOffset = 512;                      // ... for the device buffer after it (as test_io_core's 600)
  in.settings = &s;
  in.midi = &m;
  const VoiceBlockOutput o = p.process(in);
  REQUIRE(o.count == 2);
  for (int i = 0; i < o.count; ++i) REQUIRE(r.io->renderRing(id).push(o.commands[i]));
  r.run();
  CHECK(r.at(0, 99) == 0.f);
  CHECK(r.at(0, 100) == doctest::Approx(0.1f));
  CHECK(r.at(1, 99) == 0.f);
  CHECK(r.at(1, 100) == 0.5f);
  CHECK(r.io->counters().late == 0);
}

TEST_CASE("voice producer: a role change clears the bend; a settings change of the same role keeps it") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings();
  const MidiBlock none;
  const MidiBlock bent = block({bend(0, 16383)});
  const MidiBlock on = block({noteOn(0, 60, 100)});
  p.process(input(s, bent));
  RoleSettings cv = s;
  cv.serial = 2;
  cv.role = Role::Cv;
  CHECK(p.process(input(cv, none)).count == 0);
  RoleSettings back = s;
  back.serial = 3;
  const VoiceBlockOutput o = p.process(input(back, on));
  REQUIRE(o.count == 3);
  CHECK(o.commands[0].type == CommandType::SetCv);
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[0].value == 0.f);   // note 60, no bend
}

TEST_CASE("voice producer: the mod value is sent again when the settings change, only when it is not zero") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings();
  const MidiBlock none;
  const MidiBlock wheel = block({cc(0, 1, 100)});
  VoiceBlockOutput o = p.process(input(s, none));
  CHECK(o.count == 0);
  RoleSettings a = s;
  a.serial = 2;
  o = p.process(input(a, none));   // nothing remembered: no mod command
  CHECK(o.count == 0);
  o = p.process(input(a, wheel));
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].port == out(6));
  const float sent = o.commands[0].value;
  RoleSettings b = a;
  b.serial = 3;
  o = p.process(input(b, none));
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].type == CommandType::SetCv);
  CHECK(o.commands[0].port == out(6));
  CHECK(o.commands[0].value == sent);
  CHECK(o.commands[0].value == doctest::Approx(100.f / 127.f * 0.5f));
  CHECK(o.commands[0].cycleOffset == 256);
  RoleSettings noPort = b;
  noPort.serial = 4;
  noPort.modPort.reset();
  CHECK(p.process(input(noPort, none)).count == 0);
  const MidiBlock zero = block({cc(0, 1, 0)});
  RoleSettings c = b;
  c.serial = 5;
  p.process(input(c, zero));
  RoleSettings d = b;
  d.serial = 6;
  CHECK(p.process(input(d, none)).count == 0);   // the remembered value is 0: nothing to send
}

TEST_CASE("voice producer: aftertouch is the remembered mod value when it is the source; a role change clears it") {
  VoiceProducer p;
  RoleSettings s = voiceSettings();
  s.modSource = ModSource::Aftertouch;
  const MidiBlock none;
  const MidiBlock at = block({aftertouch(0, 64)});
  VoiceBlockOutput o = p.process(input(s, at));
  REQUIRE(o.count == 1);
  RoleSettings a = s;
  a.serial = 2;
  o = p.process(input(a, none));
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].value == doctest::Approx(64.f / 127.f * 0.5f));
  RoleSettings cv = s;
  cv.serial = 3;
  cv.role = Role::Cv;
  CHECK(p.process(input(cv, none)).count == 0);
  RoleSettings back = s;
  back.serial = 4;
  CHECK(p.process(input(back, none)).count == 0);   // cleared by the role change
}
