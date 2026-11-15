#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "route_commands.h"
#include "wants.h"
#include "rackbridge/renderer.h"
#include <atomic>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <chrono>
#include <cmath>
#include "rackbridge/bridge/io_core.h"

using nlohmann::json;
using namespace rackbridge;
using namespace rackbridge::plugin::routes;

namespace {
json parse(const char* text) { return json::parse(text); }
PortId out(int i) { return {V01Port::Es8Out, uint8_t(i)}; }

RouteFields pitch(int source, int voice)
{
  RouteFields f;
  f.source = source;
  f.dest = RouteDest::VoicePitch;
  f.index = voice;
  return f;
}

InstanceState voiceState()
{
  InstanceState s;
  s.role = Role::Voice;
  s.voice.voices = 2;
  return s;
}

// M6: a renderer whose ES-8 out N is device channel N - 1 (identity trims), rendering 256-frame cycles; out 1's samples.
struct Out1
{
  std::unique_ptr<Renderer> r{std::make_unique<Renderer>()};
  int64_t sample{0};
  std::vector<float> rec;
  Out1()
  {
    r->setSampleRate(48000.0);
    HardwareMap m;
    for (int i = 0; i < 8; ++i)
      m.es8OutChannel[size_t(i)] = i;
    m.es5Enabled = false;
    r->setHardwareMap(m);
  }
  void cycles(int n)
  {
    std::vector<std::vector<float>> buf(8, std::vector<float>(256, 0.f));
    std::vector<float*> ptrs;
    for (auto& b : buf)
      ptrs.push_back(b.data());
    for (int c = 0; c < n; ++c)
    {
      r->render(sample, 256, ptrs.data(), 8, RouteInputs{});
      rec.insert(rec.end(), buf[0].begin(), buf[0].end());
      sample += 256;
    }
  }
};
}  // namespace

TEST_CASE("route commands: payloads") {
  std::string e;
  const auto a = parseAddRoute(parse(R"({"source":2,"dest":"pitch","index":0,"mode":"raw","amount":-1.5,"on":false})"), e);
  REQUIRE(a);
  CHECK(a->source == 2);
  CHECK(a->dest == RouteDest::VoicePitch);
  CHECK(a->index == 0);
  CHECK(a->mode == PitchMode::Raw);
  CHECK(a->amount == -1.5);
  CHECK(a->on == false);
  CHECK_FALSE(a->offset);
  const std::pair<const char*, const char*> bad[] = {
      {R"({"dest":"pitch","index":1})", "addRoute: needs \"source\", \"dest\" and \"index\""},
      {R"({"source":9,"dest":"pitch","index":1})", "addRoute: \"source\" must be an integer 1-8"},
      {R"({"source":0,"dest":"pitch","index":1})", "addRoute: \"source\" must be an integer 1-8"},
      {R"({"source":1,"dest":"volume","index":1})",
       "addRoute: \"dest\" must be \"pitch\", \"fine\", \"aux\", \"cvLevel\" or \"mixer\""},
      {R"({"source":1,"dest":"pitch","index":9})", "addRoute: \"index\" must be an integer 0-8"},
      {R"({"source":1,"dest":"pitch","index":1,"mode":"fast"})", "addRoute: \"mode\" must be \"calibrated\" or \"raw\""},
      {R"({"source":1,"dest":"pitch","index":1,"quantize":1})", "addRoute: \"quantize\" must be a boolean"},
      {R"({"source":1,"dest":"pitch","index":1,"slewMs":"5"})", "addRoute: \"slewMs\" must be a finite number"},
      // Review fix (Opus Tasks 4-5 #1): a port name too long to keep names no port (never ES-8 in 1).
      {R"({"source":"abcdefghijklmnop.in3","dest":"pitch","index":1})", "addRoute: \"source\" must be an integer 1-8"},
  };
  for (const auto& [text, why] : bad)
  {
    e.clear();
    CHECK_FALSE(parseAddRoute(parse(text), e));
    CHECK(e == why);
  }
  const auto g = parseAddRoute(parse(R"({"source":8,"dest":"aux","index":2})"), e);   // M5: Env 2 onto voice 2's Aux
  REQUIRE(g);
  CHECK(g->source == 8);
  CHECK(g->dest == RouteDest::VoiceAux);
  const auto ed = parseEditRoute(parse(R"({"id":7,"on":true})"), e);
  REQUIRE(ed);
  CHECK(ed->id == 7);
  CHECK(ed->fields.on == true);
  CHECK_FALSE(ed->fields.source);
  CHECK_FALSE(parseEditRoute(parse(R"({"id":0})"), e));
  CHECK(e == "editRoute: \"id\" must be an integer 1-65535");
  CHECK_FALSE(parseEditRoute(parse(R"({"id":3,"offset":null})"), e));
  CHECK(e == "editRoute: \"offset\" must be a finite number");
  CHECK(parseRemoveRoute(parse(R"({"id":65535})"), e) == 65535);
  CHECK_FALSE(parseRemoveRoute(parse(R"({"id":"3"})"), e));
  const auto m = parseMixerOutput(parse(R"({"out":8,"on":true})"), e);   // v0.1's form: slot n, es8.out<n> (Decision 38)
  REQUIRE(m);
  CHECK(m->slot == 8);
  CHECK(m->port == "es8.out8");
  CHECK(parseMixerOutput(parse(R"({"out":2,"on":false})"), e)->port == "");
  CHECK_FALSE(parseMixerOutput(parse(R"({"out":9,"on":true})"), e));
  CHECK(e == "setMixerOutput: needs \"out\" (an integer 1-8) and \"on\" (a boolean)");
  CHECK(parseSetInputs(parse(R"({"enabled":false})"), e) == false);
  CHECK_FALSE(parseSetInputs(parse(R"({"enabled":"no"})"), e));
  CHECK(e == "setInputs: \"enabled\" must be a boolean");
  const auto t = parseStartTrim(parse(R"({"input":1,"reference":2})"), e, v01Ports());   // Decision 38: still accepted
  REQUIRE(t);
  CHECK(t->inputPort == "es8.in1");
  CHECK(t->referencePort == "es8.out2");
  CHECK_FALSE(parseStartTrim(parse(R"({"input":5,"reference":2})"), e, v01Ports()));
  CHECK(e == "startInputTrim: needs \"input\" (an integer 1-4) and \"reference\" (an integer 1-8)");
}

TEST_CASE("route commands: add, edit and remove against the active role") {
  InstanceState s = voiceState();
  uint16_t id = 0;
  CHECK(addRoute(s, pitch(1, 1), id) == "");
  CHECK(id == 1);
  REQUIRE(s.voice.routes.size() == 1);
  CHECK(s.voice.routes[0].amount == 0.f);   // M6 (fable round 1 #6): born at depth 0, so On moves nothing yet
  CHECK_FALSE(s.voice.routes[0].on);        // M6: born off
  RouteFields f = pitch(2, 0);
  f.quantize = true;
  f.offset = 500;   // clamped to the unit's +-120 semitones
  CHECK(addRoute(s, f, id) == "");
  CHECK(id == 2);
  CHECK(s.voice.routes[1].quantize);
  CHECK(s.voice.routes[1].offset == 120.f);
  f = pitch(1, 5);
  CHECK(addRoute(s, f, id) == "index 5 is out of range for a pitch route");
  f.dest = RouteDest::CvLevel;
  f.index = 1;
  CHECK(addRoute(s, f, id) == "a cvLevel route does not belong to the voice role");
  CHECK(s.voice.routes.size() == 2);
  // The id is one past the largest of any role's: a CV route kept while the role is Voice counts.
  s.cv.routes.push_back(Route{40, 1, RouteDest::CvLevel, 1});
  CHECK(addRoute(s, pitch(3, 2), id) == "");
  CHECK(id == 41);
  for (int i = 0; i < 5; ++i)
    CHECK(addRoute(s, pitch(1, 1), id) == "");
  CHECK(addRoute(s, pitch(1, 1), id) == "at most 8 routes");
  CHECK(s.voice.routes.size() == 8);

  EditArgs e;
  e.id = 2;
  e.fields.mode = PitchMode::Raw;   // quantize goes with Calibrated (normaliseRoute)
  e.fields.on = false;
  CHECK(editRoute(s, e) == "");
  CHECK(s.voice.routes[1].mode == PitchMode::Raw);
  CHECK_FALSE(s.voice.routes[1].quantize);
  CHECK_FALSE(s.voice.routes[1].on);
  CHECK(s.voice.routes[1].offset == 10.f);   // the raw unit's +-10 V
  // A finite value beyond float range lands on its field's bound, never on the default (Codex fix E3).
  e.fields = {};
  e.fields.mode = PitchMode::Calibrated;
  e.fields.amount = 1e100;
  e.fields.offset = 1e100;
  e.fields.slewMs = 1e100;
  CHECK(editRoute(s, e) == "");
  CHECK(s.voice.routes[1].amount == 2.f);
  CHECK(s.voice.routes[1].offset == 120.f);
  CHECK(s.voice.routes[1].slewMs == 10000.f);
  e.fields.amount = -1e100;
  e.fields.offset = -1e100;
  e.fields.slewMs = -1e100;
  CHECK(editRoute(s, e) == "");
  CHECK(s.voice.routes[1].amount == -2.f);
  CHECK(s.voice.routes[1].offset == -120.f);
  CHECK(s.voice.routes[1].slewMs == 0.f);
  e.fields = {};
  e.fields.index = 7;
  CHECK(editRoute(s, e) == "index 7 is out of range for a pitch route");
  CHECK(s.voice.routes[1].index == 0);       // nothing changed
  e.id = 99;
  CHECK(editRoute(s, e) == "no route 99");
  CHECK(removeRoute(s, 41) == "");
  CHECK(removeRoute(s, 41) == "no route 41");
  CHECK(s.voice.routes.size() == 7);
  s.role = Role::Clock;
  CHECK(addRoute(s, pitch(1, 1), id) == "the Clock role has no routes");
  CHECK(removeRoute(s, 1) == "no route 1");
  CHECK(nextRouteId(InstanceState{}) == 1);
  InstanceState full;
  full.voice.routes.push_back(Route{65535, 1, RouteDest::VoicePitch, 1});
  full.voice.routes.push_back(Route{1, 1, RouteDest::VoicePitch, 1});
  CHECK(nextRouteId(full) == 2);
}

TEST_CASE("route commands: the Mixer's outputs and routes") {
  InstanceState s;
  s.role = Role::Mixer;
  RouteFields f;
  f.source = 1;
  f.dest = RouteDest::Mixer;
  f.index = 3;
  uint16_t id = 0;
  CHECK(addRoute(s, f, id) == "ES-8 out 3 is not one of the Mixer's outputs");
  CHECK(setMixerOutput(s, 3, true) == 0);
  for (int i = 0; i < 4; ++i)
    CHECK(addRoute(s, f, id) == "");
  CHECK(addRoute(s, f, id) == "at most 4 routes on ES-8 out 3");
  CHECK(setMixerOutput(s, 5, true) == 0);
  EditArgs e;
  e.id = 1;
  e.fields.index = 5;   // moves to out 5: out 3 keeps three
  e.fields.on = true;   // M6: born off; switched on with the move
  CHECK(editRoute(s, e) == "");
  f.index = 3;
  CHECK(addRoute(s, f, id) == "");
  CHECK(setMixerOutput(s, 3, false) == 4);   // off removes the routes onto it
  CHECK(s.mixer.routes.size() == 1);
  CHECK(s.mixer.routes[0].index == 5);
  CHECK(s.mixer.outputPorts[2].empty());
  CHECK(inputsRead(s, v01Ports()) == 0b0001);
}

TEST_CASE("route commands: the inputs the active role's routes read") {
  InstanceState s = voiceState();
  s.voice.routes = {Route{1, 2, RouteDest::VoicePitch, 1}, Route{2, 4, RouteDest::VoiceFine, 0}};
  s.voice.routes[1].on = false;
  s.cv.routes = {Route{3, 3, RouteDest::CvLevel, 1}};
  CHECK(inputsRead(s, v01Ports()) == 0b0010);   // a route switched off reads nothing; another role's routes neither
  s.role = Role::Cv;
  CHECK(inputsRead(s, v01Ports()) == 0b0100);
  s.role = Role::Clock;
  CHECK(inputsRead(s, v01Ports()) == 0);
}

TEST_CASE("route commands: the bank from the settings in force") {
  bridge::RoleSettings st;
  st.generation = 4;
  st.revision = 9;
  st.role = Role::Voice;
  st.voices = 2;
  st.voice[0].pitchPort = out(3);
  st.voice[0].useTable = true;
  st.voice[0].table.fill(0.25f);
  st.voice[1].pitchPort = out(5);
  st.voice[1].calibrating = true;
  st.voice[2].pitchPort = out(6);   // voice 3 is not active: no output
  st.cv[0].port = out(1);           // the CV role's ports are not the Voice bank's
  std::vector<Route> routes = {Route{1, 1, RouteDest::VoicePitch, 1}, Route{2, 2, RouteDest::VoiceFine, 0},
                               Route{3, 1, RouteDest::CvLevel, 1}};
  int dropped = -1;
  const RouteBank b = buildBank(st, routes, ModSettings{}, mixSlots(0), true, v01Ports(), dropped);
  CHECK(dropped == 1);   // the CV route
  CHECK(b.generation == 4);
  CHECK(b.revision == 9);
  CHECK(b.resetState);
  CHECK(b.voices == 2);
  CHECK(b.voice[0].out == 2);
  CHECK(b.voice[0].useTable);
  CHECK(b.voice[0].table[10] == 0.25f);
  CHECK(b.voice[1].out == 4);
  CHECK(b.voice[1].calibrating);
  CHECK(b.voice[2].out == -1);
  CHECK(b.cv[0].out == -1);
  CHECK(b.count == 2);
  CHECK(b.routes[1].id == 2);

  RouteBank c = buildBank(st, routes, ModSettings{}, mixSlots(0), false, v01Ports(), dropped);
  CHECK(sameBank(b, c));   // resetState aside
  c.routes[0].amount = 0.5f;
  CHECK_FALSE(sameBank(b, c));
  bridge::RoleSettings st2 = st;
  st2.revision = 10;
  CHECK_FALSE(sameBank(b, buildBank(st2, routes, ModSettings{}, mixSlots(0), false, v01Ports(), dropped)));
  st2 = st;
  st2.voice[0].table[3] = 0.5f;
  CHECK_FALSE(sameBank(b, buildBank(st2, routes, ModSettings{}, mixSlots(0), false, v01Ports(), dropped)));

  bridge::RoleSettings mx;
  mx.generation = 4;
  mx.revision = 9;
  mx.role = Role::Mixer;
  std::vector<Route> mixer = {Route{1, 1, RouteDest::Mixer, 2}, Route{2, 3, RouteDest::Mixer, 4}};
  const RouteBank m = buildBank(mx, mixer, ModSettings{}, mixSlots(0b0010), false, v01Ports(), dropped);   // out 4's claim failed
  CHECK(m.mixerOutput == mixSlots(0b0010));
  CHECK(m.count == 1);
  CHECK(dropped == 1);
  CHECK(clippedIds(m, 0b1) == std::vector<uint16_t>{1});
  CHECK(clippedIds(b, 0b11) == std::vector<uint16_t>{1, 2});
  CHECK(clippedIds(b, 0b100).empty());

  bridge::RoleSettings clock;
  clock.generation = 4;
  const RouteBank empty = buildBank(clock, routes, ModSettings{}, mixSlots(0), false, v01Ports(), dropped);
  CHECK(empty.count == 0);
  CHECK(dropped == 3);
}

