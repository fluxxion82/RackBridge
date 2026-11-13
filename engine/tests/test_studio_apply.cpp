#include "doctest/doctest.h"
#include "nlohmann/json.hpp"
#include "rackbridge/config.h"
#include "rackbridge/studio_apply.h"
using namespace rackbridge;
using json = nlohmann::json;

// M7 Task 18 (Step 2, Codex item 87): the Hardware page's Apply (setStudio) through the pure studioApplied.
namespace {

// Topology A as the page's draft sends it ("Same as ES-8": no liveDevice), and the config it replaces.
const char* kDraft = R"({
  "devices": [ { "id": "dev1", "uid": "ES8-UID", "name": "ES-8" } ],
  "modules": [
    { "id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4] },
    { "id": "es3", "type": "es3", "label": "ES-3", "device": "dev1", "outs": [9,10,11,12,13,14,15,16] },
    { "id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4 }
  ]
})";

StudioConfig current() {
  StudioConfig c;
  std::string err;
  const auto s = studioFromJson(R"({
    "devices": [ { "id": "dev1", "uid": "ES8-UID", "name": "ES-8" }, { "id": "dev2", "uid": "MOTU-UID", "name": "UltraLite-mk5" } ],
    "nextDeviceId": 3,
    "liveDevice": { "uid": "CL-UID", "name": "Clarett 8Pre", "channel": 1 },
    "modules": [
      { "id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4] },
      { "id": "es3", "type": "es3", "label": "ES-3", "device": "dev1", "outs": [9,10,11,12,13,14,15,16] },
      { "id": "generic", "type": "generic", "label": "MOTU", "device": "dev2", "outs": [1,2], "ins": [], "outVolts": 8.5 }
    ]
  })", err);
  REQUIRE_MESSAGE(s.has_value(), err);
  c.studio = *s;
  c.origin = StudioOrigin::Explicit;
  c.version = 3;
  c.deviceTrimMs = {{"dev1", 0.4}, {"dev2", -1.0}};
  c.deviceBufferFrames = {{"dev1", 128}, {"dev2", 256}};
  c.outputTrims = {{"es8.out1", {1.02, 0.0}}, {"es3.out2", {0.99, 0.001}}, {"generic.out1", {1.01, 0.0}}};
  return c;
}

std::optional<StudioConfig> apply(const StudioConfig& c, const std::string& text, std::string& err,
                                  const std::optional<std::map<std::string, double>>& trims = std::nullopt,
                                  const std::optional<OutputTrims>& outputTrims = std::nullopt,
                                  const std::vector<DeviceFacts>& present = {},
                                  const std::optional<std::map<std::string, uint32_t>>& frames = std::nullopt) {
  err.clear();
  return studioApplied(c, text, trims, outputTrims, present, err, frames);
}

}  // namespace

TEST_CASE("studioApplied: a draft without liveDevice is module es8's device; the studio applied is explicit and valid") {
  std::string err;
  StudioConfig c = current();
  c.studioRefused = "modules[1]: unknown type 'esx8md'";   // a refused file: an explicit, valid apply replaces it
  c.studioAsRead = R"({"modules":[]})";
  c.origin = StudioOrigin::Migrated;
  const auto next = apply(c, kDraft, err);
  REQUIRE_MESSAGE(next.has_value(), err);
  CHECK(next->studio.liveDevice.uid == "ES8-UID");
  CHECK(next->studio.liveDevice.name == "ES-8");
  CHECK(next->origin == StudioOrigin::Explicit);
  CHECK(next->studioRefused == "");
  CHECK(next->studioAsRead == "");   // carry-forward (395c2c2): else setConfig's studioEditRefusal keeps the refusal
  CHECK(studioEditRefusal(*next) == "");
  CHECK(next->studio.modules.size() == 3);
  CHECK(next->deviceName == "ES-8");   // the in-memory v2 view follows (Decision 39)
  // An explicit empty record is refused by studioError, as before.
  json j = json::parse(kDraft);
  j["liveDevice"] = json{{"uid", ""}, {"name", ""}, {"channel", 1}};
  CHECK_FALSE(apply(c, j.dump(), err));
  CHECK(err == "Live's device has neither a UID nor a name");
  // A reader error is the error; nothing applied.
  CHECK_FALSE(apply(c, "not json", err));
  CHECK(err == "not JSON");
  j = json::parse(kDraft);
  j["modules"][1]["type"] = "esx8md";
  CHECK_FALSE(apply(c, j.dump(), err));
  CHECK(err == "modules[1]: unknown type 'esx8md'");
  // studioError against the devices present.
  CHECK_FALSE(apply(c, kDraft, err, std::nullopt, std::nullopt, {DeviceFacts{"dev1", "ES8-UID", 12, 12, 0.0}}));
  CHECK(err == "ES-3 out 5 is mapped to device output 13, but the device has 12 outputs");
  CHECK(apply(c, kDraft, err, std::nullopt, std::nullopt, {DeviceFacts{"dev1", "ES8-UID", 16, 12, 48000.0}}));
}

