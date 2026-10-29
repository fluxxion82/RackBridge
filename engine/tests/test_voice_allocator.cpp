#include "doctest/doctest.h"
#include "rackbridge/voice_allocator.h"
#include <vector>
using namespace rackbridge;
using Kind = VoiceEvent::Kind;

namespace {
std::vector<VoiceEvent> on(VoiceAllocator& a, int note, int vel = 100) {
  VoiceEvent e[VoiceAllocator::kMaxEvents]; const int n = a.noteOn(uint8_t(note), uint8_t(vel), e); return {e, e + n};
}
std::vector<VoiceEvent> off(VoiceAllocator& a, int note) {
  VoiceEvent e[VoiceAllocator::kMaxEvents]; const int n = a.noteOff(uint8_t(note), e); return {e, e + n};
}
std::vector<VoiceEvent> configure(VoiceAllocator& a, int voices, VoiceMode m, bool legato) {
  VoiceEvent e[VoiceAllocator::kMaxEvents]; const int n = a.configure(voices, m, legato, e); return {e, e + n};
}
}  // namespace

TEST_CASE("mono: last-note priority over a held stack, retrigger without legato") {
  VoiceAllocator a;
  configure(a, 1, VoiceMode::Mono, false);
  auto e = on(a, 60);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOn); CHECK(e[0].voice == 0); CHECK(e[0].note == 60); CHECK(e[0].velocity == 100);
  e = on(a, 64, 90);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::Retrigger); CHECK(e[0].note == 64); CHECK(e[0].velocity == 90);
  e = off(a, 64);                                   // back to the still-held 60
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::Retrigger); CHECK(e[0].note == 60);
  CHECK(off(a, 61).empty());                        // not held: nothing
  e = off(a, 60);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOff);
  CHECK(a.activeVoices() == 0);
}

TEST_CASE("mono legato: pitch changes without a gate edge while a note is held") {
  VoiceAllocator a;
  configure(a, 1, VoiceMode::Mono, true);
  on(a, 60);
  auto e = on(a, 67);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::PitchOnly); CHECK(e[0].note == 67);
  e = off(a, 67);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::PitchOnly); CHECK(e[0].note == 60);
  e = off(a, 60);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOff);
}

TEST_CASE("mono: a note released out of order leaves the stack in press order") {
  VoiceAllocator a;
  configure(a, 1, VoiceMode::Mono, true);
  on(a, 60); on(a, 64); on(a, 67);
  CHECK(off(a, 64).empty());                        // not the sounding note: nothing to do
  auto e = off(a, 67);
  REQUIRE(e.size() == 1); CHECK(e[0].note == 60);   // 64 is gone
}

TEST_CASE("poly: round-robin over free voices, note off frees its voice") {
  VoiceAllocator a;
  configure(a, 3, VoiceMode::Poly, false);
  CHECK(on(a, 60)[0].voice == 0);
  CHECK(on(a, 62)[0].voice == 1);
  CHECK(on(a, 64)[0].voice == 2);
  auto e = off(a, 62);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOff); CHECK(e[0].voice == 1);
  e = on(a, 65);                                    // the free voice is 1, found from the round-robin position
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOn); CHECK(e[0].voice == 1);
  CHECK(a.activeVoices() == 3);
}

TEST_CASE("poly: no free voice steals the oldest, a sounding note retriggers its own voice") {
  VoiceAllocator a;
  configure(a, 2, VoiceMode::Poly, false);
  on(a, 60); on(a, 62);
  auto e = on(a, 64);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::Retrigger); CHECK(e[0].voice == 0); CHECK(e[0].note == 64);
  e = on(a, 62);                                    // already sounding on voice 1
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::Retrigger); CHECK(e[0].voice == 1);
  e = on(a, 65);                                    // oldest is now voice 0 (64), 62 was refreshed
  CHECK(e[0].voice == 0);
  CHECK(off(a, 60).empty());                        // stolen long ago: nothing sounds 60
}

TEST_CASE("poly: round robin moves past the just-freed voice, then steals the oldest") {
  VoiceAllocator a;
  configure(a, 4, VoiceMode::Poly, false);
  CHECK(on(a, 60)[0].voice == 0);
  CHECK(on(a, 62)[0].voice == 1);
  CHECK(off(a, 60).size() == 1);
  auto e = on(a, 64);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOn); CHECK(e[0].voice == 2);
  e = on(a, 65);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOn); CHECK(e[0].voice == 3);
  e = on(a, 67);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOn); CHECK(e[0].voice == 0);
  e = on(a, 69);
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::Retrigger); CHECK(e[0].voice == 1);
}

