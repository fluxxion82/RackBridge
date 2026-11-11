// VoiceProducer: MIDI events of a block to commands, then end to end through IoCore with the fake cycles.
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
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
    s.voice[size_t(v)].gatePort = PortId{V01Port::Es5Gate, uint8_t(1 + v)};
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
  REQUIRE(o.count == 5);   // the first block's resync re-sends the mod value (0), then the note
  CHECK(o.commands[0].type == CommandType::SetCv);
  CHECK(o.commands[0].port == out(6));
  CHECK(o.commands[0].value == 0.f);
  CHECK(o.commands[0].cycleOffset == 256);
  CHECK(o.commands[1].revision == 3);   // every command carries the settings' lease revision
  CHECK(o.commands[1].type == CommandType::SetCv);
  CHECK(o.commands[1].port == out(1));
  CHECK(o.commands[1].value == doctest::Approx(0.1f));
  CHECK(o.commands[1].cycleOffset == 266);
  CHECK(o.commands[1].flags == kSetCvPitch);   // M4: a pitch carries its note
  CHECK(o.commands[1].ppq == 72.0);
  CHECK(o.commands[1].slewMs == 0.0);
  CHECK(o.commands[2].type == CommandType::SetGate);
  CHECK(o.commands[2].port == PortId{V01Port::Es5Gate, 1});
  CHECK(o.commands[2].value == 1.f);
  CHECK(o.commands[2].flags == 0);
  CHECK(o.commands[3].type == CommandType::SetCv);
  CHECK(o.commands[3].port == out(5));
  CHECK(o.commands[3].value == doctest::Approx(100.f / 127.f * 0.5f));
  CHECK(o.commands[4].type == CommandType::SetGate);
  CHECK(o.commands[4].value == 0.f);
  CHECK(o.commands[4].cycleOffset == 456);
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
  REQUIRE(o.count == 7);   // the resync's mod value; two voices: pitch, gate, velocity each
  CHECK(o.commands[1].flags == (kSetCvRaw | kSetCvPitch));
  CHECK(o.commands[1].ppq == 66.0);
  CHECK(o.commands[1].value == doctest::Approx(0.06f));
  in.midi = &none;
  in.octave = 1;
  in.fineCents = 50.0;   // voice 0: note 78.5: 0.12 + 6.5 * 0.01 (the top segment's slope continues); voice 1: 84.5
  o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[0].value == doctest::Approx(0.185f));
  CHECK(o.commands[0].ppq == 78.5);   // the note a trim re-send computed the level from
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
  REQUIRE(o.count == 10);   // the resync's mod value; on: 3; retrigger: 3; return to 60: 3
  CHECK(o.commands[5].type == CommandType::SetGate);
  CHECK(o.commands[5].flags == kSetGateRetrigger);
  CHECK(o.commands[5].value == 1.f);
  CHECK(o.commands[7].type == CommandType::SetCv);
  CHECK(o.commands[7].value == 0.f);   // pitch back to 60
  CHECK(o.commands[8].flags == kSetGateRetrigger);
  CHECK(o.commands[9].value == doctest::Approx(90.f / 127.f * 0.5f));   // the sounding note's velocity
  VoiceProducer q;
  const RoleSettings l = voiceSettings(1, VoiceMode::Mono, true);
  o = q.process(input(l, m));
  REQUIRE(o.count == 6);   // the resync's mod value; on: 3; pitch only; pitch only
  CHECK(o.commands[4].type == CommandType::SetCv);
  CHECK(o.commands[4].port == out(1));
  CHECK(o.commands[5].value == 0.f);
}

TEST_CASE("voice producer: bend re-sends every voice's pitch; CC1 or aftertouch drives the mod port per source") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const MidiBlock m = block({noteOn(0, 60, 100), bend(5, 16383), cc(6, 1, 127), aftertouch(7, 64)});
  VoiceBlockInput in = input(s, m);
  in.bendRange = 2.0;
  VoiceBlockOutput o = p.process(in);
  REQUIRE(o.count == 7);   // the resync's mod value; on: 3; bend: two pitches; CC1: mod
  CHECK(o.commands[4].port == out(1));
  CHECK(o.commands[4].value == doctest::Approx(linearPitch(60.0 + 2.0 * 8191.0 / 8192.0)));
  CHECK(o.commands[4].cycleOffset == 261);
  CHECK(o.commands[5].port == out(2));
  CHECK(o.commands[6].port == out(6));
  CHECK(o.commands[6].value == doctest::Approx(0.5f));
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
  CHECK(o.commands[1].port == PortId{V01Port::Es5Gate, 2});
  CHECK(p.activeVoices() == 0);

  p.process(input(s, on));
  VoiceBlockInput reset = input(s, none);
  reset.resetPending = true;
  o = p.process(reset);
  REQUIRE(o.count == 3);   // two gate-offs, the mod value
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
  REQUIRE(o.count == 1);   // nothing is remembered across a generation: the renderer was reset, and a port may have changed hands
  CHECK(o.commands[0].port == out(6));   // only the mod value, cleared to 0, is stated again
  CHECK(o.commands[0].value == 0.f);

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
  REQUIRE(o.count == 1);   // assembler's Silence, lowered what was high): the mod value only
  CHECK(o.commands[0].port == out(6));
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
    CHECK(differs([v](RoleSettings& c) { c.voice[v].auxPort = out(6); }));   // M5: the bank reads it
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

