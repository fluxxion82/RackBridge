#pragma once
#include <filesystem>
#include "rackbridge/config.h"

namespace rackbridge::bridge {

// Main thread (allocates, touches the file system). Never throws.
class ConfigStore {
public:
  explicit ConfigStore(std::filesystem::path dir);
  // ~/Library/Application Support/RackBridge, or $RACKBRIDGE_CONFIG_DIR when it is set and not empty (tests).
  static std::filesystem::path defaultDir();
  // ~/Library/Application Support/RackBridge, whatever the environment says ($HOME, else the passwd entry).
  static std::filesystem::path userDir();
  // Creates the directory and writes defaults when config.json is missing; a file that is not a JSON object
  // is renamed to config.json.broken (replacing an older one) and defaults are written in its place. An
  // unreadable file or an unwritable directory yields the defaults without touching anything. A file whose
  // "version" is below 2 (M1's) loads as the normalised version 2 (identity trims, version 2) and the file is left
  // untouched: a save-back would be a read-modify-write that can overwrite another process's newer save (save()
  // holds no interprocess lock). The next save() writes version 2.
  StudioConfig load();
  // Atomic: writes a unique temporary (mkstemp, config.json.XXXXXX in the same directory), then renames it over
  // config.json, so two processes saving at once never interleave their bytes (the last rename wins).
  // M7 (design §5.2, §5.3): false, and nothing written, for a config whose studio was refused (c.studioRefused): the
  // file stays as the user left it. The one backup, config.v2.json: a copy of config.json made once (temporary, rename),
  // before the first save that writes the studio over a file of version 1 or 2, never replaced afterwards. A failed
  // backup does not fail the save.
  bool save(const StudioConfig& c);
  const std::filesystem::path& dir() const { return dir_; }
  // M7 (design §5.2): the refused studio's recovery draft, "start from a fresh migrated studio": c (its trims, inputs
  // switch and per-device settings) with the studio config.v2.json's v2 keys migrate to when that backup reads, else
  // the v2 defaults' (withMigratedStudio). Nothing is saved: the user applies the draft.
  StudioConfig migratedDraft(const StudioConfig& c) const;
private:
  std::filesystem::path dir_;
};

// flock(LOCK_EX | LOCK_NB) on <dir>/bridge.lock. flock locks belong to the open file description, so two
// opens in the same process conflict, which is exactly the AU-next-to-VST3 case; another process (bridge_cli)
// conflicts too. The kernel drops the lock when the descriptor closes, including when the process dies.
// Main thread.
class HardwareLock {
public:
  // Where every bridge looks for the lock: ConfigStore::userDir(), a fixed per-user path that ignores
  // RACKBRIDGE_CONFIG_DIR (a custom config directory must not bypass the lock). TEST-ONLY override:
  // $RACKBRIDGE_LOCK_DIR when it is set and not empty; never set it outside tests, or two bridges can drive one
  // device.
  static std::filesystem::path defaultDir();
  explicit HardwareLock(std::filesystem::path dir);
  ~HardwareLock();   // unlock()
  HardwareLock(const HardwareLock&) = delete;
  HardwareLock& operator=(const HardwareLock&) = delete;
  bool tryLock();    // false when already held by anyone, including this object; creates the directory if needed
  void unlock();     // closes the descriptor; harmless when not held
  bool held() const { return fd_ >= 0; }
private:
  std::filesystem::path path_;
  int fd_{-1};
};

}  // namespace rackbridge::bridge