TEST_CASE("idle voices report note 60") {
  VoiceAllocator a;
  configure(a, 4, VoiceMode::Poly, false);
  for (int v = 0; v < 4; ++v) { CHECK(a.noteOf(v) == 60); CHECK_FALSE(a.sounding(v)); }
  VoiceAllocator m;
  configure(m, 2, VoiceMode::Mono, false);
  on(m, 72);
  for (int v = 0; v < 2; ++v) { CHECK(m.sounding(v)); CHECK(m.noteOf(v) == 72); }   // unison: both pairs
  for (int v = 2; v < 4; ++v) { CHECK(m.noteOf(v) == 60); CHECK_FALSE(m.sounding(v)); }   // beyond Voices: idle
  VoiceEvent all[VoiceAllocator::kMaxEvents];
  CHECK(m.allOff(all) == 2);
  CHECK(m.noteOf(0) == 72); CHECK(m.noteOf(1) == 72);   // the release tail keeps its pitch
}

TEST_CASE("configure and allOff gate every sounding voice off, including voices beyond the new count") {
  VoiceAllocator a;
  configure(a, 4, VoiceMode::Poly, false);
  on(a, 60); on(a, 62); on(a, 64); on(a, 65);
  auto e = configure(a, 2, VoiceMode::Poly, false);
  CHECK(e.size() == 4);
  CHECK(e.size() <= size_t(VoiceAllocator::kMaxEvents));
  for (const auto& ev : e) CHECK(ev.kind == Kind::GateOff);
  CHECK(a.activeVoices() == 0);
  CHECK(a.voices() == 2);
  on(a, 60);
  CHECK(configure(a, 2, VoiceMode::Poly, true).empty());   // only legato changed: nothing sounds off
  VoiceEvent all[VoiceAllocator::kMaxEvents];
  CHECK(a.allOff(all) == 1);
  CHECK(all[0].kind == Kind::GateOff);
}

TEST_CASE("the voice count is clamped and events never exceed kMaxEvents") {
  VoiceAllocator a;
  configure(a, 9, VoiceMode::Poly, false);
  CHECK(a.voices() == 4);
  {
    VoiceEvent ev[VoiceAllocator::kMaxEvents];
    on(a, 60); on(a, 62); on(a, 64); on(a, 65);
    const int n = a.configure(2, VoiceMode::Poly, false, ev);
    CHECK(n <= VoiceAllocator::kMaxEvents);
    CHECK(n == 4);
    for (int i = 0; i < n; ++i) CHECK(ev[i].kind == Kind::GateOff);
    configure(a, 9, VoiceMode::Poly, false);
  }
  configure(a, 0, VoiceMode::Mono, false);
  CHECK(a.voices() == 1);
  for (int n = 0; n < 128; ++n) on(a, n);           // 128 held notes fit the stack
  auto e = off(a, 127);
  CHECK(e.size() <= size_t(VoiceAllocator::kMaxEvents));
  REQUIRE(e.size() == 1); CHECK(e[0].note == 126);
}

namespace {
// Every event of a unison Mono call: one per voice 0..n-1, in voice order, all of one kind, note and velocity.
void checkUnison(const std::vector<VoiceEvent>& e, int n, Kind kind, int note, int vel) {
  REQUIRE(e.size() == size_t(n));
  for (int v = 0; v < n; ++v) {
    CHECK(e[size_t(v)].voice == v);
    CHECK(e[size_t(v)].kind == kind);
    CHECK(e[size_t(v)].note == note);
    CHECK(e[size_t(v)].velocity == vel);
  }
}
}  // namespace

TEST_CASE("mono unison: two voices gate on together with the same note and gate off together") {
  VoiceAllocator a;
  configure(a, 2, VoiceMode::Mono, false);
  checkUnison(on(a, 67, 80), 2, Kind::GateOn, 67, 80);
  CHECK(a.activeVoices() == 1);                     // one sounding note, not two pairs
  CHECK(a.sounding(0)); CHECK(a.sounding(1));
  CHECK_FALSE(a.sounding(2));
  CHECK(off(a, 61).empty());                        // not held: nothing on either pair
  checkUnison(off(a, 67), 2, Kind::GateOff, 67, 80);
  CHECK(a.activeVoices() == 0);
  CHECK_FALSE(a.sounding(0)); CHECK_FALSE(a.sounding(1));
}