TEST_CASE("handOver (M5): an Aux port change alone hands the voices over without a resync") {
  RoleSettings a = voiceSettings(2);
  RoleSettings b = a;
  b.voice[1].auxPort = out(6);
  b.revision = a.revision + 1;    // a new claim always comes with a new grant
  CHECK_FALSE(sameSettings(a, b));
  CHECK(handOver(a, b));          // the producers never read the Aux port: nothing they hold changes
  b.voice[1].gatePort = out(7);
  CHECK_FALSE(handOver(a, b));    // a gate port change still resyncs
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
  REQUIRE(o.count == 10);   // the resync's mod value; on: 3 + 3, off: 1 (note 60 sits on voice 0), bend: 2 pitches (the released voice's pitch still moves)
  CHECK(o.commands[1].cycleOffset == 266);          // the note at offset 10 first
  CHECK(o.commands[o.count - 1].cycleOffset == 456);   // the bend at 200 last
}

TEST_CASE("voice producer: a settings change lowers a sounding gate only on a port it still names; another role names none") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings();
  const MidiBlock on = block({noteOn(0, 60, 100)});
  const MidiBlock none;
  p.process(input(s, on));
  RoleSettings moved = s;
  moved.serial = 2;
  moved.revision = 4;
  moved.voice[0].gatePort = PortId{V01Port::Es5Gate, 7};
  VoiceBlockOutput o = p.process(input(moved, none));
  REQUIRE(o.count == 1);                   // the old gate port left the grant: main's shrink zeroed it
  CHECK(o.commands[0].port == out(6));     // the mod value only
  CHECK(p.activeVoices() == 0);
  p.process(input(moved, on));
  RoleSettings velocity = moved;
  velocity.serial = 3;
  velocity.revision = 5;
  velocity.voice[0].gatePort = PortId{V01Port::Es5Gate, 1};
  velocity.velocityPort = PortId{V01Port::Es5Gate, 7};   // the sounding gate's port is the velocity port now: still ours
  o = p.process(input(velocity, none));
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].type == CommandType::SetGate);
  CHECK(o.commands[0].port == PortId{V01Port::Es5Gate, 7});
  CHECK(o.commands[0].value == 0.f);
  CHECK(o.commands[0].revision == 5);
  p.process(input(velocity, on));
  RoleSettings cv = velocity;
  cv.serial = 4;
  cv.role = Role::Cv;                      // the voice fields stay filled: the role says they mean nothing
  o = p.process(input(cv, on));            // notes while the role is CV are ignored
  CHECK(o.count == 0);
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
  REQUIRE(o.count == 2);   // the resync's mod value, the pitch
  CHECK(o.commands[1].type == CommandType::SetCv);
  CHECK(o.commands[1].port == out(1));
}

TEST_CASE("voice producer: a block that needs more than 64 commands drops its remaining events and counts them") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings(4, VoiceMode::Poly);
  MidiBlock m;
  for (int i = 0; i < 40; ++i) m.events[size_t(m.count++)] = noteOn(i, 40 + i, 100);   // three commands each
  const VoiceBlockOutput o = p.process(input(s, m));
  CHECK(o.count == 61);      // the resync's mod value and 20 events; the 21st would pass 60 + the reserve
  CHECK(o.overflow == 20);   // the events that were not handled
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
  REQUIRE(o.count == 4);   // the resync's mod value (cleared), then the note
  CHECK(o.commands[1].type == CommandType::SetCv);
  CHECK(o.commands[1].port == out(1));
  CHECK(o.commands[1].value == 0.f);   // note 60, no bend
}

TEST_CASE("voice producer: the mod value, zero included, is sent again on every resync with a mod port") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings();
  const MidiBlock none;
  const MidiBlock wheel = block({cc(0, 1, 100)});
  VoiceBlockOutput o = p.process(input(s, none));
  REQUIRE(o.count == 1);           // nothing remembered: the mod value is 0, and it is stated
  CHECK(o.commands[0].port == out(6));
  CHECK(o.commands[0].value == 0.f);
  RoleSettings a = s;
  a.serial = 2;
  o = p.process(input(a, none));
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].value == 0.f);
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
  o = p.process(input(c, zero));
  REQUIRE(o.count == 2);           // the resync's 100, then the zero
  CHECK(o.commands[1].value == 0.f);
  RoleSettings d = b;
  d.serial = 6;
  o = p.process(input(d, none));   // the remembered value is 0: sent again, in case the ring refused the zero
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].type == CommandType::SetCv);
  CHECK(o.commands[0].port == out(6));
  CHECK(o.commands[0].value == 0.f);
}

