#pragma once
// M7 Task 22: bridge_cli --print-studio. Reads config.json (never through ConfigStore::load(), which can write) and
// prints the studio as the v3 file a save would write (toJson: studioJson's keys "devices", "nextDeviceId", "liveDevice",
// "modules", the trims by port name, none of v2's device keys) with "origin" ("migrated" or "explicit") and, for a
// refused studio, "refused" (the reason; the studio as read, see printStudioText). No device, no bridge, no lock. Header-only: its users (bridge_cli, bridge_tests) add engine/third_party for
// nlohmann. Main thread (allocates, reads the file system).
#include <filesystem>
#include <optional>
#include <string>
#include "nlohmann/json.hpp"
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/config.h"

namespace rackbridge::bridge::cli {

inline const char* studioOriginName(StudioOrigin o) { return o == StudioOrigin::Explicit ? "explicit" : "migrated"; }

// The printed JSON (keys sorted, two-space indent). Task 22/23 fixes: a studio the reader refused for a reason other than
// studioError() (studioAsRead kept: `studio` holds only what was read up to the fault) prints its studio keys as written
// (those the file has, as the Hardware page shows it, shownStudioJson), the rest as a save would write it; one whose text
// is not a JSON object (a config.json that does not parse) prints no studio and no other key read from it, only the
// origin, the refusal and "studioNotShown" saying why.
inline std::string printStudioText(const StudioConfig& c) {
  nlohmann::json j = nlohmann::json::parse(toJson(c));
  if (!c.studioAsRead.empty()) {
    const nlohmann::json read = nlohmann::json::parse(c.studioAsRead, nullptr, false);
    if (!read.is_discarded() && read.is_object()) {
      for (const char* key : {"devices", "nextDeviceId", "liveDevice", "modules"}) {
        j.erase(key);
        if (auto it = read.find(key); it != read.end()) j[key] = *it;
      }
    } else {
      j = nlohmann::json::object();
      j["studioNotShown"] = "config.json does not parse as JSON, so its studio cannot be shown; the file is left as it is";
    }
  }
  j["origin"] = studioOriginName(c.origin);
  if (!c.studioRefused.empty()) j["refused"] = c.studioRefused;
  return j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

// A config.json's bytes printed into `out` (0), or why not into `err` (1; `label` names the file). No file system access
// at all (configFromFileText): a text that is not a config (not JSON, no "modules") is refused, one that does not parse
// but names "modules" prints as refused, a v2 file migrates.
inline int printStudioFromText(const std::string& text, const std::string& label, std::string& out, std::string& err) {
  std::string why;
  const std::optional<StudioConfig> c = configFromFileText(text, why);
  if (!c) {
    err = label + " is not a config (" + why + "); left as it is";
    return 1;
  }
  out = printStudioText(*c);
  return 0;
}

// <dir>/config.json printed into `out` (0), or why not into `err` (1). Read-only by construction (Task 22/23 fixes): the
// file's bytes are read once (readConfigText) and parsed by printStudioFromText; nothing here can create, rename or write
// a file (ConfigStore::load() would write the defaults for a missing file and rename a broken one to .broken).
inline int printStudioFromDir(const std::filesystem::path& dir, std::string& out, std::string& err) {
  const std::filesystem::path file = dir / "config.json";
  std::string text;
  if (!readConfigText(file, text)) {
    std::error_code ec;
    err = std::filesystem::exists(file, ec) ? "cannot read " + file.string() : "no config.json in " + dir.string();
    return 1;
  }
  return printStudioFromText(text, file.string(), out, err);
}

}  // namespace rackbridge::bridge::cli
