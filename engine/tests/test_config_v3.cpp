#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "nlohmann/json.hpp"
#include "rackbridge/config.h"
#include <filesystem>
#include <fstream>
#include <iterator>
using namespace rackbridge;
using json = nlohmann::json;

namespace {

// Topology A with Live on the Clarett: an ES-8 on USB, an ES-3 on its ADAT out, an ES-5 and two expanders.
const char* kTopologyA = R"({
  "version": 3, "trimMs": 0.5, "inputTrims": [], "inputsAllowed": true,
  "devices": [ { "id": "dev1", "uid": "ES8-UID", "name": "ES-8" } ],
  "liveDevice": { "uid": "CL-UID", "name": "Clarett 8Pre", "channel": 1 },
  "modules": [
    { "id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4] },
    { "id": "es3", "type": "es3", "label": "ES-3", "device": "dev1", "outs": [9,10,11,12,13,14,15,16] },
    { "id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4 },
    { "id": "esx8gt", "type": "esx8gt", "label": "ESX-8GT", "host": "es5", "header": 2 },
    { "id": "esx8cv", "type": "esx8cv", "label": "ESX-8CV", "host": "es5", "header": 3, "range": "wide" }
  ],
  "outputTrims": { "es8.out1": { "scale": 1.005, "offset": 0.0005 }, "es3.out2": { "scale": 0.99, "offset": 0 } },
  "deviceTrimMs": { "dev1": 0.4 },
  "future": [1, 2]
})";

StudioConfig parse(const std::string& text) {
  std::string err;
  const auto c = studioConfigFromJson(text, err);
  REQUIRE_MESSAGE(c.has_value(), err);
  return *c;
}

// M7 Task 18: setStudioEs5 went with the Device page's ES-5 switch; the tests that used it to edit a studio add or remove
// the ES-5 on es8 pair 4 (and the expanders on its headers) by hand, as the Hardware page's draft does.
void editEs5(StudioConfig& c, bool on) {
  auto& mods = c.studio.modules;
  const auto it = std::find_if(mods.begin(), mods.end(), [](const StudioModule& m) { return m.type == ModuleType::Es5 && m.host == "es8"; });
  if (on && it == mods.end()) {
    StudioModule es5;
    es5.id = freeModuleId(c.studio, ModuleType::Es5);
    es5.type = ModuleType::Es5;
    es5.label = "ES-5";
    es5.host = "es8";
    es5.pair = kDefaultEs5Pair;
    mods.push_back(es5);
  } else if (!on && it != mods.end()) {
    const std::string id = it->id;
    mods.erase(std::remove_if(mods.begin(), mods.end(), [&](const StudioModule& m) { return m.id == id || m.host == id; }), mods.end());
  }
}

}  // namespace

TEST_CASE("config v3: a v2 file migrates to es8 and es5 (design §5.2)") {
  int fv = 0;
  std::string err;
  const auto c = studioConfigFromJson(R"({"version":2,"deviceName":"Clarett","es8OutDeviceChannels":[11,12,13,14,15,16,17,18],
    "es5Enabled":true,"es8OutScale":[1.01,1,1,1,1,1,1,1],"es8OutOffset":[0,0,0,0,0,0,0,-0.002],"es8InDeviceChannels":[13,0,15,16],
    "inputTrims":[{"deviceUid":"CL-UID","input":2,"gain":10.1,"offset":0.01,"reference":"es8.out2"}]})", err, &fv);
  REQUIRE(c.has_value());
  CHECK(fv == 2);
  CHECK(c->origin == StudioOrigin::Migrated);
  CHECK(c->studioRefused == "");
  CHECK(studioError(c->studio) == "");
  REQUIRE(c->studio.modules.size() == 2);
  CHECK(c->studio.devices[0].name == "Clarett");
  CHECK(c->studio.modules[0].ins == std::vector<int>{13, 0, 15, 16});
  CHECK(c->studio.modules[1].id == "es5");
  CHECK(c->outputTrims.size() == 2);
  CHECK(c->outputTrims.at("es8.out1").scale == 1.01);
  CHECK(c->outputTrims.at("es8.out8").offset == -0.002);
  REQUIRE(c->inputTrims.size() == 1);
  CHECK(c->inputTrims[0].inputPort == "es8.in2");
  CHECK(c->inputTrims[0].input == 2);
  // ES-5 off, odd maps, a v1 file without a version.
  const StudioConfig off = parse(R"({"deviceName":"MOTU","es8OutDeviceChannels":[3,4,5,6,7,8,9,10],"es5Enabled":false})");
  CHECK(off.origin == StudioOrigin::Migrated);
  CHECK(off.version == 2);
  REQUIRE(off.studio.modules.size() == 1);
  CHECK(off.studio.modules[0].outs == std::vector<int>{3, 4, 5, 6, 7, 8, 9, 10});
  CHECK(off.outputTrims.empty());
  // Phase B: a v2 file is written as v3, its studio the migrated one, none of v2's device keys (design §5.3).
  const json back = json::parse(toJson(off));
  CHECK(back["version"] == kConfigVersion);   // Phase H: every save writes version 4
  REQUIRE(back["modules"].size() == 1);
  CHECK(back["devices"][0]["name"] == "MOTU");
  CHECK(back["modules"][0]["outs"] == json::array({3, 4, 5, 6, 7, 8, 9, 10}));
  CHECK_FALSE(back.contains("deviceName"));
  CHECK_FALSE(back.contains("es5Enabled"));
}

TEST_CASE("config v3: an explicit studio is read, validated and its v2 view follows it") {
  const StudioConfig c = parse(kTopologyA);
  CHECK(c.origin == StudioOrigin::Explicit);
  CHECK(c.studioRefused == "");
  CHECK(c.version == 3);
  REQUIRE(c.studio.modules.size() == 5);
  CHECK(c.studio.modules[0].link == Es8Link::Usb);
  CHECK(c.studio.modules[4].range == CvRange::Wide);
  CHECK(c.studio.liveDevice.name == "Clarett 8Pre");
  CHECK(c.outputTrims.at("es3.out2").scale == 0.99);
  CHECK(c.deviceTrimMs.at("dev1") == 0.4);
  CHECK(c.trimMs == 0.5);
  // The v2 view (v2View, in memory only): the ES-8's channels on the device the ES-8 module names.
  CHECK(c.deviceName == "ES-8");
  CHECK(c.es8OutDeviceChannels == std::array<int, 8>{1, 2, 3, 4, 5, 6, 7, 8});
  CHECK(c.es5Enabled);
  CHECK(c.es8OutScale[0] == 1.005);
}

