#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "rackbridge/config.h"
#include <cmath>
#include <limits>
using namespace rackbridge;

TEST_CASE("studio config defaults describe the Clarett + ES-8 + ES-5 rig") {
  const StudioConfig c;
  CHECK(c.deviceName == "Clarett");
  CHECK(c.es8OutDeviceChannels == std::array<int, 8>{11, 12, 13, 14, 15, 16, 17, 18});
  CHECK(c.es5Enabled);
  CHECK(c.trimMs == doctest::Approx(0.0));
}

TEST_CASE("studio config round-trips through JSON and tolerates unknown keys") {
  StudioConfig c; c.deviceName = "ES-8"; c.es5Enabled = false; c.trimMs = 1.5;
  std::string err;
  auto back = studioConfigFromJson(toJson(c), err);
  REQUIRE(back.has_value());
  CHECK(back->deviceName == "ES-8"); CHECK_FALSE(back->es5Enabled); CHECK(back->trimMs == 1.5);
  auto loose = studioConfigFromJson(R"({"version":1,"deviceName":"X","future":true})", err);
  REQUIRE(loose.has_value());
  CHECK(loose->deviceName == "X");
  CHECK(loose->es5Enabled);
}

TEST_CASE("bad JSON reports an error and returns nothing") {
  std::string err;
  CHECK_FALSE(studioConfigFromJson("{not json", err).has_value());
  CHECK_FALSE(err.empty());
}

TEST_CASE("hardware map derives from the config and clamps bad channels") {
  StudioConfig c;
  c.es8OutDeviceChannels[2] = 0;
  const HardwareMap m = c.hardwareMap();
  CHECK(m.es8OutChannel[0] == 10);
  CHECK(m.es8OutChannel[2] == -1);
  CHECK(m.es5Channel() == 16);
  CHECK(m.es5Enabled);
}

TEST_CASE("instance state round-trips, defaults to the clock role, and reads null ports") {
  InstanceState s;
  CHECK(s.role == Role::Clock);
  s.label = "Clock"; s.clock.clockPort = PortRef("es5.gate1"); s.clock.resetPort = PortRef("es5.gate3");
  std::string err;
  auto back = instanceStateFromJson(toJson(s), err);
  REQUIRE(back.has_value());
  CHECK(back->label == "Clock");
  CHECK(back->clock.clockPort == PortRef("es5.gate1"));
  CHECK(back->clock.runPort.empty());
  CHECK(back->clock.resetPort == PortRef("es5.gate3"));
  auto unknown = instanceStateFromJson(R"({"version":1,"role":"clock","label":"x","clock":{"clockPort":"es9.out1"}})", err);
  REQUIRE(unknown.has_value());
  CHECK(unknown->clock.clockPort == "es9.out1");   // M7: a name this studio does not have is kept (design §5.4)
}

// ---- Per-field parsing, ranges, trim, and never-throwing serialisation ----

TEST_CASE("studio config: wrongly typed fields fall back individually") {
  std::string err;
  const StudioConfig d;
  auto a = studioConfigFromJson(R"({"trimMs":"abc","es5Enabled":false})", err);
  REQUIRE(a.has_value());
  CHECK(a->trimMs == d.trimMs); CHECK_FALSE(a->es5Enabled);
  auto b = studioConfigFromJson(R"({"trimMs":null,"deviceName":"X"})", err);
  REQUIRE(b.has_value());
  CHECK(b->trimMs == d.trimMs); CHECK(b->deviceName == "X");
  auto c = studioConfigFromJson(R"({"es5Enabled":1,"trimMs":2.5})", err);
  REQUIRE(c.has_value());
  CHECK(c->es5Enabled == d.es5Enabled); CHECK(c->trimMs == 2.5);
  auto e = studioConfigFromJson(R"({"deviceName":42,"es5Enabled":false})", err);
  REQUIRE(e.has_value());
  CHECK(e->deviceName == d.deviceName); CHECK_FALSE(e->es5Enabled);
  auto f = studioConfigFromJson(R"({"version":"2","deviceName":"Y"})", err);
  REQUIRE(f.has_value());
  CHECK(f->version == d.version); CHECK(f->deviceName == "Y");
  auto g = studioConfigFromJson(R"({"deviceName":"","trimMs":1})", err);
  REQUIRE(g.has_value());
  CHECK(g->deviceName == d.deviceName); CHECK(g->trimMs == 1.0);
}

TEST_CASE("studio config: integer ranges") {
  std::string err;
  const StudioConfig d;
  auto a = studioConfigFromJson(R"({"es8OutDeviceChannels":[1e10,2,3,4,5,6,7,8]})", err);
  REQUIRE(a.has_value());
  CHECK(a->es8OutDeviceChannels[0] == d.es8OutDeviceChannels[0]);
  CHECK(a->es8OutDeviceChannels[1] == 2); CHECK(a->es8OutDeviceChannels[7] == 8);
  auto b = studioConfigFromJson(R"({"es8OutDeviceChannels":[0,65,-3,"x",null,1.5,64,1]})", err);
  REQUIRE(b.has_value());
  CHECK(b->es8OutDeviceChannels[0] == d.es8OutDeviceChannels[0]);
  CHECK(b->es8OutDeviceChannels[1] == d.es8OutDeviceChannels[1]);
  CHECK(b->es8OutDeviceChannels[2] == d.es8OutDeviceChannels[2]);
  CHECK(b->es8OutDeviceChannels[3] == d.es8OutDeviceChannels[3]);
  CHECK(b->es8OutDeviceChannels[4] == d.es8OutDeviceChannels[4]);
  CHECK(b->es8OutDeviceChannels[5] == d.es8OutDeviceChannels[5]);
  CHECK(b->es8OutDeviceChannels[6] == 64); CHECK(b->es8OutDeviceChannels[7] == 1);
  auto c = studioConfigFromJson(R"({"es8OutDeviceChannels":[1,2,3,4,5,6,7]})", err);
  REQUIRE(c.has_value());
  CHECK(c->es8OutDeviceChannels == d.es8OutDeviceChannels);
  auto e = studioConfigFromJson(R"({"version":1e10})", err);
  REQUIRE(e.has_value());
  CHECK(e->version == d.version);
  auto f = studioConfigFromJson(R"({"version":1001})", err);
  REQUIRE(f.has_value());
  CHECK(f->version == d.version);
  auto g = studioConfigFromJson(R"({"version":7})", err);  // newer versions are accepted
  REQUIRE(g.has_value());
  CHECK(g->version == 7);
  int fv = 0;
  auto g2 = studioConfigFromJson(R"({"version":7})", err, &fv);
  REQUIRE(g2.has_value()); CHECK(fv == 7);
  const auto s1 = studioConfigFromJson(R"({"version":1,"deviceName":"Clarett","es5Enabled":true})", err, &fv);
  REQUIRE(s1); CHECK(fv == 1); CHECK(s1->version == 2);
  for (int i = 0; i < 8; ++i) { CHECK(s1->es8OutScale[i] == 1.0); CHECK(s1->es8OutOffset[i] == 0.0); }
}

