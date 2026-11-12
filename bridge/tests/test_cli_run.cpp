// M7 Task 23: bridge_cli's studio for one run (--device, --live-device) and its timing line (--status), cli_run.h.
#include "doctest/doctest.h"
#include "nlohmann/json.hpp"
#include "rackbridge/bridge/cli_run.h"
#include "rackbridge/bridge/cli_studio.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>   // mkdtemp
using namespace rackbridge;
using namespace rackbridge::bridge;
using json = nlohmann::json;

namespace {

StudioConfig parsedRun(const std::string& text) {
  std::string err;
  const auto c = studioConfigFromJson(text, err);
  REQUIRE_MESSAGE(c.has_value(), err);
  return *c;
}

std::filesystem::path runDir() {
  std::string tmpl = (std::filesystem::temp_directory_path() / "rb-cli-run.XXXXXX").string();
  REQUIRE(mkdtemp(tmpl.data()) != nullptr);
  return tmpl;
}

std::string readAll(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// The migrated Clarett studio (v0.1's defaults) with a trim and a buffer size on dev1.
const char* kClarett = R"({"version":2,"deviceName":"Clarett 8Pre","es5Enabled":true,"deviceTrimMs":{"dev1":-0.45}})";

const char* kTopologyARun = R"({
  "version": 3, "trimMs": 0.0, "inputTrims": [], "inputsAllowed": true,
  "devices": [ { "id": "dev1", "uid": "ES8-UID", "name": "ES-8" } ],
  "liveDevice": { "uid": "CL-UID", "name": "Clarett 8Pre", "channel": 3 },
  "modules": [
    { "id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4] },
    { "id": "es3", "type": "es3", "label": "ES-3", "device": "dev1", "outs": [9,10,11,12,13,14,15,16] },
    { "id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4 }
  ],
  "outputTrims": {"es8.out1": {"scale": 1.02, "offset": 0.0}},
  "deviceTrimMs": { "dev1": -0.45 }, "deviceBufferFrames": { "dev1": 128 }
})";

}  // namespace

TEST_CASE("bridge_cli run (Task 23): --device renames the instances' device record; its trim and buffer go, Live's device stays") {
  StudioConfig c = parsedRun(kTopologyARun);
  REQUIRE(c.deviceTrimMs.count("dev1") == 1);
  REQUIRE(c.deviceBufferFrames.count("dev1") == 1);
  cli::RunOverrides o;
  o.device = "ES-8 + Clarett";
  std::vector<std::string> notes;
  CHECK(cli::applyRunOverrides(c, o, &notes) == "");
  REQUIRE(c.studio.devices.size() == 1);
  CHECK(c.studio.devices[0].id == "dev1");
  CHECK(c.studio.devices[0].uid == "");
  CHECK(c.studio.devices[0].name == "ES-8 + Clarett");
  CHECK(c.deviceTrimMs.count("dev1") == 0);
  CHECK(c.deviceBufferFrames.count("dev1") == 0);
  CHECK(c.studio.liveDevice.uid == "CL-UID");   // Live's device where it was
  CHECK(c.studio.liveDevice.name == "Clarett 8Pre");
  CHECK(c.studio.liveDevice.channel == 3);
  CHECK(c.studio.modules[0].outs == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8});   // channels kept
  CHECK(c.outputTrims.count("es8.out1") == 1);
  REQUIRE(notes.size() == 1);
  CHECK(notes[0].find("'ES-8' -> 'ES-8 + Clarett'") != std::string::npos);
}

TEST_CASE("bridge_cli run (Task 23): the same name (any case) keeps the record, its UID and its trim") {
  StudioConfig c = parsedRun(kTopologyARun);
  cli::RunOverrides o;
  o.device = "es-8";
  o.liveDevice = "CLARETT 8PRE";
  std::vector<std::string> notes;
  CHECK(cli::applyRunOverrides(c, o, &notes) == "");
  CHECK(c.studio.devices[0].uid == "ES8-UID");
  CHECK(c.studio.devices[0].name == "ES-8");
  CHECK(c.deviceTrimMs.at("dev1") == doctest::Approx(-0.45));
  CHECK(c.deviceBufferFrames.at("dev1") == 128u);
  CHECK(c.studio.liveDevice.uid == "CL-UID");
  REQUIRE(notes.size() == 2);
  CHECK(notes[0] == "dev1: 'ES-8' as it is");
  CHECK(notes[1] == "Live's device: 'Clarett 8Pre' as it is");
}

TEST_CASE("bridge_cli run (Task 23): --live-device sets Live's record by name, its channel kept; the migrated studio gets foreign") {
  StudioConfig c = parsedRun(kClarett);
  REQUIRE(c.origin == StudioOrigin::Migrated);
  REQUIRE(c.studio.liveDevice.name == "Clarett 8Pre");
  cli::RunOverrides o;
  o.device = "ES-8";   // the migrated Clarett studio's dev1 becomes the ES-8; Live stays on the Clarett
  CHECK(cli::applyRunOverrides(c, o) == "");
  CHECK(c.studio.devices[0].name == "ES-8");
  CHECK(c.studio.liveDevice.name == "Clarett 8Pre");
  CHECK(c.deviceTrimMs.count("dev1") == 0);
  CHECK(c.origin == StudioOrigin::Explicit);

  StudioConfig t = parsedRun(kTopologyARun);
  cli::RunOverrides l;
  l.liveDevice = "MacBook Pro Speakers";
  CHECK(cli::applyRunOverrides(t, l) == "");
  CHECK(t.studio.liveDevice.uid == "");
  CHECK(t.studio.liveDevice.name == "MacBook Pro Speakers");
  CHECK(t.studio.liveDevice.channel == 3);
  CHECK(t.studio.devices[0].uid == "ES8-UID");   // the engine's device untouched
  CHECK(t.deviceTrimMs.at("dev1") == doctest::Approx(-0.45));
}

