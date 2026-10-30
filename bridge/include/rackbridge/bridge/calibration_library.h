#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/calibration_sidecar.h"
#include "rackbridge/pitch.h"

namespace rackbridge::bridge {

// The calibration library (M2 design §6, M3 design §4.3): one Silent Way file per table, "<dir>/<name>.txt", and for a
// table the calibrator made, its measurements in "<dir>/<name>.json" (the sidecar; never listed). Only files with the
// lowercase ".txt" extension are tables ("x.TXT" is not listed: load() and remove() would look for "x.txt", a
// different file on a case-sensitive volume). Main thread (allocates,
// touches the file system). Never throws. A name is 1..64 bytes, no '/', no NUL, no control byte (below 0x20 or 0x7F), not
// starting with '.', not starting or ending with a space or tab; the file name is the name plus ".txt". The plug-in's instance
// state stores names; a name with no file shows an error on its voice row and the voice plays Linear.
// Never include this from a file under -Werror=function-effects: tables reach the render thread by value through
// RoleSettings, never through the library.
// renamex_np(from, to, RENAME_EXCL)'s shape: 0, or -1 with errno set.
using RenameExclusive = int (*)(const char* from, const char* to);
// Moves `from` to `to` without ever replacing `to`: `rename` (nullptr: renamex_np with RENAME_EXCL), and when that
// fails with ENOTSUP (a file system without exclusive rename) link(from, to), which fails with EEXIST if `to` exists,
// atomically, on any POSIX file system, then unlink(from). Never a plain, replacing rename. Returns 0, or the errno of
// the failure (EEXIST: `to` exists); on failure `from` is left for the caller to remove. import() uses it; `rename` is
// a parameter so a test can take the link path.
int moveExclusive(const char* from, const char* to, RenameExclusive rename = nullptr);

class CalibrationLibrary {
public:
  explicit CalibrationLibrary(std::filesystem::path dir);   // creates nothing; rescan() lists what is there
  static std::filesystem::path defaultDir();                 // ConfigStore::defaultDir() / "calibrations"
  static bool validName(const std::string& name);
  const std::filesystem::path& dir() const { return dir_; }
  std::vector<std::string> names() const { return names_; }  // sorted, as of the last rescan()/import()/remove()
  // Every "<valid name>.txt" that is a regular file or a link to one (lowercase ".txt" only; the content is read by
  // load()). A missing directory lists nothing, and a link to nothing is not a table; any other error, the
  // directory's or an entry's (a link whose target cannot be examined), fails the scan: names() keeps its last
  // listing (never a partial one) and the bool form reports "cannot read <dir>".
  void rescan();                                             // rescan(std::string&), discarding the message
  bool rescan(std::string& error);
  // Parses the file (a regular file of at most 1 MiB, at least two calibrated notes, as import() requires); error:
  // "no such table", why it could not be read ("<file>: not a regular file", "<file>: too large", "cannot read
  // <path>"), or the parser's reason. Clears error on success. Reads never block: a FIFO is refused without waiting
  // for a writer, and at most 1 MiB + 1 bytes are read whatever the file grows to.
  std::optional<CalibrationTable> load(const std::string& name, std::string& error) const;
  // Reads source, parses it to validate it, then copies the ORIGINAL bytes to "<name>.txt" (a temporary renamed
  // into place, as ConfigStore does): the library's file is byte-identical to the Silent Way file, so a table can
  // be diffed against its source and nothing is lost to re-serialisation. Refuses an invalid name, an existing
  // name, an unreadable, non-regular, too large (1 MiB) or unparsable source, a source with fewer than two calibrated
  // notes (filled() could not interpolate it), or an unwritable directory (created if missing). Never replaces a
  // table: one created after the existence check fails the import with "exists" (moveExclusive). A "<name>.json"
  // without its table refuses the name ("name in use"): it may be a save in progress, and an imported table must
  // never show another table's curve. Rescans on success.
  bool import(const std::filesystem::path& source, const std::string& name, std::string& error);
  // Deletes the file (a regular file or symlink only) and its sidecar if there is one (first: a sidecar that cannot be
  // removed fails the call with "cannot remove <path>" and leaves the table); false (with a reason) if the table did
  // not exist.
  bool remove(const std::string& name, std::string& error);
  // A calibrator run's table and its sidecar: toJson(sidecar) to "<name>.json", then silentway::format(table) to
  // "<name>.txt", each written to a temporary and moved into place with moveExclusive, in that order: the table is
  // listed only once its sidecar is there, and each file is created by this call or not at all. Refuses an invalid
  // name, an existing table ("a table named ... exists"), an existing "<name>.json" of any kind ("name in use": a
  // sidecar is never deleted on the strength of an earlier check, it may be another save's), a table with fewer than
  // two notes, an unwritable directory (created if missing). When the table cannot be placed, the sidecar this call
  // just created is removed again: a failed save leaves the library as it was. Rescans on success. prepare() then
  // commit(), then rescan().
  bool save(const std::string& name, const CalibrationTable& table, const CalibrationSidecar& sidecar, std::string& error);
  // save() in two steps, for a caller that must make the placing atomic with its own state (the plug-in's Save
  // commits under its state mutex, after its run's invalidation epoch check, M3 design §13). prepare() makes save()'s
  // checks and writes both temporaries into the directory (the slow part: no lock needed); nothing is listed or
  // placed; temporaries `out` still holds from an earlier prepare() are removed first. commit() checks the name again
  // and that no table took it since, then places them, the sidecar first, exactly as save() does, and does not
  // rescan; the temporaries are gone afterwards whatever it returns. discard() removes the temporaries of a save that
  // will not happen. A copy of a PreparedSave shares its temporaries: commit or discard one of them only.
  struct PreparedSave {
    std::string name;
    std::filesystem::path tmpSide, tmpTable;   // empty once committed or discarded
  };
  bool prepare(const std::string& name, const CalibrationTable& table, const CalibrationSidecar& sidecar,
               PreparedSave& out, std::string& error);
  bool commit(PreparedSave& p, std::string& error);
  void discard(PreparedSave& p) noexcept;
  // "<name>.json", parsed (bounded and non-blocking like load()); error "no sidecar" for a table without one (an
  // imported table), else why it could not be read or parsed. Clears error on success.
  std::optional<CalibrationSidecar> sidecar(const std::string& name, std::string& error) const;
private:
  std::filesystem::path pathOf(const std::string& name) const { return dir_ / (name + ".txt"); }
  std::filesystem::path sidecarOf(const std::string& name) const { return dir_ / (name + ".json"); }
  std::filesystem::path dir_;
  std::vector<std::string> names_;
};

}  // namespace rackbridge::bridge
