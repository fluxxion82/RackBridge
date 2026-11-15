// Phase H ("Connected to", config v4): every module records how it is wired. An ES-6 names the ES-8 or ES-3 whose
// header it is on (`host`); an ES-3, an ES-8 over ADAT (standalone) and an ES-6 name the ADAT port their lightpipe goes
// to (`adatPort`: "" an ADAT port of their own interface, else an ES-8 on USB on that device). studioError validates
// it; a config.json before version 4 has it filled in once from the rules the editor used to infer it.
#include "doctest/doctest.h"
#include "nlohmann/json.hpp"
#include "rackbridge/config.h"
#include "rackbridge/studio.h"
#include <string>

using namespace rackbridge;
using nlohmann::json;

namespace {

StudioModule mod(const char* id, ModuleType t, const char* label, std::vector<int> outs, std::vector<int> ins) {
  StudioModule m;
  m.id = id;
  m.type = t;
  m.label = label;
  m.device = "dev1";
  m.outs = std::move(outs);
  m.ins = std::move(ins);
  return m;
}

// An ES-8 on USB (device "ES-8") with an ES-3 on its ADAT out and an ES-6 on its header, lightpipe into its ADAT in.
Studio es8Rig() {
  Studio s;
  s.devices.push_back({"dev1", "ES8-UID", "ES-8"});
  s.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  s.modules.push_back(mod("es8", ModuleType::Es8, "ES-8", {1, 2, 3, 4, 5, 6, 7, 8}, {1, 2, 3, 4}));
  StudioModule es3 = mod("es3", ModuleType::Es3, "ES-3", {9, 10, 11, 12, 13, 14, 15, 16}, {});
  es3.adatPort = "es8";
  s.modules.push_back(es3);
  StudioModule es6 = mod("es6", ModuleType::Es6, "ES-6", {}, {5, 6, 7, 8, 9, 10});
  es6.host = "es8";
  es6.adatPort = "es8";
  s.modules.push_back(es6);
  return s;
}

// The owner's topology A as config-topology-a.json writes it (version 3: no wiring recorded).
const char* kTopologyA = R"({"version":3,"trimMs":0.0,"inputTrims":[],"inputsAllowed":true,
  "devices":[{"id":"dev1","uid":"","name":"ES-8"}],"liveDevice":{"uid":"","name":"Clarett 8Pre","channel":1},
  "modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]},
             {"id":"es3","type":"es3","label":"ES-3","device":"dev1","outs":[9,10,11,12,13,14,15,16]},
             {"id":"es5","type":"es5","label":"ES-5","host":"es8","pair":4}],
  "outputTrims":{},"deviceTrimMs":{"dev1":0.0}})";

StudioConfig read(const std::string& text) {
  std::string err;
  const std::optional<StudioConfig> c = studioConfigFromJson(text, err);
  REQUIRE(c.has_value());
  return *c;
}

const StudioModule& module(const StudioConfig& c, const char* id) {
  const StudioModule* m = findModule(c.studio, id);
  REQUIRE(m != nullptr);
  return *m;
}

}  // namespace