TEST_CASE("route commands (M5): generator sources, the Voice aux destination and the Gate envelope's role") {
  InstanceState s = voiceState();
  uint16_t id = 0;
  RouteFields f = pitch(int(RouteSource::Lfo1), 0);
  CHECK(addRoute(s, f, id) == "");                 // LFO 1 onto every voice's pitch
  f.source = int(RouteSource::Env2);
  f.dest = RouteDest::VoiceAux;
  f.index = 2;
  CHECK(addRoute(s, f, id) == "");                 // Env 2 onto voice 2's Aux
  CHECK(s.voice.routes[1].dest == RouteDest::VoiceAux);
  CHECK(s.voice.routes[1].mode == PitchMode::Calibrated);
  f.index = 5;
  CHECK(addRoute(s, f, id) == "index 5 is out of range for an aux route");
  EditArgs e;
  e.id = 2;
  e.fields.quantize = true;                        // only a Calibrated pitch route quantizes
  CHECK(editRoute(s, e) == "");
  CHECK_FALSE(s.voice.routes[1].quantize);
  s.role = Role::Cv;
  f = RouteFields{};
  f.source = int(RouteSource::Lfo2);
  f.dest = RouteDest::VoiceAux;
  f.index = 1;
  CHECK(addRoute(s, f, id) == "an aux route does not belong to the cv role");
  f.dest = RouteDest::CvLevel;
  CHECK(addRoute(s, f, id) == "");
  // A Gate envelope outside a Voice exists only in a hand-edited state (setModulator refuses it): a route reading it
  // would read 0 V (part 1 decision 12), so a new one, or an edit onto it, is refused with the reason.
  s.cv.mod.env[0].trigger = EnvTrigger::Gate;
  f.source = int(RouteSource::Env1);
  CHECK(addRoute(s, f, id) == "Env 1 is a Gate envelope: only a Voice instance has gates");
  e = EditArgs{};
  e.id = s.cv.routes[0].id;
  e.fields.source = int(RouteSource::Env1);
  CHECK(editRoute(s, e) == "Env 1 is a Gate envelope: only a Voice instance has gates");
  e.fields = {};
  e.fields.amount = 0.5;
  CHECK(editRoute(s, e) == "");                    // an edit of a route that reads another source is fine
  // Decision 21: a route already reading the Gate envelope stays (it reads 0 V); it can be switched off, adjusted, or
  // moved to another source, and an edit that keeps its source is not an edit onto it.
  Route held;
  held.id = 900;
  held.source = uint8_t(RouteSource::Env1);
  held.dest = RouteDest::CvLevel;
  held.index = 2;
  s.cv.routes.push_back(held);
  e = EditArgs{};
  e.id = 900;
  e.fields.on = false;
  CHECK(editRoute(s, e) == "");
  CHECK_FALSE(s.cv.routes.back().on);
  e.fields = {};
  e.fields.amount = 0.25;
  e.fields.offset = 1.0;
  CHECK(editRoute(s, e) == "");
  CHECK(s.cv.routes.back().amount == doctest::Approx(0.25));
  CHECK(s.cv.routes.back().offset == doctest::Approx(1.0));
  e.fields = {};
  e.fields.source = int(RouteSource::Env1);        // naming the source it already reads changes nothing
  CHECK(editRoute(s, e) == "");
  e.fields.source = int(RouteSource::Lfo1);        // moving it off the Gate envelope
  CHECK(editRoute(s, e) == "");
  CHECK(s.cv.routes.back().source == uint8_t(RouteSource::Lfo1));
  e.fields.source = int(RouteSource::Env1);        // and back onto it is an edit onto it
  CHECK(editRoute(s, e) == "Env 1 is a Gate envelope: only a Voice instance has gates");
  CHECK(s.cv.routes.back().source == uint8_t(RouteSource::Lfo1));
  s.cv.routes.pop_back();
  s.role = Role::Voice;
  s.voice.mod.env[0].trigger = EnvTrigger::Gate;   // in a Voice, Env 1's copies follow the voices' gates
  f = pitch(int(RouteSource::Env1), 1);
  CHECK(addRoute(s, f, id) == "");
}

TEST_CASE("route commands (M5): setModulator's payload, its refusals and its clamps") {
  std::string e;
  const auto l = parseSetModulator(parse(R"({"kind":"lfo","index":2,"shape":"square","rateMode":"sync","division":"1/8",
      "divisionKind":"dotted","rateHz":1e300,"phase":-30,"polarity":"unipolar","width":99,"resetOnNote":true})"), e);
  REQUIRE(l);
  CHECK_FALSE(l->env);
  CHECK(l->index == 2);
  CHECK(l->lfo.shape == LfoShape::Square);
  CHECK(l->lfo.rateMode == LfoRateMode::Sync);
  CHECK(l->lfo.division == DivisionBase::Eighth);
  CHECK(l->lfo.divisionKind == DivisionKind::Dotted);
  CHECK(l->lfo.rateHz == 100.0);      // clamped in double: 1e300 is the bound, not inf (the M4 fix E rule)
  CHECK(l->lfo.phase == 0.0);
  CHECK(l->lfo.polarity == LfoPolarity::Unipolar);
  CHECK(l->lfo.width == 95.0);
  CHECK(l->lfo.resetOnNote == true);
  CHECK_FALSE(l->lfo.resetOnTransport);
  const auto v = parseSetModulator(parse(R"({"kind":"env","index":1,"trigger":"input","attackMs":0,"decayMs":1e9,
      "releaseMs":250,"sustain":101,"curve":-3,"input":3,"thresholdV":-12.5,"division":"2bars","divisionKind":"triplet",
      "resetOnTransport":true})"), e);
  REQUIRE(v);
  CHECK(v->env);
  CHECK(v->envelope.trigger == EnvTrigger::Input);
  CHECK(v->envelope.attackMs == 0.5);
  CHECK(v->envelope.decayMs == 30000.0);
  CHECK(v->envelope.releaseMs == 250.0);
  CHECK(v->envelope.sustain == 100.0);
  CHECK(v->envelope.curve == -1.0);
  CHECK(v->envelope.input == 3);
  CHECK(v->envelope.thresholdV == -10.0);
  CHECK(v->envelope.division == DivisionBase::Bars2);
  CHECK(v->envelope.divisionKind == DivisionKind::Triplet);
  CHECK(v->envelope.resetOnTransport == true);
  const std::pair<const char*, const char*> bad[] = {
      {R"({"index":1,"shape":"sine"})", "setModulator: \"kind\" must be \"lfo\" or \"env\""},
      {R"({"kind":"lfo","index":3,"shape":"sine"})", "setModulator: \"index\" must be an integer 1-2"},
      {R"({"kind":"lfo","index":1})", "setModulator: no LFO setting given"},
      {R"({"kind":"env","index":1,"shape":"sine"})", "setModulator: no envelope setting given"},
      {R"({"kind":"lfo","index":1,"shape":"saw"})",
       "setModulator: \"shape\" must be \"sine\", \"triangle\", \"sawUp\", \"sawDown\", \"square\", \"random\" or \"smoothRandom\""},
      {R"({"kind":"lfo","index":1,"rateMode":"tempo"})", "setModulator: \"rateMode\" must be \"free\" or \"sync\""},
      {R"({"kind":"lfo","index":1,"polarity":1})", "setModulator: \"polarity\" must be \"bipolar\" or \"unipolar\""},
      {R"({"kind":"lfo","index":1,"division":"1/64"})",
       "setModulator: \"division\" must be \"8bars\", \"4bars\", \"2bars\", \"1bar\", \"1/2\", \"1/4\", \"1/8\", \"1/16\" or \"1/32\""},
      {R"({"kind":"lfo","index":1,"divisionKind":"swing"})",
       "setModulator: \"divisionKind\" must be \"straight\", \"dotted\" or \"triplet\""},
      {R"({"kind":"lfo","index":1,"rateHz":"fast"})", "setModulator: \"rateHz\" must be a finite number"},
      {R"({"kind":"lfo","index":1,"resetOnNote":1})", "setModulator: \"resetOnNote\" must be a boolean"},
      {R"({"kind":"env","index":1,"trigger":"note"})", "setModulator: \"trigger\" must be \"loop\", \"gate\", \"input\" or \"grid\""},
      {R"({"kind":"env","index":1,"input":5})", "setModulator: \"input\" must be an integer 1-4"},
      {R"({"kind":"env","index":1,"sustain":null})", "setModulator: \"sustain\" must be a finite number"},
  };
  for (const auto& [text, why] : bad)
  {
    e.clear();
    CHECK_FALSE(parseSetModulator(parse(text), e));
    CHECK(e == why);
  }
}

TEST_CASE("route commands (M5): setModulator edits the active role's generator, Gate only in a Voice") {
  InstanceState s = voiceState();
  std::string e;
  auto args = [&](const char* text) {
    const auto a = parseSetModulator(parse(text), e);
    REQUIRE(a);
    return *a;
  };
  CHECK(setModulator(s, args(R"({"kind":"lfo","index":2,"shape":"triangle","rateHz":0.001})")) == "");
  CHECK(s.voice.mod.lfo[1].shape == LfoShape::Triangle);
  CHECK(s.voice.mod.lfo[1].rateHz == float(kLfoMinHz));
  CHECK(s.voice.mod.lfo[0].shape == LfoShape::Sine);              // the other LFO is untouched
  CHECK(setModulator(s, args(R"({"kind":"lfo","index":2,"phase":90.5})")) == "");
  CHECK(s.voice.mod.lfo[1].shape == LfoShape::Triangle);          // only the fields given change
  CHECK(s.voice.mod.lfo[1].phaseDeg == 90.5f);
  CHECK(setModulator(s, args(R"({"kind":"env","index":1,"trigger":"gate","sustain":40})")) == "");
  CHECK(s.voice.mod.env[0].trigger == EnvTrigger::Gate);
  CHECK(s.voice.mod.env[0].sustainPct == 40.f);
  CHECK(s.cv.mod.env[0].trigger == EnvTrigger::Loop);            // every role keeps its own generators
  s.role = Role::Cv;
  CHECK(setModulator(s, args(R"({"kind":"env","index":1,"trigger":"gate"})")) ==
        "the Gate trigger needs a Voice instance (its voices' gates)");
  CHECK(s.cv.mod.env[0].trigger == EnvTrigger::Loop);            // a refused command changes nothing
  CHECK(setModulator(s, args(R"({"kind":"env","index":1,"trigger":"grid","division":"1bar"})")) == "");
  CHECK(s.cv.mod.env[0].division.base == DivisionBase::Bar1);
  s.role = Role::Mixer;
  CHECK(setModulator(s, args(R"({"kind":"env","index":2,"trigger":"input","input":4,"thresholdV":2.5})")) == "");
  CHECK(s.mixer.mod.env[1].input == 4);
  CHECK(s.mixer.mod.env[1].thresholdV == 2.5f);
  s.role = Role::Clock;
  CHECK(setModulator(s, args(R"({"kind":"lfo","index":1,"shape":"sine"})")) == "the Clock role has no modulators");
}

TEST_CASE("route commands (M5): the inputs read include an Input envelope's that a route reads") {
  InstanceState s;
  s.role = Role::Mixer;
  s.mixer.outputPorts[0] = "es8.out1";
  s.mixer.routes = {Route{1, uint8_t(RouteSource::Env2), RouteDest::Mixer, 1}};
  CHECK(inputsRead(s, v01Ports()) == 0);                       // Env 2 is a Loop
  s.mixer.mod.env[1].trigger = EnvTrigger::Input;
  s.mixer.mod.env[1].input = 3;
  CHECK(inputsRead(s, v01Ports()) == 0b0100);                  // design §5: it turns the input path on like an input route
  s.mixer.routes[0].on = false;
  CHECK(inputsRead(s, v01Ports()) == 0);
  s.mixer.routes[0].on = true;
  s.mixer.mod.env[0].trigger = EnvTrigger::Input;  // an Input envelope no route reads reads nothing
  s.mixer.mod.env[0].input = 1;
  CHECK(inputsRead(s, v01Ports()) == 0b0100);
}

TEST_CASE("route commands (M5): the bank carries the generators, each active voice's gate and Aux port") {
  bridge::RoleSettings st;
  st.generation = 4;
  st.revision = 9;
  st.role = Role::Voice;
  st.voices = 2;
  st.voice[0].pitchPort = out(3);
  st.voice[0].gatePort = PortId{V01Port::Es5Gate, 2};   // ordinal 9: ES-8 outs are 0-7, ES-5 gates 8-15
  st.voice[0].auxPort = out(6);
  st.voice[1].gatePort = out(4);
  st.voice[2].gatePort = out(7);                          // voice 3 is not active
  st.voice[2].auxPort = out(8);
  ModSettings mod;
  mod.lfo[0].shape = LfoShape::SawDown;
  mod.env[1].trigger = EnvTrigger::Gate;
  mod.env[1].attackMs = 1e9f;                             // normaliseBank clamps what a stale state may hold
  const std::vector<Route> routes = {Route{1, uint8_t(RouteSource::Env2), RouteDest::VoiceAux, 1}};
  int dropped = -1;
  const RouteBank b = buildBank(st, routes, mod, mixSlots(0), false, v01Ports(), dropped);
  CHECK(dropped == 0);
  CHECK(b.voice[0].gate == 9);
  CHECK(b.voice[0].aux == 5);
  CHECK(b.voice[1].gate == 3);
  CHECK(b.voice[1].aux == -1);
  CHECK(b.voice[2].gate == -1);
  CHECK(b.voice[2].aux == -1);
  CHECK(b.mod.lfo[0].shape == LfoShape::SawDown);
  CHECK(b.mod.env[1].trigger == EnvTrigger::Gate);
  CHECK(b.mod.env[1].attackMs == float(kEnvMaxMs));
  CHECK(b.count == 1);
  CHECK(sameBank(b, buildBank(st, routes, mod, mixSlots(0), true, v01Ports(), dropped)));
  ModSettings edited = mod;
  edited.lfo[1].phaseDeg = 45.f;                          // an edit of any generator republishes the bank
  CHECK_FALSE(sameBank(b, buildBank(st, routes, edited, mixSlots(0), false, v01Ports(), dropped)));
  bridge::RoleSettings moved = st;
  moved.voice[0].auxPort = out(7);
  CHECK_FALSE(sameBank(b, buildBank(moved, routes, mod, mixSlots(0), false, v01Ports(), dropped)));
  moved = st;
  moved.voice[1].gatePort.reset();
  CHECK_FALSE(sameBank(b, buildBank(moved, routes, mod, mixSlots(0), false, v01Ports(), dropped)));
  bridge::RoleSettings cv;
  cv.generation = 4;
  cv.role = Role::Cv;
  cv.voice[0].gatePort = out(1);                          // a CV bank names no voice ports, but carries its generators
  const RouteBank c = buildBank(cv, {}, mod, mixSlots(0), false, v01Ports(), dropped);
  CHECK(c.voice[0].gate == -1);
  CHECK(c.mod.lfo[0].shape == LfoShape::SawDown);
}

