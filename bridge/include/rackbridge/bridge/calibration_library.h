#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/pitch.h"

namespace rackbridge::bridge {

// The calibration library (design §6): one Silent Way file per table, "<dir>/<name>.txt". Main thread (allocates,
// touches the file system). Never throws. A name is 1..64 bytes, no '/', no NUL, no CR or LF, not starting with
// '.', not starting or ending with a space or tab; the file name is the name plus ".txt". The plug-in's instance
// state stores names; a name with no file shows an error on its voice row and the voice plays Linear.
// Never include this from a file under -Werror=function-effects: tables reach the render thread by value through
// RoleSettings, never through the library.
class CalibrationLibrary {
public:
  explicit CalibrationLibrary(std::filesystem::path dir);   // creates nothing; rescan() lists what is there
  static std::filesystem::path defaultDir();                 // ConfigStore::defaultDir() / "calibrations"
  static bool validName(const std::string& name);
  const std::filesystem::path& dir() const { return dir_; }
  std::vector<std::string> names() const { return names_; }  // sorted, as of the last rescan()/import()/remove()
  void rescan();                                             // every "<valid name>.txt" (the content is read by load())
  // Parses the file; error: "no such table", why it could not be read, or the parser's reason.
  std::optional<CalibrationTable> load(const std::string& name, std::string& error) const;
  // Reads source, parses it to validate it, then copies the ORIGINAL bytes to "<name>.txt" (a temporary renamed
  // into place, as ConfigStore does): the library's file is byte-identical to the Silent Way file, so a table can
  // be diffed against its source and nothing is lost to re-serialisation. Refuses an invalid name, an existing
  // name, an unreadable or unparsable source, a source with fewer than two calibrated notes (filled() could not
  // interpolate it), or an unwritable directory (created if missing). Rescans on success.
  bool import(const std::filesystem::path& source, const std::string& name, std::string& error);
  bool remove(const std::string& name, std::string& error);   // deletes the file; false (with a reason) if it did not exist
private:
  std::filesystem::path pathOf(const std::string& name) const { return dir_ / (name + ".txt"); }
  std::filesystem::path dir_;
  std::vector<std::string> names_;
};

}  // namespace rackbridge::bridge