TEST_CASE("studio config: trimMs is clamped to +-50 ms") {
  std::string err;
  auto hi = studioConfigFromJson(R"({"trimMs":1e300})", err);
  REQUIRE(hi.has_value()); CHECK(hi->trimMs == 50.0);
  auto lo = studioConfigFromJson(R"({"trimMs":-1e300})", err);
  REQUIRE(lo.has_value()); CHECK(lo->trimMs == -50.0);
  StudioConfig c; c.trimMs = std::nan("");
  auto nan = studioConfigFromJson(toJson(c), err);
  REQUIRE(nan.has_value()); CHECK(nan->trimMs == 0.0);
  CHECK(toJson(c).find("null") == std::string::npos);
  c.trimMs = 1e9;
  CHECK(studioConfigFromJson(toJson(c), err)->trimMs == 50.0);
  c.trimMs = -std::numeric_limits<double>::infinity();
  CHECK(toJson(c).find("null") == std::string::npos);
  c.trimMs = -0.35;
  CHECK(studioConfigFromJson(toJson(c), err)->trimMs == -0.35);
}

TEST_CASE("studio config: empty object gives defaults, non-object roots are rejected") {
  std::string err;
  const StudioConfig d;
  auto e = studioConfigFromJson("{}", err);
  REQUIRE(e.has_value());
  CHECK(e->version == d.version); CHECK(e->deviceName == d.deviceName);
  CHECK(e->es8OutDeviceChannels == d.es8OutDeviceChannels);
  CHECK(e->es5Enabled == d.es5Enabled); CHECK(e->trimMs == d.trimMs);
  for (const char* t : {"[]", "\"x\"", "null", "42", "", "{not json"}) {
    err.clear();
    CHECK_FALSE(studioConfigFromJson(t, err).has_value());
    CHECK_FALSE(err.empty());
  }
}

TEST_CASE("studio config: non-default fields round-trip") {
  StudioConfig c; c.version = 3; c.es8OutDeviceChannels = {{1, 2, 3, 4, 5, 6, 7, 64}};
  std::string err;
  auto back = studioConfigFromJson(toJson(c), err);
  REQUIRE(back.has_value());
  CHECK(back->version == kConfigVersion);   // Phase H: written as version 4
  int fv = 0;
  REQUIRE(studioConfigFromJson(toJson(c), err, &fv)); CHECK(fv == kConfigVersion);
  CHECK(back->es8OutDeviceChannels == c.es8OutDeviceChannels);
}

TEST_CASE("toJson never throws on invalid UTF-8") {
  InstanceState s; s.label = "Kl\xC3";
  std::string text;
  CHECK_NOTHROW(text = toJson(s));
  std::string err;
  auto back = instanceStateFromJson(text, err);
  REQUIRE(back.has_value());
  StudioConfig c; c.deviceName = "Kl\xC3";
  CHECK_NOTHROW(text = toJson(c));
  auto b2 = studioConfigFromJson(text, err);
  REQUIRE(b2.has_value());
}

TEST_CASE("instance state: per-field defaults and edge cases") {
  std::string err;
  auto e = instanceStateFromJson("{}", err);
  REQUIRE(e.has_value());
  CHECK(e->version == 3); CHECK(e->role == Role::Clock); CHECK(e->label.empty());   // M7: read as version 3
  CHECK(e->clock.clockPort.empty()); CHECK(e->clock.runPort.empty());
  CHECK(e->clock.resetPort.empty());
  for (const char* t : {"{not json", "", "[]", "\"x\"", "null"}) {
    err.clear();
    CHECK_FALSE(instanceStateFromJson(t, err).has_value());
    CHECK_FALSE(err.empty());
  }
  auto l = instanceStateFromJson(R"({"label":null,"clock":{"clockPort":"es5.gate1"}})", err);
  REQUIRE(l.has_value());
  CHECK(l->label.empty());
  CHECK(l->clock.clockPort == PortRef("es5.gate1"));
  auto r = instanceStateFromJson(R"({"role":"theremin","version":2})", err);
  REQUIRE(r.has_value());
  CHECK(r->role == Role::Clock); CHECK(r->version == 3);
  auto n = instanceStateFromJson(R"({"clock":{"clockPort":null}})", err);
  auto m = instanceStateFromJson(R"({"clock":{}})", err);
  REQUIRE(n.has_value()); REQUIRE(m.has_value());
  CHECK(n->clock.clockPort.empty()); CHECK(m->clock.clockPort.empty());
  InstanceState s; s.version = 5; s.role = Role::Clock;
  auto back = instanceStateFromJson(toJson(s), err);
  REQUIRE(back.has_value());
  CHECK(back->version == 5); CHECK(back->role == Role::Clock);
  int fv = 0;
  REQUIRE(instanceStateFromJson(toJson(s), err, &fv)); CHECK(fv == 5);
}

