// M7 Task 18: the Hardware page's commands' pure parts (studio_commands.h). Compiled into the route commands' binary
// (run_route_commands.sh; doctest's main is route_commands_test.cpp's).
#include "doctest/doctest.h"
#include "studio_commands.h"

using nlohmann::json;
using namespace rackbridge;
using namespace rackbridge::plugin::studio;

namespace {

// The studio M6's file migrates to (v9.12 Step 2b): the ES-8 on USB on the Clarett's ADAT channels, the ES-5.
json m6Studio() {
  return json::parse(R"({
    "devices": [ { "id": "dev1", "uid": "", "name": "ES-8" } ],
    "liveDevice": { "uid": "", "name": "ES-8", "channel": 1 },
    "modules": [
      { "id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [11,12,13,14,15,16,17,18], "ins": [13,14,15,16] },
      { "id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4 }
    ]
  })");
}

const Detected kPlainEs8{"ES8-UID", "ES-8", 16, 12, 48000.0};
const Detected kAggregate{"AGG-UID", "ES-8 + Clarett", 36, 32, 48000.0};

}  // namespace

TEST_CASE("studio commands: the facts of a draft's devices are the detected devices it resolves (UID, else the name rule)") {
  Studio s;
  s.devices = {StudioDevice{"dev1", "ES8-UID", "ES-8"}, StudioDevice{"dev2", "", "clarett"}, StudioDevice{"dev3", "GONE", "X"}};
  const std::vector<DeviceFacts> f = presentFacts(s, {kPlainEs8, Detected{"CL-UID", "Clarett 8Pre", 20, 20, 44100.0}});
  REQUIRE(f.size() == 2);
  CHECK(f[0].deviceId == "dev1");
  CHECK(f[0].outputs == 16);
  CHECK(f[0].inputs == 12);
  CHECK(f[1].deviceId == "dev2");
  CHECK(f[1].uid == "CL-UID");
  CHECK(f[1].rate == 44100.0);
  // Two devices matching a UID-less name: none (the name rule needs exactly one).
  CHECK(presentFacts(s, {Detected{"A", "Clarett 8Pre", 20, 20, 0}, Detected{"B", "Clarett 4Pre", 20, 20, 0}}).empty());
}

TEST_CASE("studio commands: checkStudio's answer: the reader's error, studioError against the detected devices") {
  std::string e;
  auto a = parseCheckStudio(json::parse(R"({"cmd":"checkStudio","serial":7,"studio":{"devices":[],"modules":[]}})"), e);
  REQUIRE(a);
  CHECK(a->serial == 7);
  CHECK(checkStudioError(a->studio, {}) == "");   // Phase G: no device, no module: the first-run setup, valid
  CHECK(checkStudioError(R"({"devices":[{"id":"dev1","uid":"u","name":"ES-8"}],"liveDevice":{"uid":"","name":"","channel":1},"modules":[]})", {}) ==
        "Live's device has neither a UID nor a name");   // an explicit empty Live record beside a device: refused, as before
  CHECK_FALSE(parseCheckStudio(json::parse(R"({"serial":-1,"studio":{}})"), e));
  CHECK(e == "checkStudio: \"serial\" must be an integer 0-4294967295");
  CHECK_FALSE(parseCheckStudio(json::parse(R"({"serial":1,"studio":3})"), e));
  CHECK(e == "checkStudio: \"studio\" must be an object");
  CHECK(checkStudioError(R"({"devices":[],"modules":[{"id":"x","type":"esx8md"}]})", {}) == "modules[0]: unknown type 'esx8md'");
  // M6's map: refused with the cause and the remedy on a plain ES-8 detected; an aggregate's counts start it; an absent
  // device is checked against 1-256 only.
  const std::string m6 = m6Studio().dump();
  CHECK(checkStudioError(m6, {kPlainEs8}) ==
        "ES-8 over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's ADAT ones "
        "(outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels");
  CHECK(checkStudioError(m6, {kAggregate}) == "");
  CHECK(checkStudioError(m6, {}) == "");
}

TEST_CASE("studio commands (v9.12): the USB channels repair against another module on those channels: the clash, red") {
  // HardwareDraft.applyUsbChannelsRepair assigns exactly outs 1-8 and ins 1-4; a generic interface already on outputs
  // 1-8 (or inputs 1-4) of the ES-8's device is the ownership pass's text, before the device facts.
  json s = m6Studio();
  s["modules"][0]["outs"] = json::array({1, 2, 3, 4, 5, 6, 7, 8});
  s["modules"][0]["ins"] = json::array({1, 2, 3, 4});
  CHECK(checkStudioError(s.dump(), {kPlainEs8}) == "");   // the repair alone starts
  json outs = s;
  outs["modules"].push_back(json::parse(R"({"id":"generic","type":"generic","label":"Interface","device":"dev1","outs":[1,2,3,4,5,6,7,8],"ins":[],"outVolts":10})"));
  CHECK(checkStudioError(outs.dump(), {kPlainEs8}) == "device output 1 is mapped twice (ES-8 out 1 and Interface out 1)");
  json ins = s;
  ins["modules"].push_back(json::parse(R"({"id":"generic","type":"generic","label":"Interface","device":"dev1","outs":[],"ins":[1,2,3,4],"inVolts":10})"));
  CHECK(checkStudioError(ins.dump(), {kPlainEs8}) == "device input 1 is read twice (ES-8 in 1 and Interface in 1)");
}

TEST_CASE("studio commands: setStudio's payload; absent maps stay absent") {
  std::string e;
  auto a = parseSetStudio(json::parse(R"({"cmd":"setStudio","studio":{"devices":[],"modules":[]}})"), e);
  REQUIRE(a);
  CHECK_FALSE(a->deviceTrimMs);
  CHECK_FALSE(a->deviceBufferFrames);
  CHECK_FALSE(a->outputTrims);
  CHECK_FALSE(a->confirm);
  a = parseSetStudio(json::parse(R"({"studio":{"devices":[],"modules":[]},"deviceTrimMs":{"dev1":-0.3},"deviceBufferFrames":{"dev1":128},
                                     "outputTrims":{"es8.out1":{"offset":0,"scale":1.02}},"confirm":true})"), e);
  REQUIRE(a);
  CHECK(a->deviceTrimMs->at("dev1") == doctest::Approx(-0.3));
  CHECK(a->deviceBufferFrames->at("dev1") == 128);
  CHECK(a->outputTrims->at("es8.out1").scale == doctest::Approx(1.02));
  CHECK(a->confirm);
  CHECK_FALSE(parseSetStudio(json::parse(R"({"studio":{},"deviceTrimMs":{"dev1":"x"}})"), e));
  CHECK(e == "setStudio: deviceTrimMs.dev1 is not a number");
  CHECK_FALSE(parseSetStudio(json::parse(R"({"studio":{},"outputTrims":{"es8.out1":{"scale":"1"}}})"), e));
  CHECK(e == "setStudio: outputTrims.es8.out1.scale is not a number");
  CHECK_FALSE(parseSetStudio(json::parse(R"({"studio":{},"confirm":1})"), e));
  CHECK(e == "setStudio: \"confirm\" must be a boolean");
  CHECK_FALSE(parseSetStudio(json::parse(R"({"cmd":"setStudio"})"), e));
  CHECK(e == "setStudio: \"studio\" must be an object");
}

TEST_CASE("studio commands: the confirmation when instances hold ports of a module the new studio drops") {
  std::string e;
  const std::optional<Studio> after = studioFromJson(R"({"devices":[{"id":"dev1","uid":"U","name":"ES-8"}],
    "modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]},
               {"id":"generic","type":"generic","label":"MOTU","device":"dev1","outs":[9],"ins":[],"outVolts":10}]})", e);
  REQUIRE_MESSAGE(after, e);
  CHECK(lossText(*after, {}) == "");
  CHECK(lossText(*after, {Held{"es8.out1", Claim{1, "Bass", "voice", "pitch 1"}}}) == "");
  CHECK(lossText(*after, {Held{"es3.out1", Claim{1, "Bass", "voice", "pitch 1"}}, Held{"es3.out4", Claim{2, "Lead", "cv", "cv 2"}},
                          Held{"es8.out2", Claim{2, "Lead", "cv", "cv 1"}}}) ==
        "removes es3: Bass (pitch 1), Lead (cv 2) lose their ports");
  CHECK(lossText(*after, {Held{"generic.out2", Claim{3, "Pad", "cv", "cv 3"}}}) == "removes generic.out2: Pad (cv 3) loses its port");
  // Phase G review round 1: an ES-5 added on the ES-8 reserves its output 7; an output set to channel 0 is not mapped.
  const std::optional<Studio> withEs5 = studioFromJson(R"({"devices":[{"id":"dev1","uid":"U","name":"ES-8"}],
    "modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","outs":[0,2,3,4,5,6,7,8],"ins":[1,2,3,4]},
               {"id":"es5","type":"es5","label":"ES-5","host":"es8","pair":4}]})", e);
  REQUIRE_MESSAGE(withEs5, e);
  CHECK(lossText(*withEs5, {Held{"es8.out7", Claim{1, "Bass", "voice", "pitch 1"}}, Held{"es8.out8", Claim{2, "Lead", "cv", "cv 1"}}}) ==
        "removes es8.out7 (ES-5 data): Bass (pitch 1) loses its port");
  CHECK(lossText(*withEs5, {Held{"es8.out1", Claim{3, "Pad", "cv", "cv 3"}}}) == "removes es8.out1 (not mapped): Pad (cv 3) loses its port");
}