TEST_CASE("config v3: liveDevice defaults to es8's device") {
  json j = json::parse(kTopologyA);
  j.erase("liveDevice");
  const StudioConfig c = parse(j.dump());
  CHECK(c.studio.liveDevice.uid == "ES8-UID");
  CHECK(c.studio.liveDevice.channel == 1);
}

TEST_CASE("config v3: an invalid studio is refused, never replaced (design §5.2)") {
  json j = json::parse(kTopologyA);
  j["modules"][1]["outs"][0] = 3;   // the ES-3 onto ES-8 out 3's channel
  StudioConfig c = parse(j.dump());
  CHECK(c.origin == StudioOrigin::Explicit);
  CHECK(c.studioRefused == "device output 3 is mapped twice (ES-8 out 3 and ES-3 out 1)");
  CHECK(c.studio.modules.size() == 5);   // kept as read: the Hardware page shows it
  j = json::parse(kTopologyA);
  j["modules"][1]["type"] = "esx8md";
  c = parse(j.dump());
  CHECK(c.studioRefused == "modules[1]: unknown type 'esx8md'");
  j = json::parse(kTopologyA);
  j["modules"][0]["outs"] = "1-8";
  c = parse(j.dump());
  CHECK(c.studioRefused == "modules[0]: \"outs\" is not an array");
  j = json::parse(kTopologyA);
  j["devices"] = json::object();
  c = parse(j.dump());
  CHECK(c.studioRefused == "\"devices\" is not an array");
  CHECK(c.deviceName == "Clarett");   // a refused studio has no v2 view: the defaults (the file carries no v2 keys)
}

TEST_CASE("config v3: version 3 without modules reads as v2 (design §5.2)") {
  json j = json::parse(kTopologyA);
  for (const char* k : {"devices", "liveDevice", "modules", "outputTrims", "deviceTrimMs", "future"}) j.erase(k);
  j["deviceName"] = "ES-8";
  j["es8OutDeviceChannels"] = {1, 2, 3, 4, 5, 6, 7, 8};
  const StudioConfig c = parse(j.dump());
  CHECK(c.origin == StudioOrigin::Migrated);   // an older build rewrote it: no special recovery (owner 2026-11-09)
  CHECK(c.studioRefused == "");
  REQUIRE(c.studio.modules.size() == 2);   // synthesised from the v2 keys an older build kept
  CHECK(c.studio.devices[0].name == "ES-8");
  CHECK(c.studio.devices[0].uid == "");
  CHECK(c.studio.modules[0].link == Es8Link::Usb);   // v0.1 played on the ES-8 itself (F7)
}

TEST_CASE("config v3: round trip of an explicit studio") {
  StudioConfig c = parse(kTopologyA);
  InputTrim es9;
  es9.deviceUid = "ES8-UID";
  es9.inputPort = "es8.in3";
  es9.gain = 10.2;
  REQUIRE(putInputTrim(c, es9));
  InputTrim other;
  other.deviceUid = "ES9-UID";
  other.input = 0;
  other.inputPort = "es9.in11";
  other.gain = 9.9;
  REQUIRE(putInputTrim(c, other));
  CHECK(c.inputTrims[0].input == 3);   // filled from the es8 port name
  CHECK(c.inputTrims[1].input == 0);
  const std::string text = toJson(c);
  const json j = json::parse(text);
  CHECK(j["version"] == kConfigVersion);
  CHECK(j["modules"].size() == 5);
  for (const char* k : {"deviceName", "es8OutDeviceChannels", "es5Enabled", "es8OutScale", "es8OutOffset", "es8InDeviceChannels"})
    CHECK_FALSE(j.contains(k));   // no legacy projection (design §5.3)
  CHECK(j["modules"][2] == json{{"id", "es5"}, {"type", "es5"}, {"label", "ES-5"}, {"host", "es8"}, {"pair", 4}});
  CHECK(j["inputTrims"][0]["input"] == 3);
  CHECK(j["inputTrims"][0]["inputPort"] == "es8.in3");
  CHECK_FALSE(j["inputTrims"][1].contains("input"));   // only es8.in1..4 carry the number
  CHECK(j["inputTrims"][1]["inputPort"] == "es9.in11");
  const StudioConfig back = parse(text);
  CHECK(back.origin == StudioOrigin::Explicit);
  CHECK(back.studioRefused == "");
  REQUIRE(back.studio.modules.size() == c.studio.modules.size());
  for (size_t i = 0; i < back.studio.modules.size(); ++i) {
    const StudioModule &a = back.studio.modules[i], &b = c.studio.modules[i];
    CHECK(a.id == b.id);
    CHECK(a.type == b.type);
    CHECK(a.label == b.label);
    CHECK(a.device == b.device);
    CHECK(a.link == b.link);
    CHECK(a.outs == b.outs);
    CHECK(a.ins == b.ins);
    CHECK(a.host == b.host);
    CHECK(a.pair == b.pair);
    CHECK(a.header == b.header);
    CHECK(a.range == b.range);
  }
  CHECK(back.outputTrims.size() == 2);
  CHECK(back.deviceTrimMs.at("dev1") == 0.4);
  REQUIRE(back.inputTrims.size() == 2);
  CHECK(findInputTrim(back, "ES9-UID", std::string("es9.in11"))->gain == 9.9);
  CHECK(findInputTrim(back, "ES8-UID", 3)->gain == 10.2);
  CHECK(findInputTrim(back, "ES9-UID", 0) == nullptr);
}