TEST_CASE("studioApplied: deviceTrimMs absent kept, present replacing and clamped, refused keys and values") {
  std::string err;
  const StudioConfig c = current();
  // Absent: the current map, minus the device the draft dropped (dev2).
  auto next = apply(c, kDraft, err);
  REQUIRE(next);
  CHECK(next->deviceTrimMs == std::map<std::string, double>{{"dev1", 0.4}});
  // Present: replaces it, clamped to +-50 ms.
  next = apply(c, kDraft, err, std::map<std::string, double>{{"dev1", 60.0}});
  REQUIRE(next);
  CHECK(next->deviceTrimMs.at("dev1") == doctest::Approx(StudioConfig::kMaxTrimMs));
  next = apply(c, kDraft, err, std::map<std::string, double>{});
  REQUIRE(next);
  CHECK(next->deviceTrimMs.empty());
  // An unknown device id, a dropped device's id, a non-finite value: refused.
  CHECK_FALSE(apply(c, kDraft, err, std::map<std::string, double>{{"dev7", 0.1}}));
  CHECK(err == "deviceTrimMs: no device 'dev7'");
  CHECK_FALSE(apply(c, kDraft, err, std::map<std::string, double>{{"dev2", 0.1}}));
  CHECK(err == "deviceTrimMs: no device 'dev2'");
  CHECK_FALSE(apply(c, kDraft, err, std::map<std::string, double>{{"dev1", std::nan("")}}));
  CHECK(err == "deviceTrimMs.dev1 is not a number");
  // The payload's text: a string value refused.
  CHECK_FALSE(deviceTrimMsFromJson(R"({"dev1":"0.3"})", err));
  CHECK(err == "deviceTrimMs.dev1 is not a number");
  CHECK_FALSE(deviceTrimMsFromJson(R"([1])", err));
  CHECK(err == "deviceTrimMs is not an object");
  const auto parsed = deviceTrimMsFromJson(R"({"dev1":-0.3})", err);
  REQUIRE(parsed);
  CHECK(parsed->at("dev1") == doctest::Approx(-0.3));
}

// Hardware page 0.2.1 (step 5c): the page's timing trim moves in 0.01 ms steps; the plug-in keeps the value it is sent
// (parsed as a double, only clamped to its bounds) and writes it without rounding: -0.45 survives Apply and the save.
TEST_CASE("studioApplied: a device trim of -0.45 ms survives the command, the apply and the saved file") {
  std::string err;
  const auto parsed = deviceTrimMsFromJson(R"({"dev1":-0.45})", err);
  REQUIRE(parsed);
  CHECK(parsed->at("dev1") == -0.45);
  const auto next = apply(current(), kDraft, err, *parsed);
  REQUIRE_MESSAGE(next.has_value(), err);
  CHECK(next->deviceTrimMs.at("dev1") == -0.45);
  const std::string text = toJson(*next);
  CHECK(json::parse(text)["deviceTrimMs"]["dev1"].get<double>() == -0.45);
  const auto back = studioConfigFromJson(text, err);
  REQUIRE_MESSAGE(back.has_value(), err);
  CHECK(back->deviceTrimMs.at("dev1") == -0.45);
}

TEST_CASE("studioApplied: deviceBufferFrames like deviceTrimMs (Task 15b): dropped devices' entries go, present replaces") {
  std::string err;
  const StudioConfig c = current();
  auto next = apply(c, kDraft, err);
  REQUIRE(next);
  CHECK(next->deviceBufferFrames == std::map<std::string, uint32_t>{{"dev1", 128}});
  next = apply(c, kDraft, err, std::nullopt, std::nullopt, {}, std::map<std::string, uint32_t>{{"dev1", 64}});
  REQUIRE(next);
  CHECK(next->deviceBufferFrames == std::map<std::string, uint32_t>{{"dev1", 64}});
  next = apply(c, kDraft, err, std::nullopt, std::nullopt, {}, std::map<std::string, uint32_t>{});
  REQUIRE(next);
  CHECK(next->deviceBufferFrames.empty());
  CHECK_FALSE(apply(c, kDraft, err, std::nullopt, std::nullopt, {}, std::map<std::string, uint32_t>{{"dev9", 64}}));
  CHECK(err == "deviceBufferFrames: no device 'dev9'");
  CHECK_FALSE(apply(c, kDraft, err, std::nullopt, std::nullopt, {}, std::map<std::string, uint32_t>{{"dev1", 8}}));
  CHECK(err == "deviceBufferFrames.dev1 must be 16-4096 frames");
  CHECK_FALSE(deviceBufferFramesFromJson(R"({"dev1":128.5})", err));
  CHECK(err == "deviceBufferFrames.dev1 is not an integer");
  CHECK_FALSE(deviceBufferFramesFromJson(R"({"dev1":"128"})", err));
  CHECK(err == "deviceBufferFrames.dev1 is not an integer");
  const auto parsed = deviceBufferFramesFromJson(R"({"dev1":128})", err);
  REQUIRE(parsed);
  CHECK(parsed->at("dev1") == 128);
}