TEST_CASE("voice producer: aftertouch is the remembered mod value when it is the source; a role change clears it") {
  VoiceProducer p;
  RoleSettings s = voiceSettings();
  s.modSource = ModSource::Aftertouch;
  const MidiBlock none;
  const MidiBlock at = block({aftertouch(0, 64)});
  VoiceBlockOutput o = p.process(input(s, at));
  REQUIRE(o.count == 2);   // the resync's mod value (0), the aftertouch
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
  o = p.process(input(back, none));
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].value == 0.f);   // cleared by the role change
}

TEST_CASE("voice producer: the resync after a grant that gave the old gate port to this instance's clock leaves the run line alone") {
  // The review's sequence: a Voice gate high on out 2; main shrinks the lease (out 2 goes to 0), grants outs 1 and 2
  // again for the Clock role (clock on out 1, run on out 2) and the clock runs; then the settings of the new grant
  // arrive. The voice fields of the Clock settings are left as they were: only the role says what the ports mean.
  Rig r;
  const uint32_t id = r.io->allocate();
  const auto lease = [&](uint32_t revision, uint16_t mask) {
    Command c = cmd(id, CommandType::SetLease);
    c.revision = revision;
    c.ports = maskPorts(mask);
    REQUIRE(r.io->controlRing(id).push(c));
  };
  lease(2, 0x3);
  CycleInfo c = r.run();
  RoleSettings v;
  v.serial = 1;
  v.generation = kGen;
  v.revision = 2;
  v.role = Role::Voice;
  v.voice[0].pitchPort = out(1);
  v.voice[0].gatePort = out(2);
  VoiceProducer p;
  const MidiBlock on = block({noteOn(0, 72, 100)});
  const MidiBlock none;
  VoiceBlockInput in;
  in.instanceId = id;
  in.generation = kGen;
  in.hostNanos = c.cycleStartNanos + 10;
  in.cycleOffset = 512;
  in.settings = &v;
  in.midi = &on;
  VoiceBlockOutput o = p.process(in);
  for (int i = 0; i < o.count; ++i) REQUIRE(r.io->renderRing(id).push(o.commands[i]));
  r.run();
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);   // the gate is high
  lease(3, 0);                             // the shrink: out 2 goes to 0
  lease(4, 0x3);                           // the Clock grant
  Command cp = clockPorts(id);
  cp.flags = 3;                            // clock on out 1, run on out 2
  cp.revision = 4;
  REQUIRE(r.io->controlRing(id).push(cp));
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
  c = r.run();
  REQUIRE(r.io->leaseRevision(id) == 4);
  REQUIRE(r.io->clockRevision(id) == 4);
  REQUIRE(r.at(1, kFrames - 1) == 0.5f);   // the run line is high
  RoleSettings clock = v;
  clock.serial = 2;
  clock.revision = 4;
  clock.role = Role::Clock;
  in.settings = &clock;
  in.midi = &none;
  in.hostNanos = c.cycleStartNanos + 10;
  o = p.process(in);
  CHECK(o.count == 0);                     // out 2 is the run line now: no gate-off under the new grant
  for (int i = 0; i < o.count; ++i) REQUIRE(r.io->renderRing(id).push(o.commands[i]));
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);
  r.run();
  CHECK(r.at(1, kFrames - 1) == 0.5f);
  CHECK(r.io->counters().fenced == 0);
}

TEST_CASE("voice producer: a grow that keeps the gate port lowers the gate under the new revision; a shrink that drops it skips it") {
  const RoleSettings s = [] {
    RoleSettings x = voiceSettings(2, VoiceMode::Poly);
    x.voice[1].pitchPort.reset();
    x.voice[1].gatePort.reset();
    return x;
  }();
  const MidiBlock on = block({noteOn(0, 60, 100)});
  const MidiBlock none;
  VoiceProducer p;
  p.process(input(s, on));
  RoleSettings grown = s;
  grown.serial = 2;
  grown.revision = 4;
  grown.voice[1].pitchPort = out(2);
  grown.voice[1].gatePort = PortId{V01Port::Es5Gate, 2};
  VoiceBlockOutput o = p.process(input(grown, none));
  REQUIRE(o.count == 2);   // the gate-off of voice 0, the mod value
  CHECK(o.commands[0].type == CommandType::SetGate);
  CHECK(o.commands[0].port == PortId{V01Port::Es5Gate, 1});
  CHECK(o.commands[0].value == 0.f);
  CHECK(o.commands[0].revision == 4);
  VoiceProducer q;
  q.process(input(s, on));
  RoleSettings shrunk = s;
  shrunk.serial = 2;
  shrunk.revision = 4;
  shrunk.voice[0].gatePort.reset();   // main's shrink zeroed it; the port may be another instance's by now
  o = q.process(input(shrunk, none));
  REQUIRE(o.count == 1);              // the mod value only
  CHECK(o.commands[0].port == out(6));
  CHECK(q.activeVoices() == 0);
}