TEST_CASE("config v3: a generic interface and an NTX-8CV: volts, the DC flag, strict reading, input trims by port volts") {
  json j = json::parse(kTopologyA);
  j["devices"].push_back({{"id", "dev2"}, {"uid", "MOTU-UID"}, {"name", "UltraLite-mk5"}});
  j["devices"].push_back({{"id", "dev3"}, {"uid", "NTX-UID"}, {"name", "NTX-8CV"}});
  j["modules"].push_back(json::parse(R"({ "id": "generic", "type": "generic", "label": "MOTU UltraLite", "device": "dev2",
    "outs": [3,4,5,6,7,8,9,10], "ins": [1,2], "outVolts": 8.5, "inVolts": 5, "inDc": true })"));
  j["modules"].push_back(json::parse(R"({ "id": "ntx8cv", "type": "ntx8cv", "label": "NTX-8CV", "device": "dev3",
    "outs": [1,2,3,4,5,6,7,8] })"));
  StudioConfig c = parse(j.dump());
  CHECK(c.studioRefused == "");
  REQUIRE(c.studio.modules.size() == 7);
  const StudioModule& g = c.studio.modules[5];
  CHECK(g.type == ModuleType::Generic);
  CHECK(g.outVolts == 8.5);
  CHECK(g.inVolts == 5.0);
  CHECK(g.inDc);
  CHECK(c.studio.modules[6].type == ModuleType::Ntx8Cv);
  // Written for a generic interface only; volts not given are null.
  c.studio.modules[5].inVolts = 0.0;
  c.studio.modules[5].ins.clear();
  c.studio.modules[5].inDc = false;
  json w = json::parse(toJson(c));
  CHECK(w["modules"][5]["outVolts"] == 8.5);
  CHECK(w["modules"][5]["inVolts"].is_null());
  CHECK(w["modules"][5]["inDc"] == false);
  CHECK_FALSE(w["modules"][0].contains("outVolts"));
  CHECK_FALSE(w["modules"][6].contains("inDc"));
  const StudioConfig back = parse(w.dump());
  CHECK(back.studioRefused == "");
  CHECK(back.studio.modules[5].outVolts == 8.5);
  CHECK(back.studio.modules[5].inVolts == 0.0);
  CHECK_FALSE(back.studio.modules[5].inDc);
  // Strict: a key of the wrong type refuses; a value out of range is studioError's text.
  json bad = j;
  bad["modules"][5]["outVolts"] = "8.5";
  CHECK(parse(bad.dump()).studioRefused == "modules[5]: \"outVolts\" is not a number");
  bad = j;
  bad["modules"][5]["inDc"] = 1;
  CHECK(parse(bad.dump()).studioRefused == "modules[5]: \"inDc\" is not a boolean");
  bad = j;
  bad["modules"][5]["outVolts"] = nullptr;
  CHECK(parse(bad.dump()).studioRefused == "MOTU UltraLite: its outputs need volts at full scale from 1 to 20");
  bad = j;
  bad["modules"][0]["outVolts"] = 10;
  CHECK(parse(bad.dump()).studioRefused == "modules[0]: \"outVolts\" is an interface's only");   // by presence (review fix A4)
  // Input trims: a new trim must fit its port (its volts / 2 .. x 2, putInputTrim); a stored one is kept by (device UID,
  // port) within any input's bounds (kMinStoredGain..kMaxStoredGain), whatever the port's volts are now (Codex item 78).
  c = parse(j.dump());
  InputTrim t;
  t.deviceUid = "MOTU-UID";
  t.input = 0;
  t.inputPort = "generic.in1";
  t.gain = 5.1;   // a 5 V input
  CHECK(putInputTrim(c, t));
  t.gain = 10.5;  // beyond 2 x 5 V
  CHECK_FALSE(putInputTrim(c, t));
  t.inputPort = "es8.in1";
  t.deviceUid = "ES8-UID";
  t.gain = 3.0;   // a 10 V input: 5-20, as v0.1
  CHECK_FALSE(putInputTrim(c, t));
  CHECK(inputPortVolts(c.studio, "generic.in2") == 5.0);
  CHECK(inputPortVolts(c.studio, "generic.in3") == 10.0);   // no such jack
  CHECK(inputPortVolts(c.studio, "es9.in1") == 10.0);       // not in this studio
  CHECK(inputTrimFits(10.0, 0.0, 10.0));
  CHECK_FALSE(inputTrimFits(20.5, 0.0, 10.0));
  json kept = json::parse(toJson(c));
  kept["inputTrims"].push_back({{"deviceUid", "MOTU-UID"}, {"inputPort", "generic.in2"}, {"gain", 2.6}, {"offset", 0.0}});
  CHECK(findInputTrim(parse(kept.dump()), "MOTU-UID", std::string("generic.in2"))->gain == 2.6);
  kept["inputTrims"].push_back({{"deviceUid", "X-UID"}, {"inputPort", "generic.in1"}, {"gain", 40.5}, {"offset", 0.0}});
  kept["inputTrims"].push_back({{"deviceUid", "Y-UID"}, {"inputPort", "generic.in1"}, {"gain", 0.4}, {"offset", 0.0}});
  CHECK(findInputTrim(parse(kept.dump()), "X-UID", std::string("generic.in1")) == nullptr);   // beyond 20 V x 2: skipped
  CHECK(findInputTrim(parse(kept.dump()), "Y-UID", std::string("generic.in1")) == nullptr);   // below 1 V / 2: skipped
  // Interface A (MOTU-UID, 5 V) replaced by interface B (20 V) on the same module id: B's save and read keep A's trim,
  // which does not fit B's port (10-40); B's own trim sits beside it; with A back, A's fits again and B's stays stored.
  StudioConfig ab = parse(kept.dump());
  ab.studio.devices[1].uid = "B-UID";
  ab.studio.devices[1].name = "AudioFuse X8";
  ab.studio.modules[5].inVolts = 20.0;
  REQUIRE(studioError(ab.studio) == "");
  ab = parse(toJson(ab));
  REQUIRE(ab.studio.modules[5].inVolts == 20.0);
  const InputTrim* fromA = findInputTrim(ab, "MOTU-UID", std::string("generic.in1"));
  REQUIRE(fromA != nullptr);
  CHECK(fromA->gain == 5.1);
  CHECK_FALSE(inputTrimFits(fromA->gain, fromA->offset, inputPortVolts(ab.studio, "generic.in1")));
  CHECK(findInputTrim(ab, "MOTU-UID", std::string("generic.in2"))->gain == 2.6);
  t.deviceUid = "B-UID";
  t.inputPort = "generic.in1";
  t.gain = 20.4;
  CHECK(putInputTrim(ab, t));
  ab.studio.devices[1].uid = "MOTU-UID";
  ab.studio.devices[1].name = "UltraLite-mk5";
  ab.studio.modules[5].inVolts = 5.0;
  ab = parse(toJson(ab));
  fromA = findInputTrim(ab, "MOTU-UID", std::string("generic.in1"));
  REQUIRE(fromA != nullptr);
  CHECK(inputTrimFits(fromA->gain, fromA->offset, inputPortVolts(ab.studio, "generic.in1")));
  CHECK(findInputTrim(ab, "B-UID", std::string("generic.in1"))->gain == 20.4);
  // Removing the module keeps its trims (generic.in2 then reads 10 V, which 2.6 does not fit); re-adding it, they fit.
  StudioConfig removed = ab;
  const StudioModule generic = removed.studio.modules[5];
  removed.studio.modules.erase(removed.studio.modules.begin() + 5);
  REQUIRE(studioError(removed.studio) == "");
  removed = parse(toJson(removed));
  REQUIRE(removed.studio.modules.size() == 6);
  CHECK(inputPortVolts(removed.studio, "generic.in2") == 10.0);
  REQUIRE(findInputTrim(removed, "MOTU-UID", std::string("generic.in2")) != nullptr);
  CHECK(findInputTrim(removed, "MOTU-UID", std::string("generic.in1"))->gain == 5.1);
  CHECK(findInputTrim(removed, "B-UID", std::string("generic.in1"))->gain == 20.4);
  removed.studio.modules.push_back(generic);
  removed = parse(toJson(removed));
  CHECK(inputTrimFits(2.6, 0.0, inputPortVolts(removed.studio, "generic.in2")));
  CHECK(findInputTrim(removed, "MOTU-UID", std::string("generic.in2"))->gain == 2.6);
}

