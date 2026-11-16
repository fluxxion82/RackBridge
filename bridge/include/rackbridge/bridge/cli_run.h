#pragma once
// M7 Task 23: bridge_cli's studio for one run and its timing line.
//  - --device NAME sets the record of the instances' device (defaultInstanceDevice: module es8's device, else the first)
//    and --live-device NAME Live's device record, for this run only: the user's config.json is read, never written. The
//    edited config goes to a scratch directory (writeRunConfig) that bridge_cli hands to the bridge as
//    $RACKBRIDGE_CONFIG_DIR before Bridge::shared() reads it, written as v3 (toJson: no v2 device key). A record given a
//    name (a new one or its own: Task 22/23 fixes, a stored UID never falls back to the name) is found by the name rule
//    (uid ""), its modules keep their channels, its deviceTrimMs and deviceBufferFrames are dropped (they were measured
//    and set for the device the UID named; the Hardware page's Replace does the same), and Live's device stays where it
//    was (as Replace leaves it).
//  - liveStatusLine: the M7 status fields (--status, and every bridge mode's status period): foreign, liveDevice,
//    commonDelayMs, liveBlocksHeld, residuals, deviceNotices, and Live's timing error while there is one.
// Header-only (nlohmann through cli_studio.h is not needed here). Main thread (allocates, reads the file system).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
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

// A config.json's bytes as the bridge would load them into `out` (0), with no file system access at all
// (configFromFileText): a text that is not a config (not JSON, no "modules") is refused (1, `err`; `label` names the file).
inline int runConfigFromText(const std::string& text, const std::string& label, StudioConfig& out, std::string& err) {
  std::string why;
  std::optional<StudioConfig> c = configFromFileText(text, why);
  if (!c) {
    err = label + " is not a config (" + why + "); left as it is";
    return 1;
  }
  out = std::move(*c);
  return 0;
}

// <dir>/config.json as the bridge would load it, without writing anything (Task 22/23 fixes: read once by readConfigText
// and parsed by runConfigFromText; nothing here can create, rename or write a file): no config.json reads the first-run
// setup (Phase G: empty; the bridge would write it at its first start); a file that is not a config is refused (1, `err`) rather than renamed to
// config.json.broken as ConfigStore::load() would.
inline int loadForRun(const std::filesystem::path& dir, StudioConfig& out, std::string& err) {
  const std::filesystem::path file = dir / "config.json";
  std::string text;
  if (!readConfigText(file, text)) {
    std::error_code ec;
    if (!std::filesystem::exists(file, ec) && !ec) {
      out = firstRunConfig();
      return 0;
    }
    err = "cannot read " + file.string();
    return 1;
  }
  return runConfigFromText(text, file.string(), out, err);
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
    // Task 22/23 fixes: the same name too. A record's stored UID never falls back to its name (resolveStudioDevice), so
    // keeping it would refuse another unit of that name as "not connected" although the user named the device.
    lines.push_back(id + ": '" + it->name + "' -> '" + *o.device +
                    "' for this run (found by name; its modules keep their channels; its trim and buffer size, the previous "
                    "device's, are dropped)");
    it->uid.clear();
    it->name = *o.device;
    next.deviceTrimMs.erase(id);
    next.deviceBufferFrames.erase(id);
  }
  if (o.liveDevice) {
    LiveDevice& l = next.studio.liveDevice;
    lines.push_back("Live's device: '" + l.name + "' -> '" + *o.liveDevice + "' for this run (found by name)");
    l.uid.clear();
    l.name = *o.liveDevice;
  }
  if (const std::string e = studioError(next.studio); !e.empty()) return "with --device / --live-device the studio is refused: " + e;
  next.origin = StudioOrigin::Explicit;   // as the scratch file reads back: v3 with its studio
  c = std::move(next);
  if (notes) notes->insert(notes->end(), lines.begin(), lines.end());
  return {};
}

// writeRunConfig's file steps (tests inject failures: a full disk cannot be made in a test). Each mirrors its stdio call:
// open (fopen "wb": nullptr on failure), write (fwrite of n bytes: the count written), flush and close (0, or EOF).
struct RunFileOps {
  std::function<FILE*(const char*)> open = [](const char* path) { return std::fopen(path, "wb"); };
  std::function<size_t(const void*, size_t, FILE*)> write = [](const void* p, size_t n, FILE* f) { return std::fwrite(p, 1, n, f); };
  std::function<int(FILE*)> flush = [](FILE* f) { return std::fflush(f); };
  std::function<int(FILE*)> close = [](FILE* f) { return std::fclose(f); };
};

// A new scratch directory (under the system's temporary directory) holding `c` as config.json (toJson: v3, no v2
// device key). Returns the directory, or nullopt with `err`. The caller removes it (std::filesystem::remove_all).
// Task 22/23 fixes: every step is checked (open, a short write, the flush, the close: a buffered write can fail only at
// fclose, ENOSPC); on any failure the directory is removed and nullopt returned, so the caller stops before the bridge
// would read an empty or partial file and run the defaults instead of the studio asked for.
inline std::optional<std::filesystem::path> writeRunConfig(const StudioConfig& c, std::string& err, const RunFileOps& ops = {}) {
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
  const std::filesystem::path file = dir / "config.json";
  const std::string text = toJson(c);
  bool ok = false;
  if (FILE* f = ops.open(file.c_str())) {
    ok = ops.write(text.data(), text.size(), f) == text.size();
    ok = ops.flush(f) == 0 && ok;
    ok = ops.close(f) == 0 && ok;   // closed whatever happened before
  }
  if (!ok) {
    std::filesystem::remove_all(dir, ec);
    err = "cannot write " + file.string();
    return std::nullopt;
  }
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