TEST_CASE("wiring: the recorded wiring is valid, and each rule refuses with its text") {
  Studio s = es8Rig();
  REQUIRE(studioError(s) == "");
  struct Case { const char* text; void (*mutate)(Studio&); };
  const Case cases[] = {
      {"ES-6 needs the ES-8 or ES-3 whose header it is on", [](Studio& t) { t.modules[2].host.clear(); }},
      {"ES-6: no host module 'es9'", [](Studio& t) { t.modules[2].host = "es9"; }},
      {"ES-6 connects to the header of an ES-8 or ES-3, not ES-6 2", [](Studio& t) {
         StudioModule other = t.modules[2];
         other.id = "es6-2";
         other.label = "ES-6 2";
         other.ins = {17, 18, 19, 20, 21, 22};
         other.adatPort.clear();
         t.modules.push_back(other);
         t.modules[2].host = "es6-2";
       }},
      {"ES-8's ES-6 header already holds ES-6", [](Studio& t) {
         StudioModule other = t.modules[2];
         other.id = "es6-2";
         other.label = "ES-6 2";
         other.ins = {17, 18, 19, 20, 21, 22};
         other.adatPort.clear();
         t.modules.push_back(other);
       }},
      {"ES-8's ADAT out already feeds ES-3", [](Studio& t) {
         StudioModule other = t.modules[1];
         other.id = "es3-2";
         other.label = "ES-3 2";
         other.outs = {17, 18, 19, 20, 21, 22, 23, 24};
         t.modules.push_back(other);
       }},
      {"ES-8's ADAT input already takes ES-6", [](Studio& t) {
         StudioModule standalone = mod("es8-2", ModuleType::Es8, "ES-8 2", {25, 26, 27, 28, 29, 30, 31, 32}, {17, 18, 19, 20});
         standalone.link = Es8Link::Adat;
         standalone.adatPort = "es8";
         t.devices[0].name = "ES-8 + Clarett";   // an aggregate: the ES-3 on its own ADAT out, the ES-8's is free
         t.modules[1].adatPort.clear();          // its ADAT in is the ES-6's
         t.modules.push_back(standalone);
       }},
      {"ES-3: its ADAT port 'es6' is not an ES-8 on USB", [](Studio& t) { t.modules[1].adatPort = "es6"; }},
      {"ES-3: its ADAT port 'nothing' is not an ES-8 on USB", [](Studio& t) { t.modules[1].adatPort = "nothing"; }},
      {"ES-8: only an ES-3, an ES-6 or an ES-8 over ADAT takes an ADAT port", [](Studio& t) { t.modules[0].adatPort = "es8"; }},
      {"ES-3 sits on a device, not on a host", [](Studio& t) { t.modules[1].host = "es8"; }},
  };
  for (const Case& c : cases) {
    Studio t = es8Rig();
    c.mutate(t);
    CHECK_MESSAGE(studioError(t) == c.text, c.text);
  }
  // An ES-6 on the ES-3's header, its lightpipe into the ES-8: valid; a second ES-6 on the ES-8's header, into the
  // interface's own ADAT input: on a record that is one ES-8 that input is the ES-8's, already the first ES-6's; on an
  // aggregate ("ES-8 + Clarett") it is another (not counted beside an ES-8's): valid.
  s.modules[2].host = "es3";
  CHECK(studioError(s) == "");
  StudioModule second = s.modules[2];
  second.id = "es6-2";
  second.label = "ES-6 2";
  second.host = "es8";
  second.adatPort.clear();
  second.ins = {17, 18, 19, 20, 21, 22};
  s.modules.push_back(second);
  CHECK(studioError(s) == "ES-8's ADAT input already takes ES-6");
  s.devices[0].name = "ES-8 + Clarett";
  CHECK(studioError(s) == "");
  // ADAT ports of an interface are not counted: two ES-3s on a Clarett's.
  Studio c;
  c.devices.push_back({"dev1", "CL-UID", "Clarett 8Pre"});
  c.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  c.modules.push_back(mod("es3", ModuleType::Es3, "ES-3", {11, 12, 13, 14, 15, 16, 17, 18}, {}));
  c.modules.push_back(mod("es3-2", ModuleType::Es3, "ES-3 2", {19, 20, 21, 22, 23, 24, 25, 26}, {}));
  CHECK(studioError(c) == "");
  // The ES-8's port on another device than the module: refused.
  Studio t = es8Rig();
  t.devices.push_back({"dev2", "CL-UID", "Clarett 8Pre"});
  t.modules[1].device = "dev2";
  CHECK(studioError(t) == "ES-3 and ES-8, whose ADAT port it uses, are on different devices");
  t = es8Rig();
  t.devices.push_back({"dev2", "CL-UID", "Clarett 8Pre"});
  t.modules[2].device = "dev2";
  t.modules[2].adatPort.clear();
  CHECK(studioError(t) == "ES-6 and ES-8, whose header clocks it, are on different devices");
}

