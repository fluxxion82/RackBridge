#include "rackbridge/bridge/config_store.h"
#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <system_error>
#include <utility>

namespace rackbridge::bridge {

namespace fs = std::filesystem;

bool readConfigText(const fs::path& p, std::string& out) {
  FILE* f = std::fopen(p.c_str(), "rb");
  if (!f) return false;
  out.clear();
  char buf[4096];
  size_t n = 0;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  const bool ok = std::ferror(f) == 0;
  std::fclose(f);
  return ok;
}

std::optional<StudioConfig> configFromFileText(const std::string& text, std::string& error) {
  // An older file (M1's version 1) loads as the normalised version 2 and is left as it is: rewriting it here would
  // be a read-modify-write that can rename a stale copy over another process's newer save. The next save writes v2.
  if (auto c = studioConfigFromJson(text, error)) return c;
  // Review fix (Opus Phase A #6): a hand-edited v3 studio that no longer parses is refused and left as it is (design
  // §5.2), not replaced by the defaults; M6's rename stays for any other broken file.
  if (text.find("\"modules\"") == std::string::npos) return std::nullopt;
  StudioConfig r;
  r.version = 3;
  r.origin = StudioOrigin::Explicit;
  r.studioRefused = "config.json does not parse: " + error;
  r.studioAsRead = text;
  return r;
}

namespace {

// Writes text to a new, uniquely named file next to `target` (mkstemp); returns its path, or empty on failure
// (nothing left behind).
fs::path writeTemp(const fs::path& target, const std::string& text, int (*syncFile)(int) = ::fsync) {
  std::string tmpl = target.string() + ".XXXXXX";
  const int fd = ::mkstemp(tmpl.data());
  if (fd < 0) return {};
  ::fchmod(fd, 0644);   // mkstemp creates 0600; the config is an ordinary user file
  FILE* f = ::fdopen(fd, "wb");
  if (!f) { ::close(fd); ::unlink(tmpl.c_str()); return {}; }
  bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  ok = std::fflush(f) == 0 && ok;
  ok = syncFile(::fileno(f)) == 0 && ok;
  ok = std::fclose(f) == 0 && ok;
  if (!ok) { ::unlink(tmpl.c_str()); return {}; }
  return fs::path(tmpl);
}

// The directory's entries made durable (a new name, a rename): fsync on the directory itself. 0, else -1 with errno.
int syncDirectory(const char* dir) {
  const int fd = ::open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return -1;
  const int r = ::fsync(fd);
  const int saved = errno;
  ::close(fd);
  errno = saved;
  return r;
}

}  // namespace

ConfigStore::ConfigStore(fs::path dir) : dir_(std::move(dir)) {}

fs::path ConfigStore::defaultDir() {
  if (const char* o = std::getenv("RACKBRIDGE_CONFIG_DIR"); o && *o) return fs::path(o);
  return userDir();
}

fs::path ConfigStore::userDir() {
  const char* home = std::getenv("HOME");
  if (!home || !*home) {
    const passwd* pw = ::getpwuid(::getuid());
    home = pw ? pw->pw_dir : "/tmp";
  }
  return fs::path(home) / "Library" / "Application Support" / "RackBridge";
}

StudioConfig ConfigStore::load() {
  try {
    const fs::path file = dir_ / "config.json";
    std::error_code ec;
    // Phase G: a new install (or a file replaced) starts with an empty setup, never a device of anyone's rig.
    if (!fs::exists(file, ec)) {
      if (ec) return unreadableConfig(file, ec.message());   // whether it is there cannot be told: never written over
      StudioConfig d = firstRunConfig();
      save(d);
      return d;
    }
    std::string text;
    if (!readConfigText(file, text)) return unreadableConfig(file, std::strerror(errno));
    unreadable_ = false;
    std::string error;
    if (auto c = configFromFileText(text, error)) return *c;
    fs::rename(file, dir_ / "config.json.broken", ec);   // replaces an older .broken
    StudioConfig d = firstRunConfig();
    if (!ec) save(d);
    return d;
  } catch (...) {   // bad_alloc and friends: the contract is "never throws"
    return firstRunConfig();
  }
}

StudioConfig ConfigStore::unreadableConfig(const fs::path& file, const std::string& why) {
  unreadable_ = true;
  struct stat st;
  unreadableKnown_ = ::stat(file.c_str(), &st) == 0;   // which file it was: write() keeps that one, never a replacement
  unreadableDev_ = unreadableKnown_ ? st.st_dev : 0;
  unreadableIno_ = unreadableKnown_ ? st.st_ino : 0;
  StudioConfig c = firstRunConfig();
  c.studioRefused = file.string() + " cannot be read (" + why + ")";
  c.studioAsRead = "{}";   // a refusal no edit recomputes (studioEditRefusal); an applied setup clears it (studio_apply)
  return c;
}

StudioConfig ConfigStore::migratedDraft(const StudioConfig& c) const {
  StudioConfig d = c;
  const StudioConfig defaults;
  d.deviceName = defaults.deviceName;
  d.es8OutDeviceChannels = defaults.es8OutDeviceChannels;
  d.es8InDeviceChannels = defaults.es8InDeviceChannels;
  d.es5Enabled = defaults.es5Enabled;
  d.es8OutScale = defaults.es8OutScale;
  d.es8OutOffset = defaults.es8OutOffset;
  bool fromBackup = false;
  try {
    std::string text, error;
    if (readConfigText(dir_ / "config.v2.json", text))
      if (const auto old = studioConfigFromJson(text, error); old && old->origin == StudioOrigin::Migrated) {
        fromBackup = true;
        d.deviceName = old->deviceName;
        d.es8OutDeviceChannels = old->es8OutDeviceChannels;
        d.es8InDeviceChannels = old->es8InDeviceChannels;
        d.es5Enabled = old->es5Enabled;
        d.es8OutScale = old->es8OutScale;
        d.es8OutOffset = old->es8OutOffset;
        // Gate F fixes (H6, Note 6): the backup's input trims as its migration keeps them (by input port, "es8.in<n>",
        // and device UID), each over the refused config's trim of that identity; the refused config's others stay.
        // Review #1: merged as the reader accepted them, never judged against the refused studio still in `d`.
        for (const InputTrim& t : old->inputTrims) storeInputTrim(d.inputTrims, t);
      }
  } catch (...) {
  }
  // Review fix (Opus Phase A #7): the per-device corrections were keyed by the refused studio's device ids, which the
  // draft hands out afresh (its dev1 is the migrated device, whatever the refused dev1 was): none carries over.
  d.deviceTrimMs.clear();
  d.deviceBufferFrames.clear();   // Task 15b: keyed by those ids too
  // Phase G: without the backup, no rig is invented: the recovery is an empty setup the user fills from what is detected.
  return fromBackup ? withMigratedStudio(d) : withEmptyStudio(d);
}

bool ConfigStore::writeBackup(const std::string& text) const {
  try {
    const fs::path dest = dir_ / "config.v2.json";
    const fs::path t = writeTemp(dest, text);
    if (t.empty()) return false;
    // Atomic and never replacing: the name is published only while nothing holds it; an existing backup (another save
    // made it first) is success, and ours goes.
    if (::renamex_np(t.c_str(), dest.c_str(), RENAME_EXCL) == 0) return true;
    const bool exists = errno == EEXIST;
    ::unlink(t.c_str());
    return exists;
  } catch (...) {
    return false;
  }
}

ConfigStore::SaveOutcome ConfigStore::saveOutcome(const StudioConfig& c) {
  failure_.clear();
  try {
    if (!c.studioRefused.empty()) return SaveOutcome::Withheld;   // M7: a refused studio's file is left as it is (§5.2)
    // Review fix batch B (Codex #2): nor is a studio studioError() refuses ever written, whoever saves (the input switch,
    // a trim, setConfig): checked on the studio the writer serialises (toJson syncs a migrated one to its v2 fields).
    StudioConfig written = c;
    syncMigratedStudio(written);
    if (!studioError(written.studio).empty()) return SaveOutcome::Withheld;
  } catch (...) {
    return SaveOutcome::Failed;
  }
  return write(c) ? SaveOutcome::Saved : SaveOutcome::Failed;
}

bool ConfigStore::write(const StudioConfig& c) {
  try {
    std::error_code ec;
    fs::create_directories(dir_, ec);
    if (ec) return false;
    const fs::path file = dir_ / "config.json";
    const std::string text = toJson(c);
    if (struct stat st; ::lstat((dir_ / "config.v2.json").c_str(), &st) != 0) {
      // M7: before the first v3 save over a v1/v2 file, keep that file once. Review fixes (Codex A3, Opus Phase A #5):
      // published without replacing (writeBackup), and a backup that is due and fails fails the save, so config.json
      // stays the v1/v2 file and the next save tries again.
      std::string old, error;
      int fileVersion = 0;
      if (readConfigText(file, old) && studioConfigFromJson(old, error, &fileVersion) && fileVersion < 3 && !writeBackup(old)) return false;
    }
    int (*const renameFile)(const char*, const char*) = ops_.rename ? ops_.rename : ::rename;
    const fs::path tmp = writeTemp(file, text, ops_.fsync ? ops_.fsync : ::fsync);   // complete and synced first
    if (tmp.empty()) return false;
    // Phase G review round 2: the file the last load could not read is kept, never moved, renamed or deleted: a hard
    // link to a free recovery name (link never replaces), made only now that the replacement is complete. When no link
    // can be made the save fails and config.json stays as it was. Another store's replacement (a different file at
    // config.json) is not kept: that save is an ordinary save over it.
    if (unreadable_ && !keepUnreadable(file)) {
      std::error_code ignored;
      fs::remove(tmp, ignored);
      return false;
    }
    if (renameFile(tmp.c_str(), file.c_str()) != 0) {   // the original, never moved, is still at config.json
      std::error_code ignored;
      fs::remove(tmp, ignored);
      return false;
    }
    // The rename made durable. Its sync failing still counts as saved: the new file is installed and read back by every
    // load; only whether it survives a power loss is uncertain, and SaveOutcome has no "saved, but" to say so.
    (ops_.dirSync ? ops_.dirSync : syncDirectory)(dir_.c_str());
    unreadable_ = false;
    return true;
  } catch (...) {
    return false;
  }
}

bool ConfigStore::keepUnreadable(const fs::path& file) {
  struct stat now;
  if (::stat(file.c_str(), &now) != 0) {
    if (errno == ENOENT) return true;   // gone: nothing to keep
  } else if (unreadableKnown_ && (now.st_dev != unreadableDev_ || now.st_ino != unreadableIno_)) {
    return true;                        // replaced since the load (another store's save): not the file found unreadable
  }
  int (*const linkFile)(const char*, const char*) = ops_.link ? ops_.link : ::link;
  std::string why = "1000 recovery copies already exist";
  bool kept = false;
  for (int n = 0; n < 1000 && !kept; ++n) {
    const fs::path name = dir_ / ("config.json.unreadable" + (n == 0 ? std::string() : "." + std::to_string(n)));
    if (linkFile(file.c_str(), name.c_str()) == 0) { kept = true; break; }
    if (errno != EEXIST) {
      const int e = errno;
      why = e == EPERM || e == ENOTSUP || e == EXDEV ? std::string("this disk does not allow a second name for a file")
                                                     : std::string(std::strerror(e));
      break;
    }
    struct stat there;   // a copy already made of this very file (an earlier save that failed later) is enough
    kept = ::stat(name.c_str(), &there) == 0 && ::stat(file.c_str(), &now) == 0 && there.st_dev == now.st_dev &&
           there.st_ino == now.st_ino;
  }
  // The copy made durable before config.json is replaced: a sync that fails fails the save (the copy may stay: harmless).
  if (kept && (ops_.dirSync ? ops_.dirSync : syncDirectory)(dir_.c_str()) != 0) {
    why = std::string("the copy could not be written to disk: ") + std::strerror(errno);
    kept = false;
  }
  if (!kept)
    failure_ = "could not keep a copy of the unreadable config.json (" + why + "), so nothing was saved. Make the file "
               "readable again and restart Live (or your host), or move it somewhere safe yourself and apply again.";
  return kept;
}

fs::path HardwareLock::defaultDir() {
  if (const char* o = std::getenv("RACKBRIDGE_LOCK_DIR"); o && *o) return fs::path(o);   // tests only
  return ConfigStore::userDir();
}

HardwareLock::HardwareLock(fs::path dir) : path_(std::move(dir) / "bridge.lock") {}

HardwareLock::~HardwareLock() { unlock(); }

bool HardwareLock::tryLock() {
  if (fd_ >= 0) return false;
  std::error_code ec;
  fs::create_directories(path_.parent_path(), ec);
  const int fd = ::open(path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
  if (fd < 0) return false;
  if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
    ::close(fd);
    return false;
  }
  fd_ = fd;
  return true;
}

void HardwareLock::unlock() {
  if (fd_ < 0) return;
  ::flock(fd_, LOCK_UN);
  ::close(fd_);
  fd_ = -1;
}

}  // namespace rackbridge::bridge
