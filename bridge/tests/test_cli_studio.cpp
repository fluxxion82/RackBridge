// M7 Task 22: bridge_cli --print-studio's formatter and its read-only load (cli_studio.h).
#include "doctest/doctest.h"
#include "nlohmann/json.hpp"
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

StudioConfig parsed(const std::string& text) {
  std::string err;
  const auto c = studioConfigFromJson(text, err);
  REQUIRE_MESSAGE(c.has_value(), err);
  return *c;
}

std::filesystem::path freshDir() {
  std::string tmpl = (std::filesystem::temp_directory_path() / "rb-cli-studio.XXXXXX").string();
  REQUIRE(mkdtemp(tmpl.data()) != nullptr);
  return tmpl;
}

std::string slurp(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void spit(const std::filesystem::path& p, const std::string& text) {
  std::ofstream f(p, std::ios::binary);
  f << text;
}

const char* kM6 = R"({"version":2,"deviceName":"ES-8","es8OutDeviceChannels":[11,12,13,14,15,16,17,18],"es8InDeviceChannels":[13,14,15,16],"es5Enabled":true,"es8OutScale":[1.02,1,1,1,1,1,1,1]})";

const char* kTopologyA = R"({
  "version": 3, "trimMs": 0.0, "inputTrims": [], "inputsAllowed": true,
  "devices": [ { "id": "dev1", "uid": "", "name": "ES-8" } ],
  "liveDevice": { "uid": "", "name": "Clarett 8Pre", "channel": 1 },
  "modules": [
    { "id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4] },
    { "id": "es3", "type": "es3", "label": "ES-3", "device": "dev1", "outs": [9,10,11,12,13,14,15,16] },
    { "id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4 }
  ],
  "outputTrims": {}, "deviceTrimMs": { "dev1": 0.0 }
})";

}  // namespace

TEST_CASE("print-studio (Task 22): a migrated v2 file as its v3: studioJson's keys, trims by name, the origin, no v2 keys") {
  const StudioConfig c = parsed(kM6);
  const json out = json::parse(cli::printStudioText(c));
  CHECK(out["origin"] == "migrated");
  CHECK_FALSE(out.contains("refused"));
  CHECK(out["version"] == 4);   // Phase H: as a save writes it
  // The studio exactly as studioJson writes it.
  const json studio = json::parse(studioJson(c.studio));
  for (const char* key : {"devices", "nextDeviceId", "liveDevice", "modules"}) {
    CAPTURE(key);
    CHECK(out[key] == studio[key]);
  }
  CHECK(out["devices"] == json::parse(R"([{"id":"dev1","uid":"","name":"ES-8"}])"));
  CHECK(out["liveDevice"] == json::parse(R"({"uid":"","name":"ES-8","channel":1})"));
  REQUIRE(out["modules"].size() == 2);
  CHECK(out["modules"][0]["link"] == "usb");
  CHECK(out["modules"][0]["outs"] == json::parse("[11,12,13,14,15,16,17,18]"));
  CHECK(out["modules"][0]["ins"] == json::parse("[13,14,15,16]"));
  CHECK(out["modules"][1] == json::parse(R"({"id":"es5","type":"es5","label":"ES-5","host":"es8","pair":4})"));
  CHECK(out["outputTrims"] == json::parse(R"({"es8.out1":{"scale":1.02,"offset":0.0}})"));
  for (const char* key : {"deviceName", "es8OutDeviceChannels", "es8InDeviceChannels", "es5Enabled", "es8OutScale", "es8OutOffset"}) {
    CAPTURE(key);
    CHECK_FALSE(out.contains(key));
  }
  // Exactly the file a save would write, plus the origin.
  json written = json::parse(toJson(c));
  written["origin"] = "migrated";
  CHECK(out == written);
}

TEST_CASE("print-studio (Task 22): input trims by port name, an explicit studio, a refused one") {
  const StudioConfig v2 = parsed(R"({"version":2,"deviceName":"Clarett","inputTrims":[
      {"deviceUid":"CL-UID","input":3,"gain":10.2,"offset":0.01,"reference":"es8.out2","date":"2026-10-30T09:05:00"}]})");
  const json t = json::parse(cli::printStudioText(v2))["inputTrims"];
  REQUIRE(t.size() == 1);
  CHECK(t[0]["inputPort"] == "es8.in3");
  CHECK(t[0]["input"] == 3);
  CHECK(t[0]["deviceUid"] == "CL-UID");

  const json a = json::parse(cli::printStudioText(parsed(kTopologyA)));
  CHECK(a["origin"] == "explicit");
  CHECK_FALSE(a.contains("refused"));
  CHECK(a["modules"].size() == 3);

  json bad = json::parse(kTopologyA);
  bad["modules"][1]["outs"] = json::parse("[1,10,11,12,13,14,15,16]");   // device output 1 twice
  const StudioConfig r = parsed(bad.dump());
  REQUIRE_FALSE(r.studioRefused.empty());
  const json ro = json::parse(cli::printStudioText(r));
  CHECK(ro["origin"] == "explicit");
  CHECK(ro["refused"] == r.studioRefused);
  CHECK(cli::studioOriginName(StudioOrigin::Migrated) == std::string("migrated"));
  CHECK(cli::studioOriginName(StudioOrigin::Explicit) == std::string("explicit"));
}