// ---- M7 phase B: the instance state's persisted references (design §5.4) -------------------------------------------

TEST_CASE("instance state v3: a v2 state's numbers read as the migrated modules' names") {
  std::string err;
  int fv = 0;
  const auto s = instanceStateFromJson(R"({"version":2,"role":"mixer",
    "voice":{"mod":{"env":[{"trigger":"input","input":3},{}]}},
    "mixer":{"outputs":[2,6],"routes":[{"id":1,"source":"es8.in2","dest":"mixer","index":6},
                                       {"id":2,"source":"lfo1","dest":"mixer","index":2}]}})", err, &fv);
  REQUIRE(s.has_value());
  CHECK(fv == 2);
  CHECK(s->version == 3);
  CHECK(s->mixer.outputPorts == std::array<PortRef, 8>{"", "es8.out2", "", "", "", "es8.out6", "", ""});
  REQUIRE(s->mixer.routes.size() == 2);
  CHECK(s->mixer.routes[0].index == 6);   // slot n holds es8.out<n>: the v2 index is the slot
  CHECK(routeInputName(s->mixer.routes[0]) == "es8.in2");
  CHECK(s->mixer.routes[1].source == uint8_t(RouteSource::Lfo1));
  CHECK(s->voice.mod.env[0].inputPort.str() == "es8.in3");
  CHECK(s->voice.mod.env[0].input == 3);
}

TEST_CASE("instance state v3: names are written with the numbers older readers take, and unresolved names are kept") {
  InstanceState s;
  s.role = Role::Mixer;
  s.clock.clockPort = "es3.out2";                     // a module this studio may not have
  s.mixer.outputPorts[0] = "es8.out5";
  s.mixer.outputPorts[2] = "es3-2.out4";
  Route a;
  a.id = 1;
  a.source = uint8_t(RouteSource::In1);
  a.input = PortName::from("es9.in11");
  a.dest = RouteDest::Mixer;
  a.index = 3;                                         // slot 3: es3-2.out4
  Route b = a;
  b.id = 2;
  b.source = uint8_t(RouteSource::Env2);
  b.input = {};
  b.index = 1;                                         // slot 1: es8.out5
  s.mixer.routes = {a, b};
  s.mixer.mod.env[1].trigger = EnvTrigger::Input;
  s.mixer.mod.env[1].inputPort = PortName::from("es9.in2");
  s.mixer.mod.env[1].input = 0;
  const json j = json::parse(toJson(s));
  CHECK(j["version"] == 3);
  CHECK(j["clock"]["clockPort"] == "es3.out2");
  CHECK(j["mixer"]["outputs"] == json::array({5}));    // v0.1 reads the ES-8 outputs alone
  CHECK(j["mixer"]["outputPorts"] == json::array({"es8.out5", nullptr, "es3-2.out4"}));
  const json& r0 = j["mixer"]["routes"][0];
  CHECK(r0["source"] == "es9.in11");
  CHECK(r0["slot"] == 3);
  CHECK(r0["output"] == "es3-2.out4");
  CHECK(r0["index"] == 0);                             // not an ES-8 output: v0.1 drops the route
  const json& r1 = j["mixer"]["routes"][1];
  CHECK(r1["index"] == 5);                             // v0.1: a route on ES-8 out 5, which its outputs claim
  CHECK(r1["output"] == "es8.out5");
  CHECK(j["mixer"]["mod"]["env"][1]["inputPort"] == "es9.in2");
  CHECK_FALSE(j["mixer"]["mod"]["env"][1].contains("input"));
  std::string err;
  const auto back = instanceStateFromJson(j.dump(), err);
  REQUIRE(back.has_value());
  CHECK(back->clock.clockPort == "es3.out2");
  CHECK(back->mixer.outputPorts[2] == "es3-2.out4");
  REQUIRE(back->mixer.routes.size() == 2);
  CHECK(back->mixer.routes[0].index == 3);
  CHECK(routeInputName(back->mixer.routes[0]) == "es9.in11");
  CHECK(back->mixer.routes[1].index == 1);
  CHECK(back->mixer.mod.env[1].inputPort.str() == "es9.in2");
  CHECK(back->mixer.mod.env[1].input == 0);
  // What reads: an unresolved input reads nothing (V01PortResolver knows es8.in1..4 only).
  CHECK(inputsReadBy(back->mixer.routes, back->mixer.mod, v01Ports()) == 0);
  Route c = a;
  c.input = PortName::from("es8.in4");
  CHECK(inputsReadBy({c}, ModSettings{}, v01Ports()) == 0b1000);
}

TEST_CASE("instance state v3: a Mixer slot is found by its output's name when the slot key is missing") {
  std::string err;
  const auto s = instanceStateFromJson(R"({"role":"mixer","mixer":{"outputPorts":["es3.out1","es3.out1","es8.out2"],
    "routes":[{"id":1,"source":"lfo1","dest":"mixer","index":0,"output":"es8.out2"}]}})", err);
  REQUIRE(s.has_value());
  CHECK(s->mixer.outputPorts[1] == "");               // one output in one slot
  REQUIRE(s->mixer.routes.size() == 1);
  CHECK(s->mixer.routes[0].index == 3);
}