TEST_CASE("studio config v2 carries a scale and offset per ES-8 output, bounded") {
  StudioConfig c;
  CHECK(c.version == 2);
  for (int i = 0; i < 8; ++i) { CHECK(c.es8OutScale[i] == 1.0); CHECK(c.es8OutOffset[i] == 0.0); }
  c.es8OutScale[2] = 1.02; c.es8OutOffset[2] = -0.001;
  std::string err;
  const auto back = studioConfigFromJson(toJson(c), err);
  REQUIRE(back);
  CHECK(back->es8OutScale[2] == doctest::Approx(1.02));
  CHECK(back->es8OutOffset[2] == doctest::Approx(-0.001));
  const HardwareMap m = back->hardwareMap();
  CHECK(m.es8OutScale[2] == doctest::Approx(1.02f));
  CHECK(m.es8OutOffset[2] == doctest::Approx(-0.001f));
  // Out of range values are clamped, non-finite ones ignored, a v1 file (no keys) loads the defaults.
  const auto clamped = studioConfigFromJson(R"({"version":2,"es8OutScale":[2.0,0.5,1,1,1,1,1,1],"es8OutOffset":[0.5,-0.5,0,0,0,0,0,0]})", err);
  REQUIRE(clamped);
  CHECK(clamped->es8OutScale[0] == StudioConfig::kMaxScale);
  CHECK(clamped->es8OutScale[1] == StudioConfig::kMinScale);
  CHECK(clamped->es8OutOffset[0] == StudioConfig::kMaxOffset);
  CHECK(clamped->es8OutOffset[1] == -StudioConfig::kMaxOffset);
  const auto v1 = studioConfigFromJson(R"({"version":1,"deviceName":"Clarett","trimMs":0.5})", err);
  REQUIRE(v1);
  CHECK(v1->es8OutScale[7] == 1.0);
  CHECK(v1->trimMs == 0.5);
}

TEST_CASE("instance state v2 keeps every role's settings and names the role") {
  InstanceState s;
  CHECK(s.version == 3);   // M7
  CHECK(s.role == Role::Clock);
  CHECK(s.voice.voices == 1);
  CHECK(s.voice.mode == VoiceMode::Mono);
  CHECK(s.cv.slots[0].range == CvRangeMode::Zero5);
  CHECK(s.cv.slots[0].slewMs == 5.0);
  s.role = Role::Voice;
  s.voice.voices = 3; s.voice.mode = VoiceMode::Poly; s.voice.legato = true;
  s.voice.slots[1].pitchPort = PortRef("es8.out2");
  s.voice.slots[1].gatePort = PortRef("es5.gate2");
  s.voice.slots[1].table = "out2 Cwejman VCO-6 green";
  s.voice.velocityPort = PortRef("es8.out5");
  s.voice.velocityRange = VelocityRange::V8;
  s.voice.modPort = PortRef("es8.out6");
  s.voice.modSource = ModSource::Aftertouch;
  s.cv.slots[7].port = PortRef("es8.out8");
  s.cv.slots[7].range = CvRangeMode::Pm10;
  s.cv.slots[7].slewMs = 250.0;
  std::string err;
  const auto back = instanceStateFromJson(toJson(s), err);
  REQUIRE(back);
  CHECK(back->role == Role::Voice);
  CHECK(back->voice.voices == 3);
  CHECK(back->voice.mode == VoiceMode::Poly);
  CHECK(back->voice.legato);
  CHECK(back->voice.slots[1].pitchPort == PortRef("es8.out2"));
  CHECK(back->voice.slots[1].gatePort == PortRef("es5.gate2"));
  CHECK(back->voice.slots[1].table == "out2 Cwejman VCO-6 green");
  CHECK(back->voice.slots[0].pitchPort.empty());
  CHECK(back->voice.velocityRange == VelocityRange::V8);
  CHECK(back->voice.modSource == ModSource::Aftertouch);
  CHECK(back->cv.slots[7].port == PortRef("es8.out8"));
  CHECK(back->cv.slots[7].range == CvRangeMode::Pm10);
  CHECK(back->cv.slots[7].slewMs == 250.0);
  CHECK(roleName(Role::Cv) == std::string("cv"));
  CHECK(roleFromName("voice") == Role::Voice);
  CHECK(!roleFromName("triggers"));
}

TEST_CASE("instance state v2 tolerates a v1 payload and bad values") {
  std::string err;
  int fileVersion = 0;
  const auto v1 = instanceStateFromJson(R"({"version":1,"role":"clock","label":"Clock A","clock":{"clockPort":"es5.gate1","runPort":null,"resetPort":null}})", err, &fileVersion);
  REQUIRE(v1);
  CHECK(fileVersion == 1);
  CHECK(v1->version == 3);   // a version below 3 is normalised on read (M7): the next save writes v3; the caller sees the file's version
  const auto v9 = instanceStateFromJson(R"({"version":9,"role":"cv"})", err, &fileVersion);
  REQUIRE(v9);
  CHECK(fileVersion == 9);
  CHECK(v9->version == 9);   // 2 and above are kept as read
  CHECK(v1->clock.clockPort == PortRef("es5.gate1"));
  CHECK(v1->voice.voices == 1);
  CHECK(v1->cv.slots[3].slewMs == 5.0);
  const auto bad = instanceStateFromJson(R"({"version":2,"role":"voice","voice":{"voices":9,"mode":"duo","slots":[{"table":7}]},"cv":{"slots":[{"range":"pm99","slewMs":-3}]}})", err);
  REQUIRE(bad);
  CHECK(bad->voice.voices == 4);                 // clamped to 1..4
  CHECK(bad->voice.mode == VoiceMode::Mono);     // unknown name: default
  CHECK(bad->voice.slots[0].table.empty());      // wrong type: default
  CHECK(bad->cv.slots[0].range == CvRangeMode::Zero5);
  CHECK(bad->cv.slots[0].slewMs == 0.0);         // clamped to 0..kMaxSlewMs
}

TEST_CASE("hardwareMap guards non-finite and out-of-range trims") {
  StudioConfig c;
  const double inf = std::numeric_limits<double>::infinity();
  c.es8OutScale[0] = std::numeric_limits<double>::quiet_NaN();
  c.es8OutOffset[0] = inf;
  c.es8OutScale[1] = 5.0;
  const HardwareMap m = c.hardwareMap();
  CHECK(m.es8OutScale[0] == 1.0f);
  CHECK(m.es8OutOffset[0] == 0.0f);
  CHECK(m.es8OutScale[1] == doctest::Approx(StudioConfig::kMaxScale));
}