TEST_CASE("voice producer: mono with two voices plays both pairs in unison; the note off lowers both gates") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings(2, VoiceMode::Mono);
  const MidiBlock m = block({noteOn(10, 72, 100)});
  VoiceBlockInput in = input(s, m);
  VoiceBlockOutput o = p.process(in);
  REQUIRE(o.count == 6);   // the resync's mod value; pitch 1, gate 1, pitch 2, gate 2; one velocity
  CHECK(o.commands[1].type == CommandType::SetCv);
  CHECK(o.commands[1].port == out(1));
  CHECK(o.commands[1].value == doctest::Approx(0.1f));
  CHECK(o.commands[2].type == CommandType::SetGate);
  CHECK(o.commands[2].port == PortId{V01Port::Es5Gate, 1});
  CHECK(o.commands[2].value == 1.f);
  CHECK(o.commands[2].flags == 0);
  CHECK(o.commands[3].type == CommandType::SetCv);
  CHECK(o.commands[3].port == out(2));
  CHECK(o.commands[3].value == doctest::Approx(0.1f));   // the same note on the second pair
  CHECK(o.commands[4].type == CommandType::SetGate);
  CHECK(o.commands[4].port == PortId{V01Port::Es5Gate, 2});
  CHECK(o.commands[4].value == 1.f);
  CHECK(o.commands[5].type == CommandType::SetCv);
  CHECK(o.commands[5].port == out(5));
  CHECK(o.commands[5].value == doctest::Approx(100.f / 127.f * 0.5f));
  for (int i = 1; i < o.count; ++i) CHECK(o.commands[i].cycleOffset == 266);
  CHECK(p.activeVoices() == 1);   // sounding notes, not pairs

  const MidiBlock none;
  in.midi = &none;
  in.octave = 1;                  // octave moves both pairs: note 84 on each
  o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[0].value == doctest::Approx(0.2f));
  CHECK(o.commands[1].port == out(2));
  CHECK(o.commands[1].value == doctest::Approx(0.2f));

  const MidiBlock offBlock = block({noteOff(30, 72)});
  in.midi = &offBlock;
  o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].type == CommandType::SetGate);
  CHECK(o.commands[0].port == PortId{V01Port::Es5Gate, 1});
  CHECK(o.commands[0].value == 0.f);
  CHECK(o.commands[1].type == CommandType::SetGate);
  CHECK(o.commands[1].port == PortId{V01Port::Es5Gate, 2});
  CHECK(o.commands[1].value == 0.f);
  CHECK(o.commands[1].cycleOffset == 286);
  CHECK(p.activeVoices() == 0);
}

TEST_CASE("voice producer: mono unison retriggers both gates, legato moves both pitches, CC123 lowers both gates") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings(2, VoiceMode::Mono);
  const MidiBlock m = block({noteOn(0, 60, 100), noteOn(10, 64, 90)});
  VoiceBlockInput in = input(s, m);
  VoiceBlockOutput o = p.process(in);
  REQUIRE(o.count == 11);   // the resync's mod value; on: 5; retrigger: 5
  CHECK(o.commands[6].port == out(1));
  CHECK(o.commands[6].value == doctest::Approx(linearPitch(64.0)));
  CHECK(o.commands[7].type == CommandType::SetGate);
  CHECK(o.commands[7].port == PortId{V01Port::Es5Gate, 1});
  CHECK(o.commands[7].flags == kSetGateRetrigger);
  CHECK(o.commands[8].port == out(2));
  CHECK(o.commands[8].value == o.commands[6].value);
  CHECK(o.commands[9].type == CommandType::SetGate);
  CHECK(o.commands[9].port == PortId{V01Port::Es5Gate, 2});
  CHECK(o.commands[9].flags == kSetGateRetrigger);
  CHECK(o.commands[10].port == out(5));
  CHECK(o.commands[10].value == doctest::Approx(90.f / 127.f * 0.5f));
  const MidiBlock panic = block({cc(5, 123, 0)});
  in.midi = &panic;
  o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].port == PortId{V01Port::Es5Gate, 1});
  CHECK(o.commands[0].value == 0.f);
  CHECK(o.commands[1].port == PortId{V01Port::Es5Gate, 2});
  CHECK(o.commands[1].value == 0.f);
  CHECK(p.activeVoices() == 0);

  VoiceProducer q;
  const RoleSettings l = voiceSettings(2, VoiceMode::Mono, true);
  const MidiBlock lm = block({noteOn(0, 60, 100), noteOn(10, 67, 90), noteOff(20, 67)});
  o = q.process(input(l, lm));
  REQUIRE(o.count == 10);   // the resync's mod value; on: 5; pitch only on both pairs, twice
  CHECK(o.commands[6].port == out(1));
  CHECK(o.commands[7].port == out(2));
  CHECK(o.commands[7].value == o.commands[6].value);
  CHECK(o.commands[8].port == out(1));
  CHECK(o.commands[8].value == 0.f);   // back to 60
  CHECK(o.commands[9].port == out(2));
  CHECK(o.commands[9].value == 0.f);
  CHECK(q.activeVoices() == 1);
}

