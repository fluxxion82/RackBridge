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
         t.modules[1].adatPort.clear();   // its ADAT out is free; its ADAT in is the ES-6's
         t.modules.push_back(standalone);
       }},
      {"ES-8's ADAT input already takes ES-6", [](Studio& t) {   // two ES-6s naming one ES-8's ADAT input
         StudioModule other = t.modules[2];
         other.id = "es6-2";
         other.label = "ES-6 2";
         other.host = "es3";
         other.ins = {17, 18, 19, 20, 21, 22};
         t.modules.push_back(other);
       }},
      {"ES-8's ADAT out already feeds ES-3", [](Studio& t) {   // a standalone ES-8 naming the port the ES-3 names
         StudioModule standalone = mod("es8-2", ModuleType::Es8, "ES-8 2", {25, 26, 27, 28, 29, 30, 31, 32}, {17, 18, 19, 20});
         standalone.link = Es8Link::Adat;
         standalone.adatPort = "es8";
         t.modules.erase(t.modules.begin() + 2);
         t.modules.push_back(standalone);
       }},
      {"ES-3: its ADAT port 'es8-2' is not an ES-8 on USB", [](Studio& t) {   // an ES-8 over ADAT has no port to lend
         StudioModule standalone = mod("es8-2", ModuleType::Es8, "ES-8 2", {25, 26, 27, 28, 29, 30, 31, 32}, {17, 18, 19, 20});
         standalone.link = Es8Link::Adat;
         t.modules.push_back(standalone);
         t.modules[1].adatPort = "es8-2";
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
  // interface's own ADAT input (not counted): valid too.
  s.modules[2].host = "es3";
  CHECK(studioError(s) == "");
  StudioModule second = s.modules[2];
  second.id = "es6-2";
  second.label = "ES-6 2";
  second.host = "es8";
  second.adatPort.clear();
  second.ins = {17, 18, 19, 20, 21, 22};
  s.modules.push_back(second);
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
  // Version 3, two ES-3s on a plain ES-8: the second finds the ES-8's port taken: the interface's own, to confirm.
  json two = json::parse(kTopologyA);
  two["modules"].push_back({{"id", "es3-2"}, {"type", "es3"}, {"label", "ES-3 2"}, {"device", "dev1"},
                            {"outs", {0, 0, 0, 0, 0, 0, 0, 0}}});
  const StudioConfig st = read(two.dump());
  CHECK(st.studioRefused == "");
  CHECK(module(st, "es3-2").adatPort == "");
  CHECK(module(st, "es3-2").wiringToConfirm);
  CHECK(module(st, "es3").wiringToConfirm);   // review round 2: which ES-3 has the port is a guess too
  // Review round 2: a device whose name only contains "ES-8" may be an aggregate ("ES-8 + Clarett"): to confirm.
  json named = json::parse(kTopologyA);
  named["devices"][0]["name"] = "ES-8 + Clarett";
  CHECK(module(read(named.dump()), "es3").wiringToConfirm);
  // Review round 2: two ES-6s, two headers: both matched, both to confirm.
  json pair = six;
  pair["modules"].push_back({{"id", "es6-2"}, {"type", "es6"}, {"label", "ES-6 2"}, {"device", "dev1"}, {"ins", {17, 18, 19, 20, 21, 22}}});
  const StudioConfig sp = read(pair.dump());
  CHECK(sp.studioRefused == "");
  CHECK(module(sp, "es6").host == "es8");
  CHECK(module(sp, "es6-2").host == "es3");
  CHECK(module(sp, "es6").wiringToConfirm);
  CHECK(module(sp, "es6-2").wiringToConfirm);
  CHECK(module(sp, "es6-2").adatPort == "");   // the ES-8's ADAT input is the first ES-6's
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

// Review 1c (Codex): an absent ADAT port is "an ADAT port of the interface, unspecified": never counted, any number on
// one device, whatever the device is named; only an ES-8's port, named by its id, is counted (one user per direction).
TEST_CASE("wiring: an absent ADAT port is never counted and a device's name changes nothing") {
  // On a record named "ES-8": an absent ES-3, ES-6 and standalone ES-8 beside the ones naming the ES-8: valid.
  Studio s = es8Rig();
  StudioModule es3 = mod("es3-2", ModuleType::Es3, "ES-3 2", {17, 18, 19, 20, 21, 22, 23, 24}, {});
  s.modules.push_back(es3);
  StudioModule six = mod("es6-2", ModuleType::Es6, "ES-6 2", {}, {17, 18, 19, 20, 21, 22});
  six.host = "es3";
  s.modules.push_back(six);
  StudioModule standalone = mod("es8-2", ModuleType::Es8, "ES-8 2", {25, 26, 27, 28, 29, 30, 31, 32}, {23, 24, 25, 26});
  standalone.link = Es8Link::Adat;
  s.modules.push_back(standalone);
  CHECK(studioError(s) == "");
  // Renamed, the ES-8's named port is still counted once per direction.
  for (const char* name : {"ES-8", "Expert Sleepers ES-8", "Studio Aggregate"}) {
    Studio t = es8Rig();
    t.devices[0].name = name;
    t.modules.push_back(es3);
    t.modules.back().adatPort = "es8";
    CHECK_MESSAGE(studioError(t) == "ES-8's ADAT out already feeds ES-3", name);
    t.modules.back().adatPort.clear();
    CHECK_MESSAGE(studioError(t) == "", name);
  }
  // Two ES-3s each clocking an ES-6 whose lightpipe goes into a different ADAT input of a Clarett, plus a standalone
  // ES-8 on a third: none counted, distinct channels: valid.
  Studio c;
  c.devices.push_back({"dev1", "CL-UID", "Clarett 8Pre"});
  c.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  c.modules.push_back(mod("es3", ModuleType::Es3, "ES-3", {1, 2, 3, 4, 5, 6, 7, 8}, {}));
  c.modules.push_back(mod("es3-2", ModuleType::Es3, "ES-3 2", {9, 10, 11, 12, 13, 14, 15, 16}, {}));
  StudioModule a = mod("es6", ModuleType::Es6, "ES-6", {}, {1, 2, 3, 4, 5, 6});
  a.host = "es3";
  c.modules.push_back(a);
  StudioModule b = mod("es6-2", ModuleType::Es6, "ES-6 2", {}, {9, 10, 11, 12, 13, 14});
  b.host = "es3-2";
  c.modules.push_back(b);
  StudioModule e = mod("es8", ModuleType::Es8, "ES-8", {17, 18, 19, 20, 21, 22, 23, 24}, {17, 18, 19, 20});
  e.link = Es8Link::Adat;
  c.modules.push_back(e);
  CHECK(studioError(c) == "");
  // The channels are still checked: the second ES-6 on the first one's inputs is refused by rule 8.
  c.modules[3].ins = {1, 2, 3, 4, 5, 6};
  CHECK(studioError(c) == "device input 1 is read twice (ES-6 in 1 and ES-6 2 in 1)");
}

TEST_CASE("wiring: version 3 files migrate without refusing an interface's ADAT ports (review 1c)") {
  // Two independent banks of a Clarett's ADAT inputs: two ES-3s, each clocking an ES-6, distinct channels: loads, the
  // ES-6s on the headers in order (two possible: to confirm), both on their interface's own ADAT inputs.
  const char* banks = R"({"version":3,"trimMs":0.0,"inputTrims":[],"inputsAllowed":true,
    "devices":[{"id":"dev1","uid":"","name":"Clarett 8Pre"}],"liveDevice":{"uid":"","name":"Clarett 8Pre","channel":1},
    "modules":[{"id":"es3","type":"es3","label":"ES-3","device":"dev1","outs":[1,2,3,4,5,6,7,8]},
               {"id":"es6","type":"es6","label":"ES-6","device":"dev1","ins":[1,2,3,4,5,6]},
               {"id":"es3-2","type":"es3","label":"ES-3 2","device":"dev1","outs":[9,10,11,12,13,14,15,16]},
               {"id":"es6-2","type":"es6","label":"ES-6 2","device":"dev1","ins":[9,10,11,12,13,14]}],
    "outputTrims":{},"deviceTrimMs":{"dev1":0.0}})";
  const StudioConfig b = read(banks);
  CHECK(b.studioRefused == "");
  CHECK(module(b, "es6").host == "es3");
  CHECK(module(b, "es6-2").host == "es3-2");
  for (const char* id : {"es3", "es6", "es3-2", "es6-2"}) CHECK_MESSAGE(module(b, id).adatPort == "", id);
  CHECK(module(b, "es6").wiringToConfirm);
  CHECK(module(b, "es6-2").wiringToConfirm);
  CHECK_FALSE(module(b, "es3").wiringToConfirm);
  // The same beside an ES-8 on USB in an aggregate: the ES-8's out to the first ES-3, its input to the ES-6 on its
  // header; the others keep their interface's own ports. Loads; everything matched is to confirm (not an ES-8's name).
  json agg = json::parse(banks);
  agg["devices"][0]["name"] = "ES-8 + Clarett";
  const json usb = {{"id", "es8"}, {"type", "es8"}, {"label", "ES-8"}, {"device", "dev1"}, {"link", "usb"},
                    {"outs", {17, 18, 19, 20, 21, 22, 23, 24}}, {"ins", {17, 18, 19, 20}}};
  agg["modules"].insert(agg["modules"].begin(), usb);
  const StudioConfig g = read(agg.dump());
  CHECK(g.studioRefused == "");
  CHECK(module(g, "es3").adatPort == "es8");
  CHECK(module(g, "es3-2").adatPort == "");
  CHECK(module(g, "es6").host == "es8");
  CHECK(module(g, "es6").adatPort == "es8");
  CHECK(module(g, "es6-2").adatPort == "");
  for (const char* id : {"es3", "es6", "es3-2", "es6-2"}) CHECK_MESSAGE(module(g, id).wiringToConfirm, id);
  // A standalone ES-8 beside the owner's ES-8 on USB: it keeps its interface's own port, and the ES-3 given the ES-8's
  // out is a guess too (the standalone one may be on it): both to confirm, loads.
  json lone = json::parse(kTopologyA);
  lone["modules"].push_back({{"id", "es8-2"}, {"type", "es8"}, {"label", "ES-8 2"}, {"device", "dev1"}, {"link", "adat"},
                             {"outs", {17, 18, 19, 20, 21, 22, 23, 24}}, {"ins", {5, 6, 7, 8}}});
  const StudioConfig l = read(lone.dump());
  CHECK(l.studioRefused == "");
  CHECK(module(l, "es3").adatPort == "es8");
  CHECK(module(l, "es8-2").adatPort == "");
  CHECK(module(l, "es3").wiringToConfirm);
  CHECK(module(l, "es8-2").wiringToConfirm);
}