TEST_CASE("toJson clamps non-finite and out-of-range values on write") {
  InstanceState s;
  s.cv.slots[0].slewMs = std::numeric_limits<double>::quiet_NaN();
  std::string err;
  {
    s.voice.voices = 0;
    const auto b = instanceStateFromJson(toJson(s), err);
    REQUIRE(b);
    CHECK(b->cv.slots[0].slewMs == 0.0);
    CHECK(b->voice.voices == 1);
  }
  s.voice.voices = 9;
  const auto b9 = instanceStateFromJson(toJson(s), err);
  REQUIRE(b9);
  CHECK(b9->voice.voices == 4);
  StudioConfig c;
  c.es8OutScale[3] = std::numeric_limits<double>::quiet_NaN();
  c.es8OutOffset[3] = std::numeric_limits<double>::infinity();
  const auto bc = studioConfigFromJson(toJson(c), err);
  REQUIRE(bc);
  CHECK(bc->es8OutScale[3] == 1.0);
  CHECK(bc->es8OutOffset[3] == 0.0);
}

// ---- M4 part 2: routes in the instance state, the Mixer role, the inputs switch ----

namespace {
Route route(uint16_t id, RouteDest d, uint8_t index, uint8_t source = 1) {
  Route r;
  r.id = id;
  r.dest = d;
  r.index = index;
  r.source = source;
  return r;
}
}  // namespace

TEST_CASE("instance state: routes round-trip per role with stable names") {
  InstanceState s;
  s.role = Role::Voice;
  Route p = route(3, RouteDest::VoicePitch, 0, 2);   // all voices, ES-8 in 2
  p.mode = PitchMode::Raw;
  p.amount = -0.5f;
  p.offset = 1.25f;
  p.slewMs = 40.f;
  p.on = false;
  Route q = route(7, RouteDest::VoicePitch, 1);
  q.quantize = true;
  s.voice.routes = {p, q, route(9, RouteDest::VoiceFine, 2, 4)};
  s.cv.routes = {route(1, RouteDest::CvLevel, 8, 3)};
  s.mixer.outputPorts[1] = "es8.out2";
  s.mixer.outputPorts[5] = "es8.out6";
  s.mixer.routes = {route(2, RouteDest::Mixer, 2), route(4, RouteDest::Mixer, 6, 4)};
  const std::string text = toJson(s);
  CHECK(text.find(R"("source":"es8.in2")") != std::string::npos);
  CHECK(text.find(R"("dest":"pitch")") != std::string::npos);
  CHECK(text.find(R"("mode":"raw")") != std::string::npos);
  CHECK(text.find(R"("outputs":[2,6])") != std::string::npos);
  std::string err;
  const auto back = instanceStateFromJson(text, err);
  REQUIRE(back);
  REQUIRE(back->voice.routes.size() == 3);
  const Route& b = back->voice.routes[0];
  CHECK(b.id == 3);
  CHECK(b.source == 1);                       // M7: "an input", identified by its name
  CHECK(routeInputName(b) == "es8.in2");
  CHECK(b.dest == RouteDest::VoicePitch);
  CHECK(b.index == 0);
  CHECK(b.mode == PitchMode::Raw);
  CHECK_FALSE(b.quantize);
  CHECK_FALSE(b.on);
  CHECK(b.amount == doctest::Approx(-0.5));
  CHECK(b.offset == doctest::Approx(1.25));
  CHECK(b.slewMs == doctest::Approx(40.0));
  CHECK(back->voice.routes[1].quantize);
  CHECK(back->voice.routes[2].dest == RouteDest::VoiceFine);
  REQUIRE(back->cv.routes.size() == 1);
  CHECK(back->cv.routes[0].index == 8);
  CHECK(back->mixer.outputPorts == std::array<PortRef, 8>{"", "es8.out2", "", "", "", "es8.out6", "", ""});
  REQUIRE(back->mixer.routes.size() == 2);
  CHECK(routeInputName(back->mixer.routes[1]) == "es8.in4");
  CHECK(roleName(Role::Mixer) == std::string("mixer"));
  CHECK(roleFromName("mixer") == Role::Mixer);
}

TEST_CASE("instance state: a state without routes, and bad routes, load as an M3 state would") {
  std::string err;
  const auto m3 = instanceStateFromJson(R"({"version":2,"role":"voice","voice":{"voices":2}})", err);
  REQUIRE(m3);
  CHECK(m3->voice.routes.empty());
  CHECK(m3->cv.routes.empty());
  CHECK(m3->mixer.routes.empty());
  CHECK(m3->mixer.outputPorts == std::array<PortRef, 8>{});
  // Skipped one by one: no id, id 0, an unknown source or destination, a missing index, a destination of another role,
  // a repeated id; a bad optional field falls back to its default.
  const auto s = instanceStateFromJson(R"({"role":"voice","voice":{"routes":[
      {"source":"es8.in1","dest":"pitch","index":1},
      {"id":0,"source":"es8.in1","dest":"pitch","index":1},
      {"id":2,"source":"es8.in5","dest":"pitch","index":1},
      {"id":3,"source":"es8.in1","dest":"volume","index":1},
      {"id":4,"source":"es8.in1","dest":"pitch"},
      {"id":5,"source":"es8.in1","dest":"cvLevel","index":1},
      {"id":6,"source":"es8.in1","dest":"pitch","index":1,"amount":"x","mode":"loud","on":1,"slewMs":-5},
      {"id":6,"source":"es8.in2","dest":"fine","index":0},
      7]},
      "mixer":{"outputs":[0,1,9,"2",1.5,8,8],"routes":"none"}})",
                                       err);
  REQUIRE(s);
  REQUIRE(s->voice.routes.size() == 2);
  CHECK(s->voice.routes[0].id == 2);   // M7: an input this studio may not have is kept, unresolved (design §5.4)
  CHECK(routeInputName(s->voice.routes[0]) == "es8.in5");
  const Route& r = s->voice.routes[1];
  CHECK(r.id == 6);
  CHECK(r.amount == doctest::Approx(1.0));
  CHECK(r.mode == PitchMode::Calibrated);
  CHECK(r.on);
  CHECK(r.slewMs == doctest::Approx(0.0));   // clamped by normaliseRoute
  CHECK(s->mixer.outputPorts == std::array<PortRef, 8>{"es8.out1", "", "", "", "", "", "", "es8.out8"});
  CHECK(s->mixer.routes.empty());
  // A finite number beyond float range lands on its field's bound, never on the default (Codex fix E3).
  const auto big = instanceStateFromJson(R"({"role":"voice","voice":{"routes":[
      {"id":1,"source":"es8.in1","dest":"pitch","index":1,"amount":1e100,"offset":1e100,"slewMs":1e100},
      {"id":2,"source":"es8.in1","dest":"pitch","index":1,"amount":-1e100,"offset":-1e100,"slewMs":-1e100}]}})",
                                         err);
  REQUIRE(big);
  REQUIRE(big->voice.routes.size() == 2);
  CHECK(big->voice.routes[0].amount == 2.f);
  CHECK(big->voice.routes[0].offset == 120.f);
  CHECK(big->voice.routes[0].slewMs == 10000.f);
  CHECK(big->voice.routes[1].amount == -2.f);
  CHECK(big->voice.routes[1].offset == -120.f);
  CHECK(big->voice.routes[1].slewMs == 0.f);
}