TEST_CASE("wiring: config v4 writes and reads the wiring; a version 3 file has it filled in once") {
  // The owner's topology A: the ES-3 sits on the ES-8's ADAT out (the device is an ES-8: its only ADAT port).
  StudioConfig a = read(kTopologyA);
  CHECK(a.studioRefused == "");
  CHECK(module(a, "es3").adatPort == "es8");
  CHECK_FALSE(module(a, "es3").wiringToConfirm);
  const json written = json::parse(toJson(a));
  CHECK(written["version"] == kConfigVersion);
  CHECK(written["modules"][1]["adatPort"] == "es8");
  CHECK_FALSE(written["modules"][1].contains("wiringToConfirm"));
  CHECK_FALSE(written["modules"][0].contains("adatPort"));
  const StudioConfig back = read(toJson(a));
  CHECK(module(back, "es3").adatPort == "es8");
  // Version 4 is read as written: an ES-3 without an ADAT port is on the interface's own.
  json v4 = json::parse(kTopologyA);
  v4["version"] = 4;
  CHECK(module(read(v4.dump()), "es3").adatPort == "");
  // Version 3, an ES-6 beside an ES-8 and an ES-3: the ES-8's header (the first), its ADAT input; to confirm.
  json six = json::parse(kTopologyA);
  six["modules"].push_back({{"id", "es6"}, {"type", "es6"}, {"label", "ES-6"}, {"device", "dev1"}, {"ins", {5, 6, 7, 8, 9, 10}}});
  const StudioConfig s6 = read(six.dump());
  CHECK(s6.studioRefused == "");
  CHECK(module(s6, "es6").host == "es8");
  CHECK(module(s6, "es6").adatPort == "es8");
  CHECK(module(s6, "es6").wiringToConfirm);
  CHECK(json::parse(toJson(s6))["modules"][3]["wiringToConfirm"] == true);
  // Version 3, an aggregate (not named after an ES-8) holding a USB ES-8: the ES-3 on the ES-8's port, to confirm.
  json agg = json::parse(kTopologyA);
  agg["devices"][0]["name"] = "Studio Aggregate";
  const StudioConfig sa = read(agg.dump());
  CHECK(module(sa, "es3").adatPort == "es8");
  CHECK(module(sa, "es3").wiringToConfirm);
  // Version 3, a Clarett with an ES-8 over ADAT and an ES-3: both on the Clarett's own ports, nothing to confirm.
  json cl = json::parse(kTopologyA);
  cl["devices"][0]["name"] = "Clarett 8Pre";
  cl["modules"][0]["link"] = "adat";
  cl["modules"][0]["outs"] = {11, 12, 13, 14, 15, 16, 17, 18};
  cl["modules"][0]["ins"] = {13, 14, 15, 16};
  cl["modules"][1]["outs"] = {1, 2, 3, 4, 5, 6, 7, 8};
  const StudioConfig sc = read(cl.dump());
  CHECK(sc.studioRefused == "");
  CHECK(module(sc, "es8").adatPort == "");
  CHECK(module(sc, "es3").adatPort == "");
  CHECK_FALSE(module(sc, "es8").wiringToConfirm);
  CHECK_FALSE(module(sc, "es3").wiringToConfirm);
  // Version 3, two ES-3s on a plain ES-8: the second finds the ES-8's port taken: the interface's own, to confirm. A
  // record that is one ES-8 has no other ADAT out (its own is the ES-8's), so the setup is refused until one is moved.
  json two = json::parse(kTopologyA);
  two["modules"].push_back({{"id", "es3-2"}, {"type", "es3"}, {"label", "ES-3 2"}, {"device", "dev1"},
                            {"outs", {0, 0, 0, 0, 0, 0, 0, 0}}});
  const StudioConfig st = read(two.dump());
  CHECK(st.studioRefused == "ES-8's ADAT out already feeds ES-3");
  CHECK(module(st, "es3-2").adatPort == "");
  CHECK(module(st, "es3-2").wiringToConfirm);
  CHECK(module(st, "es3").wiringToConfirm);   // review round 2: which ES-3 has the port is a guess too
  // Review round 2: a device whose name only contains "ES-8" may be an aggregate ("ES-8 + Clarett"): to confirm.
  json named = json::parse(kTopologyA);
  named["devices"][0]["name"] = "ES-8 + Clarett";
  CHECK(module(read(named.dump()), "es3").wiringToConfirm);
  // Review round 2: two ES-6s, two headers: both matched, both to confirm. On an aggregate the second's lightpipe goes to
  // the aggregate's own ADAT input.
  json pair = six;
  pair["devices"][0]["name"] = "Studio Aggregate";
  pair["modules"].push_back({{"id", "es6-2"}, {"type", "es6"}, {"label", "ES-6 2"}, {"device", "dev1"}, {"ins", {17, 18, 19, 20, 21, 22}}});
  const StudioConfig sp = read(pair.dump());
  CHECK(sp.studioRefused == "");
  CHECK(module(sp, "es6").host == "es8");
  CHECK(module(sp, "es6-2").host == "es3");
  CHECK(module(sp, "es6").wiringToConfirm);
  CHECK(module(sp, "es6-2").wiringToConfirm);
  CHECK(module(sp, "es6").adatPort == "es8");
  CHECK(module(sp, "es6-2").adatPort == "");   // the ES-8's ADAT input is the first ES-6's
  // On a record that is one ES-8 its only ADAT input is the first ES-6's: the second is left to confirm, and refused.
  pair["devices"][0]["name"] = "ES-8";
  const StudioConfig sp8 = read(pair.dump());
  CHECK(sp8.studioRefused == "ES-8's ADAT input already takes ES-6");
  CHECK(module(sp8, "es6-2").adatPort == "");
  CHECK(module(sp8, "es6-2").wiringToConfirm);
  // Version 3, a standalone ES-8 on a record that is one ES-8 keeps "" (that ES-8's port, out and input): an ES-3 there
  // is not given the same port by name, both are to confirm, and the setup is refused until one is moved.
  json lone = json::parse(kTopologyA);
  lone["modules"].push_back({{"id", "es8-2"}, {"type", "es8"}, {"label", "ES-8 2"}, {"device", "dev1"}, {"link", "adat"},
                           {"outs", {17, 18, 19, 20, 21, 22, 23, 24}}, {"ins", {5, 6, 7, 8}}});
  const StudioConfig ss = read(lone.dump());
  CHECK(module(ss, "es3").adatPort == "");
  CHECK(module(ss, "es8-2").adatPort == "");
  CHECK(module(ss, "es3").wiringToConfirm);
  CHECK(module(ss, "es8-2").wiringToConfirm);
  CHECK(ss.studioRefused == "ES-8's ADAT out already feeds ES-3");
}