TEST_CASE("studio commands: the confirmation counts ports that sit on another interface than the instance plays on") {
  // An ES-5 (and its expander) moved from the active ES-8 to an ES-9 on another interface record: the ports exist, but the
  // bridge drops their claims (the resolver plays on the ES-8's record).
  std::string e;
  const std::optional<Studio> after = studioFromJson(R"({"devices":[{"id":"dev1","uid":"U1","name":"ES-8"},{"id":"dev2","uid":"U2","name":"ES-9"}],
    "liveDevice":{"uid":"U1","name":"ES-8","channel":1},
    "modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]},
               {"id":"es9","type":"es9","label":"ES-9","device":"dev2","outs":[9,10,11,12,13,14,15,16],"ins":[1,2,3,4,5,6,7,8,9,10,11,12,13,14]},
               {"id":"es5","type":"es5","label":"ES-5","host":"es9","dataChannels":[7,8]},
               {"id":"esx8cv","type":"esx8cv","label":"ESX-8CV","host":"es5","header":3}]})", e);
  REQUIRE_MESSAGE(after, e);
  CHECK(lossText(*after, {Held{"es8.out1", Claim{1, "Bass", "voice", "pitch 1"}}}) == "");
  CHECK(lossText(*after, {Held{"es5.gate1", Claim{1, "Gates", "gate", "gate 1"}}, Held{"esx8cv.out1", Claim{2, "Mod", "cv", "cv 1"}},
                          Held{"es8.out2", Claim{3, "Pad", "cv", "cv 3"}}}) ==
        "removes es5.gate1 (on another interface), esx8cv.out1 (on another interface): Gates (gate 1), Mod (cv 1) lose their ports");
}