TEST_CASE("voice producer: mono unison on four voices keeps a whole note-on's commands in reserve") {
  VoiceProducer p;
  const RoleSettings s = voiceSettings(4, VoiceMode::Mono);
  MidiBlock m;
  for (int i = 0; i < 6; ++i) m.events[size_t(m.count++)] = noteOn(i, 40 + i, 100);   // nine commands each
  m.events[size_t(m.count++)] = cc(10, 1, 20);                                           // one
  m.events[size_t(m.count++)] = noteOn(20, 70, 100);
  const VoiceBlockOutput o = p.process(input(s, m));
  CHECK(o.count == 56);      // 1 + 6 * 9 + 1: more than 64 - 9, so the last note-on is dropped whole (a reserve of 4
  CHECK(o.overflow == 1);    // would have let it in and cut it after 8 of its 9 commands)
  CHECK(o.commands[55].type == CommandType::SetCv);
  CHECK(o.commands[55].port == out(6));
  CHECK(o.commands[54].port == out(5));   // the sixth note's velocity closes it
}

namespace {
// How many commands of `o` go to port p (of type t).
int countTo(const VoiceBlockOutput& o, PortId p, CommandType t) {
  int n = 0;
  for (int i = 0; i < o.count; ++i) n += (o.commands[size_t(i)].port == p && o.commands[size_t(i)].type == t) ? 1 : 0;
  return n;
}
// The value of the first command of `o` to port p (of type t); -1 when there is none.
float valueTo(const VoiceBlockOutput& o, PortId p, CommandType t) {
  for (int i = 0; i < o.count; ++i)
    if (o.commands[size_t(i)].port == p && o.commands[size_t(i)].type == t) return o.commands[size_t(i)].value;
  return -1.f;
}
const PortId kGate1{V01Port::Es5Gate, 1};
const PortId kGate2{V01Port::Es5Gate, 2};
const PortId kGate3{V01Port::Es5Gate, 3};
}  // namespace

TEST_CASE("voice producer: a calibrating voice's gate goes low once when the flag appears; its notes are dropped, the others play") {
  VoiceProducer p;
  RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const MidiBlock none;
  VoiceBlockOutput o = p.process(input(s, block({noteOn(0, 60, 100)})));   // voice 0 sounds note 60
  REQUIRE(countTo(o, kGate1, CommandType::SetGate) == 1);
  s.serial = 2;
  s.revision = 4;   // main grants the mute as a lease of its own
  s.voice[0].calibrating = true;
  o = p.process(input(s, none));
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);   // one gate-off
  CHECK(o.commands[0].value == 0.f);
  CHECK(countTo(o, out(1), CommandType::SetCv) == 0);
  // Two notes: voice 1 takes the first; the second steals voice 0 (the allocator kept its note 60), and is dropped,
  // velocity included.
  o = p.process(input(s, block({noteOn(10, 64, 90), noteOn(20, 67, 90)})));
  CHECK(countTo(o, out(1), CommandType::SetCv) == 0);
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 0);
  CHECK(countTo(o, out(2), CommandType::SetCv) == 1);
  CHECK(countTo(o, kGate2, CommandType::SetGate) == 1);
  CHECK(countTo(o, out(5), CommandType::SetCv) == 1);   // one velocity: voice 1's note only
  // A bend re-sends voice 1's pitch only.
  o = p.process(input(s, block({bend(0, 12000)})));
  CHECK(countTo(o, out(1), CommandType::SetCv) == 0);
  CHECK(countTo(o, out(2), CommandType::SetCv) == 1);
}

TEST_CASE("voice producer: the flag on a silent voice still lowers its gate once; another role ignores the flag") {
  VoiceProducer p;
  RoleSettings s = voiceSettings(1);
  const MidiBlock none;
  p.process(input(s, none));
  s.serial = 2;
  s.voice[0].calibrating = true;
  VoiceBlockOutput o = p.process(input(s, none));
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);
  o = p.process(input(s, none));
  CHECK(o.count == 0);   // no new settings: nothing again
  RoleSettings cv = s;
  cv.serial = 3;
  cv.role = Role::Cv;   // a Cv-role push carries stale voice flags: never acted on
  o = p.process(input(cv, none));
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 0);
  CHECK(countTo(o, out(1), CommandType::SetCv) == 0);
}