TEST_CASE("instance state: route ids stay unique across the roles, the active role's routes kept first") {
  std::string err;
  const auto s = instanceStateFromJson(R"({"role":"cv",
      "voice":{"routes":[{"id":1,"source":"es8.in1","dest":"pitch","index":1},
                         {"id":2,"source":"es8.in1","dest":"pitch","index":1}]},
      "cv":{"routes":[{"id":2,"source":"es8.in2","dest":"cvLevel","index":1},
                      {"id":3,"source":"es8.in2","dest":"cvLevel","index":2}]},
      "mixer":{"outputs":[1],"routes":[{"id":3,"source":"es8.in3","dest":"mixer","index":1},
                                       {"id":1,"source":"es8.in3","dest":"mixer","index":1},
                                       {"id":4,"source":"es8.in3","dest":"mixer","index":1}]}})",
                                       err);
  REQUIRE(s);
  REQUIRE(s->cv.routes.size() == 2);   // the active role keeps both
  CHECK(s->cv.routes[0].id == 2);
  CHECK(s->cv.routes[1].id == 3);
  REQUIRE(s->voice.routes.size() == 1);   // id 2 is the CV role's
  CHECK(s->voice.routes[0].id == 1);
  REQUIRE(s->mixer.routes.size() == 1);   // id 3 is the CV role's, id 1 the voice role's
  CHECK(s->mixer.routes[0].id == 4);
}

TEST_CASE("instance state: toJson writes only the routes a reader keeps") {
  InstanceState s;
  s.role = Role::Voice;
  s.voice.routes = {route(1, RouteDest::VoicePitch, 1), route(0, RouteDest::VoicePitch, 1),
                    route(2, RouteDest::CvLevel, 1), route(1, RouteDest::VoiceFine, 2),
                    route(3, RouteDest::VoicePitch, 1, 9)};
  s.cv.routes = {route(1, RouteDest::CvLevel, 1), route(4, RouteDest::CvLevel, 1)};
  const std::string text = toJson(s);
  size_t ids = 0;
  for (size_t at = text.find(R"("id":)"); at != std::string::npos; at = text.find(R"("id":)", at + 1)) ++ids;
  CHECK(ids == 2);   // voice id 1 (pitch) and CV id 4; CV id 1 belongs to the active voice role
  CHECK(text.find(R"("dest":"fine")") == std::string::npos);
  CHECK(text.find(R"("id":4)") != std::string::npos);
  std::string err;
  const auto back = instanceStateFromJson(text, err);
  REQUIRE(back);
  REQUIRE(back->voice.routes.size() == 1);
  CHECK(back->voice.routes[0].dest == RouteDest::VoicePitch);
  REQUIRE(back->cv.routes.size() == 1);
  CHECK(back->cv.routes[0].id == 4);
}

TEST_CASE("normaliseRoutes: the role's destinations, unique ids and the counts") {
  std::vector<Route> v;
  for (uint16_t id = 1; id <= 10; ++id) v.push_back(route(id, RouteDest::VoicePitch, 1));
  v.insert(v.begin(), route(20, RouteDest::CvLevel, 1));
  CHECK(normaliseRoutes(Role::Voice, v) == 3);   // the CV route and two past the eight
  REQUIRE(v.size() == size_t(kMaxRoutesPerInstance));
  CHECK(v.front().id == 1);
  CHECK(v.back().id == 8);
  std::vector<Route> m;
  for (uint16_t id = 1; id <= 6; ++id) m.push_back(route(id, RouteDest::Mixer, 3));
  m.push_back(route(7, RouteDest::Mixer, 4));
  CHECK(normaliseRoutes(Role::Mixer, m) == 2);   // four per output; out 4 has its own four
  CHECK(m.size() == 5);
  CHECK(m.back().index == 4);
  std::vector<Route> c = {route(1, RouteDest::Mixer, 1)};
  CHECK(normaliseRoutes(Role::Clock, c) == 1);
  CHECK(c.empty());
  CHECK(routeDestAllowed(Role::Voice, RouteDest::VoiceFine));
  CHECK_FALSE(routeDestAllowed(Role::Cv, RouteDest::VoicePitch));
  CHECK(routeSourceFromName("es8.in4") == 4);
  CHECK(routeSourceFromName("es8.in0") == 0);
  CHECK(routeDestFromName("cvLevel") == RouteDest::CvLevel);
  CHECK(pitchModeFromName("raw") == PitchMode::Raw);
  InstanceState st;
  st.role = Role::Cv;
  st.cv.routes = {route(5, RouteDest::CvLevel, 2)};
  CHECK(roleRoutes(st).size() == 1);
  st.role = Role::Clock;
  CHECK(roleRoutes(st).empty());
  CHECK(mutableRoleRoutes(st) == nullptr);
}