TEST_CASE("route commands (M6): a new route is born off, so it reads no input and moves nothing until switched on") {
  InstanceState s = voiceState();
  uint16_t id = 0;
  REQUIRE(addRoute(s, pitch(1, 0), id) == "");   // ES-8 in 1 onto every voice's pitch: the old default
  CHECK_FALSE(s.voice.routes[0].on);
  CHECK(s.voice.routes[0].amount == 0.f);        // and at depth 0: switching it on moves nothing until it is raised
  CHECK(inputsRead(s, v01Ports()) == 0);                     // the inputs stay off: no restart, no latch
  RouteFields on = pitch(2, 1);
  on.on = true;                                  // a payload that asks for on gets it
  REQUIRE(addRoute(s, on, id) == "");
  CHECK(s.voice.routes[1].on);
  CHECK(inputsRead(s, v01Ports()) == 0b0010);
  EditArgs e;
  e.id = s.voice.routes[0].id;
  e.fields.on = true;                            // committed: now it reads ES-8 in 1
  REQUIRE(editRoute(s, e) == "");
  CHECK(inputsRead(s, v01Ports()) == 0b0011);
}

TEST_CASE("route commands (M6): the Trigger button's payload and rules") {
  std::string e;
  const auto a = parseTriggerEnvelope(parse(R"({"index":2,"on":true})"), e);
  REQUIRE(a);
  CHECK(a->index == 2);
  CHECK(a->on);
  const std::pair<const char*, const char*> bad[] = {
      {R"({"on":true})", "triggerEnvelope: \"index\" must be an integer 1-2"},
      {R"({"index":3,"on":true})", "triggerEnvelope: \"index\" must be an integer 1-2"},
      {R"({"index":1})", "triggerEnvelope: \"on\" must be a boolean"},
      {R"({"index":1,"on":1})", "triggerEnvelope: \"on\" must be a boolean"},
  };
  for (const auto& [text, why] : bad)
  {
    e.clear();
    CHECK_FALSE(parseTriggerEnvelope(parse(text), e));
    CHECK(e == why);
  }
  InstanceState s = voiceState();   // Voice: Env 1 Gate, Env 2 Loop (M6 defaults)
  uint8_t held = 0;
  CHECK(triggerEnvelope(s, TriggerArgs{1, true}, held) == "");
  CHECK(held == 0b01);
  CHECK(triggerEnvelope(s, TriggerArgs{2, true}, held) == "Env 2 is a Loop envelope: the Trigger button is for Gate and Input");
  CHECK(held == 0b01);
  s.voice.mod.env[1].trigger = EnvTrigger::Input;
  CHECK(triggerEnvelope(s, TriggerArgs{2, true}, held) == "");
  CHECK(held == 0b11);
  s.voice.mod.env[1].trigger = EnvTrigger::Grid;   // changed while held: the release is still taken
  CHECK(triggerEnvelope(s, TriggerArgs{2, false}, held) == "");
  CHECK(held == 0b01);
  CHECK(triggerEnvelope(s, TriggerArgs{1, false}, held) == "");
  CHECK(held == 0);
  s.role = Role::Clock;
  CHECK(triggerEnvelope(s, TriggerArgs{1, true}, held) == "the Clock role has no modulators");
  CHECK(triggerEnvelope(s, TriggerArgs{1, false}, held) == "");   // a release is never refused
  s.role = Role::Cv;
  s.cv.mod.env[0].trigger = EnvTrigger::Gate;     // only a hand-edited state: no gates outside a Voice
  CHECK(triggerEnvelope(s, TriggerArgs{1, true}, held) == "Env 1 is a Gate envelope: only a Voice instance has gates");
}

TEST_CASE("route commands (M6): a state load during a command is not the command's change (Codex plan round 2 #6)") {
  // The AU's state thread loads another state between OnMessage's two reads; the command itself (a Trigger press, a
  // refused edit) changed nothing, so the host is not told. A command that edits after the load is its change.
  InstanceState s = voiceState();
  uint32_t recalls = 1;
  const SavedStamp before{savedState(s, false), recalls};
  s.label = "Loaded";   // the load: the state and its count, under the mutex; it leaves its saved state behind
  ++recalls;
  const std::string lastLoad = savedState(s, false);
  CHECK_FALSE(commandMovedState(before, SavedStamp{savedState(s, false), recalls}, lastLoad));
  uint16_t id = 0;
  REQUIRE(addRoute(s, pitch(1, 0), id) == "");   // an edit after the load
  CHECK(commandMovedState(before, SavedStamp{savedState(s, false), recalls}, lastLoad));
  // No load: the state before and after decide.
  const SavedStamp quiet{savedState(s, false), recalls};
  CHECK_FALSE(commandMovedState(quiet, quiet, lastLoad));
  s.voice.slots[0].table = "VCO-6 green 2026-10-29";
  CHECK(commandMovedState(quiet, SavedStamp{savedState(s, false), recalls}, lastLoad));
}

TEST_CASE("route commands (M6): the host is told the state changed when the saved state moved, whatever the command") {
  // Codex plan round 1 #5: saveCalibration's "Save and use" assigns the voice's table with no setTable, so a list of
  // command names missed it. The plug-in compares the saved state before and after each command.
  InstanceState s = voiceState();
  const std::string before = savedState(s, false);
  CHECK(savedState(s, false) == before);
  s.voice.slots[0].table = "VCO-6 green 2026-10-29";   // saveCalibration with use: the voice plays the saved table
  CHECK(savedState(s, false) != before);
  s = voiceState();
  uint16_t id = 0;
  REQUIRE(addRoute(s, pitch(1, 0), id) == "");
  CHECK(savedState(s, false) != before);
  const std::string added = savedState(s, false);
  EditArgs bad;
  bad.id = 99;
  bad.fields.amount = 0.5;
  CHECK(editRoute(s, bad) != "");                      // refused: nothing changed
  CHECK(savedState(s, false) == added);
  EditArgs same;
  same.id = id;
  same.fields.on = false;                              // the value it has
  REQUIRE(editRoute(s, same) == "");
  CHECK(savedState(s, false) == added);
  CHECK(savedState(s, true) != added);                 // the label following the track is saved with the state
}

TEST_CASE("route commands (M6): a removed route fades out in the bank before it leaves") {
  // Codex gate 2 #2: a route leaves once the io thread has rendered the bank that switched it off for a whole fade
  // (`settled`: Bridge::routeFadeSettled, here a stand-in for the io core's count).
  uint32_t faded = 0;
  const auto settled = [&](uint32_t seq) { return int32_t(faded - seq) >= 0; };
  InstanceState s = voiceState();
  uint16_t id = 0;
  RouteFields on = pitch(5, 0);
  on.on = true;
  REQUIRE(addRoute(s, on, id) == "");
  REQUIRE(addRoute(s, on, id) == "");
  FadingRoutes fading;
  CHECK(fading.empty());
  const Route removed = s.voice.routes[0];
  REQUIRE(removeRoute(s, removed.id) == "");
  fading.add(removed);
  CHECK(s.voice.routes.size() == 1);             // the state, the snapshot and the count no longer see it
  std::vector<Route> bank = fading.withFading(roleRoutes(s), s.role);
  REQUIRE(bank.size() == 2);
  CHECK(bank[1].id == removed.id);
  CHECK_FALSE(bank[1].on);                       // carried switched off: the renderer fades it over 10 ms
  CHECK(bank[1].source == removed.source);       // the same route key, so its state (and fade) carries on
  CHECK_FALSE(fading.expire([](uint32_t) { return true; }));   // not published yet: no bank to wait on
  fading.published(1);                           // pushed as the slot's sequence 1
  CHECK_FALSE(fading.expire(settled));           // not yet rendered for a fade
  faded = 1;
  CHECK(fading.expire(settled));                 // rendered: drop it, republish
  CHECK(fading.empty());
  CHECK(fading.withFading(roleRoutes(s), s.role).size() == 1);
  // A full list leaves no room: the fading route is dropped at once (as before M6); so is one whose id came back.
  for (int i = 0; i < 7; ++i) REQUIRE(addRoute(s, on, id) == "");
  REQUIRE(s.voice.routes.size() == 8);
  const Route last = s.voice.routes.back();
  REQUIRE(removeRoute(s, last.id) == "");
  fading.add(last);
  REQUIRE(addRoute(s, on, id, fading.ids()) == "");   // Codex plan round 1 #7: a fading route's id is not handed out
  CHECK(id == last.id + 1);
  const std::vector<Route> published = [&] {   // what the last bank carried: the seven, and `last` before it went
    std::vector<Route> v;
    for (const Route& r : roleRoutes(s))
      if (r.id != id) v.push_back(r);
    v.push_back(last);
    return v;
  }();
  bank = fading.withFading(roleRoutes(s), s.role, published);
  REQUIRE(bank.size() == 8);                     // full: the fading route keeps its place, the new one waits
  CHECK(bank.back().id == last.id);
  CHECK_FALSE(bank.back().on);
  CHECK(std::none_of(bank.begin(), bank.end(), [&](const Route& r) { return r.id == id; }));
  fading.published(2);
  REQUIRE_FALSE(fading.expire(settled));
  faded = 2;
  REQUIRE(fading.expire(settled));
  bank = fading.withFading(roleRoutes(s), s.role, published);
  CHECK(bank.size() == 8);
  CHECK(bank.back().id == id);                   // the fade done: the new route joins the next bank
  fading.add(last);
  fading.clear();
  CHECK(fading.empty());
}

TEST_CASE("route commands (M6): only a route a bank carried retires; the bank never exceeds the count (Codex plan round 3 #2)") {
  // A route removed before any bank carried it (deferred, or added and removed between banks) has nothing to fade:
  // retiring it would take a place from an audible route. And whatever the entries, the selection keeps the count.
  Route a = Route{1, 5, RouteDest::Mixer, 1};
  Route b = Route{2, 5, RouteDest::Mixer, 1};
  Route c = Route{3, 5, RouteDest::Mixer, 1};
  Route d = Route{4, 5, RouteDest::Mixer, 1};
  Route e = Route{5, 5, RouteDest::Mixer, 1};
  const std::vector<Route> published = {a, b, c, d};
  FadingRoutes f;
  f.retire(e, published);
  CHECK(f.empty());                              // never carried: nothing to fade
  // Review 6-12 #2: matched by id, not key: a route edited (here moved to out 2) and removed before the next bank fades
  // as the bank carried it (out 1, on), which is what the renderer still plays.
  Route moved = a;
  moved.index = 2;
  moved.on = false;
  f.retire(moved, published);
  REQUIRE(f.ids() == std::vector<uint16_t>{1});
  const std::vector<Route> fadingOut = f.withFading({b, c, d}, Role::Mixer, published);
  CHECK(std::any_of(fadingOut.begin(), fadingOut.end(), [](const Route& r) { return r.id == 1 && r.index == 1 && !r.on; }));
  f.retire(d, published);
  CHECK(f.ids() == std::vector<uint16_t>{1, 4});
  // Four carried routes and one fading entry on out 1 (a hand-built overflow): carried first, the count held.
  f.clear();
  Route old = Route{9, 5, RouteDest::Mixer, 1};
  f.add(old);
  const std::vector<Route> out = f.withFading({a, b, c, d}, Role::Mixer, published);
  CHECK(out.size() == 4);
  CHECK(std::none_of(out.begin(), out.end(), [](const Route& r) { return r.id == 9; }));
}

TEST_CASE("route commands (M6): a route removed and replaced at once fades out, rendered (Codex plan round 1 #7)") {
  // A Mixer's out 1 full (four routes of +1 V each: amount 0, offset 1). Remove the highest id and add another source at
  // once: the new route must not take the removed one's id (the renderer would lose its state and drop it at once), and
  // the full output must keep the removed route fading in the bank (the new one waits for the fade).
  InstanceState s;
  s.role = Role::Mixer;
  s.mixer.outputPorts[0] = "es8.out1";
  RouteFields f;
  f.source = int(RouteSource::Lfo1);
  f.dest = RouteDest::Mixer;
  f.index = 1;
  f.on = true;
  f.amount = 0.0;
  f.offset = 1.0;
  uint16_t id = 0;
  for (int i = 0; i < 4; ++i)
    REQUIRE(addRoute(s, f, id) == "");
  bridge::RoleSettings st;
  st.role = Role::Mixer;
  FadingRoutes fading;
  int dropped = 0;
  Out1 o;
  const RouteBank b0 = buildBank(st, fading.withFading(roleRoutes(s), s.role, {}), ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped);
  o.r->setRoutes(5, &b0);
  o.cycles(4);
  CHECK(o.rec.back() == doctest::Approx(0.4f));   // 4 V
  const Route removed = s.mixer.routes.back();
  REQUIRE(removeRoute(s, removed.id) == "");
  fading.add(removed);
  f.source = int(RouteSource::Lfo2);
  REQUIRE(addRoute(s, f, id, fading.ids()) == "");
  CHECK(id != removed.id);
  const RouteBank b1 = buildBank(st, fading.withFading(roleRoutes(s), s.role, bankRoutes(b0)), ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped);
  CHECK(dropped == 0);
  o.r->setRoutes(5, &b1);
  fading.published(1);
  const size_t at = o.rec.size();
  o.cycles(2);   // 512 frames: the 10 ms fade (480 frames) runs from 4 V down to 3 V
  CHECK(o.rec[at] > 0.399f);                                  // no step: the removed route is still there
  CHECK(o.rec[at + 240] == doctest::Approx(0.35f).epsilon(0.01));   // half-way down its fade
  CHECK(o.rec.back() == doctest::Approx(0.3f));
  REQUIRE(fading.expire([](uint32_t) { return true; }));   // the io thread rendered the fade
  const RouteBank b2 = buildBank(st, fading.withFading(roleRoutes(s), s.role, bankRoutes(b1)), ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped);
  REQUIRE(b2.count == 4);
  CHECK(b2.routes[3].id == id);
  o.r->setRoutes(5, &b2);
  o.cycles(4);
  CHECK(o.rec.back() == doctest::Approx(0.4f));   // the new route faded in
}