TEST_CASE("voice producer: clearing the flag re-sends the voice's pitch at its note") {
  VoiceProducer p;
  RoleSettings s = voiceSettings(1);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 72, 100)})));
  s.serial = 2;
  s.voice[0].calibrating = true;
  p.process(input(s, none));
  VoiceBlockOutput o = p.process(input(s, block({noteOff(0, 72), noteOn(10, 65, 100)})));
  CHECK(o.count == 0);   // mono, one voice, calibrating: every command of the note is dropped
  s.serial = 3;
  s.voice[0].calibrating = false;
  o = p.process(input(s, none));
  REQUIRE(countTo(o, out(1), CommandType::SetCv) == 1);
  CHECK(valueTo(o, out(1), CommandType::SetCv) == doctest::Approx(linearPitch(65.0)));
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 1.f);   // 65 is still held: the voice sounds it again
  o = p.process(input(s, block({noteOff(0, 65)})));
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 0.f);
  o = p.process(input(s, block({noteOn(0, 67, 100)})));
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 1.f);   // the voice plays again
}

TEST_CASE("voice producer: muting one voice keeps the other voices' notes and states them again under the new revision") {
  VoiceProducer p;
  RoleSettings s = voiceSettings(3, VoiceMode::Poly);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 60, 100), noteOn(1, 64, 100), noteOn(2, 67, 100)})));   // voices 0, 1, 2
  p.process(input(s, block({cc(0, 1, 40), noteOff(10, 67)})));   // voice 2's gate-off may still be pending
  s.serial = 2;
  s.revision = 4;   // the mute's own grant: the renderer drops the pending commands of revision 3
  s.voice[0].calibrating = true;
  VoiceBlockOutput o = p.process(input(s, none));
  for (int i = 0; i < o.count; ++i) CHECK(o.commands[size_t(i)].revision == 4);
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);   // voice 0: low, once
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 0.f);
  CHECK(countTo(o, out(1), CommandType::SetCv) == 0);
  CHECK(valueTo(o, out(2), CommandType::SetCv) == doctest::Approx(linearPitch(64.0)));   // voice 1: as it plays
  CHECK(valueTo(o, kGate2, CommandType::SetGate) == 1.f);
  CHECK(valueTo(o, out(3), CommandType::SetCv) == doctest::Approx(linearPitch(67.0)));   // voice 2: released
  CHECK(valueTo(o, kGate3, CommandType::SetGate) == 0.f);
  CHECK(valueTo(o, out(6), CommandType::SetCv) == doctest::Approx(modCv(40)));           // the mod value again
  CHECK(countTo(o, out(5), CommandType::SetCv) == 1);                                    // and the last note's velocity
  CHECK(valueTo(o, out(5), CommandType::SetCv) == doctest::Approx(velocityCv(100, s.velocityRange)));
  CHECK(p.activeVoices() == 2);   // nothing forgotten: voices 0 and 1 still hold their notes
  o = p.process(input(s, block({noteOff(0, 64)})));
  CHECK(valueTo(o, kGate2, CommandType::SetGate) == 0.f);   // the allocator kept voice 1's note: its note-off plays
}

TEST_CASE("voice producer: ending the calibration resyncs only that voice; the others keep sounding") {
  VoiceProducer p;
  RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 60, 100)})));   // voice 0
  s.serial = 2;
  s.revision = 4;
  s.voice[0].calibrating = true;
  p.process(input(s, none));
  VoiceBlockOutput o = p.process(input(s, block({noteOn(0, 64, 100), noteOff(10, 60)})));   // voice 1; voice 0 released
  CHECK(countTo(o, kGate2, CommandType::SetGate) == 1);
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 0);
  s.serial = 3;
  s.revision = 5;
  s.voice[0].calibrating = false;
  o = p.process(input(s, none));
  for (int i = 0; i < o.count; ++i) CHECK(o.commands[size_t(i)].revision == 5);
  CHECK(valueTo(o, out(1), CommandType::SetCv) == doctest::Approx(linearPitch(60.0)));   // off the calibrator's level
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);   // its key was released during the run: low again, under the
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 0.f); // end's revision (the mute's gate-off may have been dropped)
  CHECK(valueTo(o, out(2), CommandType::SetCv) == doctest::Approx(linearPitch(64.0)));   // voice 1 goes on
  CHECK(valueTo(o, kGate2, CommandType::SetGate) == 1.f);
  CHECK(p.activeVoices() == 1);
  o = p.process(input(s, block({noteOn(0, 67, 100)})));
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 1.f);   // voice 0 plays again
}

TEST_CASE("voice producer: the flag together with another change is a resync: every note is forgotten") {
  VoiceProducer p;
  RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 60, 100), noteOn(1, 64, 100)})));
  s.serial = 2;
  s.revision = 4;
  s.voice[0].calibrating = true;
  s.velocityRange = VelocityRange::V8;   // and something else
  VoiceBlockOutput o = p.process(input(s, none));
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 0.f);
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);
  CHECK(valueTo(o, kGate2, CommandType::SetGate) == 0.f);   // gateOffAll
  CHECK(p.activeVoices() == 0);
}