TEST_CASE("instance state (M5): generator sources and the Voice aux destination round-trip by name") {
  for (int src = 1; src <= int(RouteSource::Env2); ++src) CHECK(routeSourceFromName(routeSourceName(src)) == src);
  CHECK(routeSourceFromName("") == 0);   // M7: inputs 5..24 have no wire name; their routes name their ports
  CHECK(routeSourceName(1) == "es8.in1");
  CHECK(routeSourceName(5) == "lfo1");
  CHECK(routeSourceName(8) == "env2");
  CHECK(routeSourceName(9).empty());
  CHECK(routeSourceName(0).empty());
  CHECK(routeSourceFromName("lfo3") == 0);
  CHECK(routeDestName(RouteDest::VoiceAux) == std::string("aux"));
  CHECK(routeDestFromName("aux") == RouteDest::VoiceAux);
  CHECK(routeDestAllowed(Role::Voice, RouteDest::VoiceAux));
  CHECK_FALSE(routeDestAllowed(Role::Cv, RouteDest::VoiceAux));
  CHECK_FALSE(routeDestAllowed(Role::Mixer, RouteDest::VoiceAux));
  InstanceState s;
  s.role = Role::Voice;
  s.voice.routes = {route(1, RouteDest::VoiceAux, 2, uint8_t(RouteSource::Env1)), route(2, RouteDest::VoicePitch, 0, uint8_t(RouteSource::Lfo2)),
                    route(3, RouteDest::VoiceFine, 1, 3)};
  s.cv.routes = {route(4, RouteDest::CvLevel, 1, uint8_t(RouteSource::Lfo1)), route(5, RouteDest::VoiceAux, 1, 1)};
  const std::string text = toJson(s);
  CHECK(text.find(R"("source":"env1")") != std::string::npos);
  CHECK(text.find(R"("dest":"aux")") != std::string::npos);
  CHECK(text.find(R"("source":"lfo2")") != std::string::npos);
  std::string err;
  const auto back = instanceStateFromJson(text, err);
  REQUIRE(back);
  REQUIRE(back->voice.routes.size() == 3);
  CHECK(back->voice.routes[0].dest == RouteDest::VoiceAux);
  CHECK(back->voice.routes[0].source == uint8_t(RouteSource::Env1));
  CHECK(back->voice.routes[1].source == uint8_t(RouteSource::Lfo2));
  CHECK(routeInputName(back->voice.routes[2]) == "es8.in3");
  REQUIRE(back->cv.routes.size() == 1);   // an Aux route in a CV list is not the role's: never written
  CHECK(back->cv.routes[0].source == uint8_t(RouteSource::Lfo1));
}

TEST_CASE("instance state (M5): every role's generators round-trip with stable names") {
  InstanceState s;
  s.role = Role::Cv;
  LfoSettings& l = s.voice.mod.lfo[1];
  l.shape = LfoShape::SmoothRandom;
  l.rateMode = LfoRateMode::Sync;
  l.rateHz = 0.25f;
  l.division = NoteDivision{DivisionBase::Sixteenth, DivisionKind::Triplet};
  l.phaseDeg = 90.f;
  l.polarity = LfoPolarity::Unipolar;
  l.widthPct = 30.f;
  l.resetOnTransport = true;
  l.resetOnNote = true;
  EnvSettings& e = s.voice.mod.env[0];
  e.trigger = EnvTrigger::Gate;
  e.attackMs = 2.5f;
  e.decayMs = 120.f;
  e.releaseMs = 900.f;
  e.sustainPct = 40.f;
  e.curve = 0.75f;
  s.cv.mod.env[1].trigger = EnvTrigger::Input;
  s.cv.mod.env[1].input = 3;
  s.cv.mod.env[1].thresholdV = -1.5f;
  s.mixer.mod.env[0].trigger = EnvTrigger::Grid;
  s.mixer.mod.env[0].division = NoteDivision{DivisionBase::Bars2, DivisionKind::Dotted};
  s.mixer.mod.env[0].resetOnTransport = true;
  s.mixer.mod.lfo[0].shape = LfoShape::Square;
  const std::string text = toJson(s);
  CHECK(text.find(R"("shape":"smoothRandom")") != std::string::npos);
  CHECK(text.find(R"("division":"1/16")") != std::string::npos);
  CHECK(text.find(R"("divisionKind":"triplet")") != std::string::npos);
  CHECK(text.find(R"("trigger":"grid")") != std::string::npos);
  CHECK(text.find(R"("version":3)") != std::string::npos);   // M7: version 3 (the names), M5's keys additive
  std::string err;
  const auto back = instanceStateFromJson(text, err);
  REQUIRE(back);
  const LfoSettings& bl = back->voice.mod.lfo[1];
  CHECK(bl.shape == LfoShape::SmoothRandom);
  CHECK(bl.rateMode == LfoRateMode::Sync);
  CHECK(bl.rateHz == 0.25f);
  CHECK(bl.division.base == DivisionBase::Sixteenth);
  CHECK(bl.division.kind == DivisionKind::Triplet);
  CHECK(bl.phaseDeg == 90.f);
  CHECK(bl.polarity == LfoPolarity::Unipolar);
  CHECK(bl.widthPct == 30.f);
  CHECK(bl.resetOnTransport);
  CHECK(bl.resetOnNote);
  CHECK(back->voice.mod.lfo[0].shape == LfoShape::Sine);   // untouched: the defaults
  const EnvSettings& be = back->voice.mod.env[0];
  CHECK(be.trigger == EnvTrigger::Gate);
  CHECK(be.attackMs == 2.5f);
  CHECK(be.decayMs == 120.f);
  CHECK(be.releaseMs == 900.f);
  CHECK(be.sustainPct == 40.f);
  CHECK(be.curve == 0.75f);
  CHECK(back->cv.mod.env[1].trigger == EnvTrigger::Input);
  CHECK(back->cv.mod.env[1].input == 3);
  CHECK(back->cv.mod.env[1].thresholdV == -1.5f);
  CHECK(back->mixer.mod.env[0].trigger == EnvTrigger::Grid);
  CHECK(back->mixer.mod.env[0].division.base == DivisionBase::Bars2);
  CHECK(back->mixer.mod.env[0].division.kind == DivisionKind::Dotted);
  CHECK(back->mixer.mod.env[0].resetOnTransport);
  CHECK(back->mixer.mod.lfo[0].shape == LfoShape::Square);
  CHECK(&roleMod(*back) == &back->cv.mod);
}