TEST_CASE("route commands (M6): a route moved onto a full output waits for the fade there, rendered (Codex plan round 2 #3)") {
  // Out 1 full (four +1 V routes), out 2 one. Remove one of out 1's and, before the next bank, move out 2's route onto
  // out 1 (legal in the state: out 1 holds three). The moved route is not what the last bank carried (its destination
  // changed), so it waits for the fade like a new route; the removed route keeps its place and fades.
  InstanceState s;
  s.role = Role::Mixer;
  s.mixer.outputPorts[0] = "es8.out1";
  s.mixer.outputPorts[1] = "es8.out2";
  RouteFields f;
  f.source = int(RouteSource::Lfo1);
  f.dest = RouteDest::Mixer;
  f.index = 1;
  f.on = true;
  f.amount = 0.0;
  f.offset = 1.0;
  uint16_t id = 0;
  for (int i = 0; i < 4; ++i)
    REQUIRE(addRoute(s, f, id) == "");
  f.index = 2;
  uint16_t moved = 0;
  REQUIRE(addRoute(s, f, moved) == "");
  bridge::RoleSettings st;
  st.role = Role::Mixer;
  FadingRoutes fading;
  int dropped = 0;
  Out1 o;
  const RouteBank b0 = buildBank(st, fading.withFading(roleRoutes(s), s.role), ModSettings{}, mixSlots(0b11), false, v01Ports(), dropped);
  o.r->setRoutes(5, &b0);
  o.cycles(4);
  CHECK(o.rec.back() == doctest::Approx(0.4f));
  const Route removed = s.mixer.routes[3];
  REQUIRE(removeRoute(s, removed.id) == "");
  fading.add(removed);
  EditArgs e;
  e.id = moved;
  e.fields.index = 1;
  REQUIRE(editRoute(s, e) == "");
  const std::vector<Route> b1Routes = fading.withFading(roleRoutes(s), s.role, bankRoutes(b0));
  CHECK(std::any_of(b1Routes.begin(), b1Routes.end(), [&](const Route& r) { return r.id == removed.id && !r.on; }));
  CHECK(std::none_of(b1Routes.begin(), b1Routes.end(), [&](const Route& r) { return r.id == moved; }));   // waits
  const RouteBank b1 = buildBank(st, b1Routes, ModSettings{}, mixSlots(0b11), false, v01Ports(), dropped);
  CHECK(dropped == 0);
  o.r->setRoutes(5, &b1);
  fading.published(1);
  const size_t at = o.rec.size();
  o.cycles(2);
  CHECK(o.rec[at] > 0.399f);   // no step on out 1: the removed route still fades there
  CHECK(o.rec.back() == doctest::Approx(0.3f));
  REQUIRE(fading.expire([](uint32_t) { return true; }));   // the io thread rendered the fade
  const RouteBank b2 = buildBank(st, fading.withFading(roleRoutes(s), s.role, bankRoutes(b1)), ModSettings{}, mixSlots(0b11), false, v01Ports(), dropped);
  CHECK(b2.count == 4);
  o.r->setRoutes(5, &b2);
  o.cycles(4);
  CHECK(o.rec.back() == doctest::Approx(0.4f));   // the moved route faded in on out 1
}

TEST_CASE("route commands (M6): an off route removed from a full bank starts its fade on the unchanged bank (Codex gate 2 #1)") {
  // Review 6-12 #1 (its probe): Mixer out 1 holds four routes, the last one off (born off). Removing it leaves a bank
  // equal to the one published (its fading copy is that same off route, last), so PushRoutes publishes nothing; the
  // fade must still wait on the published bank and end, or the entry holds a place forever and a route added later
  // never reaches the renderer.
  InstanceState s;
  s.role = Role::Mixer;
  s.mixer.outputPorts[0] = "es8.out1";
  RouteFields f;
  f.source = int(RouteSource::Lfo1);
  f.dest = RouteDest::Mixer;
  f.index = 1;
  uint16_t id = 0;
  for (int i = 0; i < 4; ++i)
    REQUIRE(addRoute(s, f, id) == "");   // born off
  s.mixer.routes[0].on = true;
  bridge::RoleSettings st;
  st.role = Role::Mixer;
  FadingRoutes fading;
  int dropped = 0;
  uint32_t faded = 0;
  const auto settled = [&](uint32_t seq) { return int32_t(faded - seq) >= 0; };
  const RouteBank b0 = buildBank(st, fading.withFading(roleRoutes(s), s.role, {}), ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped);
  REQUIRE(b0.count == 4);
  REQUIRE(bankOwed(fading, b0, nullptr, 0, false));
  fading.published(1);   // pushed as sequence 1
  const Route gone = s.mixer.routes.back();
  REQUIRE(removeRoute(s, gone.id) == "");
  fading.retire(gone, bankRoutes(b0));   // as HandleCommand does
  REQUIRE_FALSE(fading.empty());
  const RouteBank b1 = buildBank(st, fading.withFading(roleRoutes(s), s.role, bankRoutes(b0)), ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped);
  REQUIRE(sameBank(b1, b0));
  CHECK_FALSE(bankOwed(fading, b1, &b0, 1, false));   // the same bank: nothing to publish...
  CHECK_FALSE(fading.expire(settled));                // ...and its fade waits on bank 1, not yet rendered
  faded = 1;
  CHECK(fading.expire(settled));                      // bank 1 rendered for a fade: the place frees
  CHECK(fading.empty());
  REQUIRE(addRoute(s, f, id, fading.ids()) == "");    // a route added onto the full output and switched on
  EditArgs e;
  e.id = id;
  e.fields.on = true;
  e.fields.amount = 1.0;
  REQUIRE(editRoute(s, e) == "");
  const RouteBank b2 = buildBank(st, fading.withFading(roleRoutes(s), s.role, bankRoutes(b0)), ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped);
  CHECK(bankOwed(fading, b2, &b0, 1, false));         // it reaches the renderer
  REQUIRE(b2.count == 4);
  CHECK(std::any_of(b2.routes.begin(), b2.routes.begin() + b2.count, [&](const Route& r) { return r.id == id && r.on; }));
  CHECK(bankOwed(fading, b0, &b0, 1, true));          // a recall's bank is always published
}

namespace {
// M6 (Codex gate 2 #2): the io core as the plug-in drives it: banks through IoCore::publishRoutes, cycles through its
// io-thread entry (ES-8 out N on channel N - 1, 48 kHz); out 1's samples. A 0-frame cycle drains and renders nothing.
struct Io
{
  std::unique_ptr<bridge::IoCore> io{std::make_unique<bridge::IoCore>()};
  uint32_t id{0};
  int64_t sample{10000};
  std::vector<float> rec;
  Io()
  {
    HardwareMap m;
    for (int i = 0; i < 8; ++i)
      m.es8OutChannel[size_t(i)] = i;
    m.es5Enabled = false;
    io->prepare(bridge::IoCore::StartParams{48000.0, v01OutputTable(m), 0});
    io->publishEpoch(7, 256);
    id = io->allocate();
  }
  void cycle(int frames)
  {
    std::vector<std::vector<float>> buf(8, std::vector<float>(size_t(std::max(frames, 1)), 0.f));
    std::vector<float*> ptrs;
    for (auto& b : buf)
      ptrs.push_back(b.data());
    bridge::CycleInfo c;
    c.outputSample = sample;
    c.frames = frames;
    io->render(c, ptrs.data(), 8);
    rec.insert(rec.end(), buf[0].begin(), buf[0].begin() + frames);
    sample += frames;
  }
};
}  // namespace

TEST_CASE("route commands (M6): a removed route leaves once the io thread rendered its fade, however late (Codex gate 2 #2)") {
  // Out 1 full (four +1 V routes). Remove one: the bank that switches it off is published, then the io thread stalls
  // past any wall-clock hold, takes it with no frames rendered, and takes the next edit's bank in the same cycle. The
  // route must stay (fading) until those banks have rendered a whole fade, and leave only then: no step on out 1.
  InstanceState s;
  s.role = Role::Mixer;
  s.mixer.outputPorts[0] = "es8.out1";
  RouteFields f;
  f.source = int(RouteSource::Lfo1);
  f.dest = RouteDest::Mixer;
  f.index = 1;
  f.on = true;
  f.amount = 0.0;
  f.offset = 1.0;
  uint16_t id = 0;
  for (int i = 0; i < 4; ++i)
    REQUIRE(addRoute(s, f, id) == "");
  bridge::RoleSettings st;
  st.role = Role::Mixer;
  st.generation = 7;
  ModSettings mod;
  FadingRoutes fading;
  Io io;
  RouteBank published;
  uint32_t publishedSeq = 0;
  bool have = false;
  const auto settled = [&](uint32_t seq) { return io.io->routeFadeSettled(io.id, seq); };
  const auto push = [&] {   // PushRoutes' steps
    int dropped = 0;
    const std::vector<Route> carried = have ? bankRoutes(published) : std::vector<Route>{};
    const RouteBank b = buildBank(st, fading.withFading(roleRoutes(s), s.role, carried), mod, mixSlots(0b1), false, v01Ports(), dropped);
    CHECK(dropped == 0);
    if (!bankOwed(fading, b, have ? &published : nullptr, publishedSeq, false))
      return false;
    uint32_t seq = 0;
    REQUIRE(io.io->publishRoutes(io.id, b, &seq) == bridge::RoutePublish::Pushed);
    published = b;
    publishedSeq = seq;
    have = true;
    fading.published(seq);
    return true;
  };
  REQUIRE(push());
  for (int i = 0; i < 4; ++i)
    io.cycle(256);
  REQUIRE(io.rec.back() == doctest::Approx(0.4f));
  const Route gone = s.mixer.routes.back();
  REQUIRE(removeRoute(s, gone.id) == "");
  fading.retire(gone, bankRoutes(published));
  REQUIRE(push());
  std::this_thread::sleep_for(std::chrono::milliseconds(60));   // the io thread stalls longer than a 50 ms hold
  CHECK_FALSE(fading.expire(settled));
  io.cycle(0);                                   // it takes the bank and acknowledges it; nothing rendered yet
  CHECK_FALSE(fading.expire(settled));
  mod.lfo[0].rateHz = 2.f;                       // another edit before the next render
  REQUIRE(push());
  CHECK(std::any_of(published.routes.begin(), published.routes.begin() + published.count,
                    [&](const Route& r) { return r.id == gone.id && !r.on; }));   // still fading in it
  io.cycle(0);                                   // both banks taken in one cycle
  CHECK_FALSE(fading.expire(settled));
  const size_t at = io.rec.size();
  io.cycle(256);
  CHECK_FALSE(fading.expire(settled));           // 256 of the fade's 481 frames
  io.cycle(256);
  CHECK(fading.expire(settled));
  REQUIRE(push());                               // the bank without it
  CHECK(std::none_of(published.routes.begin(), published.routes.begin() + published.count,
                     [&](const Route& r) { return r.id == gone.id; }));
  io.cycle(256);
  io.cycle(256);
  CHECK(io.rec[at] > 0.399f);                    // no step: it faded from 4 V to 3 V
  double worst = 0.0;
  for (size_t k = at; k < io.rec.size(); ++k)
    worst = std::max(worst, std::fabs(double(io.rec[k]) - double(io.rec[k - 1])));
  CHECK(worst < 0.1 / 480 * 1.5);
  CHECK(io.rec.back() == doctest::Approx(0.3f));
}

TEST_CASE("route commands (M6): a state load lets the Trigger buttons go; a retried press does not outlive it") {
  // Codex plan round 1 #4: a press whose push was refused (the control ring full) is retried by OnIdle; a load counted
  // meanwhile (its bank releases the buttons in the renderer) must not see it pushed again after that bank.
  InstanceState s = voiceState();
  TriggerButtons b;
  b.mask(1);                                              // the press, under load count 1
  REQUIRE(triggerEnvelope(s, TriggerArgs{1, true}, b.held) == "");
  CHECK(b.mask(1) == 0b01);                               // its push (refused: owed)
  CHECK(b.mask(2) == 0);                                  // a load counted since: the retry pushes the release
  CHECK(b.held == 0);
  b.mask(2);                                              // a new press under the new count holds
  REQUIRE(triggerEnvelope(s, TriggerArgs{1, true}, b.held) == "");
  CHECK(b.mask(2) == 0b01);
  REQUIRE(triggerEnvelope(s, TriggerArgs{1, false}, b.held) == "");   // a release is always taken
  CHECK(b.mask(2) == 0);
}

TEST_CASE("route commands: the inputs' enable decision") {
  InputsFacts f;
  f.hardwareRequested = true;
  f.wanted = 0b0001;
  f.micStatus = 3;
  CHECK(inputsStep(f) == InputsStep::Enable);
  CHECK(inputsNeedMic(f));
  f.micStatus = 0;
  CHECK(inputsStep(f) == InputsStep::Ask);
  f.micStatus = 2;
  CHECK(inputsStep(f) == InputsStep::Deny);
  f.micStatus = 1;
  CHECK(inputsStep(f) == InputsStep::Deny);
  for (int i = 0; i < 7; ++i)
  {
    InputsFacts g = f;
    g.micStatus = 3;
    switch (i)
    {
      case 0: g.noDevice = true; break;
      case 1: g.hardwareRequested = false; break;   // never at load, under auval or in the smoke test
      case 2: g.allowed = false; break;             // the Device page's switch is off
      case 3: g.wanted = 0; break;
      case 4: g.latchOn = true; break;              // already on (another instance, or an earlier route)
      case 5: g.asking = true; break;
      case 6: g.denied = true; break;               // until Retry
    }
    CHECK(inputsStep(g) == InputsStep::None);
    CHECK_FALSE(inputsNeedMic(g));
  }
}