TEST_CASE("wiring: channels to check are written, read and never refused (review round 2)") {
  json j = json::parse(kTopologyA);
  j["version"] = 4;
  j["modules"][1]["adatPort"] = "es8";
  j["modules"][1]["channelsToCheck"] = true;
  const StudioConfig c = read(j.dump());
  CHECK(c.studioRefused == "");
  CHECK(module(c, "es3").channelsToCheck);
  CHECK(json::parse(toJson(c))["modules"][1]["channelsToCheck"] == true);
  CHECK_FALSE(json::parse(toJson(c))["modules"][0].contains("channelsToCheck"));
  j["modules"][2]["channelsToCheck"] = true;
  CHECK(read(j.dump()).studioRefused == "modules[2]: \"channelsToCheck\" is an ES-3's, an ES-6's or an ES-8's only");
  j["modules"][2].erase("channelsToCheck");
  j["modules"][1]["channelsToCheck"] = 1;
  CHECK(read(j.dump()).studioRefused == "modules[1]: \"channelsToCheck\" is not a boolean");
}

TEST_CASE("wiring: the reader refuses a wiring key on a type that takes none, or of the wrong type") {
  json j = json::parse(kTopologyA);
  j["version"] = 4;
  j["modules"][2]["adatPort"] = "es8";
  CHECK(read(j.dump()).studioRefused == "modules[2]: \"adatPort\" is an ES-3's, an ES-6's or an ES-8's only");
  j = json::parse(kTopologyA);
  j["version"] = 4;
  j["modules"][1]["wiringToConfirm"] = "yes";
  CHECK(read(j.dump()).studioRefused == "modules[1]: \"wiringToConfirm\" is not a boolean");
  j = json::parse(kTopologyA);
  j["version"] = 4;
  j["modules"][1]["adatPort"] = 3;
  CHECK(read(j.dump()).studioRefused == "modules[1]: \"adatPort\" is not a string");
}