TEST_CASE("mono unison: retrigger and the return to a held note cover every pair") {
  VoiceAllocator a;
  configure(a, 3, VoiceMode::Mono, false);
  checkUnison(on(a, 60, 100), 3, Kind::GateOn, 60, 100);
  checkUnison(on(a, 64, 90), 3, Kind::Retrigger, 64, 90);
  checkUnison(off(a, 64), 3, Kind::Retrigger, 60, 90);   // back to the still-held 60, the last velocity kept
  for (int v = 0; v < 3; ++v) CHECK(a.noteOf(v) == 60);
  checkUnison(off(a, 60), 3, Kind::GateOff, 60, 90);
  CHECK(a.activeVoices() == 0);
}

TEST_CASE("mono unison legato: pitch changes reach every pair without a gate edge") {
  VoiceAllocator a;
  configure(a, 2, VoiceMode::Mono, true);
  checkUnison(on(a, 60, 100), 2, Kind::GateOn, 60, 100);
  checkUnison(on(a, 67, 70), 2, Kind::PitchOnly, 67, 70);
  checkUnison(off(a, 67), 2, Kind::PitchOnly, 60, 70);
  checkUnison(off(a, 60), 2, Kind::GateOff, 60, 70);
}

TEST_CASE("mono unison on four voices fills kMaxEvents on every call") {
  VoiceAllocator a;
  configure(a, 4, VoiceMode::Mono, false);
  checkUnison(on(a, 48), 4, Kind::GateOn, 48, 100);
  checkUnison(on(a, 50), 4, Kind::Retrigger, 50, 100);
  CHECK(on(a, 52).size() == size_t(VoiceAllocator::kMaxEvents));
  VoiceEvent all[VoiceAllocator::kMaxEvents];
  CHECK(a.allOff(all) == VoiceAllocator::kMaxEvents);
  for (int v = 0; v < 4; ++v) { CHECK(all[v].voice == v); CHECK(all[v].kind == Kind::GateOff); CHECK(all[v].note == 52); }
  CHECK(off(a, 52).empty());                        // allOff cleared the held stack
}

TEST_CASE("mono with one voice still plays voice 0 alone") {
  VoiceAllocator a;
  configure(a, 1, VoiceMode::Mono, false);
  checkUnison(on(a, 60), 1, Kind::GateOn, 60, 100);
  checkUnison(on(a, 62, 90), 1, Kind::Retrigger, 62, 90);
  CHECK_FALSE(a.sounding(1)); CHECK(a.noteOf(1) == 60);
  checkUnison(off(a, 62), 1, Kind::Retrigger, 60, 90);
  checkUnison(off(a, 60), 1, Kind::GateOff, 60, 90);
}

TEST_CASE("switching Poly and Mono with held notes releases every pair and forgets the held notes") {
  VoiceAllocator a;
  configure(a, 2, VoiceMode::Poly, false);
  on(a, 60); on(a, 64);
  auto e = configure(a, 2, VoiceMode::Mono, false);
  REQUIRE(e.size() == 2);
  CHECK(e[0].kind == Kind::GateOff); CHECK(e[0].voice == 0); CHECK(e[0].note == 60);
  CHECK(e[1].kind == Kind::GateOff); CHECK(e[1].voice == 1); CHECK(e[1].note == 64);
  CHECK(a.activeVoices() == 0);
  CHECK(off(a, 60).empty());                        // the Poly notes are not Mono's held notes
  checkUnison(on(a, 67), 2, Kind::GateOn, 67, 100);  // a fresh start, no retrigger
  on(a, 69);
  e = configure(a, 3, VoiceMode::Mono, false);      // more voices while two pairs sound: both off
  REQUIRE(e.size() == 2);
  for (int v = 0; v < 2; ++v) { CHECK(e[size_t(v)].kind == Kind::GateOff); CHECK(e[size_t(v)].voice == v); CHECK(e[size_t(v)].note == 69); }
  CHECK(off(a, 69).empty());                        // the held stack went with them
  checkUnison(on(a, 72), 3, Kind::GateOn, 72, 100);
  e = configure(a, 3, VoiceMode::Poly, false);
  REQUIRE(e.size() == 3);
  for (int v = 0; v < 3; ++v) { CHECK(e[size_t(v)].kind == Kind::GateOff); CHECK(e[size_t(v)].voice == v); CHECK(e[size_t(v)].note == 72); }
  CHECK(a.activeVoices() == 0);
  CHECK(off(a, 72).empty());
  e = on(a, 74);                                    // Poly again: one voice per note
  REQUIRE(e.size() == 1); CHECK(e[0].kind == Kind::GateOn); CHECK(e[0].voice == 0);
  CHECK(a.activeVoices() == 1);
}