TEST_CASE("voice producer: a mute and its end seen as one change (the flags as before, a new revision) forget nothing") {
  // The assembler keeps only the last settings it pops: a mute and its end drained before one block reach the
  // producer as one serial whose flags read as before. The voicing is unchanged, so it is a hand-over, not a resync.
  VoiceProducer p;
  RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 60, 100), noteOn(1, 64, 100)})));   // voices 0 and 1
  s.serial = 3;     // serial 2 (the mute, revision 4) was coalesced away
  s.revision = 5;   // the end's own grant
  VoiceBlockOutput o = p.process(input(s, none));
  for (int i = 0; i < o.count; ++i) CHECK(o.commands[size_t(i)].revision == 5);
  CHECK(valueTo(o, out(1), CommandType::SetCv) == doctest::Approx(linearPitch(60.0)));   // off the calibrator's level
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 1.f);
  CHECK(valueTo(o, out(2), CommandType::SetCv) == doctest::Approx(linearPitch(64.0)));
  CHECK(valueTo(o, kGate2, CommandType::SetGate) == 1.f);
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);   // no gate-off from a resync: one gate each, both high
  CHECK(countTo(o, kGate2, CommandType::SetGate) == 1);
  CHECK(valueTo(o, out(5), CommandType::SetCv) == doctest::Approx(velocityCv(100, s.velocityRange)));   // the velocity again
  CHECK(p.activeVoices() == 2);
  o = p.process(input(s, block({noteOff(0, 64)})));
  CHECK(valueTo(o, kGate2, CommandType::SetGate) == 0.f);   // the allocator kept the note
}

TEST_CASE("voice producer: every new grant states a calibrating voice's gate low again, a resync too") {
  // Codex round 4: with a positive timing trim the mute's gate-off can still be pending when another grant arrives
  // (Output-trim Test armed during the run). That grant drops it with the old revision, so the gate is stated low
  // again under the new one; the other voices are stated as they play.
  VoiceProducer p;
  RoleSettings s = voiceSettings(2, VoiceMode::Poly);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 60, 100), noteOn(1, 64, 100)})));   // voices 0 and 1
  s.serial = 2;
  s.revision = 4;   // the mute's grant
  s.voice[0].calibrating = true;
  p.process(input(s, none));
  s.serial = 3;
  s.revision = 5;   // the Test level's grant: the same settings under a new revision
  VoiceBlockOutput o = p.process(input(s, none));
  for (int i = 0; i < o.count; ++i) CHECK(o.commands[size_t(i)].revision == 5);
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 0.f);
  CHECK(countTo(o, out(1), CommandType::SetCv) == 0);       // the calibrator's port: no pitch
  CHECK(valueTo(o, kGate2, CommandType::SetGate) == 1.f);   // voice 1 goes on
  // A change of the voicing during the run (the velocity range) is a resync: the calibrating voice's gate low again.
  s.serial = 4;
  s.revision = 6;
  s.velocityRange = VelocityRange::V8;
  o = p.process(input(s, none));
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 0.f);
  CHECK(countTo(o, out(1), CommandType::SetCv) == 0);
  // The end under its own grant, after that resync forgot every note: the pitch at 60 and the gate low.
  s.serial = 5;
  s.revision = 7;
  s.voice[0].calibrating = false;
  o = p.process(input(s, none));
  CHECK(valueTo(o, out(1), CommandType::SetCv) == doctest::Approx(linearPitch(60.0)));
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 0.f);
}

TEST_CASE("voice producer: a voice back from the calibrator in a resync gets its pitch at its note and one gate low") {
  // The end arrives together with a voicing change (the velocity range): a resync, not a hand-over. Without the
  // branch the pitch port would stay at the calibrator's last level until the next note.
  VoiceProducer p;
  RoleSettings s = voiceSettings(1);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 64, 100)})));
  s.serial = 2;
  s.revision = 4;
  s.voice[0].calibrating = true;
  p.process(input(s, none));                 // the mute: a hand-over, the held note stays in the allocator
  s.serial = 3;
  s.revision = 5;
  s.voice[0].calibrating = false;
  s.velocityRange = VelocityRange::V8;       // and something else: a resync
  const VoiceBlockOutput o = p.process(input(s, none));
  CHECK(p.activeVoices() == 0);              // the resync forgot the note
  REQUIRE(countTo(o, out(1), CommandType::SetCv) == 1);
  CHECK(valueTo(o, out(1), CommandType::SetCv) == doctest::Approx(linearPitch(64.0)));
  CHECK(countTo(o, kGate1, CommandType::SetGate) == 1);
  CHECK(valueTo(o, kGate1, CommandType::SetGate) == 0.f);
}

