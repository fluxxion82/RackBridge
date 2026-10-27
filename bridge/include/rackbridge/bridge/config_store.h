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
  // Creates the directory and writes defaults when config.json is missing; a file that is not a JSON object
  // is renamed to config.json.broken (replacing an older one) and defaults are written in its place. An
  // unreadable file or an unwritable directory yields the defaults without touching anything.
  StudioConfig load();
  bool save(const StudioConfig& c);   // atomic: write config.json.tmp, then rename over config.json
  const std::filesystem::path& dir() const { return dir_; }
private:
  std::filesystem::path dir_;
};

// flock(LOCK_EX | LOCK_NB) on <dir>/bridge.lock. flock locks belong to the open file description, so two
// opens in the same process conflict, which is exactly the AU-next-to-VST3 case; another process (bridge_cli)
// conflicts too. The kernel drops the lock when the descriptor closes, including when the process dies.
// Main thread.
class HardwareLock {
public:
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