TEST_CASE("route commands: the readers of each input, by port name, every device-local input (gate F #9)") {
  InputReaders r;
  r.set(7, "Bass", {"es8.in1", "es8.in2"});
  r.set(3, "Lead", {"es8.in2"});
  auto l = r.byPort();
  CHECK(l["es8.in1"] == std::vector<std::string>{"Bass"});
  CHECK(l["es8.in2"] == std::vector<std::string>{"Lead", "Bass"});   // instance id order
  CHECK(l.count("es8.in3") == 0);
  // Codex's sequence: a route reads an ES-9 input past the fourth (es9.in11): it is listed, not "no route reads it".
  r.set(9, "Pad", {"es9.in11", "es9.in14"});
  l = r.byPort();
  CHECK(l["es9.in11"] == std::vector<std::string>{"Pad"});
  CHECK(l["es9.in14"] == std::vector<std::string>{"Pad"});
  r.set(7, "Bass", {});
  r.erase(3);
  r.erase(9);
  CHECK(r.byPort().empty());
  CHECK(&sharedInputReaders() == &sharedInputReaders());
  // A route mask (device-local bits, kRouteInputs of them) to the device's port names: bits past the fourth too.
  std::vector<std::string> names;
  for (int i = 1; i <= 14; ++i)
    names.push_back("es9.in" + std::to_string(i));
  CHECK(inputPortNames((1u << 0) | (1u << 10) | (1u << 13), names) == std::vector<std::string>{"es9.in1", "es9.in11", "es9.in14"});
  CHECK(inputPortNames(1u << 20, names).empty());   // a bit past the device's inputs names nothing
  CHECK(inputPortNames(0, names).empty());
}

TEST_CASE("route commands: clip lights hold for a second and restart with the generation") {
  ClipHold h;
  h.update(3, {0, 2, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 5}, {}, 10.0);   // the first read is the baseline
  CHECK_FALSE(h.input(1, 10.0));
  CHECK_FALSE(h.output(7, 10.0));
  h.update(3, {0, 3, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 5}, {4}, 10.5);
  CHECK(h.input(1, 10.6));
  CHECK_FALSE(h.input(0, 10.6));
  CHECK(h.routes(11.4) == std::vector<uint16_t>{4});
  CHECK_FALSE(h.input(1, 11.6));
  CHECK(h.routes(11.6).empty());
  h.update(4, {0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {}, 12.0);   // a new device start: counts restarted
  CHECK_FALSE(h.output(7, 12.0));
  h.update(0, {9, 9, 9, 9}, {}, {}, 12.1);   // nothing published: nothing changes
  CHECK_FALSE(h.input(0, 12.1));
  h.update(4, {0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 1}, {}, 12.2);
  CHECK(h.output(7, 12.2));
  CHECK(h.routeUntil.empty());   // route 4's light expired at 11.5: dropped, not kept for ever
  h.update(4, {0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 1}, {5, 6}, 13.0);
  h.forgetRoute(5);              // removeRoute: its light goes with it
  CHECK(h.routes(13.1) == std::vector<uint16_t>{6});
}

TEST_CASE("route commands: edits onto a full or released Mixer output, index 0, and off outside the Mixer role") {
  InstanceState s;
  s.role = Role::Mixer;
  RouteFields f;
  f.source = 1;
  f.dest = RouteDest::Mixer;
  f.index = 2;
  uint16_t id = 0;
  setMixerOutput(s, 2, true);
  setMixerOutput(s, 6, true);
  for (int i = 0; i < 4; ++i)
    REQUIRE(addRoute(s, f, id) == "");
  f.index = 6;
  REQUIRE(addRoute(s, f, id) == "");
  EditArgs e;
  e.id = id;
  e.fields.index = 2;
  CHECK(editRoute(s, e) == "at most 4 routes on ES-8 out 2");   // out 2 is full
  e.fields.index = 3;
  CHECK(editRoute(s, e) == "ES-8 out 3 is not one of the Mixer's outputs");
  e.fields.index = 0;
  CHECK(editRoute(s, e) == "index 0 is out of range for a mixer route");
  CHECK(s.mixer.routes.back().index == 6);   // nothing changed
  f.index = 0;
  CHECK(addRoute(s, f, id) == "index 0 is out of range for a mixer route");
  e.id = 1;
  e.fields.index = 6;   // a route of out 2 moves onto out 6 (one there): admitted, its own slot not counted twice
  CHECK(editRoute(s, e) == "");
  // The other destinations' range texts.
  InstanceState v = voiceState();
  RouteFields fine = pitch(1, 9);
  fine.dest = RouteDest::VoiceFine;
  CHECK(addRoute(v, fine, id) == "index 9 is out of range for a fine route");
  InstanceState c;
  c.role = Role::Cv;
  RouteFields lvl;
  lvl.source = 1;
  lvl.dest = RouteDest::CvLevel;
  lvl.index = 0;
  CHECK(addRoute(c, lvl, id) == "index 0 is out of range for a cvLevel route");
  lvl.index = 9;
  CHECK(addRoute(c, lvl, id) == "index 9 is out of range for a cvLevel route");
  // setMixerOutput off while another role is active still releases the output and removes the routes onto it.
  s.role = Role::Voice;
  CHECK(setMixerOutput(s, 2, false) == 3);
  CHECK(s.mixer.outputPorts[1].empty());
  CHECK(s.mixer.routes.size() == 2);
  for (const Route& r : s.mixer.routes)
    CHECK(r.index == 6);
}

TEST_CASE("route commands: the CV role's bank, and sameBank on the CV slots, a calibration and the Mixer's outputs") {
  bridge::RoleSettings st;
  st.generation = 2;
  st.revision = 5;
  st.role = Role::Cv;
  st.cv[0].port = out(4);
  st.cv[0].range = CvRangeMode::Pm5;
  st.cv[3].port = out(8);
  st.voice[0].pitchPort = out(1);   // the Voice role's ports are not the CV bank's
  std::vector<Route> routes = {Route{1, 1, RouteDest::CvLevel, 1}, Route{2, 2, RouteDest::VoicePitch, 1},
                               Route{3, 3, RouteDest::CvLevel, 4}};
  int dropped = -1;
  const RouteBank b = buildBank(st, routes, ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped);
  CHECK(dropped == 1);   // the pitch route
  CHECK(b.cv[0].out == 3);
  CHECK(b.cv[0].range == CvRangeMode::Pm5);
  CHECK(b.cv[1].out == -1);
  CHECK(b.cv[3].out == 7);
  CHECK(b.voices == 0);
  CHECK(b.voice[0].out == -1);
  CHECK(b.mixerOutput == mixSlots(0));   // the claims are the Mixer role's only
  REQUIRE(b.count == 2);
  CHECK(b.routes[1].id == 3);

  bridge::RoleSettings other = st;
  other.cv[3].port = out(7);
  CHECK_FALSE(sameBank(b, buildBank(other, routes, ModSettings{}, mixSlots(0), false, v01Ports(), dropped)));
  other = st;
  other.cv[0].range = CvRangeMode::Zero10;
  CHECK_FALSE(sameBank(b, buildBank(other, routes, ModSettings{}, mixSlots(0), false, v01Ports(), dropped)));

  bridge::RoleSettings vs;
  vs.role = Role::Voice;
  vs.voices = 1;
  vs.voice[0].pitchPort = out(2);
  const std::vector<Route> pitchRoutes = {Route{1, 1, RouteDest::VoicePitch, 1}};
  const RouteBank v = buildBank(vs, pitchRoutes, ModSettings{}, mixSlots(0), false, v01Ports(), dropped);
  vs.voice[0].calibrating = true;
  CHECK_FALSE(sameBank(v, buildBank(vs, pitchRoutes, ModSettings{}, mixSlots(0), false, v01Ports(), dropped)));

  bridge::RoleSettings mx;
  mx.role = Role::Mixer;
  const std::vector<Route> mixRoutes = {Route{1, 1, RouteDest::Mixer, 1}};
  const RouteBank m = buildBank(mx, mixRoutes, ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped);
  CHECK_FALSE(sameBank(m, buildBank(mx, mixRoutes, ModSettings{}, mixSlots(0b11), false, v01Ports(), dropped)));
  CHECK(sameBank(m, buildBank(mx, mixRoutes, ModSettings{}, mixSlots(0b1), true, v01Ports(), dropped)));
}

TEST_CASE("route commands: the trim run's refusals in order, and its record") {
  TrimFacts f;
  f.instanceId = 4;
  f.bridgeRunning = true;
  f.inputsOn = true;
  CHECK(trimRefusal(f) == "");
  const std::pair<void (*)(TrimFacts&), const char*> cases[] = {
      {[](TrimFacts& g) { g.noDevice = true; }, "device disabled"},
      {[](TrimFacts& g) { g.instanceId = 0; }, "no instance slot"},
      {[](TrimFacts& g) { g.bridgeRunning = false; }, "bridge stopped"},
      {[](TrimFacts& g) { g.inputsOn = false; }, "the inputs are off"},
      {[](TrimFacts& g) { g.inputLabel = "MOTU in 1"; g.inputAc = true; g.inputMapped = false; }, "MOTU in 1 is AC-coupled: it cannot carry CV"},
      {[](TrimFacts& g) { g.inputMapped = false; }, "the input has no device channel"},
      {[](TrimFacts& g) { g.inputLabel = "ES-9 in 9"; g.inputDelivered = false; }, "ES-9 in 9: the input trim measures inputs 1-4 only"},
      {[](TrimFacts& g) { g.referenceLabel = "ES-8 out 7"; g.referenceIsEs5Data = true; }, "ES-8 out 7 carries the ES-5's data"},
      {[](TrimFacts& g) { g.referenceLabel = "ES-3 out 4"; g.referenceUntrimmed = true; }, "ES-3 out 4 has no DMM trim (docs/testing/m2-output-trim.md)"},
      {[](TrimFacts& g) { g.active = false; }, "the instance is deactivated, bypassed or rendering offline"},
      {[](TrimFacts& g) { g.panelOpen = true; }, "close the calibration panel first"},
      {[](TrimFacts& g) { g.trimming = true; }, "an input trim is running"},
      {[](TrimFacts& g) { g.holder = rackbridge::plugin::cal::Hold{9, 2, "Bass"}; }, "voice 2 of 'Bass' is calibrating"},
      {[](TrimFacts& g) { g.holder = rackbridge::plugin::cal::Hold{4, 0, "Lead"}; }, "'Lead' is trimming an input"},
      {[](TrimFacts& g) { g.settled = false; }, "the ports are being updated; try again"},
  };
  for (const auto& [set, why] : cases)
  {
    TrimFacts g = f;
    set(g);
    CHECK(trimRefusal(g) == why);
  }
  TrimFacts both = f;
  both.bridgeRunning = false;
  both.settled = false;
  CHECK(trimRefusal(both) == "bridge stopped");   // the first that fails

  OutputTrims trims;   // M7 Task 17a: the reference's trim by name, from the studio's outputTrims
  trims["es8.out2"] = OutputTrim{1.04, -0.002};
  std::tm tm{};
  tm.tm_year = 126;
  tm.tm_mon = 9;
  tm.tm_mday = 30;
  tm.tm_hour = 9;
  tm.tm_min = 5;
  const InputTrim t = makeInputTrim("Clarett:uid", 1, InputTrimFit{10.4, -0.012}, "es8.out2", trims, {0.8, -1.1}, tm);
  CHECK(t.deviceUid == "Clarett:uid");
  CHECK(t.input == 1);
  CHECK(t.gain == 10.4);
  CHECK(t.offset == -0.012);
  CHECK(t.reference == "es8.out2");
  CHECK(t.referenceScale == 1.04);
  CHECK(t.referenceOffset == -0.002);
  CHECK(t.checkMv == std::array<double, 2>{0.8, -1.1});
  CHECK(t.date == "2026-10-30T09:05:00");
  const InputTrim u = makeInputTrim("ES-8:uid", 0, InputTrimFit{10.1, 0.0}, "es3.out1", trims, {0.1, 0.2}, tm);
  CHECK(u.reference == "es3.out1");   // untrimmed in the map: identity
  CHECK(u.referenceScale == 1.0);
  CHECK(u.referenceOffset == 0.0);
  CHECK(std::string(kMicNotice) == "Inputs need microphone access");
  CHECK(std::string(kReferenceLost) == "referenceLost");
  CHECK(std::string(kSaveFailed) == "saveFailed");
}

TEST_CASE("route commands: a bank serves the recall its routes were read with, never a later one") {
  // Codex round 1 #5, with a barrier: a state load lands between the capture and the push. The bank pushed serves the
  // count captured with its routes; the load stays owed and the next capture reads its routes with its count.
  std::mutex stateMutex;
  std::atomic<uint32_t> recalls{0};
  std::vector<Route> state(1);
  state[0].id = 1;
  auto load = [&](uint16_t id) {   // UnserializeState: the state and its count, under the mutex
    std::lock_guard<std::mutex> lock(stateMutex);
    state.assign(1, Route{});
    state[0].id = id;
    recalls.fetch_add(1, std::memory_order_release);
  };
  auto capture = [&] { return captureRoutes(stateMutex, recalls, [&](RouteCapture& c) { c.routes = state; }); };
  RecallBook book;
  load(2);
  std::promise<void> captured, loaded;
  std::thread loader([&] {
    captured.get_future().wait();
    load(3);
    loaded.set_value();
  });
  const RouteCapture first = capture();
  captured.set_value();
  loaded.get_future().wait();   // the load lands here, after the capture, before the push
  CHECK(book.owed(first));      // load 2's routes go out with resetState
  CHECK(first.routes[0].id == 2);
  CHECK(first.recalls == 1);
  book.pushed(first);
  loader.join();
  const RouteCapture second = capture();
  CHECK(book.owed(second));     // load 3 is still owed: its routes restart too
  CHECK(second.routes[0].id == 3);
  book.pushed(second);
  CHECK_FALSE(book.owed(capture()));
  // Under load: every capture's routes are the load its count names.
  std::atomic<bool> done{false};
  std::thread loads([&] {
    for (uint16_t k = 4; k < 2000; ++k) load(k);
    done.store(true);
  });
  int mismatched = 0;
  while (!done.load()) {
    const RouteCapture c = capture();
    if (c.routes[0].id != c.recalls + 1) ++mismatched;
  }
  loads.join();
  CHECK(mismatched == 0);
}

TEST_CASE("route commands (M6): the snapshot's state-load count is read with the state it describes") {
  // Codex plan round 1 #2: BuildSnapshot read the count before it took mStateMutex for the state, so an AU restore in
  // between published the loaded settings with the old count, and the editor's undo history stayed live against them.
  // A mutex whose lock lets a load land first (the AU's state thread winning the race) shows the pairing.
  struct LoadFirst
  {
    std::mutex m;
    std::function<void()> before;
    void lock()
    {
      if (before)
      {
        const std::function<void()> f = std::move(before);
        before = nullptr;
        f();
      }
      m.lock();
    }
    void unlock() { m.unlock(); }
  };
  LoadFirst stateMutex;
  std::atomic<uint32_t> recalls{0};
  int state = 0;   // which load the state came from
  stateMutex.before = [&] {   // UnserializeState: the state and its count
    state = 1;
    recalls.fetch_add(1, std::memory_order_release);
  };
  int seen = -1;
  const uint32_t n = readWithRecalls(stateMutex, recalls, [&] { seen = state; });
  CHECK(seen == 1);
  CHECK(n == 1);   // the load the state came from
  // The first draft's order, for the record: the count, then the state: a load in between pairs load 2's state with
  // load 1's count.
  stateMutex.before = [&] {
    state = 2;
    recalls.fetch_add(1, std::memory_order_release);
  };
  const uint32_t early = recalls.load(std::memory_order_acquire);
  {
    std::lock_guard<LoadFirst> lock(stateMutex);
    seen = state;
  }
  CHECK(early == 1);
  CHECK(seen == 2);
}

TEST_CASE("route commands (M6): an edit made before a state load the editor had not seen is refused (Codex plan round 2 #1)") {
  // The editor stamps the edit with the snapshot it showed: Voice, load count 1. A restore lands between the command's
  // creation and its handling (count 2, another state); the check, in the scope that would edit, refuses it.
  InstanceState s = voiceState();
  uint32_t recalls = 1;
  const json edit = parse(R"({"cmd":"setModulator","kind":"env","index":1,"attackMs":50,"expectRole":"voice","expectStateLoads":1})");
  CHECK(staleEdit(edit, s.role, recalls) == "");   // handled before the restore: it goes
  s = voiceState();                                 // the restore: the state and its count, under the mutex
  s.voice.mod.env[0].attackMs = 7.f;
  ++recalls;
  CHECK(staleEdit(edit, s.role, recalls) == kStaleEdit);
  std::string err;
  const auto a = parseSetModulator(edit, err);
  REQUIRE(a);
  if (staleEdit(edit, s.role, recalls).empty())
    REQUIRE(setModulator(s, *a) == "");
  CHECK(s.voice.mod.env[0].attackMs == 7.f);        // the loaded value stands
  s.role = Role::Cv;
  CHECK(staleEdit(parse(R"({"expectRole":"voice","expectStateLoads":2})"), s.role, recalls) == kStaleEdit);   // another role
  CHECK(staleEdit(parse(R"({"cmd":"removeRoute","id":1})"), s.role, recalls) == "");   // unstamped: not checked
  CHECK(staleEdit(parse(R"({"expectStateLoads":"2"})"), s.role, recalls) == kStaleEdit);
}

TEST_CASE("route commands (M6): restoreModulation puts the role's generators and routes back as a whole (round 3)") {
  // The editor's undo: a state captured from a snapshot. Kept ids keep their place; a removed route comes back under its
  // id; a route the state has and the restore has not goes (the caller fades it); a fading id is not reused.
  InstanceState s = voiceState();
  uint16_t id = 0;
  RouteFields f = pitch(5, 0);
  f.on = true;
  REQUIRE(addRoute(s, f, id) == "");   // 1
  REQUIRE(addRoute(s, f, id) == "");   // 2
  const json undo = parse(R"({"cmd":"restoreModulation",
      "generators":[{"kind":"lfo","index":1,"shape":"square","rateHz":3},{"kind":"env","index":2,"trigger":"input","input":3}],
      "routes":[{"id":1,"source":5,"dest":"pitch","index":0,"on":true,"amount":0.5},
                {"id":4,"source":6,"dest":"aux","index":1,"on":false,"offset":2}]})");
  std::string err;
  const std::optional<RestoreArgs> a = parseRestoreModulation(undo, err);
  REQUIRE(a);
  std::vector<Route> removed;
  std::string note;
  REQUIRE(restoreModulation(s, *a, {}, removed, note) == "");
  CHECK(note.empty());
  CHECK(s.voice.mod.lfo[0].shape == LfoShape::Square);
  CHECK(s.voice.mod.lfo[0].rateHz == 3.f);
  CHECK(s.voice.mod.env[1].trigger == EnvTrigger::Input);
  REQUIRE(s.voice.routes.size() == 2);
  CHECK(s.voice.routes[0].id == 1);
  CHECK(s.voice.routes[0].amount == 0.5f);
  CHECK(s.voice.routes[1].id == 4);                // back under its own id
  CHECK(s.voice.routes[1].offset == 2.f);
  REQUIRE(removed.size() == 1);
  CHECK(removed[0].id == 2);                       // gone from the state: faded out by the caller
  // A fading id is retired: the route comes back under a new one, never 2 or 4 or 1.
  const json back = parse(R"({"generators":[],"routes":[{"id":2,"source":5,"dest":"pitch","index":0}]})");
  REQUIRE(restoreModulation(s, *parseRestoreModulation(back, err), {2}, removed, note) == "");
  REQUIRE(s.voice.routes.size() == 1);
  CHECK(s.voice.routes[0].id == 5);
  CHECK(removed.size() == 2);
  // A generator the role refuses refuses the whole restore: nothing changed.
  s.role = Role::Cv;
  const InstanceState kept = s;
  const json gate = parse(R"({"generators":[{"kind":"env","index":1,"trigger":"gate"}],"routes":[]})");
  CHECK(restoreModulation(s, *parseRestoreModulation(gate, err), {}, removed, note) ==
        "Env 1: the Gate trigger needs a Voice instance (its voices' gates)");
  CHECK(toJson(s) == toJson(kept));
  // A Mixer route onto a released output is left out and named; the rest applies.
  InstanceState m;
  m.role = Role::Mixer;
  m.mixer.outputPorts[0] = "es8.out1";
  const json mix = parse(R"({"generators":[],"routes":[{"id":7,"source":5,"dest":"mixer","index":1},{"id":8,"source":5,"dest":"mixer","index":2}]})");
  note.clear();
  REQUIRE(restoreModulation(m, *parseRestoreModulation(mix, err), {}, removed, note) == "");
  CHECK(m.mixer.routes.size() == 1);
  CHECK(note == "route 8 left out: ES-8 out 2 is not one of the Mixer's outputs");
  m.role = Role::Clock;
  CHECK(restoreModulation(m, *parseRestoreModulation(mix, err), {}, removed, note) == "the Clock role has no modulators");
  // Payloads.
  const std::pair<const char*, const char*> bad[] = {
      {R"({"routes":[]})", "restoreModulation: needs \"generators\" and \"routes\" (arrays)"},
      {R"({"generators":[{"kind":"x","index":1}],"routes":[]})", "restoreModulation: \"kind\" must be \"lfo\" or \"env\""},
      {R"({"generators":[],"routes":[{"source":5,"dest":"pitch","index":0}]})", "restoreModulation: a route needs \"id\" (an integer 1-65535)"},
      {R"({"generators":[],"routes":[{"id":3,"dest":"pitch","index":0}]})", "restoreModulation: a route needs \"source\", \"dest\" and \"index\""},
  };
  for (const auto& [text, why] : bad)
  {
    err.clear();
    CHECK_FALSE(parseRestoreModulation(parse(text), err));
    CHECK(err == why);
  }
}