// ---- review fix batch A ---------------------------------------------------------------------------------------------

TEST_CASE("config v3 review fixes: a refused studio keeps its keys as read (Codex A1)") {
  json j = json::parse(kTopologyA);
  j["modules"][1]["type"] = "esx8md";   // the typed studio stops at modules[1]
  StudioConfig c = parse(j.dump());
  CHECK(c.studioRefused == "modules[1]: unknown type 'esx8md'");
  REQUIRE_FALSE(c.studioAsRead.empty());
  const json kept = json::parse(c.studioAsRead);
  CHECK(kept["modules"].size() == 5);                       // the offending module and every one after it
  CHECK(kept["modules"][1]["type"] == "esx8md");
  CHECK(kept["liveDevice"]["name"] == "Clarett 8Pre");
  CHECK(kept["devices"][0]["uid"] == "ES8-UID");
  CHECK(json::parse(toJson(c)).value("version", 0) == kConfigVersion);   // never written (save refuses it), but serialisable
  // A studioError refusal: the typed studio is complete, nothing more to keep.
  j = json::parse(kTopologyA);
  j["modules"][1]["outs"][0] = 3;
  c = parse(j.dump());
  CHECK_FALSE(c.studioRefused.empty());
  CHECK(c.studioAsRead.empty());
}

TEST_CASE("config v3 review fixes: explicit empty or misplaced keys refuse, absent ones take their defaults (Codex A2, A4)") {
  const auto refusal = [](const char* key, json value, int module) {
    json j = json::parse(kTopologyA);
    j["modules"][module][key] = value;
    return parse(j.dump()).studioRefused;
  };
  CHECK(refusal("label", "", 1) == "module es3: the label needs 1 to 24 characters");
  CHECK(refusal("link", "", 0) == "modules[0]: \"link\" must be \"usb\" or \"adat\"");
  CHECK(refusal("range", "", 4) == "modules[4]: \"range\" must be \"calibrated\" or \"wide\"");
  CHECK(refusal("inDc", false, 0) == "modules[0]: \"inDc\" is an interface's only");
  CHECK(refusal("outVolts", nullptr, 1) == "modules[1]: \"outVolts\" is an interface's only");
  CHECK(refusal("inVolts", 10.0, 0) == "modules[0]: \"inVolts\" is an interface's only");
  CHECK(refusal("link", "usb", 1) == "modules[1]: \"link\" is an ES-8's only");
  CHECK(refusal("range", "calibrated", 3) == "modules[3]: \"range\" is an ESX-8CV's only");
  CHECK(refusal("es7", false, 1) == "modules[1]: \"es7\" is an ES-6's only");
  json j = json::parse(kTopologyA);
  j["modules"][1].erase("label");
  j["modules"][4].erase("range");
  StudioConfig c = parse(j.dump());
  CHECK(c.studioRefused == "");
  CHECK(c.studio.modules[1].label == "ES-3");
  CHECK(c.studio.modules[4].range == CvRange::Calibrated);
}

TEST_CASE("config v3 review fixes: an ES-5's pair and data channels default when left out (Opus Phase A #2)") {
  json j = json::parse(kTopologyA);
  j["modules"][2].erase("pair");
  StudioConfig c = parse(j.dump());
  CHECK(c.studioRefused == "");
  CHECK(c.studio.modules[2].pair == 4);
  j["modules"][2]["pair"] = 0;   // an explicit 0 stays a refusal
  CHECK(parse(j.dump()).studioRefused == "ES-5: the pair must be 1 to 4");
  json n = json::parse(R"({"version": 3,
    "devices": [ { "id": "dev1", "uid": "ES9-UID", "name": "ES-9" } ],
    "modules": [ { "id": "es9", "type": "es9", "label": "ES-9", "device": "dev1", "outs": [9,10,11,12,13,14,15,16],
                   "ins": [1,2,3,4,5,6,7,8,9,10,11,12,13,14] },
                 { "id": "es5", "type": "es5", "label": "ES-5", "host": "es9" } ] })");
  c = parse(n.dump());
  CHECK(c.studioRefused == "");
  CHECK(c.studio.modules[1].dataChannels == std::vector<int>{7, 8});
  CHECK(c.studio.modules[1].pair == 0);
}

TEST_CASE("config v3 review fixes: \"modules\" under a version below 3 is refused, above the cap it is explicit (Opus Phase A #1)") {
  json j = json::parse(kTopologyA);
  for (json v : {json(nullptr), json(2), json(3.0), json("3")}) {
    if (v.is_null()) j.erase("version");
    else j["version"] = v;
    const StudioConfig c = parse(j.dump());
    CHECK(c.origin == StudioOrigin::Explicit);
    CHECK(c.studioRefused == "\"modules\" needs \"version\" 3 or later");
    CHECK_FALSE(c.studioAsRead.empty());
  }
  j["version"] = 1001;
  const StudioConfig c = parse(j.dump());
  CHECK(c.origin == StudioOrigin::Explicit);
  CHECK(c.studioRefused == "");
  CHECK(c.studio.modules.size() == 5);
}