// An ES-6 whose ADAT port is absent takes an ADAT input of its own interface: a second one (or a standalone ES-8) on that
// interface's own port finds it taken. How many ADAT inputs an interface has is not known: one is assumed.
TEST_CASE("wiring: an ES-6 on its interface's own ADAT input finds it taken by another ES-6 or standalone ES-8") {
  Studio c;
  c.devices.push_back({"dev1", "CL-UID", "Clarett 8Pre"});
  c.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  StudioModule a = mod("es8", ModuleType::Es8, "ES-8", {1, 2, 3, 4, 5, 6, 7, 8}, {7, 8, 9, 10});
  c.modules.push_back(a);
  StudioModule six = mod("es6", ModuleType::Es6, "ES-6", {}, {1, 2, 3, 4, 5, 6});
  six.host = "es8";
  c.modules.push_back(six);
  CHECK(studioError(c) == "");
  StudioModule es3 = mod("es3", ModuleType::Es3, "ES-3", {9, 10, 11, 12, 13, 14, 15, 16}, {});
  c.modules.push_back(es3);
  StudioModule six2 = mod("es6-2", ModuleType::Es6, "ES-6 2", {}, {9, 10, 11, 12, 13, 14});
  six2.host = "es3";
  c.modules.push_back(six2);
  CHECK(studioError(c) == "The ADAT input of Clarett 8Pre already takes ES-6");
  // Beside a standalone ES-8 on the interface's own port.
  c.modules.pop_back();
  StudioModule sa = mod("es8-2", ModuleType::Es8, "ES-8 2", {17, 18, 19, 20, 21, 22, 23, 24}, {17, 18, 19, 20});
  sa.link = Es8Link::Adat;
  c.modules.insert(c.modules.begin() + 1, sa);
  CHECK(studioError(c) == "The ADAT input of Clarett 8Pre already takes ES-8 2");
}