TEST_CASE("print-studio (Task 22): reads the directory's config.json and writes nothing") {
  std::string out, err;
  // No config.json: refused, and none is created (ConfigStore::load would write the defaults).
  const auto empty = freshDir();
  CHECK(cli::printStudioFromDir(empty, out, err) == 1);
  CHECK(err.find("no config.json") != std::string::npos);
  CHECK(std::filesystem::is_empty(empty));
  // Not JSON: refused and left as it is (load would rename it to config.json.broken and write the defaults).
  const auto broken = freshDir();
  spit(broken / "config.json", "{not json");
  CHECK(cli::printStudioFromDir(broken, out, err) == 1);
  CHECK(slurp(broken / "config.json") == "{not json");
  CHECK_FALSE(std::filesystem::exists(broken / "config.json.broken"));
  // A v2 file: printed through ConfigStore, the file untouched, no config.v2.json backup.
  const auto dir = freshDir();
  spit(dir / "config.json", kM6);
  out.clear();
  err.clear();
  REQUIRE(cli::printStudioFromDir(dir, out, err) == 0);
  CHECK(err.empty());
  CHECK(out == cli::printStudioText(ConfigStore(dir).load()));
  CHECK(json::parse(out)["origin"] == "migrated");
  CHECK(slurp(dir / "config.json") == kM6);
  int files = 0;
  for (const auto& e : std::filesystem::directory_iterator(dir)) files += e.path().filename() == "config.json" ? 1 : 100;
  CHECK(files == 1);
  // A hand-edited v3 that does not parse is printed as refused (load keeps it as read), not renamed.
  const auto v3 = freshDir();
  spit(v3 / "config.json", R"({"version":3,"modules":[)");
  REQUIRE(cli::printStudioFromDir(v3, out, err) == 0);
  CHECK(json::parse(out)["refused"].get<std::string>().find("does not parse") != std::string::npos);
  CHECK(slurp(v3 / "config.json") == R"({"version":3,"modules":[)");
  std::filesystem::remove_all(empty);
  std::filesystem::remove_all(broken);
  std::filesystem::remove_all(dir);
  std::filesystem::remove_all(v3);
}