TEST_CASE("bridge_cli run (Task 23): refusals leave the config as it was") {
  StudioConfig c = parsedRun(kTopologyARun);
  const std::string before = toJson(c);
  cli::RunOverrides empty;
  empty.device = "";
  CHECK(cli::applyRunOverrides(c, empty) == "--device needs a device name");
  cli::RunOverrides emptyLive;
  emptyLive.liveDevice = "";
  CHECK(cli::applyRunOverrides(c, emptyLive) == "--live-device needs a device name");
  CHECK(toJson(c) == before);
  CHECK(cli::applyRunOverrides(c, cli::RunOverrides{}) == "");   // nothing asked: nothing changes
  CHECK(toJson(c) == before);

  json bad = json::parse(kTopologyARun);
  bad["modules"][1]["outs"] = json::parse("[1,10,11,12,13,14,15,16]");   // device output 1 twice
  StudioConfig r = parsedRun(bad.dump());
  REQUIRE_FALSE(r.studioRefused.empty());
  const std::string rb = toJson(r);
  cli::RunOverrides o;
  o.device = "ES-8";
  const std::string e = cli::applyRunOverrides(r, o);
  CHECK(e.find("config.json's studio is refused (") == 0);
  CHECK(toJson(r) == rb);
}

TEST_CASE("bridge_cli run (Task 23): the scratch config.json is v3 without v2 keys and reads back with the overrides") {
  const auto user = runDir();
  {
    std::ofstream f(user / "config.json", std::ios::binary);
    f << kClarett;
  }
  StudioConfig c;
  std::string err;
  REQUIRE(cli::loadForRun(user, c, err) == 0);
  cli::RunOverrides o;
  o.device = "ES-8";
  REQUIRE(cli::applyRunOverrides(c, o) == "");
  const auto dir = cli::writeRunConfig(c, err);
  REQUIRE_MESSAGE(dir.has_value(), err);
  const json written = json::parse(readAll(*dir / "config.json"));
  CHECK(written["version"] == 3);
  for (const char* key : {"deviceName", "es8OutDeviceChannels", "es8InDeviceChannels", "es5Enabled", "es8OutScale", "es8OutOffset"}) {
    CAPTURE(key);
    CHECK_FALSE(written.contains(key));
  }
  const StudioConfig back = ConfigStore(*dir).load();
  CHECK(back.origin == StudioOrigin::Explicit);
  CHECK(back.studioRefused == "");
  CHECK(back.studio.devices[0].name == "ES-8");
  CHECK(back.studio.liveDevice.name == "Clarett 8Pre");
  CHECK(json::parse(cli::printStudioText(back))["devices"] == json::parse(R"([{"id":"dev1","uid":"","name":"ES-8"}])"));
  // The user's file is as it was, alone in its directory.
  CHECK(readAll(user / "config.json") == kClarett);
  int files = 0;
  for (const auto& e : std::filesystem::directory_iterator(user)) files += e.path().filename() == "config.json" ? 1 : 100;
  CHECK(files == 1);
  std::filesystem::remove_all(*dir);
  std::filesystem::remove_all(user);
}

TEST_CASE("bridge_cli run (Task 23): loadForRun writes nothing: no file reads the defaults, a broken one is refused") {
  const auto empty = runDir();
  StudioConfig c;
  c.trimMs = 3.0;
  std::string err;
  CHECK(cli::loadForRun(empty, c, err) == 0);
  CHECK(c.trimMs == 0.0);
  CHECK(c.studio.devices.size() == StudioConfig{}.studio.devices.size());
  CHECK(std::filesystem::is_empty(empty));
  const auto broken = runDir();
  {
    std::ofstream f(broken / "config.json", std::ios::binary);
    f << "{not json";
  }
  CHECK(cli::loadForRun(broken, c, err) == 1);
  CHECK(err.find("is not a config") != std::string::npos);
  CHECK(readAll(broken / "config.json") == "{not json");
  CHECK_FALSE(std::filesystem::exists(broken / "config.json.broken"));
  std::filesystem::remove_all(empty);
  std::filesystem::remove_all(broken);
}

TEST_CASE("bridge_cli --status (Task 23): the live line names foreign, Live's device, commonDelay, blocks, residuals, notices") {
  BridgeStatus st;
  CHECK(cli::liveStatusLine(st) ==
        "  live: foreign=no liveDevice='' commonDelayMs=0.000 liveBlocksHeld=0 residuals=[] deviceNotices=[]");
  st.foreign = true;
  st.liveDevice = "Clarett 8Pre";
  st.commonDelayMs = 8.1459;
  st.liveBlocksHeld = 14;
  st.residuals = {"ES-3: +0.4 ms against ES-8"};
  st.deviceNotices = {"deviceBufferFrames.dev1 is not applied on Live's device", "ES-3 on ES-8: drift correction resamples its outputs"};
  CHECK(cli::liveStatusLine(st) ==
        "  live: foreign=yes liveDevice='Clarett 8Pre' commonDelayMs=8.146 liveBlocksHeld=14 residuals=['ES-3: +0.4 ms against ES-8'] "
        "deviceNotices=['deviceBufferFrames.dev1 is not applied on Live's device', 'ES-3 on ES-8: drift correction resamples its outputs']");
  st.liveError = "Live's device 'Clarett 8Pre' is not connected";
  CHECK(cli::liveStatusLine(st).find(" liveError='Live's device 'Clarett 8Pre' is not connected'") != std::string::npos);
}
