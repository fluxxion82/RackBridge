// M7 Task 12b (voice_producer.h, "a timeline hold"): the notes still held when a timeline hold lifts sound again. The
// producer follows the hold's MIDI without pushing (follow()), and at the lift sends each voice's pitch, one gate-on per sounding
// voice, the velocity and the mod value; a render-offline block, a new generation or new settings forget as before.
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "rackbridge/bridge/voice_producer.h"
#include "resound_test_access.h"
#include <initializer_list>
#include <vector>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {

constexpr uint32_t kId = 0x21;
constexpr uint32_t kGeneration = 5;

RoleSettings settings(int voices, VoiceMode mode) {
  RoleSettings s;
  s.serial = 1;
  s.generation = kGeneration;
  s.revision = 3;
  s.role = Role::Voice;
  s.voices = voices;
  s.mode = mode;
  for (int v = 0; v < VoiceSettings::kMaxVoices; ++v) {
    s.voice[size_t(v)].pitchPort = out(1 + v);
    s.voice[size_t(v)].gatePort = PortId{V01Port::Es5Gate, uint8_t(1 + v)};
  }
  s.velocityPort = out(5);
  s.modPort = out(6);
  return s;
}

MidiEvent noteOn(int note, int vel = 100) { return MidiEvent{0, 0x90, uint8_t(note), uint8_t(vel)}; }
MidiEvent noteOff(int note) { return MidiEvent{0, 0x80, uint8_t(note), 0}; }

struct Run {
  VoiceProducer p;
  RoleSettings s;
  uint32_t generation{kGeneration};
  explicit Run(int voices = 2, VoiceMode mode = VoiceMode::Poly) : s(settings(voices, mode)) {
    VoiceProducerTestAccess::setResound(p, true);   // Task 12e: the re-sound is off in production; these tests drive it
  }
  // One block: held (a timeline hold), offline (a render), resound (the lift ending the hold; the assembler's resync).
  int octave{0};
  VoiceBlockOutput block(std::initializer_list<MidiEvent> evs, bool held = false, bool offline = false, bool resound = false,
                         bool hostReset = false) {
    MidiBlock m;
    for (const MidiEvent& e : evs) m.events[size_t(m.count++)] = e;
    VoiceBlockInput in;
    in.instanceId = kId;
    in.generation = generation;
    in.hostNanos = 1'000'000;
    in.settings = &s;
    in.midi = &m;
    in.octave = octave;
    in.offline = held || offline;
    in.resetPending = hostReset;   // follow() sees the host's reset only ...
    p.follow(in, held);            // ... as the assembler passes it, before every process()
    in.resound = resound;                     // the lift ending the hold, whatever else (one emission path) ...
    in.forget = hostReset;                    // ... with the host's reset forgetting the notes from before it
    in.resetPending = resound || hostReset;   // process() sees the lift's resync too
    return p.process(in);
  }
};

int gateOns(const VoiceBlockOutput& o, uint8_t gate) {
  int n = 0;
  for (int i = 0; i < o.count; ++i)
    if (o.commands[size_t(i)].type == CommandType::SetGate && o.commands[size_t(i)].port == PortId{V01Port::Es5Gate, gate} &&
        o.commands[size_t(i)].value == 1.f)
      ++n;
  return n;
}
int gateOffs(const VoiceBlockOutput& o) {
  int n = 0;
  for (int i = 0; i < o.count; ++i)
    if (o.commands[size_t(i)].type == CommandType::SetGate && o.commands[size_t(i)].value == 0.f) ++n;
  return n;
}

}  // namespace

TEST_CASE("voice resound (Task 12b): a note held through a timeline hold sounds again once at the lift, pitch first") {
  Run r(1, VoiceMode::Mono);
  r.block({noteOn(60, 90)});
  for (int k = 0; k < 5; ++k) CHECK(r.block({}, true).count == 0);   // held: nothing pushed
  const VoiceBlockOutput o = r.block({}, false, false, true);
  REQUIRE(o.count == 4);
  CHECK(o.commands[0].type == CommandType::SetCv);          // pitch at its note
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[0].ppq == 60.0);
  CHECK(o.commands[1].type == CommandType::SetGate);        // one gate-on, no retrigger flag (the gate went low)
  CHECK(o.commands[1].value == 1.f);
  CHECK(o.commands[1].flags == 0);
  CHECK(o.commands[2].port == out(5));                      // the last velocity
  CHECK(o.commands[3].port == out(6));                      // the mod value
  CHECK(gateOffs(o) == 0);
  CHECK(r.p.activeVoices() == 1);
  CHECK(gateOns(r.block({}), 1) == 0);                      // once: the next block sends nothing
  const VoiceBlockOutput off = r.block({noteOff(60)});      // and its note-off still lands
  CHECK(gateOffs(off) == 1);
}