TEST_CASE("studio commands: the recovery draft's snapshot value, and the studio shown for a refused file") {
  StudioConfig d = withMigratedStudio(StudioConfig{});
  d.outputTrims = {{"es8.out1", {1.02, 0.0}}};
  const json r = json::parse(recoveryJson(d));
  CHECK(r["studio"]["modules"][0]["id"] == "es8");
  CHECK(r["outputTrims"] == json::parse(R"({"es8.out1":{"scale":1.02,"offset":0.0}})"));
  StudioConfig c;
  CHECK(json::parse(shownStudioJson(c)) == json::parse(studioJson(c.studio)));
  c.studioAsRead = R"({"modules":[{"id":"x","type":"esx8md"}],"devices":[]})";
  CHECK(json::parse(shownStudioJson(c))["modules"][0]["type"] == "esx8md");
  c.studioAsRead = "{ not json \"modules\"";
  CHECK(json::parse(shownStudioJson(c))["modules"].empty());
}

TEST_CASE("studio commands, Gate F fixes (H6, Note 6): the recovery's input trims on Apply, filtered to the applied studio's inputs") {
  StudioConfig current;   // the refused file's own trims stay, whatever the applied studio holds
  InputTrim own;
  own.deviceUid = "ES9-UID";
  own.inputPort = "es9.in11";
  own.gain = 10.0;
  REQUIRE(putInputTrim(current, own));
  InputTrim old = own;   // the refused file's trim of the backup's identity: replaced by the backup's
  old.deviceUid = "CL-UID";
  old.inputPort = "es8.in1";
  old.gain = 9.0;
  REQUIRE(putInputTrim(current, old));
  std::vector<InputTrim> recovered;
  InputTrim in1 = old;
  in1.gain = 10.05;
  in1.reference = "es8.out2";
  in1.date = "2026-11-03";
  recovered.push_back(in1);
  InputTrim in4 = in1;
  in4.inputPort = "es8.in4";
  in4.input = 4;
  recovered.push_back(in4);
  StudioConfig draft = withMigratedStudio(StudioConfig{});   // the ES-8 behind the Clarett, ins 13-16
  std::vector<InputTrim> got = recoveredInputTrims(current, recovered, draft.studio);
  REQUIRE(got.size() == 3);
  StudioConfig back;
  back.inputTrims = got;
  REQUIRE(findInputTrim(back, "CL-UID", "es8.in1") != nullptr);
  CHECK(findInputTrim(back, "CL-UID", "es8.in1")->gain == doctest::Approx(10.05));
  CHECK(findInputTrim(back, "CL-UID", "es8.in1")->date == "2026-11-03");
  CHECK(findInputTrim(back, "CL-UID", "es8.in4") != nullptr);
  CHECK(findInputTrim(back, "ES9-UID", "es9.in11") != nullptr);
  // T18-2's intent: a recovered trim whose port the edited draft no longer has (its ES-8 replaced by an ES-3) is not
  // carried; the refused file's own stay as they are.
  StudioModule es3;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev1";
  es3.outs = {11, 12, 13, 14, 15, 16, 17, 18};
  draft.studio.modules = {es3};
  got = recoveredInputTrims(current, recovered, draft.studio);
  back.inputTrims = got;
  CHECK(got.size() == 2);
  REQUIRE(findInputTrim(back, "CL-UID", "es8.in1") != nullptr);
  CHECK(findInputTrim(back, "CL-UID", "es8.in1")->gain == doctest::Approx(9.0));
  CHECK(findInputTrim(back, "CL-UID", "es8.in4") == nullptr);
  // Review of the Gate F fixes #1: a recovered trim is merged by device UID and port, not judged against a default
  // studio: a generic interface's input at 20 V keeps its gain of 25 (it fits 20 V, not the default 10 V).
  StudioModule gen;
  gen.id = "generic";
  gen.type = ModuleType::Generic;
  gen.label = "Interface";
  gen.device = "dev1";
  gen.ins = {1, 2};
  gen.inVolts = 20.0;
  gen.inDc = true;
  draft.studio.modules = {gen};
  InputTrim wide;
  wide.deviceUid = "CL-UID";
  wide.inputPort = "generic.in1";
  wide.input = 0;
  wide.gain = 25.0;
  got = recoveredInputTrims(current, {wide}, draft.studio);
  back.inputTrims = got;
  REQUIRE(findInputTrim(back, "CL-UID", "generic.in1") != nullptr);
  CHECK(findInputTrim(back, "CL-UID", "generic.in1")->gain == doctest::Approx(25.0));
}

