#include "doctest/doctest.h"
#include "nlohmann/json.hpp"
#include "rackbridge/config.h"
#include "rackbridge/studio.h"
#include <string>
using namespace rackbridge;
using json = nlohmann::json;

// Phase G (setup for anyone's rig): a new install starts with an empty setup, never the owner's interface. The engine
// represents "no interface yet" as an explicit studio with no device and no module; Live's device may then be empty.

TEST_CASE("Phase G: an empty studio is valid; Live's device may be empty only while the studio has no device") {
  Studio s;
  CHECK(studioError(s) == "");
  s.liveDevice = LiveDevice{"", "Clarett 8Pre", 1};   // a named Live device without any studio device: valid too
  CHECK(studioError(s) == "");
  s.liveDevice = LiveDevice{};
  s.devices.push_back(StudioDevice{"dev1", "ES8-UID", "ES-8"});
  CHECK(studioError(s) == "Live's device has neither a UID nor a name");   // as before, once there is a device
  s.liveDevice = LiveDevice{"", "", 0};
  s.devices.clear();
  CHECK(studioError(s) == "Live's main output channel is out of range");   // the channel rule still applies
  CHECK(defaultInstanceDevice(Studio{}) == "");
}

TEST_CASE("Phase G: firstRunConfig is an explicit, empty, valid setup that names no device") {
  const StudioConfig c = firstRunConfig();
  CHECK(c.version == 3);
  CHECK(c.origin == StudioOrigin::Explicit);
  CHECK(c.studio.devices.empty());
  CHECK(c.studio.modules.empty());
  CHECK(c.studio.liveDevice.uid == "");
  CHECK(c.studio.liveDevice.name == "");
  CHECK(c.studioRefused == "");
  CHECK(c.outputTrims.empty());
  CHECK(c.deviceName == "");             // the v2 view follows the studio: no device name for the status line
  CHECK_FALSE(c.es5Enabled);
  CHECK(studioEditRefusal(c) == "");
  // Written and read back: the same empty setup, explicit, with none of v2's device keys.
  const std::string text = toJson(c);
  const json j = json::parse(text);
  CHECK(j["version"] == kConfigVersion);
  CHECK(j["devices"].empty());
  CHECK(j["modules"].empty());
  CHECK_FALSE(j.contains("deviceName"));
  CHECK(text.find("Clarett") == std::string::npos);
  std::string error;
  const auto back = studioConfigFromJson(text, error);
  REQUIRE_MESSAGE(back, error);
  CHECK(back->origin == StudioOrigin::Explicit);
  CHECK(back->studioRefused == "");
  CHECK(back->studio.devices.empty());
  CHECK(back->studio.modules.empty());
  CHECK(back->deviceName == "");
}

TEST_CASE("Phase G: withEmptyStudio keeps a config's own settings and drops everything keyed by its studio") {
  StudioConfig c;   // the v2 defaults' migrated studio (v0.1's)
  c.trimMs = 1.5;
  c.inputsAllowed = false;
  c.deviceTrimMs["dev1"] = 0.4;
  c.deviceBufferFrames["dev1"] = 128;
  c.outputTrims["es8.out1"] = OutputTrim{1.01, 0.0};
  c.studioRefused = "refused";
  c.studioAsRead = "{}";
  const StudioConfig e = withEmptyStudio(c);
  CHECK(e.trimMs == 1.5);
  CHECK_FALSE(e.inputsAllowed);
  CHECK(e.studio.devices.empty());
  CHECK(e.studio.modules.empty());
  CHECK(e.deviceTrimMs.empty());
  CHECK(e.deviceBufferFrames.empty());
  CHECK(e.outputTrims.empty());
  CHECK(e.studioRefused == "");
  CHECK(e.studioAsRead == "");
  CHECK(e.origin == StudioOrigin::Explicit);
  CHECK(e.version == 3);
}

TEST_CASE("Phase G: a v1/v2 file still migrates to v0.1's studio, as before") {
  std::string error;
  const auto c = studioConfigFromJson(R"({"version":1})", error);
  REQUIRE_MESSAGE(c, error);
  CHECK(c->origin == StudioOrigin::Migrated);
  REQUIRE(c->studio.devices.size() == 1);
  CHECK(c->studio.devices[0].name == "Clarett");   // the v2 keys' own default: an old file without "deviceName"
  CHECK(c->studio.modules.size() == 2);
}

TEST_CASE("Phase G: the catalogue gives an ES-8 over ADAT no channels of its own, whatever the interface's name") {
  CHECK_FALSE(defaultChannels(ModuleType::Es8, Es8Link::Adat).found);
  const DefaultChannels usb = defaultChannels(ModuleType::Es8, Es8Link::Usb);
  REQUIRE(usb.found);
  CHECK(usb.outs[0] == 1);
  CHECK(usb.ins[3] == 4);
}

namespace {
StudioModule module(const char* id, ModuleType t, const char* label, std::vector<int> outs, std::vector<int> ins) {
  StudioModule m;
  m.id = id;
  m.type = t;
  m.label = label;
  m.device = "dev1";
  m.outs = std::move(outs);
  m.ins = std::move(ins);
  return m;
}
}  // namespace

TEST_CASE("Phase G review: an ES-5 on an ES-9 inside an aggregate takes the ES-9's data channels shifted with it") {
  // An aggregate whose first eight outputs are another interface's: the ES-9's USB channels move up by 8.
  Studio s;
  s.devices.push_back(StudioDevice{"dev1", "AGG-UID", "Aggregate"});
  s.liveDevice = LiveDevice{"AGG-UID", "Aggregate", 1};
  StudioModule own = module("generic", ModuleType::Generic, "Interface", {1, 2, 3, 4, 5, 6, 7, 8}, {});
  own.outVolts = 10.0;
  s.modules.push_back(own);
  s.modules.push_back(module("es9", ModuleType::Es9, "ES-9", {17, 18, 19, 20, 21, 22, 23, 24},
                             {9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22}));
  StudioModule es5;
  es5.id = "es5";
  es5.type = ModuleType::Es5;
  es5.label = "ES-5";
  es5.host = "es9";
  es5.dataChannels = {15, 16};
  s.modules.push_back(es5);
  CHECK(studioError(s) == "");
  s.modules[2].dataChannels = {7, 8};   // the ES-9 alone's channels: the other interface's output 7
  CHECK(studioError(s) == "device output 7 is mapped twice (Interface out 7 and ES-5 data)");
}

TEST_CASE("Phase G review: an interface with too few inputs is accepted (they do not arrive); too few outputs is refused") {
  Studio s;
  s.devices.push_back(StudioDevice{"dev1", "MB-UID", "MacBook Pro Speakers"});
  s.liveDevice = LiveDevice{"MB-UID", "MacBook Pro Speakers", 1};
  s.modules.push_back(module("es8", ModuleType::Es8, "ES-8", {1, 2, 3, 4, 5, 6, 7, 8}, {1, 2, 3, 4}));
  DeviceFacts facts{"dev1", "MB-UID", 16, 1, 48000.0};
  CHECK(studioError(s, {facts}) == "");   // inputs 2-4 are not delivered, never refused
  facts.outputs = 2;
  CHECK(studioError(s, {facts}) == "ES-8 out 3 is mapped to device output 3, but the device has 2 outputs");
}