TEST_CASE("config v3 review fixes: the start check and the edit refusal (Opus Task 6 #1, Tasks 7-9 #1; batch B #1)") {
  // v0.1 started on a device with fewer inputs than es8InDeviceChannels name. Batch B: one rule for every studio,
  // migrated or explicit (so it survives a save and a reload): an input channel beyond the present device's inputs is
  // not delivered (M4's input decision says why), never a refusal; outputs beyond the device refuse, as in v0.1.
  StudioConfig m;   // the v2 defaults: Clarett, outs 11-18, ins 13-16, the ES-5 on
  CHECK(studioError(m.studio, {DeviceFacts{"dev1", "U", 20, 14, 0.0}}) == "");
  CHECK(studioError(m.studio, {DeviceFacts{"dev1", "U", 20, 0, 0.0}}) == "");
  CHECK(studioError(m.studio, {DeviceFacts{"dev1", "U", 16, 0, 0.0}}) ==
        "ES-8 out 7 is mapped to device output 17, but the device has 16 outputs");
  StudioConfig x = parse(kTopologyA);
  CHECK(studioError(x.studio, {DeviceFacts{"dev1", "ES8-UID", 16, 12, 0.0}}) == "");
  CHECK(studioError(x.studio, {DeviceFacts{"dev1", "ES8-UID", 16, 2, 0.0}}) == "");
  // The regression (Codex batch B #1): a v2 ES-8 on USB with the default inputs 13-16 on its 12-input device, saved
  // (v3, explicit from then on) and read back, still starts.
  const StudioConfig v2 = parse(R"({"version":2,"deviceName":"ES-8","es8OutDeviceChannels":[1,2,3,4,5,6,7,8],"es5Enabled":true})");
  const DeviceFacts es8{"dev1", "ES8-UID", 16, 12, 0.0};
  REQUIRE(v2.origin == StudioOrigin::Migrated);
  CHECK(studioError(v2.studio, {es8}) == "");
  StudioConfig saved = v2;
  saved.trimMs = 1.0;
  const StudioConfig back = parse(toJson(saved));
  CHECK(back.origin == StudioOrigin::Explicit);
  CHECK(back.studioRefused == "");
  CHECK(back.studio.modules[0].ins == std::vector<int>{13, 14, 15, 16});
  CHECK(studioError(back.studio, {es8}) == "");
  // Edits: an explicit studio's refusal is recomputed; a refusal the reader made otherwise stays; a migrated never.
  json j = json::parse(kTopologyA);
  j["modules"][0]["outs"][6] = 0;   // es8 out 7 unmapped
  j["modules"].erase(j["modules"].begin() + 2, j["modules"].end());   // no ES-5, no expanders
  StudioConfig e = parse(j.dump());
  REQUIRE(e.studioRefused == "");
  editEs5(e, true);
  CHECK(studioEditRefusal(e) == "ES-5: its data output (ES-8 out 7) is not mapped");
  editEs5(e, false);
  CHECK(studioEditRefusal(e) == "");
  j = json::parse(kTopologyA);
  j["modules"][1]["type"] = "esx8md";
  StudioConfig r = parse(j.dump());
  editEs5(r, false);
  CHECK(studioEditRefusal(r) == "modules[1]: unknown type 'esx8md'");
  StudioConfig dup;
  dup.es8OutDeviceChannels = {{11, 11, 13, 14, 15, 16, 17, 18}};
  syncMigratedStudio(dup);
  CHECK_FALSE(studioError(dup.studio).empty());
  CHECK(studioEditRefusal(dup) == "");
}

// M7 Task 18: "picking the device again relinks" (Opus Tasks 7-9 #4) went with setStudioDeviceName: the Hardware page's
// Replace sets a device's UID and name explicitly (HardwareDraft.replaceDevice).

TEST_CASE("instance state v3 review fixes: an envelope without an input stays without one (Opus Tasks 4-5 #2)") {
  InstanceState s;
  s.role = Role::Cv;
  s.cv.mod.env[0].trigger = EnvTrigger::Input;
  s.cv.mod.env[0].input = 0;
  s.cv.mod.env[0].inputPort = PortName{};
  const json j = json::parse(toJson(s));
  CHECK(j["cv"]["mod"]["env"][0]["inputPort"].is_null());
  std::string err;
  const auto back = instanceStateFromJson(j.dump(), err);
  REQUIRE(back.has_value());
  CHECK(back->cv.mod.env[0].input == 0);
  CHECK(envInputName(back->cv.mod.env[0]) == "");
  json k = j;
  k["cv"]["mod"]["env"][0]["inputPort"] = "abcdefghijklmnop.in3";   // a name too long to keep: reads low, not es8.in1
  const auto longName = instanceStateFromJson(k.dump(), err);
  REQUIRE(longName.has_value());
  CHECK(longName->cv.mod.env[0].input == 0);
  CHECK(envInputName(longName->cv.mod.env[0]) == "");
  k["cv"]["mod"]["env"][0].erase("inputPort");
  k["cv"]["mod"]["env"][0]["input"] = 2;   // an M6 state: the number
  CHECK(envInputName(instanceStateFromJson(k.dump(), err)->cv.mod.env[0]) == "es8.in2");
}

TEST_CASE("config v3: the editor's output trims edit the studio (phase B; Task 18: the device and ES-5 edits went)") {
  // A migrated studio follows its v2 fields.
  StudioConfig m;
  setStudioOutputTrim(m, "es8.out2", 1.5, -0.01);   // the scale clamps to 1.1
  CHECK(m.studio.devices[0].name == "Clarett");
  CHECK(m.studio.modules.size() == 2);
  CHECK(m.es8OutScale[1] == doctest::Approx(1.1));
  CHECK(m.outputTrims.at("es8.out2").offset == doctest::Approx(-0.01));
  // An explicit studio: the trims change, the v2 view follows (v2View).
  StudioConfig x = parse(kTopologyA);
  x.studio.devices[0].uid = "ES8-UID";
  setStudioOutputTrim(x, "es3.out2", 1.0, 0.0);      // the identity removes the entry
  CHECK(x.outputTrims.count("es3.out2") == 0);
  setStudioOutputTrim(x, "es8.out1", 0.95, 0.002);
  CHECK(x.es8OutScale[0] == doctest::Approx(0.95));
  // A UID the bridge recorded stays while the name does not change (syncMigratedStudio).
  StudioConfig u;
  u.studio.devices[0].uid = "CL-UID";
  syncMigratedStudio(u);
  CHECK(u.studio.devices[0].uid == "CL-UID");
}

TEST_CASE("config v3: device ids are never handed out twice in a file (review round 1: nextDeviceId)") {
  StudioConfig c = parse(kTopologyA);
  CHECK(c.studio.nextDeviceId == 2);   // missing: one past the highest
  c.studio.devices.push_back(StudioDevice{freeDeviceId(c.studio), "ES9-UID", "ES-9"});
  CHECK(c.studio.devices.back().id == "dev2");
  StudioConfig back = parse(toJson(c));
  CHECK(json::parse(toJson(c))["nextDeviceId"] == 3);
  CHECK(back.studio.nextDeviceId == 3);
  back.studio.devices.pop_back();   // dev2 removed: its id stays burned across a save and a reload
  const Studio before = back.studio;
  StudioConfig again = parse(toJson(back));
  CHECK(again.studio.nextDeviceId == 3);
  CHECK(freeDeviceId(again.studio) == "dev3");
  // An apply whose draft forgot the mark keeps the previous one (the Hardware page's setStudio).
  Studio draft = again.studio;
  draft.nextDeviceId = 0;
  CHECK(deviceIdMark(draft, &before) == 3);
  // A migrated studio has dev1 only; an invalid mark reads as one past the highest.
  CHECK(migratedStudio(LegacyKeys{}).nextDeviceId == 2);
  json j = json::parse(kTopologyA);
  j["nextDeviceId"] = "x";
  CHECK(parse(j.dump()).studio.nextDeviceId == 2);
  // Review round 2: dev999 handed out and removed: the mark is the exhaustion sentinel, never dev999 again.
  StudioConfig full = parse(kTopologyA);
  full.studio.devices.push_back(StudioDevice{"dev999", "X-UID", "X"});
  CHECK(freeDeviceId(full.studio) == "");
  StudioConfig lastAdded = parse(kTopologyA);
  lastAdded.studio.devices.push_back(StudioDevice{"dev999", "X-UID", "X"});
  StudioConfig removed = parse(toJson(lastAdded));
  CHECK(removed.studio.nextDeviceId == kDeviceIdsExhausted);
  removed.studio.devices.pop_back();
  StudioConfig reloaded = parse(toJson(removed));
  CHECK(reloaded.studio.nextDeviceId == kDeviceIdsExhausted);
  CHECK(freeDeviceId(reloaded.studio) == "");
}