TEST_CASE("studio commands (T18-7, T18-8): an ES-8 moved onto its catalogue jacks keeps them; the clash is the check's") {
  // HardwareDraft.moveEs8 from topology A (ES-8 on USB, ES-3 on 9-16, the ES-5) to ADAT behind the Clarett: the ES-8 on
  // the Clarett's ADAT outs 11-18, the ES-3 still on 9-16: the ES-3 cannot ride the ES-8's ADAT out then.
  const json adat = json::parse(R"({
    "devices": [ { "id": "dev1", "uid": "CL-UID", "name": "Clarett 8Pre" } ],
    "liveDevice": { "uid": "CL-UID", "name": "Clarett 8Pre", "channel": 1 },
    "modules": [
      { "id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "adat", "outs": [11,12,13,14,15,16,17,18], "ins": [13,14,15,16] },
      { "id": "es3", "type": "es3", "label": "ES-3", "device": "dev1", "outs": [9,10,11,12,13,14,15,16] },
      { "id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4 }
    ]
  })");
  const Detected clarett{"CL-UID", "Clarett 8Pre", 26, 20, 48000.0};
  CHECK(checkStudioError(adat.dump(), {clarett}) == "device output 11 is mapped twice (ES-8 out 1 and ES-3 out 3)");
  // USB with a generic interface (carried over from the Clarett) on outputs 1-8: the ES-8 keeps its jacks 1-8.
  json usb = m6Studio();
  usb["modules"][0]["outs"] = json::array({1, 2, 3, 4, 5, 6, 7, 8});
  usb["modules"][0]["ins"] = json::array({1, 2, 3, 4});
  usb["modules"].push_back(json::parse(R"({"id":"generic","type":"generic","label":"Interface","device":"dev1","outs":[1,2,3,4,5,6,7,8],"ins":[],"outVolts":10})"));
  CHECK(checkStudioError(usb.dump(), {kPlainEs8}) == "device output 1 is mapped twice (ES-8 out 1 and Interface out 1)");
}