namespace {

// Task 22/23 fixes: the cases every read-only path is checked on.
const char* kMalformed = "{not json";
const char* kMalformedStudio = R"({"version":3,"modules":[)";   // names "modules": refused and kept as read
const char* kRefusedV3 = R"({"version":3,"trimMs":0.5,"devices":[{"id":"dev1","uid":"","name":"ES-8"}],"modules":[17]})";

// Every file in `dir` with its bytes (the directory's own listing, nothing recursive).
std::map<std::string, std::string> listing(const std::filesystem::path& dir) {
  std::map<std::string, std::string> m;
  for (const auto& e : std::filesystem::directory_iterator(dir)) m[e.path().filename().string()] = slurp(e.path());
  return m;
}

// A fresh directory holding `text` as config.json (none when null), then made read-only (r-x): nothing can be created,
// renamed or removed in it, so a path that tried would fail and the listing would still match (the checks below look
// at both the answer and the listing).
std::filesystem::path readOnlyDir(const char* text) {
  const auto d = freshDir();
  if (text) spit(d / "config.json", text);
  std::filesystem::permissions(d, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
  return d;
}

void dropReadOnlyDir(const std::filesystem::path& d) {
  std::filesystem::permissions(d, std::filesystem::perms::owner_all);
  std::filesystem::remove_all(d);
}

}  // namespace

TEST_CASE("print-studio (Task 22/23 fixes): the file's bytes parsed with no directory at all") {
  std::string out, err;
  CHECK(cli::printStudioFromText(kMalformed, "config.json", out, err) == 1);
  CHECK(err.find("config.json is not a config (") == 0);
  CHECK(err.find("left as it is") != std::string::npos);
  // Not JSON but naming "modules": refused as read (as ConfigStore::load keeps it), not renamed.
  out.clear();
  REQUIRE(cli::printStudioFromText(kMalformedStudio, "config.json", out, err) == 0);
  CHECK(json::parse(out)["refused"].get<std::string>().find("config.json does not parse: ") == 0);
  // A v2 file without "modules" migrates, as the store reads it.
  REQUIRE(cli::printStudioFromText(kM6, "config.json", out, err) == 0);
  CHECK(out == cli::printStudioText(parsed(kM6)));
  CHECK(json::parse(out)["origin"] == "migrated");
  // A refused v3 studio prints, refused.
  REQUIRE(cli::printStudioFromText(kRefusedV3, "config.json", out, err) == 0);
  CHECK_FALSE(json::parse(out)["refused"].get<std::string>().empty());
}

TEST_CASE("print-studio (Task 22/23 fixes): a read-only config directory: every case answers and nothing in it changes") {
  std::string out, err;
  const auto missing = readOnlyDir(nullptr);
  CHECK(cli::printStudioFromDir(missing, out, err) == 1);
  CHECK(err.find("no config.json") != std::string::npos);
  CHECK(listing(missing).empty());

  const auto malformed = readOnlyDir(kMalformed);
  CHECK(cli::printStudioFromDir(malformed, out, err) == 1);
  CHECK(err.find("is not a config") != std::string::npos);
  CHECK(listing(malformed) == std::map<std::string, std::string>{{"config.json", kMalformed}});

  const auto v2 = readOnlyDir(kM6);
  REQUIRE(cli::printStudioFromDir(v2, out, err) == 0);
  CHECK(out == cli::printStudioText(parsed(kM6)));
  CHECK(listing(v2) == std::map<std::string, std::string>{{"config.json", kM6}});

  const auto refused = readOnlyDir(kRefusedV3);
  REQUIRE(cli::printStudioFromDir(refused, out, err) == 0);
  CHECK(json::parse(out)["modules"] == json::parse("[17]"));
  CHECK(listing(refused) == std::map<std::string, std::string>{{"config.json", kRefusedV3}});

  const auto studio = readOnlyDir(kMalformedStudio);
  REQUIRE(cli::printStudioFromDir(studio, out, err) == 0);
  CHECK(listing(studio) == std::map<std::string, std::string>{{"config.json", kMalformedStudio}});
  for (const auto& d : {missing, malformed, v2, refused, studio}) dropReadOnlyDir(d);
}

TEST_CASE("print-studio (Task 22/23 fixes): a refused studio prints as read, with why; one that cannot be shown says so") {
  // A key the reader could not take: the studio keys as written, not the empty studio the refused config holds.
  const StudioConfig r = parsed(kRefusedV3);
  REQUIRE_FALSE(r.studioRefused.empty());
  const json o = json::parse(cli::printStudioText(r));
  CHECK(o["refused"] == r.studioRefused);
  CHECK(o["origin"] == "explicit");
  CHECK(o["modules"] == json::parse("[17]"));
  CHECK(o["devices"] == json::parse(R"([{"id":"dev1","uid":"","name":"ES-8"}])"));
  CHECK_FALSE(o.contains("liveDevice"));    // not in the file: not invented
  CHECK_FALSE(o.contains("nextDeviceId"));
  CHECK(o["trimMs"] == 0.5);                // the rest as a save would write it
  CHECK_FALSE(o.contains("studioNotShown"));
  // "modules" under version 2: refused for the version, its studio as written.
  const StudioConfig v = parsed(R"({"version":2,"devices":[{"id":"dev1","uid":"","name":"ES-8"}],"modules":[]})");
  REQUIRE(v.studioRefused.find("version") != std::string::npos);
  const json vo = json::parse(cli::printStudioText(v));
  CHECK(vo["modules"] == json::array());
  CHECK(vo["devices"] == json::parse(R"([{"id":"dev1","uid":"","name":"ES-8"}])"));
  // A file that does not parse: no studio is printed at all, and the output says why instead.
  std::string out, err;
  REQUIRE(cli::printStudioFromText(kMalformedStudio, "config.json", out, err) == 0);
  const json m = json::parse(out);
  for (const char* key : {"devices", "nextDeviceId", "liveDevice", "modules", "trimMs", "inputTrims", "outputTrims"}) {
    CAPTURE(key);
    CHECK_FALSE(m.contains(key));
  }
  CHECK(m["studioNotShown"].get<std::string>().find("does not parse") != std::string::npos);
  CHECK(m["refused"].get<std::string>().find("does not parse") != std::string::npos);
  // A studioError refusal holds the whole studio: printed as before (the save's keys).
  json bad = json::parse(kTopologyA);
  bad["modules"][1]["outs"] = json::parse("[1,10,11,12,13,14,15,16]");
  const StudioConfig e = parsed(bad.dump());
  REQUIRE(e.studioAsRead.empty());
  json written = json::parse(toJson(e));
  written["origin"] = "explicit";
  written["refused"] = e.studioRefused;
  CHECK(json::parse(cli::printStudioText(e)) == written);
}