TEST_CASE("instance state (M6): new instances and missing keys take the role's generator defaults; saved values stay") {
  // Owner decision 7 (review A7): in a Voice, Env 1 follows the gates; elsewhere both envelopes loop, slower; LFO 2 is not
  // LFO 1.
  const ModSettings voice = defaultModSettings(Role::Voice), cv = defaultModSettings(Role::Cv);
  CHECK(voice.env[0].trigger == EnvTrigger::Gate);
  CHECK(voice.env[0].attackMs == 10.f);
  CHECK(voice.env[0].sustainPct == 70.f);
  CHECK(voice.env[1].trigger == EnvTrigger::Loop);
  CHECK(voice.env[1].attackMs == 200.f);
  CHECK(voice.env[1].decayMs == 800.f);
  CHECK(cv.env[0].trigger == EnvTrigger::Loop);
  CHECK(cv.env[0].attackMs == 200.f);
  CHECK(cv.env[0].decayMs == 800.f);
  CHECK(cv.env[1].attackMs == 500.f);
  CHECK(cv.env[1].decayMs == 2000.f);
  for (const ModSettings& m : {voice, cv, defaultModSettings(Role::Mixer)}) {
    CHECK(m.lfo[0].shape == LfoShape::Sine);
    CHECK(m.lfo[0].rateHz == 1.f);
    CHECK(m.lfo[1].shape == LfoShape::Triangle);
    CHECK(m.lfo[1].rateHz == 0.25f);
  }
  CHECK(sameModSettings(defaultModSettings(Role::Mixer), cv));
  CHECK(sameModSettings(defaultModSettings(Role::Clock), ModSettings{}));
  // A new instance's settings are the defaults.
  const InstanceState fresh;
  CHECK(sameModSettings(fresh.voice.mod, voice));
  CHECK(sameModSettings(fresh.cv.mod, cv));
  CHECK(sameModSettings(fresh.mixer.mod, cv));
  // A state without "mod" (M4), or with keys missing, takes them; a saved M5 state keeps every value it wrote.
  std::string err;
  const auto m4 = instanceStateFromJson(R"({"version":2,"role":"voice","voice":{"voices":1},"cv":{}})", err);
  REQUIRE(m4);
  CHECK(sameModSettings(m4->voice.mod, voice));
  CHECK(sameModSettings(m4->cv.mod, cv));
  const auto partial = instanceStateFromJson(R"({"role":"voice","voice":{"mod":{"env":[{"attackMs":50.0}]}}})", err);
  REQUIRE(partial);
  CHECK(partial->voice.mod.env[0].trigger == EnvTrigger::Gate);   // missing: the Voice default
  CHECK(partial->voice.mod.env[0].attackMs == 50.f);
  InstanceState saved;
  saved.voice.mod = ModSettings{};   // an M5 instance: both envelopes Loop 10 / 300, LFO 2 a 1 Hz sine
  const auto back = instanceStateFromJson(toJson(saved), err);
  REQUIRE(back);
  CHECK(sameModSettings(back->voice.mod, ModSettings{}));
}

TEST_CASE("instance state (M5): an M4 state loads default generators; junk falls back field by field") {
  std::string err;
  const auto m4 = instanceStateFromJson(R"({"version":2,"role":"voice","voice":{"voices":2,"routes":[]}})", err);
  REQUIRE(m4);
  CHECK(m4->voice.mod.lfo[0].rateHz == 1.f);
  CHECK(m4->voice.mod.env[1].trigger == EnvTrigger::Loop);
  const auto junk = instanceStateFromJson(R"({"role":"mixer","mixer":{"mod":{
      "lfo":[{"shape":"wobble","rateMode":7,"rateHz":1e9,"phase":-30,"width":"wide","division":"1/3","divisionKind":"dotted"},
             "not an object"],
      "env":[{"trigger":"gate","attackMs":0,"releaseMs":-1,"sustain":250,"curve":-9,"input":9,"thresholdV":40}]}}})", err);
  REQUIRE(junk);
  const LfoSettings& l = junk->mixer.mod.lfo[0];
  CHECK(l.shape == LfoShape::Sine);
  CHECK(l.rateMode == LfoRateMode::Free);
  CHECK(l.rateHz == 100.f);
  CHECK(l.phaseDeg == 0.f);
  CHECK(l.widthPct == 50.f);
  CHECK(l.division.base == DivisionBase::Quarter);
  CHECK(l.division.kind == DivisionKind::Dotted);
  const EnvSettings& e = junk->mixer.mod.env[0];
  CHECK(e.trigger == EnvTrigger::Gate);   // kept outside a Voice: it reads 0 V there (design §5)
  CHECK(e.attackMs == 0.5f);
  CHECK(e.releaseMs == 0.5f);
  CHECK(e.sustainPct == 100.f);
  CHECK(e.curve == -1.f);
  CHECK(e.input == 1);
  CHECK(e.thresholdV == 10.f);
  CHECK(junk->mixer.mod.env[1].trigger == EnvTrigger::Loop);
  // Written normalised: a value out of range never reaches the text.
  InstanceState s;
  s.cv.mod.lfo[0].rateHz = std::numeric_limits<float>::infinity();
  s.cv.mod.lfo[1].rateHz = 300.f;
  s.cv.mod.env[0].input = 0;
  s.cv.mod.env[1].sustainPct = 250.f;
  const std::string text = toJson(s);
  CHECK(text.find("Infinity") == std::string::npos);
  CHECK(text.find("\"rateHz\":null") == std::string::npos); // nlohmann's spelling of a non-finite number
  CHECK(text.find("\"rateHz\":300") == std::string::npos);  // the text itself, not what a reader makes of it
  CHECK(text.find("\"rateHz\":100.0") != std::string::npos);
  CHECK(text.find("\"input\":0") == std::string::npos);
  CHECK(text.find("\"sustain\":250") == std::string::npos);
  CHECK(text.find("\"sustain\":100.0") != std::string::npos);
  const auto back = instanceStateFromJson(text, err);
  REQUIRE(back);
  CHECK(back->cv.mod.lfo[0].rateHz == 1.f);
  CHECK(back->cv.mod.lfo[1].rateHz == 100.f);
  CHECK(back->cv.mod.env[0].input == 0);   // M7 review fix: no input (unresolved, reads low) stays so, never es8.in1
  CHECK(back->cv.mod.env[1].sustainPct == 100.f);
}

