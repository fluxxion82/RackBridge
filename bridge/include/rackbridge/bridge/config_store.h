#pragma once
#include <sys/types.h>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include "rackbridge/config.h"

namespace rackbridge::bridge {

// Task 22/23 fixes: the reading half of ConfigStore::load(), which can never write (bridge_cli's --print-studio and its
// run overrides use only these, so a file that changes between a check and a load cannot make them write).
// readConfigText: `file`'s bytes into `out`; false when it cannot be opened or read (nothing is created). configFromFileText:
// a config.json's bytes as load() takes them, with no file system access at all: studioConfigFromJson's config; a text that
// does not parse but names "modules" (a hand-edited v3 studio) refused and kept as read (version 3, origin Explicit,
// studioRefused "config.json does not parse: <error>", studioAsRead the text); nullopt with `error` for anything else (load()
// renames such a file to config.json.broken and writes the defaults). Any thread; allocates.
bool readConfigText(const std::filesystem::path& file, std::string& out);
std::optional<StudioConfig> configFromFileText(const std::string& text, std::string& error);

// Main thread (allocates, touches the file system). Never throws.
class ConfigStore {
public:
  explicit ConfigStore(std::filesystem::path dir);
  // ~/Library/Application Support/RackBridge, or $RACKBRIDGE_CONFIG_DIR when it is set and not empty (tests).
  static std::filesystem::path defaultDir();
  // ~/Library/Application Support/RackBridge, whatever the environment says ($HOME, else the passwd entry).
  static std::filesystem::path userDir();
  // Creates the directory and writes the first-run setup (firstRunConfig: Phase G, an empty setup that names no device)
  // when config.json is missing; a file that is not a JSON object is renamed to config.json.broken (replacing an older
  // one) and the first-run setup is written in its place; one that names "modules" (a hand-edited v3 studio) is refused
  // instead and left as it is (studioRefused, studioAsRead its text). A file that exists but cannot be read
  // (permissions, an I/O error; Phase G review round 1) yields the first-run setup refused with why and the path
  // ("<path> cannot be read (…)", studioAsRead "{}" so no edit clears it): nothing is saved over it (saveOutcome
  // withholds a refused studio), and a setup applied later (which clears the refusal) first keeps it as
  // config.json.unreadable (write). An unwritable directory yields the first-run setup without touching anything. A file whose
  // "version" is below 2 (M1's) loads as the normalised version 2 (identity trims, version 2) and the file is left
  // untouched: a save-back would be a read-modify-write that can overwrite another process's newer save (save()
  // holds no interprocess lock). The next save() writes version 2.
  StudioConfig load();
  // Atomic: writes a unique temporary (mkstemp, config.json.XXXXXX in the same directory), then renames it over
  // config.json, so two processes saving at once never interleave their bytes (the last rename wins).
  // M7 (design §5.2, §5.3): false, and nothing written, for a config whose studio was refused (c.studioRefused) or
  // fails studioError() (the studio toJson would write; review fix batch B): the
  // file stays as the user left it. The one backup, config.v2.json: a copy of config.json made once (temporary, rename),
  // before the first save that writes the studio over a file of version 1 or 2, never replaced afterwards (writeBackup).
  // A backup that is due and fails fails the save: nothing is written, config.json stays the v1/v2 file.
  // Phase G review round 2: over the file the last load found unreadable, the complete temporary is written and synced,
  // then that file is hard-linked to the first free recovery name (config.json.unreadable, then .unreadable.1, .2, …;
  // never replacing one), then the temporary is renamed over config.json. That file is never moved, renamed or deleted:
  // a link that cannot be made, or an install that fails, fails the save with config.json as it was (the temporary
  // removed). A different file at config.json by then (another store saved first) is saved over without a copy.
  // Phase G review round 3: the directory is synced after the recovery link (a failure fails the save before the
  // install) and after the install (a failure there still counts as saved: the file is in place, only its durability
  // is uncertain).
  bool save(const StudioConfig& c) { return saveOutcome(c) == SaveOutcome::Saved; }
  // Gate F #4: why save() returned false. Withheld: by design, a refused studio or one studioError() refuses (the file
  // stays as the user left it; callers keep such a config for the session only, as before). Failed: the file system
  // refused the write (an unwritable directory, a full disk, a backup that is due and fails): callers change nothing.
  enum class SaveOutcome : uint8_t { Saved, Withheld, Failed };
  SaveOutcome saveOutcome(const StudioConfig& c);
  // The backup's publication: `text` as config.v2.json, written to a temporary and renamed without replacing
  // (renamex_np RENAME_EXCL), so two saves racing on a first backup never replace one another's. True when it was written
  // or a config.v2.json already exists (that one stays); false when it could not be written.
  bool writeBackup(const std::string& text) const;
  const std::filesystem::path& dir() const { return dir_; }
  // M7 (design §5.2): the refused studio's recovery draft, "start from a fresh migrated studio": c (its trims, inputs
  // switch) with the studio config.v2.json's v2 keys migrate to when that backup reads (withMigratedStudio), else
  // (Phase G) an empty setup (withEmptyStudio: no rig is invented); no per-device correction (deviceTrimMs) carries
  // over, its ids named the refused studio's devices. Gate F fixes (H6, Note 6): the backup's input trims (by input port and device UID, as its
  // migration keeps them) over c's of the same identity; the defaults-only draft keeps c's alone. Nothing is saved: the
  // user applies the draft.
  StudioConfig migratedDraft(const StudioConfig& c) const;
  // TEST-ONLY seam: the file operations write() makes on the way to config.json; nullptr is the real call.
  struct FileOps {
    int (*fsync)(int fd) = nullptr;                         // the temporary's sync
    int (*link)(const char* from, const char* to) = nullptr;     // the recovery copy of an unreadable config.json
    int (*rename)(const char* from, const char* to) = nullptr;   // the install over config.json
    int (*dirSync)(const char* dir) = nullptr;   // the directory's fsync, after the recovery link and after the install
  };
  void setFileOpsForTesting(const FileOps& ops) { ops_ = ops; }
  // Why the last saveOutcome() failed, in plain words for the editor, when the store knows more than "the file system
  // refused it": the recovery copy of an unreadable config.json could not be made (its reason, and what to do). Empty
  // otherwise (callers then report kConfigSaveFailed); cleared by every saveOutcome().
  const std::string& failure() const { return failure_; }
private:
  bool write(const StudioConfig& c);   // saveOutcome's file system part: the backup when due, the temporary, the rename
  StudioConfig unreadableConfig(const std::filesystem::path& file, const std::string& why);
  // write()'s recovery copy: true when the file found unreadable is linked to a recovery name (or one already is), is
  // gone, or was replaced by another file since the load; false when it is there and no link could be made.
  bool keepUnreadable(const std::filesystem::path& file);
  std::filesystem::path dir_;
  FileOps ops_;
  std::string failure_;
  // Phase G review: the last load found config.json but could not read it (that file's device and inode, when stat
  // told them); the next write keeps it, and only a successful install clears this.
  bool unreadable_{false};
  bool unreadableKnown_{false};
  dev_t unreadableDev_{0};
  ino_t unreadableIno_{0};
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