TEST_CASE("M7 snapshot 7: studioJson and studioFromJson round-trip a studio; the strict reader refuses") {
  LegacyKeys k;
  Studio s = migratedStudio(k);
  s.devices[0].uid = "es8-uid";
  s.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 3};
  const std::string text = studioJson(s);
  std::string error;
  const std::optional<Studio> back = studioFromJson(text, error);
  REQUIRE(back);
  CHECK(studioJson(*back) == text);
  CHECK(back->liveDevice.channel == 3);
  CHECK(back->modules.size() == s.modules.size());
  CHECK_FALSE(studioFromJson("[1]", error));
  CHECK(error == "not an object");
  CHECK_FALSE(studioFromJson("{\"devices\":[],\"modules\":[{\"id\":\"x\",\"type\":\"es99\"}]}", error));
  CHECK_FALSE(error.empty());
}

TEST_CASE("review round 1: the Hardware page's \"Same as ES-8\" omits liveDevice: it reads as es8's device and passes") {
  // The payload HardwareDraft.json() sends for an empty Live-device choice (Task 18): no "liveDevice" key at all.
  const char* payload = R"({"devices":[{"id":"dev1","name":"ES-8","uid":"es8-uid"}],"modules":[
    {"device":"dev1","id":"es8","ins":[1,2,3,4],"label":"ES-8","link":"usb","outs":[1,2,3,4,5,6,7,8],"type":"es8"}],
    "nextDeviceId":2})";
  std::string error;
  const std::optional<Studio> s = studioFromJson(payload, error);
  REQUIRE_MESSAGE(s, error);
  CHECK(s->liveDevice.uid == "es8-uid");
  CHECK(s->liveDevice.name == "ES-8");
  CHECK(s->liveDevice.channel == 1);
  CHECK(studioError(*s) == "");
  CHECK(json::parse(studioJson(*s))["nextDeviceId"] == 2);
  // An explicit empty record is what studioError refuses (the draft never sends one).
  Studio empty = *s;
  empty.liveDevice = LiveDevice{"", "", 1};
  CHECK(studioError(empty) == "Live's device has neither a UID nor a name");
}

TEST_CASE("Task 15b: deviceBufferFrames, per studio device id, read leniently, written when non-empty, kept by a save") {
  using Frames = std::map<std::string, uint32_t>;
  json j = json::parse(kTopologyA);
  j["devices"].push_back({{"id", "dev2"}, {"uid", "MOTU-UID"}, {"name", "UltraLite-mk5"}});
  j["deviceBufferFrames"] = json::parse(R"({ "dev1": 128, "dev2": 4096, "dev9": 64 })");   // dev9: no such device
  StudioConfig c = parse(j.dump());
  CHECK(c.studioRefused == "");
  CHECK(c.deviceBufferFrames == Frames{{"dev1", 128}, {"dev2", 4096}});
  // Anything but an integer 16-4096 for a device the studio has is ignored, entry by entry.
  for (const char* bad : {"15", "4097", "0", "-64", "128.0", "128.5", "\"128\"", "null", "true", "[128]", "1e3", "18446744073709551615"}) {
    j["deviceBufferFrames"] = json::parse(std::string(R"({ "dev1": )") + bad + R"(, "dev2": 16 })");
    c = parse(j.dump());
    CHECK_MESSAGE((c.deviceBufferFrames == Frames{{"dev2", 16}}), bad);
  }
  j["deviceBufferFrames"] = json::array({128});   // not an object: nothing
  CHECK(parse(j.dump()).deviceBufferFrames.empty());
  j.erase("deviceBufferFrames");                  // absent: nothing (each device left as it is)
  c = parse(j.dump());
  CHECK(c.deviceBufferFrames.empty());
  CHECK_FALSE(json::parse(toJson(c)).contains("deviceBufferFrames"));   // written only when non-empty
  // Written, and kept by every save (the writer is toJson); the deviceTrimMs beside it is untouched.
  c.deviceBufferFrames["dev1"] = 64;
  const json out = json::parse(toJson(c));
  CHECK(out["deviceBufferFrames"] == json{{"dev1", 64}});
  CHECK(out["deviceTrimMs"] == json{{"dev1", 0.4}});
  const StudioConfig back = parse(out.dump());
  CHECK(back.deviceBufferFrames == Frames{{"dev1", 64}});
  CHECK(parse(toJson(back)).deviceBufferFrames == back.deviceBufferFrames);
  // A v2 file (the migrated studio's dev1) reads the key the same way; the migration itself adds none.
  const StudioConfig v2 = parse(R"({"version":2,"deviceName":"ES-8","deviceBufferFrames":{"dev1":128,"dev2":128}})");
  CHECK(v2.origin == StudioOrigin::Migrated);
  CHECK(v2.deviceBufferFrames == Frames{{"dev1", 128}});
  CHECK(parse(R"({"version":2,"deviceName":"ES-8"})").deviceBufferFrames.empty());
}