TEST_CASE("route commands (M6): a restore keeps a loaded Gate envelope outside a Voice and the routes reading it (Codex plan round 3 #5)") {
  // The loader keeps a hand-edited CV state's Gate envelope (it reads 0 V; the editor warns). Undoing an unrelated LFO edit
  // restores every generator: the unchanged Gate must not refuse the whole undo, and the route already reading it stays.
  // A restore that brings in a Gate, or a new route reading it, is still refused (left out).
  InstanceState s;
  s.role = Role::Cv;
  s.cv.mod.env[0].trigger = EnvTrigger::Gate;
  Route r3 = Route{3, 7, RouteDest::CvLevel, 1};   // Env 1 -> CV 1 level, as loaded
  s.cv.routes.push_back(r3);
  std::string err;
  const json undo = parse(R"({"serial":4,"generators":[{"kind":"lfo","index":1,"rateHz":2},{"kind":"env","index":1,"trigger":"gate","attackMs":20}],
                              "routes":[{"id":3,"source":7,"dest":"cvLevel","index":1},{"id":9,"source":7,"dest":"cvLevel","index":2}]})");
  const std::optional<RestoreArgs> a = parseRestoreModulation(undo, err);
  REQUIRE(a);
  CHECK(a->serial == 4);
  std::vector<Route> removed;
  std::string note;
  REQUIRE(restoreModulation(s, *a, {}, removed, note) == "");
  CHECK(s.cv.mod.lfo[0].rateHz == 2.f);
  CHECK(s.cv.mod.env[0].trigger == EnvTrigger::Gate);   // kept as loaded
  CHECK(s.cv.mod.env[0].attackMs == 20.f);
  REQUIRE(s.cv.routes.size() == 1);
  CHECK(s.cv.routes[0].id == 3);                        // the loaded route stays
  CHECK(note == "route 9 left out: Env 1 is a Gate envelope: only a Voice instance has gates");   // a new one does not
  const json gate2 = parse(R"({"generators":[{"kind":"env","index":2,"trigger":"gate"}],"routes":[]})");
  CHECK(restoreModulation(s, *parseRestoreModulation(gate2, err), {}, removed, note) ==
        "Env 2: the Gate trigger needs a Voice instance (its voices' gates)");   // a Gate brought in: refused
  CHECK(parseRestoreModulation(parse(R"({"generators":[],"routes":[]})"), err)->serial == 0);   // no serial: 0
}

TEST_CASE("route commands (M6): repeated restores never cut an audible route, rendered (Codex plan round 3 #2)") {
  // Out 1 full with routes 1-4 (+1 V each). Restore [2,3,4,5], then [2,3,4,6], then [3,4,7], publishing a bank between
  // restores (PushRoutes: bankRoutes of the last bank). 5 and 6 never reached a bank (deferred): they do not retire, so
  // they never take a place from 2, which must fade out on the last restore, not drop.
  InstanceState s;
  s.role = Role::Mixer;
  s.mixer.outputPorts[0] = "es8.out1";
  RouteFields f;
  f.source = int(RouteSource::Lfo1);
  f.dest = RouteDest::Mixer;
  f.index = 1;
  f.on = true;
  f.amount = 0.0;
  f.offset = 1.0;
  uint16_t id = 0;
  for (int i = 0; i < 4; ++i)
    REQUIRE(addRoute(s, f, id) == "");
  bridge::RoleSettings st;
  st.role = Role::Mixer;
  FadingRoutes fading;
  int dropped = 0;
  Out1 o;
  std::vector<RouteBank> banks;
  uint32_t seq = 0;   // the slots' sequences (fix B: published(seq) replaces the clock)
  banks.reserve(8);   // the renderer keeps a pointer to the bank in force
  const auto publish = [&] {
    const std::vector<Route> carried = banks.empty() ? std::vector<Route>{} : bankRoutes(banks.back());
    banks.push_back(buildBank(st, fading.withFading(roleRoutes(s), s.role, carried), ModSettings{}, mixSlots(0b1), false, v01Ports(), dropped));
    CHECK(dropped == 0);   // the selection kept the count: the bank's normalisation dropped nothing
    o.r->setRoutes(5, &banks.back());
    fading.published(++seq);
  };
  const auto restore = [&](const char* routes) {
    std::string err;
    const json j = json::parse(std::string(R"({"generators":[],"routes":)") + routes + "}");
    std::vector<Route> removed;
    std::string note;
    REQUIRE(restoreModulation(s, *parseRestoreModulation(j, err), fading.ids(), removed, note) == "");
    for (const Route& r : removed)
      fading.retire(r, bankRoutes(banks.back()));   // as RackBridge.mm
  };
  const std::string r = R"("source":5,"dest":"mixer","index":1,"on":true,"amount":0,"offset":1)";
  const auto list = [&](std::initializer_list<int> ids) {
    std::string t = "[";
    for (int i : ids) t += (t.size() > 1 ? "," : "") + std::string("{\"id\":") + std::to_string(i) + "," + r + "}";
    return t + "]";
  };
  publish();
  o.cycles(4);
  REQUIRE(o.rec.back() == doctest::Approx(0.4f));
  restore(list({2, 3, 4, 5}).c_str());
  publish();
  o.cycles(1);
  restore(list({2, 3, 4, 6}).c_str());
  publish();
  o.cycles(1);
  CHECK(fading.ids() == std::vector<uint16_t>{1});   // 5 never reached a bank: it did not retire
  restore(list({3, 4, 7}).c_str());
  publish();
  const size_t at = o.rec.size();
  o.cycles(4);
  double worst = 0.0;
  for (size_t k = at; k < o.rec.size(); ++k) worst = std::max(worst, std::fabs(double(o.rec[k]) - double(o.rec[k - 1])));
  CHECK(worst < 0.1 / 480 * 1.5);                    // no step: 2 fades out (and 1 has gone) instead of dropping
  CHECK(std::any_of(banks.back().routes.begin(), banks.back().routes.begin() + banks.back().count,
                    [](const Route& x) { return x.id == 2 && !x.on; }));
}

TEST_CASE("route commands: Retry restarts once a requested input that is not active, and asks otherwise") {
  // Codex round 1 #8: a transient failure (the latch on, the device running, no input read), Retry, then success.
  CHECK(inputsRequest(true, true, false) == InputsRequest::Restart);    // failed: this press restarts once
  CHECK(inputsRequest(true, true, false) == InputsRequest::Restart);    // still failing: the next press, once more
  CHECK(inputsRequest(true, true, true) == InputsRequest::Ask);         // the retry worked: nothing to restart
  CHECK(inputsRequest(false, true, false) == InputsRequest::Ask);       // not requested yet: the microphone path
  CHECK(inputsRequest(true, false, false) == InputsRequest::Ask);       // stopped: the next start plans them anyway
}

