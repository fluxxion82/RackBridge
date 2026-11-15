// M7 Task 23: bridge_cli's studio for one run (--device, --live-device) and its timing line (--status), cli_run.h.
#include "doctest/doctest.h"
#include "nlohmann/json.hpp"
#include "rackbridge/bridge/cli_run.h"
#include "rackbridge/bridge/cli_studio.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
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

TEST_CASE("bridge_cli run (Task 22/23 fixes): the same name (any case) is found by name: its UID cleared, its trim and buffer go") {
  // resolveStudioDevice (bridge.mm) never falls back from a stored UID to the name: a unit of that name other than the
  // recorded one would read "not connected". A name given explicitly decides, exactly as a new name does.
  StudioConfig c = parsedRun(kTopologyARun);
  cli::RunOverrides o;
  o.device = "es-8";
  o.liveDevice = "CLARETT 8PRE";
  std::vector<std::string> notes;
  CHECK(cli::applyRunOverrides(c, o, &notes) == "");
  CHECK(c.studio.devices[0].uid == "");
  CHECK(c.studio.devices[0].name == "es-8");
  CHECK(c.deviceTrimMs.count("dev1") == 0);
  CHECK(c.deviceBufferFrames.count("dev1") == 0);
  CHECK(c.studio.liveDevice.uid == "");
  CHECK(c.studio.liveDevice.name == "CLARETT 8PRE");
  CHECK(c.studio.liveDevice.channel == 3);
  CHECK(c.studio.modules[0].outs == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8});   // channels kept
  REQUIRE(notes.size() == 2);
  CHECK(notes[0].find("dev1: 'ES-8' -> 'es-8' for this run (found by name;") == 0);
  CHECK(notes[1] == "Live's device: 'Clarett 8Pre' -> 'CLARETT 8PRE' for this run (found by name)");
}

namespace {

// writeRunConfig's file steps with one of them failing (a full disk cannot be made in a test): the real file calls,
// except the one named, which reports failure (a short write, a failed flush, a failed close after the real close).
struct FailingOps {
  std::string failing;
  std::filesystem::path opened;
  cli::RunFileOps ops() {
    cli::RunFileOps o;
    o.open = [this](const char* path) -> FILE* {
      opened = path;
      return failing == "open" ? nullptr : std::fopen(path, "wb");
    };
    o.write = [this](const void* p, size_t n, FILE* f) -> size_t {
      return failing == "write" ? std::fwrite(p, 1, n / 2, f) : std::fwrite(p, 1, n, f);
    };
    o.flush = [this](FILE* f) -> int { return failing == "flush" ? (std::fflush(f), EOF) : std::fflush(f); };
    o.close = [this](FILE* f) -> int { return failing == "close" ? (std::fclose(f), EOF) : std::fclose(f); };
    return o;
  }
};

}  // namespace

