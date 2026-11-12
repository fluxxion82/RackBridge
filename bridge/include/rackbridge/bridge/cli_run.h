#pragma once
// M7 Task 23: bridge_cli's studio for one run and its timing line.
//  - --device NAME sets the record of the instances' device (defaultInstanceDevice: module es8's device, else the first)
//    and --live-device NAME Live's device record, for this run only: the user's config.json is read, never written. The
//    edited config goes to a scratch directory (writeRunConfig) that bridge_cli hands to the bridge as
//    $RACKBRIDGE_CONFIG_DIR before Bridge::shared() reads it, written as v3 (toJson: no v2 device key). A record given a
//    new name is found by the name rule (uid ""), its modules keep their channels, its deviceTrimMs and
//    deviceBufferFrames are dropped (they were measured and set for the previous device; the Hardware page's Replace does
//    the same), and Live's device stays where it was (as Replace leaves it).
//  - liveStatusLine: the M7 status fields (--status, and every bridge mode's status period): foreign, liveDevice,
//    commonDelayMs, liveBlocksHeld, residuals, deviceNotices, and Live's timing error while there is one.
// Header-only (nlohmann through cli_studio.h is not needed here). Main thread (allocates, reads the file system).
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <unistd.h>   // mkdtemp
#include "rackbridge/bridge/bridge.h"
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/config.h"
#include "rackbridge/studio.h"

namespace rackbridge::bridge::cli {

struct RunOverrides {
  std::optional<std::string> device;       // --device NAME (outside --probe-buffer-size)
  std::optional<std::string> liveDevice;   // --live-device NAME
  bool any() const { return device.has_value() || liveDevice.has_value(); }
};

inline std::string lowerAscii(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
  return s;
}

// <dir>/config.json as the bridge would load it, without writing anything: no config.json reads the defaults (the
// bridge would write those at its first start); a file that is not a config (not JSON, no "modules") is refused (1, `err`)
// rather than renamed to config.json.broken by ConfigStore::load().
inline int loadForRun(const std::filesystem::path& dir, StudioConfig& out, std::string& err) {
  const std::filesystem::path file = dir / "config.json";
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) {
    out = StudioConfig{};
    return 0;
  }
  if (!std::filesystem::is_regular_file(file, ec)) {
    err = file.string() + " is not a file";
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
  out = ConfigStore(dir).load();
  return 0;
}

// Applies the overrides to `c` in memory: "" when applied (or nothing asked), else why not (`c` unchanged). `notes`
// receives one line per record changed or left as it was.
inline std::string applyRunOverrides(StudioConfig& c, const RunOverrides& o, std::vector<std::string>* notes = nullptr) {
  if (!o.any()) return {};
  if (!c.studioRefused.empty())
    return "config.json's studio is refused (" + c.studioRefused +
           "): --device and --live-device need a studio that loads (fix it on the Hardware page)";
  if (o.device && o.device->empty()) return "--device needs a device name";
  if (o.liveDevice && o.liveDevice->empty()) return "--live-device needs a device name";
  StudioConfig next = c;
  std::vector<std::string> lines;
  if (o.device) {
    const std::string id = defaultInstanceDevice(next.studio);
    auto it = std::find_if(next.studio.devices.begin(), next.studio.devices.end(), [&](const StudioDevice& d) { return d.id == id; });
    if (id.empty() || it == next.studio.devices.end()) return "--device: the studio has no device to set";
    if (lowerAscii(it->name) == lowerAscii(*o.device)) {
      lines.push_back(id + ": '" + it->name + "' as it is");
    } else {
      lines.push_back(id + ": '" + it->name + "' -> '" + *o.device +
                      "' for this run (found by name; its modules keep their channels; its trim and buffer size, the previous "
                      "device's, are dropped)");
      it->uid.clear();
      it->name = *o.device;
      next.deviceTrimMs.erase(id);
      next.deviceBufferFrames.erase(id);
    }
  }
  if (o.liveDevice) {
    LiveDevice& l = next.studio.liveDevice;
    if (lowerAscii(l.name) == lowerAscii(*o.liveDevice)) {
      lines.push_back("Live's device: '" + l.name + "' as it is");
    } else {
      lines.push_back("Live's device: '" + l.name + "' -> '" + *o.liveDevice + "' for this run (found by name)");
      l.uid.clear();
      l.name = *o.liveDevice;
    }
  }
  if (const std::string e = studioError(next.studio); !e.empty()) return "with --device / --live-device the studio is refused: " + e;
  next.origin = StudioOrigin::Explicit;   // as the scratch file reads back: v3 with its studio
  c = std::move(next);
  if (notes) notes->insert(notes->end(), lines.begin(), lines.end());
  return {};
}

// A new scratch directory (under the system's temporary directory) holding `c` as config.json (toJson: v3, no v2
// device key). Returns the directory, or nullopt with `err`. The caller removes it (std::filesystem::remove_all).
inline std::optional<std::filesystem::path> writeRunConfig(const StudioConfig& c, std::string& err) {
  std::error_code ec;
  const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
  if (ec) {
    err = "no temporary directory: " + ec.message();
    return std::nullopt;
  }
  std::string tmpl = (base / "bridge_cli-run.XXXXXX").string();
  if (mkdtemp(tmpl.data()) == nullptr) {
    err = "cannot create a scratch directory in " + base.string();
    return std::nullopt;
  }
  const std::filesystem::path dir = tmpl;
  const std::string text = toJson(c);
  FILE* f = std::fopen((dir / "config.json").c_str(), "wb");
  if (!f || std::fwrite(text.data(), 1, text.size(), f) != text.size()) {
    if (f) std::fclose(f);
    std::filesystem::remove_all(dir, ec);
    err = "cannot write " + (dir / "config.json").string();
    return std::nullopt;
  }
  std::fclose(f);
  return dir;
}

// ["a", "b"] as ["a", "b"] with the quotes; [] when empty.
inline std::string quotedList(const std::vector<std::string>& v) {
  std::string s = "[";
  for (size_t i = 0; i < v.size(); ++i) s += (i ? ", '" : "'") + v[i] + "'";
  return s + "]";
}

// "  live: foreign=yes liveDevice='Clarett 8Pre' commonDelayMs=8.146 liveBlocksHeld=14 residuals=[] deviceNotices=[]",
// then " liveError='…'" while Live's timeline is unknown because the tap failed or stopped.
inline std::string liveStatusLine(const BridgeStatus& st) {
  char num[64];
  std::snprintf(num, sizeof num, "%.3f", st.commonDelayMs);
  std::string s = std::string("  live: foreign=") + (st.foreign ? "yes" : "no") + " liveDevice='" + st.liveDevice +
                  "' commonDelayMs=" + num + " liveBlocksHeld=" + std::to_string(st.liveBlocksHeld) +
                  " residuals=" + quotedList(st.residuals) + " deviceNotices=" + quotedList(st.deviceNotices);
  if (!st.liveError.empty()) s += " liveError='" + st.liveError + "'";
  return s;
}

}  // namespace rackbridge::bridge::cli