TEST_CASE("Task 18 Step 2b (v9.12): the v2 file M6's Device page left: an ES-8 on USB with the Clarett's ADAT map") {
  // M6 saved deviceName "ES-8" with the Clarett's channel map: it reads as written (no repair on load).
  const char* m6 = R"({"version":2,"deviceName":"ES-8","es8OutDeviceChannels":[11,12,13,14,15,16,17,18],"es8InDeviceChannels":[13,14,15,16],"es5Enabled":true,"es8OutScale":[1.02,1,1,1,1,1,1,1]})";
  const StudioConfig c = parse(m6);
  REQUIRE(c.origin == StudioOrigin::Migrated);
  REQUIRE(c.studio.modules.size() == 2);
  const StudioModule& es8 = c.studio.modules[0];
  CHECK(es8.id == "es8");
  CHECK(es8.link == Es8Link::Usb);
  CHECK(es8.outs == std::vector<int>{11, 12, 13, 14, 15, 16, 17, 18});
  CHECK(es8.ins == std::vector<int>{13, 14, 15, 16});
  CHECK(c.studio.modules[1].id == "es5");
  CHECK(c.studio.modules[1].pair == 4);
  REQUIRE(c.outputTrims.count("es8.out1") == 1);
  CHECK(c.outputTrims.at("es8.out1").scale == doctest::Approx(1.02));
  // A save writes it as read (explicit from then on).
  const StudioConfig back = parse(toJson(c));
  CHECK(back.origin == StudioOrigin::Explicit);
  CHECK(back.studio.modules[0].outs == es8.outs);
  CHECK(back.studio.modules[0].ins == es8.ins);
  // On a plain ES-8 over USB (16 out, 12 in) the start refuses it with the cause and the remedy.
  const DeviceFacts plain{"dev1", "ES8-UID", 16, 12, 0.0};
  const std::string text = "ES-8 over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's "
                           "ADAT ones (outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels";
  CHECK(studioError(c.studio, {plain}) == text);
  CHECK(studioError(back.studio, {plain}) == text);
  // Not M6's map (ins 1-4): the range text as before.
  Studio ins14 = c.studio;
  ins14.modules[0].ins = {1, 2, 3, 4};
  CHECK(studioError(ins14, {plain}) == "ES-8 out 7 is mapped to device output 17, but the device has 16 outputs");
  // The counterexample: an aggregate named like an ES-8 with the Clarett's channels first keeps its map and starts.
  const StudioConfig agg = parse(R"({"version":2,"deviceName":"ES-8 + Clarett"})");
  CHECK(agg.studio.modules[0].link == Es8Link::Usb);
  CHECK(agg.studio.modules[0].outs == std::vector<int>{11, 12, 13, 14, 15, 16, 17, 18});
  CHECK(agg.studio.modules[0].ins == std::vector<int>{13, 14, 15, 16});
  const DeviceFacts aggregate{"dev1", "AGG-UID", 36, 32, 0.0};
  CHECK(studioError(agg.studio, {aggregate}) == "");
  CHECK(studioError(parse(toJson(agg)).studio, {aggregate}) == "");
  // The Clarett itself keeps ADAT on 11-18 and starts on 20/20.
  const StudioConfig clarett = parse(R"({"version":2,"deviceName":"Clarett 8Pre"})");
  CHECK(clarett.studio.modules[0].link == Es8Link::Adat);
  CHECK(clarett.studio.modules[0].outs == std::vector<int>{11, 12, 13, 14, 15, 16, 17, 18});
  CHECK(studioError(clarett.studio, {DeviceFacts{"dev1", "CL-UID", 20, 20, 0.0}}) == "");
  // The batch B case (outs 1-8, ins left at 13-16) is unchanged: it starts.
  const StudioConfig batchB = parse(R"({"version":2,"deviceName":"ES-8","es8OutDeviceChannels":[1,2,3,4,5,6,7,8],"es5Enabled":true})");
  CHECK(studioError(batchB.studio, {plain}) == "");
}

// M7 Task 22: the HIL rig's frozen fixtures of the file M6's Device page left (scripts/hil/fixtures): read as written,
// refused on the plain ES-8's facts with the text in config-v2-m6-es8.refusal.txt (the same string as Step 2b's case,
// inlined here), the repair draft's studio starting there; the aggregate named like an ES-8 starts on its own counts.
TEST_CASE("Task 22: the HIL fixtures of M6's file: its refusal, the repair's studio, the aggregate") {
  const std::filesystem::path dir =
      std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "scripts" / "hil" / "fixtures";
  const auto slurp = [&](const char* name) {
    std::ifstream f(dir / name, std::ios::binary);
    REQUIRE_MESSAGE(f.good(), (dir / name).string());
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  };
  const std::string inlined = "ES-8 over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's "
                              "ADAT ones (outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels";
  std::string refusal = slurp("config-v2-m6-es8.refusal.txt");
  REQUIRE(!refusal.empty());
  CHECK(refusal.back() == '\n');
  refusal.pop_back();
  CHECK(refusal == inlined);

  const DeviceFacts plain{"dev1", "ES8-UID", 16, 12, 0.0};
  const StudioConfig m6 = parse(slurp("config-v2-m6-es8.json"));
  CHECK(m6.origin == StudioOrigin::Migrated);
  REQUIRE(m6.studio.modules.size() == 2);
  CHECK(m6.studio.modules[0].link == Es8Link::Usb);
  CHECK(m6.studio.modules[0].outs == std::vector<int>{11, 12, 13, 14, 15, 16, 17, 18});
  CHECK(m6.studio.modules[0].ins == std::vector<int>{13, 14, 15, 16});
  CHECK(studioError(m6.studio) == "");   // nothing refuses it until the device's facts are known
  CHECK(studioError(m6.studio, {plain}) == refusal);

  std::string err;
  const std::optional<Studio> repaired = studioFromJson(slurp("config-v2-m6-es8.repaired.v3.json"), err);
  REQUIRE_MESSAGE(repaired.has_value(), err);
  CHECK(repaired->modules[0].outs == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8});
  CHECK(repaired->modules[0].ins == std::vector<int>{1, 2, 3, 4});
  CHECK(repaired->devices.size() == 1);
  CHECK(repaired->liveDevice.name == "ES-8");
  CHECK(studioError(*repaired, {plain}) == "");

  const StudioConfig agg = parse(slurp("config-v2-aggregate-es8.json"));
  CHECK(agg.studio.devices[0].name == "ES-8 + Clarett");
  CHECK(agg.studio.modules[0].link == Es8Link::Usb);
  CHECK(agg.studio.modules[0].outs == m6.studio.modules[0].outs);
  CHECK(studioError(agg.studio, {DeviceFacts{"dev1", "AGG-UID", 36, 32, 0.0}}) == "");
}