// On a record that is one ES-8 (named exactly "ES-8", one ES-8 on USB), "an ADAT port of its own interface" (adatPort
// absent) is that ES-8's port: one socket, counted once per direction whichever way a module names it.
TEST_CASE("wiring: on a record that is one ES-8, an absent ADAT port is the ES-8's") {
  const auto rig = [] {
    Studio s;
    s.devices.push_back({"dev1", "ES8-UID", "ES-8"});
    s.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
    s.modules.push_back(mod("es8", ModuleType::Es8, "ES-8", {1, 2, 3, 4, 5, 6, 7, 8}, {1, 2, 3, 4}));
    s.modules.push_back(mod("es3", ModuleType::Es3, "ES-3", {9, 10, 11, 12, 13, 14, 15, 16}, {}));
    return s;
  };
  const auto es3 = [](const char* id, const char* label, const char* port) {
    StudioModule m = mod(id, ModuleType::Es3, label, {17, 18, 19, 20, 21, 22, 23, 24}, {});
    m.adatPort = port;
    return m;
  };
  const auto es6 = [](const char* id, const char* label, const char* host, const char* port, std::vector<int> ins) {
    StudioModule m = mod(id, ModuleType::Es6, label, {}, std::move(ins));
    m.host = host;
    m.adatPort = port;
    return m;
  };
  // An ES-3 absent and an ES-6 absent: the ES-8's out and its input, valid.
  Studio s = rig();
  s.modules.push_back(es6("es6", "ES-6", "es8", "", {5, 6, 7, 8, 9, 10}));
  CHECK(studioError(s) == "");
  // A second ES-3 naming the ES-8: its out already feeds the absent one, whichever comes first.
  s = rig();
  s.modules.push_back(es3("es3-2", "ES-3 2", "es8"));
  CHECK(studioError(s) == "ES-8's ADAT out already feeds ES-3");
  s.modules[1].adatPort = "es8";
  s.modules[2].adatPort.clear();
  CHECK(studioError(s) == "ES-8's ADAT out already feeds ES-3");
  // An ES-6 naming the ES-8's input and one absent.
  s = rig();
  s.modules.push_back(es6("es6", "ES-6", "es8", "es8", {5, 6, 7, 8, 9, 10}));
  s.modules.push_back(es6("es6-2", "ES-6 2", "es3", "", {13, 14, 15, 16, 17, 18}));
  CHECK(studioError(s) == "ES-8's ADAT input already takes ES-6");
  s.modules[2].adatPort.clear();
  s.modules[3].adatPort = "es8";
  CHECK(studioError(s) == "ES-8's ADAT input already takes ES-6");
  // A standalone ES-8 absent takes both: beside the absent ES-3 its out is taken.
  s = rig();
  StudioModule standalone = mod("es8-2", ModuleType::Es8, "ES-8 2", {17, 18, 19, 20, 21, 22, 23, 24}, {5, 6, 7, 8});
  standalone.link = Es8Link::Adat;
  s.modules.push_back(standalone);
  CHECK(studioError(s) == "ES-8's ADAT out already feeds ES-3");
  s.modules.erase(s.modules.begin() + 1);   // without the ES-3, an ES-6 naming the input finds it taken
  s.modules.push_back(es6("es6", "ES-6", "es8", "es8", {9, 10, 11, 12, 13, 14}));
  CHECK(studioError(s) == "ES-8's ADAT input already takes ES-8 2");
  // Not a record that is one ES-8: a name that only contains "ES-8", or two ES-8s on USB: the interface's own port is
  // another (outputs not counted).
  for (const char* name : {"ES-8 + Clarett", "Expert Sleepers ES-8"}) {
    s = rig();
    s.devices[0].name = name;
    s.modules.push_back(es3("es3-2", "ES-3 2", "es8"));
    CHECK_MESSAGE(studioError(s) == "", name);
  }
  s = rig();
  s.modules.push_back(mod("es8-2", ModuleType::Es8, "ES-8 2", {25, 26, 27, 28, 29, 30, 31, 32}, {5, 6, 7, 8}));
  s.modules.push_back(es3("es3-2", "ES-3 2", "es8"));
  CHECK(studioError(s) == "");
}

// The interface's own ADAT input (one assumed) is counted whichever comes first: an ES-6, then a standalone ES-8.
TEST_CASE("wiring: an interface's own ADAT input is taken whichever of an ES-6 or a standalone ES-8 comes first") {
  Studio c;
  c.devices.push_back({"dev1", "CL-UID", "Clarett 8Pre"});
  c.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  c.modules.push_back(mod("es3", ModuleType::Es3, "ES-3", {1, 2, 3, 4, 5, 6, 7, 8}, {}));
  StudioModule six = mod("es6", ModuleType::Es6, "ES-6", {}, {1, 2, 3, 4, 5, 6});
  six.host = "es3";
  c.modules.push_back(six);
  StudioModule sa = mod("es8", ModuleType::Es8, "ES-8", {9, 10, 11, 12, 13, 14, 15, 16}, {9, 10, 11, 12});
  sa.link = Es8Link::Adat;
  c.modules.push_back(sa);
  CHECK(studioError(c) == "The ADAT input of Clarett 8Pre already takes ES-6");
}