TEST_CASE("instance state (M5): generator names, the inputs a role's routes read, settings compared") {
  for (int i = 0; i <= int(LfoShape::SmoothRandom); ++i) CHECK(lfoShapeFromName(lfoShapeName(LfoShape(i))) == LfoShape(i));
  for (int i = 0; i <= int(EnvTrigger::Grid); ++i) CHECK(envTriggerFromName(envTriggerName(EnvTrigger(i))) == EnvTrigger(i));
  for (int i = 0; i <= int(DivisionBase::ThirtySecond); ++i)
    CHECK(divisionBaseFromName(divisionBaseName(DivisionBase(i))) == DivisionBase(i));
  for (int i = 0; i <= int(DivisionKind::Triplet); ++i)
    CHECK(divisionKindFromName(divisionKindName(DivisionKind(i))) == DivisionKind(i));
  CHECK(lfoRateModeFromName("sync") == LfoRateMode::Sync);
  CHECK(lfoPolarityFromName("unipolar") == LfoPolarity::Unipolar);
  CHECK(lfoShapeName(LfoShape(40)) == std::string("sine"));
  CHECK(divisionBaseName(DivisionBase(40)) == std::string("1/4"));
  CHECK_FALSE(envTriggerFromName("Gate"));   // names are exact
  ModSettings mod;
  mod.env[0].trigger = EnvTrigger::Input;
  mod.env[0].input = 3;
  mod.env[1].input = 4;   // a Loop envelope: reads nothing
  std::vector<Route> routes = {route(1, RouteDest::Mixer, 1, 2), route(2, RouteDest::Mixer, 1, uint8_t(RouteSource::Env1)),
                               route(3, RouteDest::Mixer, 1, uint8_t(RouteSource::Env2)), route(4, RouteDest::Mixer, 1, 4),
                               route(5, RouteDest::Mixer, 1, uint8_t(RouteSource::Lfo1))};
  routes[3].on = false;
  CHECK(inputsReadBy(routes, mod, v01Ports()) == 0b0110);   // in 2 by a route, in 3 by Env 1's trigger; in 4's route is off
  routes[1].on = false;
  CHECK(inputsReadBy(routes, mod, v01Ports()) == 0b0010);
  ModSettings other = mod;
  CHECK(sameModSettings(mod, other));
  // Every field of every generator counts: one changed at a time reads as different.
  const std::vector<void (*)(LfoSettings&)> lfoEdits = {
      [](LfoSettings& l) { l.shape = LfoShape::Square; },
      [](LfoSettings& l) { l.rateMode = LfoRateMode::Sync; },
      [](LfoSettings& l) { l.rateHz = 2.f; },
      [](LfoSettings& l) { l.division.base = DivisionBase::Eighth; },
      [](LfoSettings& l) { l.division.kind = DivisionKind::Triplet; },
      [](LfoSettings& l) { l.phaseDeg = 90.f; },
      [](LfoSettings& l) { l.polarity = LfoPolarity::Unipolar; },
      [](LfoSettings& l) { l.widthPct = 20.f; },
      [](LfoSettings& l) { l.resetOnTransport = true; },
      [](LfoSettings& l) { l.resetOnNote = true; }};
  const std::vector<void (*)(EnvSettings&)> envEdits = {
      [](EnvSettings& e) { e.trigger = EnvTrigger::Grid; },
      [](EnvSettings& e) { e.attackMs = 11.f; },
      [](EnvSettings& e) { e.decayMs = 301.f; },
      [](EnvSettings& e) { e.releaseMs = 301.f; },
      [](EnvSettings& e) { e.sustainPct = 71.f; },
      [](EnvSettings& e) { e.curve = 0.5f; },
      [](EnvSettings& e) { e.input = 2; },
      [](EnvSettings& e) { e.thresholdV = 2.f; },
      [](EnvSettings& e) { e.division.base = DivisionBase::Bar1; },
      [](EnvSettings& e) { e.division.kind = DivisionKind::Dotted; },
      [](EnvSettings& e) { e.resetOnTransport = true; }};
  for (size_t i = 0; i < size_t(kLfos); ++i)
    for (size_t k = 0; k < lfoEdits.size(); ++k) {
      other = mod;
      lfoEdits[k](other.lfo[i]);
      CAPTURE(i);
      CAPTURE(k);
      CHECK_FALSE(sameModSettings(mod, other));
      CHECK_FALSE(sameModSettings(other, mod));
    }
  for (size_t i = 0; i < size_t(kEnvelopes); ++i)
    for (size_t k = 0; k < envEdits.size(); ++k) {
      other = mod;
      envEdits[k](other.env[i]);
      CAPTURE(i);
      CAPTURE(k);
      CHECK_FALSE(sameModSettings(mod, other));
      CHECK_FALSE(sameModSettings(other, mod));
    }
  InstanceState st;
  CHECK(mutableRoleMod(st) == nullptr);   // Clock
  st.role = Role::Mixer;
  CHECK(mutableRoleMod(st) == &st.mixer.mod);
}

TEST_CASE("instance state (M5): a voice's Aux port round-trips per slot; an M4 slot has none") {
  InstanceState s;
  s.role = Role::Voice;
  s.voice.voices = 2;
  s.voice.slots[0].auxPort = PortRef("es8.out3");
  s.voice.slots[1].auxPort = PortRef("es5.gate2");   // wants.h refuses it (a continuous signal); the state keeps it
  const std::string text = toJson(s);
  CHECK(text.find(R"("auxPort":"es8.out3")") != std::string::npos);
  CHECK(text.find(R"("auxPort":null)") != std::string::npos);   // slots 3 and 4
  std::string err;
  const auto back = instanceStateFromJson(text, err);
  REQUIRE(back);
  CHECK(back->voice.slots[0].auxPort == PortRef("es8.out3"));
  CHECK(back->voice.slots[1].auxPort == PortRef("es5.gate2"));
  CHECK(back->voice.slots[2].auxPort.empty());
  const auto m4 = instanceStateFromJson(
      R"({"version":2,"role":"voice","voice":{"slots":[{"pitchPort":"es8.out1","gatePort":"es5.gate1","table":""}]}})", err);
  REQUIRE(m4);
  CHECK(m4->voice.slots[0].pitchPort == PortRef("es8.out1"));
  CHECK(m4->voice.slots[0].auxPort.empty());
  const auto junk = instanceStateFromJson(R"({"version":2,"role":"voice","voice":{"slots":[{"auxPort":"es8.out9"}]}})", err);
  REQUIRE(junk);
  CHECK(junk->voice.slots[0].auxPort == "es8.out9");   // M7: an unknown port name is kept (unresolved), as pitchPort's
}

TEST_CASE("studio config: the inputs switch defaults on and round-trips") {
  StudioConfig c;
  CHECK(c.inputsAllowed);
  c.inputsAllowed = false;
  std::string err;
  const auto back = studioConfigFromJson(toJson(c), err);
  REQUIRE(back);
  CHECK_FALSE(back->inputsAllowed);
  const auto old = studioConfigFromJson(R"({"version":2,"deviceName":"Clarett"})", err);
  REQUIRE(old);
  CHECK(old->inputsAllowed);
}