TEST_CASE("route commands: a trim result commits only with the tokens of its take") {
  // Codex round 1 #3: M3's save protocol; each invalidation lands between the result and the commit.
  const TrimTokens taken{5, 9, 2};
  CHECK(trimCommitStale(taken, taken, nullptr) == nullptr);
  CHECK(std::string(trimCommitStale(taken, TrimTokens{6, 9, 2}, nullptr)) == plugin::cal::kStateLoaded);   // an AU state load
  CHECK(std::string(trimCommitStale(taken, TrimTokens{6, 9, 2}, plugin::cal::kSuspended)) == plugin::cal::kSuspended);
  CHECK(std::string(trimCommitStale(taken, TrimTokens{5, 10, 2}, nullptr)) == plugin::cal::kDeviceRestarted);
  CHECK(std::string(trimCommitStale(taken, TrimTokens{5, 9, 3}, nullptr)) == plugin::cal::kBridgeStopped);   // a teardown began
  CHECK(std::string(trimCommitStale(taken, TrimTokens{6, 10, 3}, nullptr)) == plugin::cal::kDeviceRestarted);   // the first wins
}

TEST_CASE("route commands: the trim hold's entry waits for the io thread; its exit reports the reference gone once") {
  // Codex rounds 1 and 2: no test level before the routes faded out; the release itself is the bridge's (bridge tests).
  TrimHoldFacts f;
  f.referenceClaimed = f.leaseCurrent = true;
  CHECK(trimHoldStep(f) == TrimHoldStep::Wait);       // the fade not acknowledged yet
  f.entrySettled = true;
  CHECK(trimHoldStep(f) == TrimHoldStep::Start);
  f.referenceClaimed = false;
  CHECK(trimHoldStep(f) == TrimHoldStep::Wait);       // the reference not ours yet
  // Exit after a result or a refusal, and after Cancel (the same path): the reference goes first.
  for (const char* end : {"result", "cancel"}) {
    CAPTURE(end);
    TrimHoldFacts e;
    e.releasing = true;
    e.entrySettled = true;
    e.referenceClaimed = true;
    e.leaseCurrent = true;
    CHECK(trimHoldStep(e) == TrimHoldStep::Wait);     // still driving its last level
    e.referenceClaimed = false;
    e.leaseCurrent = false;
    CHECK(trimHoldStep(e) == TrimHoldStep::Wait);     // dropped from the wants; the shrink not reported
    e.leaseCurrent = true;
    CHECK(trimHoldStep(e) == TrimHoldStep::SourceGone);   // the output reads 0 V from that cycle: tell the bridge
  }
}

namespace {
// The bridge's identity rules for a trim run's hold (Bridge::holdInput and its release), as a fake.
struct FakeHoldBridge
{
  uint32_t id{0};
  uint64_t run{0};
  bool held{false}, releasing{false}, sourceGone{false};
  int mismatches{0}, releaseCalls{0}, goneCalls{0};
  uint32_t holdInput(uint32_t i, uint64_t r, int)
  {
    if (held)
      return 0;
    id = i;
    run = r;
    held = true;
    return 7;
  }
  void releaseInputWhenClear(uint32_t i, uint64_t r)
  {
    ++releaseCalls;
    if (i != id || r != run) { ++mismatches; return; }
    releasing = true;
  }
  void inputSourceGone(uint32_t i, uint64_t r)
  {
    ++goneCalls;
    if (i != id || r != run || !releasing) { ++mismatches; return; }
    sourceGone = true;
  }
  bool fenceSettled()   // the io thread's round trip: the bridge lifts the hold
  {
    if (!sourceGone)
      return false;
    held = releasing = sourceGone = false;
    return true;
  }
};
}  // namespace

TEST_CASE("route commands: a trim run's hold is released by its own token across the panel's session moves") {
  // Codex round 3 #1: take (session 5), EndTrim advances the session, then the release, a repeated close, the reference's
  // shrink, the fence. Every call carries the take's token; the hold is released and a new run can take it.
  FakeHoldBridge b;
  TrimHold<FakeHoldBridge> hold;
  uint64_t session = 5;
  REQUIRE(hold.take(b, 3, session, 1, 9) == 7);
  CHECK(hold.held());
  ++session;                                      // EndTrim: queued hops now do nothing
  hold.end(b, 3);
  CHECK(hold.releasing());
  ++session;                                      // closeInputTrim after Cancel
  hold.end(b, 3);
  CHECK(b.releaseCalls == 1);                     // a repeated end calls nothing again
  hold.sourceGone(b, 3);
  hold.sourceGone(b, 3);
  CHECK(b.goneCalls == 1);
  CHECK(b.mismatches == 0);
  CHECK(b.fenceSettled());
  CHECK_FALSE(b.held);
  CHECK(hold.take(b, 3, ++session, 2, 9) == 7);   // the next run takes it with its own token
  CHECK(b.run == session);
  CHECK(hold.take(b, 3, session + 1, 1, 9) == 0);   // a second take while this run holds it: refused, nothing changed
  CHECK(hold.held());
  CHECK(hold.run() == session);
  CHECK(b.run == session);
  hold.forget(b, 3);                              // forgotten while held: the run ends first (its release is the bridge's)
  CHECK(b.releaseCalls == 2);
  CHECK(b.mismatches == 0);
  CHECK_FALSE(hold.held());
  CHECK_FALSE(hold.releasing());
  hold.end(b, 3);
  CHECK(b.releaseCalls == 2);
  hold.forget(b, 3);                              // nothing held or releasing: nothing is called
  CHECK(b.releaseCalls == 2);
  // A take while the previous run's release is pending is refused as well, and keeps that release.
  FakeHoldBridge c;
  TrimHold<FakeHoldBridge> pending;
  REQUIRE(pending.take(c, 3, 20, 1, 9) == 7);
  pending.end(c, 3);
  CHECK(pending.take(c, 3, 21, 2, 9) == 0);
  CHECK(pending.releasing());
  CHECK(pending.run() == 20);
  pending.sourceGone(c, 3);
  CHECK(c.goneCalls == 1);
  CHECK(c.mismatches == 0);
  // A refused take keeps nothing.
  FakeHoldBridge busy;
  busy.held = true;
  TrimHold<FakeHoldBridge> refused;
  CHECK(refused.take(busy, 3, 1, 1, 9) == 0);
  CHECK_FALSE(refused.held());
}

// Fix H3: the editor's size kept with the set. The pure parts: one word packs both halves, and a state's
// "editorSize" is read only as two integers within iPlug2's limits (config.h: 420 x 320 to 4096 x 4096).
TEST_CASE("editor size: packed as one word, read from a state only when valid") {
  const EditorLimits limits{420, 4096, 320, 4096};
  for (EditorSize s : {EditorSize{600, 560}, EditorSize{520, 421}, EditorSize{4096, 4096}, EditorSize{420, 320}})
    CHECK(unpackEditorSize(packEditorSize(s)) == s);
  CHECK(editorSizeFromJson(json::parse(R"({"editorSize":[520,421]})"), limits) == EditorSize{520, 421});
  CHECK(editorSizeFromJson(json::parse(R"({"editorSize":[420,320]})"), limits) == EditorSize{420, 320});
  CHECK(editorSizeFromJson(json::parse(R"({"editorSize":[4096,4096]})"), limits) == EditorSize{4096, 4096});
  for (const char* junk : {R"({})", R"({"editorSize":null})", R"({"editorSize":[520]})", R"({"editorSize":[520,421,1]})",
                           R"({"editorSize":[-520,421]})", R"({"editorSize":[520,-1]})", R"({"editorSize":[419,421]})",
                           R"({"editorSize":[520,319]})", R"({"editorSize":[4097,421]})", R"({"editorSize":[520,99999999999]})",
                           R"({"editorSize":["520","421"]})", R"({"editorSize":[520.5,421]})", R"({"editorSize":{"w":520}})",
                           R"([520,421])"}) {
    INFO(junk);
    CHECK_FALSE(editorSizeFromJson(json::parse(junk), limits).has_value());
  }
  CHECK(limits.clamped({100, 100}) == EditorSize{420, 320});
  CHECK(limits.clamped({5000, 9000}) == EditorSize{4096, 4096});
  CHECK(limits.admits({600, 560}));
  CHECK_FALSE(limits.admits({419, 560}));
}

TEST_CASE("editor size: a save on another thread never pairs a new width with an old height") {
  std::atomic<uint64_t> size{packEditorSize({600, 560})};
  std::atomic<bool> stop{false};
  std::atomic<int> torn{0};
  std::thread reader([&] {
    while (!stop.load()) {
      const EditorSize s = unpackEditorSize(size.load());
      if (s.height != s.width - 40) ++torn;   // every pair set below keeps height = width - 40
    }
  });
  for (int i = 0; i < 200000; ++i) {
    const int w = 420 + i % 3000;
    size.store(packEditorSize({w, w - 40}));
  }
  stop.store(true);
  reader.join();
  CHECK(torn.load() == 0);
}


TEST_CASE("route commands review fixes: unresolved inputs and Mixer slots are inactive, not dropped (Decision 11, 13)") {
  // Decision 11: a route whose input does not resolve is left out of the bank and not counted; an Input envelope's
  // unresolved input reads low (input 0).
  bridge::RoleSettings cv;
  cv.generation = 1;
  cv.role = Role::Cv;
  cv.cv[0].port = out(1);
  Route far{1, uint8_t(RouteSource::In1), RouteDest::CvLevel, 1};
  far.input = PortName::from("es9.in1");
  Route near{2, uint8_t(RouteSource::In1), RouteDest::CvLevel, 1};
  near.input = PortName::from("es8.in2");
  ModSettings mod;
  mod.env[0].trigger = EnvTrigger::Input;
  mod.env[0].inputPort = PortName::from("es9.in2");
  int dropped = -1;
  const RouteBank b = buildBank(cv, {far, near}, mod, mixSlots(0), false, v01Ports(), dropped);
  CHECK(b.count == 1);
  CHECK(b.routes[0].id == 2);
  CHECK(dropped == 0);
  CHECK(b.mod.env[0].input == 0);
  // Opus Tasks 4-5 #4: a Mixer slot whose name does not resolve: its routes are inactive, not dropped; a slot whose
  // claim failed on a port that resolves still drops them.
  bridge::RoleSettings mx;
  mx.generation = 1;
  mx.role = Role::Mixer;
  std::array<int16_t, kMixerOutputs> claims = mixSlots(0b0001);
  claims[1] = kUnresolvedMixerSlot;   // slot 2 names es3.out2: not in this studio
  const std::vector<Route> routes = {Route{1, 5, RouteDest::Mixer, 1}, Route{2, 5, RouteDest::Mixer, 2},
                                     Route{3, 5, RouteDest::Mixer, 3}};
  const RouteBank m = buildBank(mx, routes, ModSettings{}, claims, false, v01Ports(), dropped);
  CHECK(m.mixerOutput[1] == -1);
  CHECK(m.count == 1);
  CHECK(dropped == 1);   // slot 3 (no claim, nothing unresolved) only
}

TEST_CASE("route commands batch B: the snapshot's trim of a device input is found by the port that input carries (Codex batch B #3)") {
  StudioConfig c;
  // Phase H: an interface's own jacks, not an ES-6 (the Clarett's ADAT input is the standalone ES-8's: one assumed).
  StudioModule lines;
  lines.id = "generic";
  lines.type = ModuleType::Generic;
  lines.label = "Lines";
  lines.device = "dev1";
  lines.ins = {1, 2, 3, 4, 5, 6};
  lines.inVolts = 10.0;
  c.studio.modules.insert(c.studio.modules.begin(), lines);   // the device's inputs 1-4 are generic.in1..4
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  InputTrim six;
  six.deviceUid = "U";
  six.inputPort = "generic.in2";
  six.gain = 10.5;
  InputTrim eight = six;
  eight.inputPort = "es8.in2";
  eight.gain = 9.5;
  REQUIRE(putInputTrim(c, six));
  REQUIRE(putInputTrim(c, eight));
  const StudioPortResolver ports(c.studio, "dev1");
  const InputTrim* t = deviceInputTrim(c, "U", ports, 1);
  REQUIRE(t);
  CHECK(t->inputPort == "generic.in2");
  CHECK(deviceInputTrim(c, "", ports, 1) == nullptr);
  CHECK(deviceInputTrim(c, "U", ports, 99) == nullptr);
  // The migrated studio: device input i is es8.in<i+1>, as v0.1's lookup by number.
  StudioConfig m;
  REQUIRE(putInputTrim(m, eight));
  REQUIRE(deviceInputTrim(m, "U", v01Ports(), 1));
  CHECK(deviceInputTrim(m, "U", v01Ports(), 1)->inputPort == "es8.in2");
}

TEST_CASE("phase D fixes (T15-3): the snapshot shows an input's stored trim only while it is applied (it fits the port)") {
  // Task 15's review: the io core reads a generic input with its own volts when its stored trim no longer fits them
  // (inputTrimFits); the Device page must not show that trim as if it were applied.
  StudioConfig c;
  StudioModule g;
  g.id = "generic";
  g.type = ModuleType::Generic;
  g.label = "Lines";
  g.device = "dev1";
  g.ins = {1, 2};
  g.inVolts = 5.0;
  g.inDc = true;
  c.studio.modules.insert(c.studio.modules.begin(), g);   // the device's inputs 1-2 are generic.in1..2
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  InputTrim t;
  t.deviceUid = "U";
  t.inputPort = "generic.in1";
  t.gain = 5.2;
  REQUIRE(putInputTrim(c, t));
  {
    const StudioPortResolver ports(c.studio, "dev1");
    REQUIRE(appliedDeviceInputTrim(c, "U", ports, 0));
    CHECK(appliedDeviceInputTrim(c, "U", ports, 0)->gain == 5.2);
    CHECK(appliedDeviceInputTrim(c, "U", ports, 1) == nullptr);   // none stored
  }
  c.studio.modules[0].inVolts = 20.0;   // 5.2 V per unit no longer fits a 20 V input (10..40): stored, not applied
  REQUIRE(studioError(c.studio) == "");
  const StudioPortResolver ports(c.studio, "dev1");
  CHECK(deviceInputTrim(c, "U", ports, 0) != nullptr);
  CHECK(appliedDeviceInputTrim(c, "U", ports, 0) == nullptr);
  // The migrated studio's ES-8 trims always fit (5..20 stored, 10 V ports): shown as before.
  StudioConfig m;
  InputTrim eight = t;
  eight.inputPort = "es8.in2";
  eight.gain = 9.5;
  REQUIRE(putInputTrim(m, eight));
  CHECK(appliedDeviceInputTrim(m, "U", v01Ports(), 1) == deviceInputTrim(m, "U", v01Ports(), 1));
}