TEST_CASE("studioApplied: the device ids' mark: a draft that lost it keeps the file's") {
  std::string err;
  const StudioConfig c = current();   // nextDeviceId 3 (dev2 handed out)
  const auto next = apply(c, kDraft, err);   // the draft has dev1 only and no mark
  REQUIRE(next);
  CHECK(next->studio.nextDeviceId == 3);
  CHECK(freeDeviceId(next->studio) == "dev3");
}

TEST_CASE("studioApplied: outputTrims (Codex item 87) absent keeps the map minus dropped ports, present replaces it") {
  std::string err;
  const StudioConfig c = current();
  auto next = apply(c, kDraft, err);
  REQUIRE(next);
  CHECK(next->outputTrims.size() == 2);   // generic.out1 went with the MOTU
  CHECK(next->outputTrims.count("es8.out1") == 1);
  CHECK(next->outputTrims.count("es3.out2") == 1);
  // Present: replaces it, clamped, identity entries dropped; an ESX-8CV (Cv12) output takes a trim.
  json j = json::parse(kDraft);
  j["modules"].push_back(json::parse(R"({ "id": "esx8cv", "type": "esx8cv", "label": "ESX-8CV", "host": "es5", "header": 3 })"));
  next = apply(c, j.dump(), err, std::nullopt,
               OutputTrims{{"es8.out1", {1.5, -0.2}}, {"es8.out2", {1.0, 0.0}}, {"esx8cv.out1", {1.01, 0.0}}});
  REQUIRE_MESSAGE(next, err);
  CHECK(next->outputTrims.size() == 2);
  CHECK(next->outputTrims.at("es8.out1").scale == doctest::Approx(kMaxTrimScale));
  CHECK(next->outputTrims.at("es8.out1").offset == doctest::Approx(-kMaxTrimOffsetFs));
  CHECK(next->outputTrims.count("esx8cv.out1") == 1);
  // Refused: a port the new studio lacks, an input port, a gate, a non-finite number, a string (the payload's text).
  CHECK_FALSE(apply(c, kDraft, err, std::nullopt, OutputTrims{{"es3.out9", {1.0, 0.0}}}));
  CHECK(err == "outputTrims: no output 'es3.out9'");
  CHECK_FALSE(apply(c, kDraft, err, std::nullopt, OutputTrims{{"es8.in1", {1.0, 0.0}}}));
  CHECK(err == "outputTrims: no output 'es8.in1'");
  CHECK_FALSE(apply(c, kDraft, err, std::nullopt, OutputTrims{{"es5.gate1", {1.0, 0.0}}}));
  CHECK(err == "outputTrims: no output 'es5.gate1'");
  CHECK_FALSE(apply(c, kDraft, err, std::nullopt, OutputTrims{{"es8.out1", {std::nan(""), 0.0}}}));
  CHECK(err == "outputTrims.es8.out1.scale is not a number");
  CHECK_FALSE(outputTrimsFromJson(R"({"es8.out1":{"scale":"1","offset":0}})", err));
  CHECK(err == "outputTrims.es8.out1.scale is not a number");
  CHECK_FALSE(outputTrimsFromJson(R"({"es8.out1":{"scale":1,"offset":null}})", err));
  CHECK(err == "outputTrims.es8.out1.offset is not a number");
  CHECK_FALSE(outputTrimsFromJson(R"({"es8.out1":1})", err));
  CHECK(err == "outputTrims.es8.out1 is not an object");
  const auto parsed = outputTrimsFromJson(R"({"es8.out1":{"offset":0,"scale":1.02}})", err);
  REQUIRE(parsed);
  CHECK(parsed->at("es8.out1").scale == doctest::Approx(1.02));
}

TEST_CASE("studioApplied: a generic interface needs its volts (studioError's text), 8.5 V is accepted") {
  std::string err;
  const StudioConfig c = current();
  json j = json::parse(kDraft);
  j["devices"].push_back(json{{"id", "dev2"}, {"uid", "MOTU-UID"}, {"name", "UltraLite-mk5"}});
  j["modules"].push_back(json::parse(R"({ "id": "generic", "type": "generic", "label": "MOTU", "device": "dev2", "outs": [1,2], "ins": [] })"));
  CHECK_FALSE(apply(c, j.dump(), err));
  CHECK(err == "MOTU: its outputs need volts at full scale from 1 to 20");
  j["modules"][3]["outVolts"] = 8.5;
  const auto next = apply(c, j.dump(), err);
  REQUIRE_MESSAGE(next, err);
  CHECK(next->studio.modules[3].outVolts == doctest::Approx(8.5));
  CHECK(next->deviceTrimMs.size() == 2);   // dev2 kept: the draft names it
}