TEST_CASE("voice producer: a hand-over states no velocity from before a role or generation change") {
  VoiceProducer p;
  RoleSettings s = voiceSettings(1);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 60, 100)})));   // a velocity is remembered
  RoleSettings cv = s;
  cv.serial = 2;
  cv.role = Role::Cv;
  p.process(input(cv, none));
  RoleSettings back = s;
  back.serial = 3;
  back.revision = 4;
  VoiceBlockOutput o = p.process(input(back, none));   // Cv -> Voice: a resync
  CHECK(countTo(o, out(5), CommandType::SetCv) == 0);
  RoleSettings grant = back;
  grant.serial = 4;
  grant.revision = 5;                                  // a grant alone: a hand-over
  o = p.process(input(grant, none));
  CHECK(countTo(o, out(5), CommandType::SetCv) == 0);  // no velocity from the earlier context
}

TEST_CASE("voice producer: a hand-over states no velocity from before a generation change") {
  // The generation arm of the reset (task 8 review M4): the role stays Voice throughout.
  VoiceProducer p;
  RoleSettings s = voiceSettings(1);
  const MidiBlock none;
  p.process(input(s, block({noteOn(0, 60, 100)})));   // a velocity is remembered
  RoleSettings next = s;
  next.serial = 2;
  next.generation = kGeneration + 1;                   // the bridge restarted
  VoiceBlockInput in = input(next, none);
  in.generation = kGeneration + 1;
  VoiceBlockOutput o = p.process(in);                  // a resync under the new generation
  CHECK(countTo(o, out(5), CommandType::SetCv) == 0);
  RoleSettings grant = next;
  grant.serial = 3;
  grant.revision = next.revision + 1;                  // a grant alone: a hand-over
  in = input(grant, none);
  in.generation = kGeneration + 1;
  o = p.process(in);
  CHECK(countTo(o, out(5), CommandType::SetCv) == 0);  // no velocity from the earlier generation
}

TEST_CASE("sameSettings tells a calibrating voice apart; handOver tells a hand-over from a resync") {
  RoleSettings a = voiceSettings(2);
  for (size_t v = 0; v < a.voice.size(); ++v) {
    RoleSettings c = a;
    c.voice[v].calibrating = true;
    CHECK_FALSE(sameSettings(a, c));
    CHECK_FALSE(sameSettings(c, a));
    CHECK(handOver(a, c));
    CHECK(handOver(c, a));
    c.serial += 1;
    c.revision += 1;   // the mute's own grant
    CHECK(handOver(a, c));
    c.voice[v].gatePort.reset();
    CHECK_FALSE(handOver(a, c));
  }
  RoleSettings b = a;
  b.revision += 1;
  CHECK(handOver(a, b));        // no flag changed, a new grant (a mute and its end coalesced): still a hand-over
  CHECK_FALSE(handOver(a, a));  // the same settings under a new serial alone: M2's resync
  b.voices = 1;
  CHECK_FALSE(handOver(a, b));  // the voice count is voicing: a resync
}

TEST_CASE("phase D fixes: outside a hold, a gate port these settings take over from this instance's CV levels starts low") {
  // Found while writing Task 12b: a role change CV -> Voice left a newly assigned gate output at its old CV level until
  // that voice played (the resync emitted no gate value). The resync now states each such gate low, once; a gate port
  // that was no level of this instance (main's shrink zeroed it, or it was a gate already) gets nothing new.
  VoiceProducer p;
  const MidiBlock none;
  RoleSettings cv = voiceSettings(2);
  cv.role = Role::Cv;
  cv.cv[0].port = out(7);                   // a CV level of this instance
  p.process(input(cv, none));
  RoleSettings voice = voiceSettings(2);
  voice.serial = 2;
  voice.revision = 4;
  voice.voice[0].gatePort = out(7);         // the CV output becomes voice 1's gate
  VoiceBlockOutput o = p.process(input(voice, none));
  int lows = 0;
  for (int i = 0; i < o.count; ++i)
    if (o.commands[size_t(i)].type == CommandType::SetGate && o.commands[size_t(i)].port == out(7)) {
      CHECK(o.commands[size_t(i)].value == 0.f);
      CHECK(o.commands[size_t(i)].revision == 4);
      ++lows;
    }
  CHECK(lows == 1);
  for (int i = 0; i < o.count; ++i)   // voice 2's gate (an ES-5 gate, never a level of this instance): nothing
    CHECK_FALSE((o.commands[size_t(i)].type == CommandType::SetGate && o.commands[size_t(i)].port == PortId{V01Port::Es5Gate, 2}));
  // Within the Voice role: voice 2's pitch output becomes voice 1's gate (its pitch moves to out 8).
  RoleSettings swap = voice;
  swap.serial = 3;
  swap.revision = 5;
  swap.voice[0].gatePort = out(2);
  swap.voice[1].pitchPort = out(8);
  o = p.process(input(swap, none));
  lows = 0;
  for (int i = 0; i < o.count; ++i)
    if (o.commands[size_t(i)].type == CommandType::SetGate && o.commands[size_t(i)].port == out(2) && o.commands[size_t(i)].value == 0.f) ++lows;
  CHECK(lows == 1);
}