TEST_CASE("route commands (M7 Task 17a): names on the command wire; the numeric forms of Decision 38 still read") {
  std::string e;
  // startInputTrim by name; the numbers mean the device's input n and es8.out<n>.
  auto t = parseStartTrim(parse(R"({"inputPort":"es9.in3","referencePort":"es3.out1"})"), e, v01Ports());
  REQUIRE(t);
  CHECK(t->inputPort == "es9.in3");
  CHECK(t->referencePort == "es3.out1");
  CHECK_FALSE(parseStartTrim(parse(R"({"inputPort":"es9.out3","referencePort":"es3.out1"})"), e, v01Ports()));
  CHECK(e == "startInputTrim: needs \"inputPort\" (an input port name) and \"referencePort\" (an output port name)");
  CHECK_FALSE(parseStartTrim(parse(R"({"inputPort":"es9.in3"})"), e, v01Ports()));
  CHECK(e == "startInputTrim: needs \"inputPort\" (an input port name) and \"referencePort\" (an output port name)");
  // testLevel {port, volts}; {out: n} is es8.out<n>; null disarms.
  auto l = parseTestLevel(parse(R"({"port":"es3.out2","volts":5})"), e);
  REQUIRE(l);
  CHECK(l->port == "es3.out2");
  CHECK(l->volts == 5.0);
  l = parseTestLevel(parse(R"({"out":3,"volts":5})"), e);
  REQUIRE(l);
  CHECK(l->port == "es8.out3");
  CHECK(l->volts == 5.0);
  l = parseTestLevel(parse(R"({"port":"es3.out2","volts":null})"), e);
  REQUIRE(l);
  CHECK_FALSE(l->volts);
  CHECK_FALSE(parseTestLevel(parse(R"({"out":9,"volts":1})"), e));
  CHECK(e == "testLevel: \"out\" must be an integer 1-8");
  CHECK_FALSE(parseTestLevel(parse(R"({"port":"es8.in1","volts":1})"), e));
  CHECK(e == "testLevel: \"port\" must be an output port name");
  CHECK_FALSE(parseTestLevel(parse(R"({"port":"es3.out2","volts":"1"})"), e));
  CHECK(e == "testLevel: \"volts\" must be a number or null");
  // Decision 56: the level clamps to the port's volts at full scale, at most 10 V (10 for a port without volts).
  CHECK(testLevelVolts(12.0, 10.0) == 10.0);
  CHECK(testLevelVolts(-7.0, 5.0) == -5.0);
  CHECK(testLevelVolts(4.0, 5.0) == 4.0);
  CHECK(testLevelVolts(15.0, 20.0) == 10.0);
  CHECK(testLevelVolts(-12.0, 0.0) == -10.0);   // a Cv12 port (no gain): the nominal range
  // setMixerOutput {slot, port|null}; v0.1's {out, on} (above).
  auto m = parseMixerOutput(parse(R"({"slot":3,"port":"es3.out2"})"), e);
  REQUIRE(m);
  CHECK(m->slot == 3);
  CHECK(m->port == "es3.out2");
  m = parseMixerOutput(parse(R"({"slot":3,"port":null})"), e);
  REQUIRE(m);
  CHECK(m->slot == 3);
  CHECK(m->port == "");
  CHECK_FALSE(parseMixerOutput(parse(R"({"slot":9,"port":"es3.out2"})"), e));
  CHECK(e == "setMixerOutput: needs \"slot\" (an integer 1-8) and \"port\" (an output port name or null)");
  CHECK_FALSE(parseMixerOutput(parse(R"({"slot":1,"port":"es8.in1"})"), e));
  // setOutputTrim {port, scale, offset}; Task 18: v0.1's {out: n} is refused (the numeric form went).
  auto o = parseSetOutputTrim(parse(R"({"port":"es3.out2","scale":1.01,"offset":-0.002})"), e);
  REQUIRE(o);
  CHECK(o->port == "es3.out2");
  CHECK(o->scale == 1.01);
  CHECK(o->offset == -0.002);
  CHECK_FALSE(parseSetOutputTrim(parse(R"({"out":4,"scale":1,"offset":0})"), e));
  CHECK(e == "setOutputTrim: \"port\" must be an output port name");
  CHECK_FALSE(parseSetOutputTrim(parse(R"({"port":5,"scale":1,"offset":0})"), e));
  CHECK(e == "setOutputTrim: \"port\" must be an output port name");
  CHECK_FALSE(parseSetOutputTrim(parse(R"({"port":"es3.out2","scale":"1","offset":0})"), e));
  CHECK(e == "setOutputTrim: \"scale\" and \"offset\" must be numbers");
  // A route's source by name: an input port or a generator.
  auto r = parseAddRoute(parse(R"({"source":"es9.in3","dest":"pitch","index":1})"), e);
  REQUIRE(r);
  CHECK(r->source == int(RouteSource::In1));
  CHECK(r->input == "es9.in3");
  r = parseAddRoute(parse(R"({"source":"lfo1","dest":"pitch","index":1})"), e);
  REQUIRE(r);
  CHECK(r->source == int(RouteSource::Lfo1));
  CHECK(r->input.empty());
  // An Input envelope's input by name; {input: n} stays es8.in<n>.
  auto mod = parseSetModulator(parse(R"({"kind":"env","index":1,"inputPort":"es9.in3"})"), e);
  REQUIRE(mod);
  REQUIRE(mod->envelope.inputPort);
  CHECK(*mod->envelope.inputPort == "es9.in3");
  InstanceState s = voiceState();
  REQUIRE(setModulator(s, *mod) == "");
  CHECK(s.voice.mod.env[0].inputPort.str() == "es9.in3");
  CHECK(s.voice.mod.env[0].input == 0);   // not an ES-8 input: resolved by name when the bank is built
  mod = parseSetModulator(parse(R"({"kind":"env","index":2,"inputPort":"es8.in2"})"), e);
  REQUIRE(mod);
  REQUIRE(setModulator(s, *mod) == "");
  CHECK(s.voice.mod.env[1].inputPort.str() == "es8.in2");
  CHECK(s.voice.mod.env[1].input == 2);
  CHECK_FALSE(parseSetModulator(parse(R"({"kind":"env","index":1,"inputPort":"es9.out3"})"), e));
  CHECK(e == "setModulator: \"inputPort\" must be an input port name");
}

TEST_CASE("route commands (M7 Task 17a): the Mixer's slots take any port; an empty slot drops its routes") {
  InstanceState s;
  s.role = Role::Mixer;
  CHECK(setMixerSlot(s, 3, "es3.out2") == 0);
  CHECK(s.mixer.outputPorts[2] == "es3.out2");
  RouteFields f;
  f.source = 1;
  f.dest = RouteDest::Mixer;
  f.index = 3;
  uint16_t id = 0;
  CHECK(addRoute(s, f, id) == "");
  CHECK(setMixerSlot(s, 3, "es3.out5") == 0);   // another port: the slot's routes stay (they name the slot)
  CHECK(s.mixer.routes.size() == 1);
  CHECK(setMixerSlot(s, 3, "") == 1);
  CHECK(s.mixer.outputPorts[2].empty());
  CHECK(s.mixer.routes.empty());
}

TEST_CASE("route commands (M7 Task 17a): the trim's refusals by port, with the ports' labels") {
  std::string err;
  const std::optional<Studio> st = studioFromJson(R"({
    "devices": [{"id": "dev1", "uid": "ES8-UID", "name": "ES-8"}],
    "modules": [
      {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4]},
      {"id": "es3", "type": "es3", "label": "ES-3", "device": "dev1", "outs": [9,10,11,12,13,14,15,16]},
      {"id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4},
      {"id": "generic", "type": "generic", "label": "MOTU", "device": "dev1", "outs": [], "ins": [5], "inVolts": 10, "inDc": false}],
    "nextDeviceId": 2})",
                                                     err);
  REQUIRE_MESSAGE(st, err);
  REQUIRE(studioError(*st) == "");
  const StudioPortResolver ports(*st, "dev1");
  OutputTrims trims;
  trims["es8.out7"] = OutputTrim{1.01, 0.0};
  TrimFacts base;
  base.instanceId = 4;
  base.bridgeRunning = true;
  base.inputsOn = true;
  const auto refusal = [&](const std::string& in, const std::string& ref) {
    TrimFacts f = base;
    trimPortFacts(f, ports, trims, in, ref);
    return trimRefusal(f);
  };
  CHECK(refusal("generic.in1", "es8.out7") == "MOTU in 1 is AC-coupled: it cannot carry CV");
  CHECK(refusal("es9.in3", "es8.out7") == "the input has no device channel");   // not in this studio
  CHECK(refusal("es8.in2", "es8.out7") == "ES-8 out 7 carries the ES-5's data");
  CHECK(refusal("es8.in2", "es3.out4") == "ES-3 out 4 has no DMM trim (docs/testing/m2-output-trim.md)");
  trims["es3.out4"] = OutputTrim{0.99, 0.001};
  CHECK(refusal("es8.in2", "es3.out4") == "");
  // T17a-2: the reference resolves on the instance's device and carries a level before anything is taken, whatever
  // trim entry it has: not in the studio, a gate, an input of another device by its reason.
  trims["es9.out1"] = OutputTrim{1.01, 0.0};
  trims["es5.gate1"] = OutputTrim{1.01, 0.0};
  CHECK(refusal("es8.in2", "es9.out1") == "es9.out1: not in this studio");
  CHECK(refusal("es8.in2", "es5.gate1") == "ES-5 gate 1 cannot carry a level");
  CHECK_MESSAGE(refusal("es9.in3", "es9.out1") == "the input has no device channel", "the input first");
  // The numeric form names the device's input n (here es8.in2) and es8.out<n>.
  const auto t = parseStartTrim(parse(R"({"input":2,"reference":3})"), err, ports);
  REQUIRE(t);
  CHECK(t->inputPort == "es8.in2");
  CHECK(t->referencePort == "es8.out3");
}

TEST_CASE("route commands (T17a-2): a reference on another device or not mapped is refused with the resolver's reason") {
  std::string err;
  const std::optional<Studio> st = studioFromJson(R"({
    "devices": [{"id": "dev1", "uid": "ES8-UID", "name": "ES-8"}, {"id": "dev2", "uid": "M-UID", "name": "MOTU"}],
    "modules": [
      {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,0], "ins": [1,2,3,4]},
      {"id": "generic", "type": "generic", "label": "MOTU", "device": "dev2", "outs": [1,2], "ins": [], "outVolts": 10}],
    "nextDeviceId": 3})",
                                                     err);
  REQUIRE_MESSAGE(st, err);
  const StudioPortResolver ports(*st, "dev1");
  OutputTrims trims{{"generic.out1", OutputTrim{1.01, 0.0}}, {"es8.out8", OutputTrim{1.01, 0.0}}, {"es8.out2", OutputTrim{1.01, 0.0}}};
  TrimFacts f;
  f.instanceId = 4;
  f.bridgeRunning = true;
  f.inputsOn = true;
  TrimFacts g = f;
  trimPortFacts(g, ports, trims, "es8.in1", "generic.out1");
  CHECK(trimRefusal(g) == "MOTU out 1: on MOTU; this instance plays on ES-8");
  g = f;
  trimPortFacts(g, ports, trims, "es8.in1", "es8.out8");
  CHECK(trimRefusal(g) == "ES-8 out 8: not mapped");
  g = f;
  trimPortFacts(g, ports, trims, "es8.in1", "es8.out2");
  CHECK(trimRefusal(g) == "");
}

TEST_CASE("route commands (T17a-1): testLevel arms a port that carries a level, clamped to its volts or its ESX-8CV range") {
  std::string err;
  const std::optional<Studio> st = studioFromJson(R"({
    "devices": [{"id": "dev1", "uid": "ES8-UID", "name": "ES-8"}],
    "modules": [
      {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4]},
      {"id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4},
      {"id": "esx8cv", "type": "esx8cv", "label": "ESX-8CV", "host": "es5", "header": 2, "range": "calibrated"},
      {"id": "esx8cv-2", "type": "esx8cv", "label": "ESX-8CV 2", "host": "es5", "header": 3, "range": "wide"},
      {"id": "generic", "type": "generic", "label": "MOTU", "device": "dev1", "outs": [9,10], "ins": [], "outVolts": 5}],
    "nextDeviceId": 2})",
                                                     err);
  REQUIRE_MESSAGE(st, err);
  const StudioPortResolver ports(*st, "dev1");
  const TestLevelArm es8 = armTestLevel(ports, *st, "es8.out1", 12.0);
  CHECK(es8.error == "");
  CHECK(es8.volts == 10.0);
  CHECK(armTestLevel(ports, *st, "generic.out2", -7.0).volts == -5.0);
  CHECK(armTestLevel(ports, *st, "esx8cv.out3", 8.0).volts == doctest::Approx(kCv12CalibratedVolts));
  CHECK(armTestLevel(ports, *st, "esx8cv-2.out3", -12.0).volts == doctest::Approx(-kCv12WideVolts));
  CHECK(armTestLevel(ports, *st, "esx8cv.out3", 2.5).volts == 2.5);
  CHECK(armTestLevel(ports, *st, "es5.gate1", 5.0).error == "testLevel: ES-5 gate 1 cannot carry a level");
  CHECK(armTestLevel(ports, *st, "es9.out1", 5.0).error == "testLevel: unknown port \"es9.out1\"");
  // The wants refuse a stale or loaded name the same way: "test" and "reference" carry levels.
  CHECK(rackbridge::plugin::continuousSignal("test"));
  CHECK(rackbridge::plugin::continuousSignal("reference"));
  CHECK_FALSE(rackbridge::plugin::continuousSignal("clock"));
}

TEST_CASE("route commands (T17a-3): the numeric setMixerOutput acts on slot n only while it is empty or holds es8.out<n>") {
  std::string e;
  InstanceState s;
  s.role = Role::Mixer;
  auto a = parseMixerOutput(nlohmann::json::parse(R"({"out":3,"on":true})"), e);
  REQUIRE(a);
  CHECK(a->numeric);
  CHECK(mixerOutputRefusal(s, *a) == "");   // empty
  setMixerSlot(s, 3, "es3.out2");
  CHECK(mixerOutputRefusal(s, *a) == "setMixerOutput: slot 3 holds es3.out2");
  a = parseMixerOutput(nlohmann::json::parse(R"({"out":3,"on":false})"), e);
  REQUIRE(a);
  CHECK_MESSAGE(mixerOutputRefusal(s, *a) == "setMixerOutput: slot 3 holds es3.out2", "off would drop another port's routes");
  setMixerSlot(s, 3, "es8.out3");
  CHECK(mixerOutputRefusal(s, *a) == "");
  a = parseMixerOutput(nlohmann::json::parse(R"({"slot":3,"port":"es3.out2"})"), e);   // the name form: any port
  REQUIRE(a);
  CHECK_FALSE(a->numeric);
  CHECK(mixerOutputRefusal(s, *a) == "");
}
