#pragma once
// M7 Task 22: bridge_cli --print-studio. Loads config.json through ConfigStore and prints the studio as the v3 file a
// save would write (toJson: studioJson's keys "devices", "nextDeviceId", "liveDevice", "modules", the trims by port
// name, none of v2's device keys) with "origin" ("migrated" or "explicit") and, for a refused studio, "refused" (the
// reason). No device, no bridge, no lock. Header-only: its users (bridge_cli, bridge_tests) add engine/third_party for
// nlohmann. Main thread (allocates, reads the file system).
#include <cstdio>
#include <filesystem>
#include <string>
#include "nlohmann/json.hpp"
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/config.h"

namespace rackbridge::bridge::cli {

inline const char* studioOriginName(StudioOrigin o) { return o == StudioOrigin::Explicit ? "explicit" : "migrated"; }

// The printed JSON (keys sorted, two-space indent).
inline std::string printStudioText(const StudioConfig& c) {
  nlohmann::json j = nlohmann::json::parse(toJson(c));
  j["origin"] = studioOriginName(c.origin);
  if (!c.studioRefused.empty()) j["refused"] = c.studioRefused;
  return j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

// <dir>/config.json printed into `out` (0), or why not into `err` (1). Read-only: ConfigStore::load() writes the
// defaults when config.json is missing and renames a file that is not a JSON object (and names no "modules") to
// config.json.broken; this refuses both cases before load() so nothing in `dir` is created, renamed or rewritten.
inline int printStudioFromDir(const std::filesystem::path& dir, std::string& out, std::string& err) {
  const std::filesystem::path file = dir / "config.json";
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec)) {
    err = "no config.json in " + dir.string();
    return 1;
  }
  std::string text;
  {
    FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) {
      err = "cannot read " + file.string();
      return 1;
    }
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    std::fclose(f);
  }
  std::string why;
  if (!studioConfigFromJson(text, why) && text.find("\"modules\"") == std::string::npos) {
    err = file.string() + " is not a config (" + why + "); left as it is";
    return 1;
  }
  out = printStudioText(ConfigStore(dir).load());
  return 0;
}

}  // namespace rackbridge::bridge::cli