TEST_CASE("bridge_cli run (Task 22/23 fixes): a scratch config that fails at any write step is refused and removed") {
  const StudioConfig c = parsedRun(kTopologyARun);
  for (const char* step : {"open", "write", "flush", "close"}) {
    CAPTURE(step);
    FailingOps f{step, {}};
    std::string err;
    const auto dir = cli::writeRunConfig(c, err, f.ops());
    CHECK_FALSE(dir.has_value());
    CHECK(err.find("cannot write ") == 0);
    REQUIRE_FALSE(f.opened.empty());
    CHECK_FALSE(std::filesystem::exists(f.opened.parent_path()));   // the scratch directory is gone
  }
  // The same ops failing nothing: written, and it reads back as the studio.
  FailingOps ok{"", {}};
  std::string err;
  const auto dir = cli::writeRunConfig(c, err, ok.ops());
  REQUIRE_MESSAGE(dir.has_value(), err);
  CHECK(readAll(*dir / "config.json") == toJson(c));
  std::filesystem::remove_all(*dir);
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
  CHECK(written["version"] == 4);   // Phase H: the wiring recorded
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

TEST_CASE("bridge_cli run (Task 23): loadForRun writes nothing: no file reads the first-run setup, a broken one is refused") {
  const auto empty = runDir();
  StudioConfig c;
  c.trimMs = 3.0;
  std::string err;
  CHECK(cli::loadForRun(empty, c, err) == 0);
  CHECK(c.trimMs == 0.0);
  CHECK(c.studio.devices.empty());   // Phase G: as the bridge would write it at its first start, empty
  CHECK(c.origin == StudioOrigin::Explicit);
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

namespace {

const char* kRunMalformed = "{not json";
const char* kRunMalformedStudio = R"({"version":3,"modules":[)";
const char* kRunRefusedV3 = R"({"version":3,"devices":[{"id":"dev1","uid":"","name":"ES-8"}],"modules":[17]})";

std::map<std::string, std::string> runListing(const std::filesystem::path& dir) {
  std::map<std::string, std::string> m;
  for (const auto& e : std::filesystem::directory_iterator(dir)) m[e.path().filename().string()] = readAll(e.path());
  return m;
}

// `text` as config.json (none when null) in a fresh directory then made read-only (r-x): nothing can be created, renamed
// or removed in it.
std::filesystem::path readOnlyRunDir(const char* text) {
  const auto d = runDir();
  if (text) {
    std::ofstream f(d / "config.json", std::ios::binary);
    f << text;
  }
  std::filesystem::permissions(d, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
  return d;
}

}  // namespace

TEST_CASE("bridge_cli run (Task 22/23 fixes): the file's bytes parsed with no directory at all") {
  StudioConfig c;
  std::string err;
  CHECK(cli::runConfigFromText(kRunMalformed, "config.json", c, err) == 1);
  CHECK(err.find("config.json is not a config (") == 0);
  REQUIRE(cli::runConfigFromText(kRunMalformedStudio, "config.json", c, err) == 0);
  CHECK(c.studioRefused.find("config.json does not parse: ") == 0);
  REQUIRE(cli::runConfigFromText(kClarett, "config.json", c, err) == 0);
  CHECK(c.origin == StudioOrigin::Migrated);
  CHECK(c.studio.devices[0].name == "Clarett 8Pre");
  REQUIRE(cli::runConfigFromText(kRunRefusedV3, "config.json", c, err) == 0);
  CHECK_FALSE(c.studioRefused.empty());
  cli::RunOverrides o;
  o.device = "ES-8";
  CHECK(cli::applyRunOverrides(c, o).find("config.json's studio is refused (") == 0);
}

TEST_CASE("bridge_cli run (Task 22/23 fixes): loadForRun in a read-only config directory: every case answers, nothing changes") {
  StudioConfig c;
  std::string err;
  const auto missing = readOnlyRunDir(nullptr);
  c.trimMs = 3.0;
  REQUIRE(cli::loadForRun(missing, c, err) == 0);
  CHECK(c.trimMs == 0.0);   // the defaults
  CHECK(runListing(missing).empty());

  const auto malformed = readOnlyRunDir(kRunMalformed);
  CHECK(cli::loadForRun(malformed, c, err) == 1);
  CHECK(err.find("is not a config") != std::string::npos);
  CHECK(runListing(malformed) == std::map<std::string, std::string>{{"config.json", kRunMalformed}});

  const auto v2 = readOnlyRunDir(kClarett);
  REQUIRE(cli::loadForRun(v2, c, err) == 0);
  CHECK(c.origin == StudioOrigin::Migrated);
  CHECK(c.deviceTrimMs.at("dev1") == -0.45);
  CHECK(runListing(v2) == std::map<std::string, std::string>{{"config.json", kClarett}});

  const auto refused = readOnlyRunDir(kRunRefusedV3);
  REQUIRE(cli::loadForRun(refused, c, err) == 0);
  CHECK_FALSE(c.studioRefused.empty());
  CHECK(runListing(refused) == std::map<std::string, std::string>{{"config.json", kRunRefusedV3}});

  const auto studio = readOnlyRunDir(kRunMalformedStudio);
  REQUIRE(cli::loadForRun(studio, c, err) == 0);
  CHECK(c.studioRefused.find("does not parse") != std::string::npos);
  CHECK(runListing(studio) == std::map<std::string, std::string>{{"config.json", kRunMalformedStudio}});
  for (const auto& d : {missing, malformed, v2, refused, studio}) {
    std::filesystem::permissions(d, std::filesystem::perms::owner_all);
    std::filesystem::remove_all(d);
  }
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
