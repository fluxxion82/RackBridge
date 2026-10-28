#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/pitch.h"

namespace rackbridge::bridge {

// The calibration library (design §6): one Silent Way file per table, "<dir>/<name>.txt"; only files with the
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
  // table: one created after the existence check fails the import with "exists" (moveExclusive). Rescans on success.
  bool import(const std::filesystem::path& source, const std::string& name, std::string& error);
  // Deletes the file (a regular file or symlink only); false (with a reason) if it did not exist.
  bool remove(const std::string& name, std::string& error);
private:
  std::filesystem::path pathOf(const std::string& name) const { return dir_ / (name + ".txt"); }
  std::filesystem::path dir_;
  std::vector<std::string> names_;
};

}  // namespace rackbridge::bridge