TEST_CASE("voice resound (Task 12b): released during the hold stays off; struck during it and still held sounds; two voices") {
  Run r(3, VoiceMode::Poly);
  r.block({noteOn(60), noteOn(64)});
  r.block({noteOff(64)}, true);              // released during the hold
  r.block({noteOn(67, 70)}, true);           // struck during the hold, still held at the lift
  const VoiceBlockOutput o = r.block({}, false, false, true);
  CHECK(r.p.activeVoices() == 2);
  int ons = 0;
  for (uint8_t g = 1; g <= 3; ++g) {
    CHECK(gateOns(o, g) <= 1);               // never a double gate-on
    ons += gateOns(o, g);
  }
  CHECK(ons == 2);                           // 60 and 67; 64 stays off
  CHECK(gateOffs(o) == 1);                   // the third voice's gate stated low: its final state
  bool sawVel70 = false;
  for (int i = 0; i < o.count; ++i)
    if (o.commands[size_t(i)].port == out(5)) sawVel70 = true;
  CHECK(sawVel70);
}

TEST_CASE("voice resound (Task 12b): unison mono raises every pair once; legato state kept") {
  Run r(2, VoiceMode::Mono);
  r.block({noteOn(60)});
  r.block({}, true);
  const VoiceBlockOutput o = r.block({}, false, false, true);
  CHECK(gateOns(o, 1) == 1);
  CHECK(gateOns(o, 2) == 1);
  CHECK(r.p.activeVoices() == 1);
}

TEST_CASE("voice resound (Task 12b): a render-offline block, a new generation or new settings during the hold forget") {
  {
    Run r(1, VoiceMode::Mono);              // Live's freeze or an export inside the hold: as today, forgotten
    r.block({noteOn(60)});
    r.block({}, true);
    r.block({}, false, true);
    const VoiceBlockOutput o = r.block({}, false, false, true);
    CHECK(gateOns(o, 1) == 0);
    CHECK(r.p.activeVoices() == 0);
  }
  {
    Run r(1, VoiceMode::Mono);              // an engine restart: a new generation
    r.block({noteOn(60)});
    r.block({}, true);
    r.generation = kGeneration + 1;
    r.s.generation = kGeneration + 1;
    r.block({}, true);
    const VoiceBlockOutput o = r.block({}, false, false, true);
    CHECK(gateOns(o, 1) == 0);
    CHECK(r.p.activeVoices() == 0);
  }
  {
    Run r(1, VoiceMode::Mono);              // new settings (a new serial) during the hold
    r.block({noteOn(60)});
    r.block({}, true);
    r.s.serial = 2;
    r.block({}, true);
    const VoiceBlockOutput o = r.block({}, false, false, true);
    CHECK(gateOns(o, 1) == 0);
    CHECK(r.p.activeVoices() == 0);
  }
  {
    Run r(1, VoiceMode::Mono);              // a lift that is not a timeline hold's (an activation): no resound
    r.block({noteOn(60)});
    r.block({}, true);
    MidiBlock none;
    VoiceBlockInput in;
    in.instanceId = kId;
    in.generation = kGeneration;
    in.settings = &r.s;
    in.midi = &none;
    in.resetPending = true;
    const VoiceBlockOutput o = r.p.process(in);
    CHECK(gateOns(o, 1) == 0);
    CHECK(r.p.activeVoices() == 0);
  }
}

TEST_CASE("voice resound (Task 12b): a host reset at the hold's opening or in its middle forgets: no gate-on at the lift") {
  for (int at : {0, 2}) {
    CAPTURE(at);
    Run r(1, VoiceMode::Mono);
    r.block({noteOn(60)});
    for (int k = 0; k < 4; ++k) r.block({}, true, false, false, k == at);   // a held block with the host's reset
    const VoiceBlockOutput o = r.block({}, false, false, true);
    CHECK(gateOns(o, 1) == 0);
    CHECK(r.p.activeVoices() == 0);
  }
}

TEST_CASE("voice resound (Task 12b): the lift block's MIDI is folded in; four-voice mono with an Octave change and a release: 10 commands") {
  // The largest layout (4 voices, Mono unison, velocity and mod mapped), the Octave changed during the hold, two keys held
  // and the upper one released in the lift block: the voices return to the lower note; one pitch each at the new octave,
  // one gate-on each, the velocity, the mod value: 10 commands, no gate-off, nothing dropped.
  Run r(4, VoiceMode::Mono);
  r.block({noteOn(60)});
  r.block({noteOn(64)});
  r.octave = 1;
  r.block({}, true);
  r.block({}, true);
  const VoiceBlockOutput o = r.block({noteOff(64)}, false, false, true);
  CHECK(o.count == 10);
  CHECK(o.overflow == 0);
  CHECK(gateOffs(o) == 0);
  for (uint8_t g = 1; g <= 4; ++g) CHECK(gateOns(o, g) == 1);
  for (int i = 0; i < 4; ++i) CHECK(o.commands[size_t(i)].ppq == 72.0);   // note 60 one octave up, sent once
  CHECK(r.p.activeVoices() == 1);
  CHECK(r.block({}).count == 0);   // no pitch re-send after it: the octave was taken
}
