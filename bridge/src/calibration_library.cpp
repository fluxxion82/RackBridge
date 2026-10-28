#include "rackbridge/bridge/calibration_library.h"
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/calibration_format.h"

namespace rackbridge::bridge {

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxNameBytes = 64;
constexpr int kMinNotes = 2;
constexpr off_t kMaxFileBytes = 1 << 20;   // a Silent Way table is a few KB; refuse anything above 1 MiB

enum class Read { Ok, Unreadable, TooLarge };

Read readFile(const fs::path& p, std::string& out) {
  struct stat st;
  if (::stat(p.c_str(), &st) != 0) return Read::Unreadable;
  if (S_ISREG(st.st_mode) && st.st_size > kMaxFileBytes) return Read::TooLarge;
  std::ifstream in(p, std::ios::binary);
  if (!in) return Read::Unreadable;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  if (in.bad()) return Read::Unreadable;
  return out.size() > static_cast<size_t>(kMaxFileBytes) ? Read::TooLarge : Read::Ok;
}

// The refusal shared by load() and import(): a table needs kMinNotes calibrated notes (filled() cannot interpolate
// fewer). `file` names the file in the message.
bool enoughNotes(const CalibrationTable& t, const std::string& file, std::string& error) {
  const int n = t.count();
  if (n >= kMinNotes) return true;
  error = file + ": " + std::to_string(n) + (n == 1 ? " calibrated note" : " calibrated notes") +
          " (a table needs at least " + std::to_string(kMinNotes) + ")";
  return false;
}

bool isTxt(const fs::path& p) {
  std::string ext = p.extension().string();
  for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext == ".txt";
}

// Writes text to a new, uniquely named "<dir>/.import.XXXXXX" (mkstemp; the leading '.' keeps it out of rescan());
// returns its path, or empty on failure (nothing left behind).
fs::path writeTemp(const fs::path& dir, const std::string& text) {
  std::string tmpl = (dir / ".import.XXXXXX").string();
  const int fd = ::mkstemp(tmpl.data());
  if (fd < 0) return {};
  ::fchmod(fd, 0644);   // mkstemp creates 0600; a table is an ordinary user file
  FILE* f = ::fdopen(fd, "wb");
  if (!f) { ::close(fd); ::unlink(tmpl.c_str()); return {}; }
  bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  ok = std::fflush(f) == 0 && ok;
  ok = ::fsync(::fileno(f)) == 0 && ok;
  ok = std::fclose(f) == 0 && ok;
  if (!ok) { ::unlink(tmpl.c_str()); return {}; }
  return fs::path(tmpl);
}

}  // namespace

CalibrationLibrary::CalibrationLibrary(fs::path dir) : dir_(std::move(dir)) {}

fs::path CalibrationLibrary::defaultDir() { return ConfigStore::defaultDir() / "calibrations"; }

bool CalibrationLibrary::validName(const std::string& name) {
  if (name.empty() || name.size() > kMaxNameBytes) return false;
  for (const char c : name) {
    const auto u = static_cast<unsigned char>(c);
    if (c == '/' || u < 0x20 || u == 0x7F) return false;   // no separator, no control byte (NUL, CR, LF, tab, ESC, DEL...)
  }
  if (name.front() == '.') return false;
  const auto blank = [](char c) { return c == ' ' || c == '\t'; };
  return !blank(name.front()) && !blank(name.back());
}

void CalibrationLibrary::rescan() {
  std::string ignored;
  rescan(ignored);
}

bool CalibrationLibrary::rescan(std::string& error) {
  try {
    std::vector<std::string> found;
    std::error_code ec;
    fs::directory_iterator it(dir_, ec);
    if (ec == std::errc::no_such_file_or_directory) {   // a missing directory lists nothing
      names_.clear();
      error.clear();
      return true;
    }
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
      const fs::path& p = it->path();
      std::error_code typeEc;
      if (!isTxt(p) || !it->is_regular_file(typeEc) || typeEc) continue;
      std::string stem = p.stem().string();
      if (validName(stem)) found.push_back(std::move(stem));
    }
    if (ec) { error = "cannot read " + dir_.string(); return false; }   // never install a partial list
    std::sort(found.begin(), found.end());
    names_ = std::move(found);
    error.clear();
    return true;
  } catch (...) {   // bad_alloc and friends: the contract is "never throws"; names_ keeps the last good listing
    error = "out of memory";
    return false;
  }
}

std::optional<CalibrationTable> CalibrationLibrary::load(const std::string& name, std::string& error) const {
  try {
    if (!validName(name)) { error = "invalid table name"; return std::nullopt; }
    const fs::path file = pathOf(name);
    std::error_code ec;
    if (!fs::exists(file, ec)) { error = ec ? "cannot read " + file.string() : "no such table"; return std::nullopt; }
    std::string text;
    switch (readFile(file, text)) {
      case Read::Unreadable: error = "cannot read " + file.string(); return std::nullopt;
      case Read::TooLarge: error = file.filename().string() + ": too large"; return std::nullopt;
      case Read::Ok: break;
    }
    auto table = silentway::parse(text, error);
    if (!table) return std::nullopt;
    if (!enoughNotes(*table, file.filename().string(), error)) return std::nullopt;
    error.clear();
    return table;
  } catch (...) {
    error = "out of memory";
    return std::nullopt;
  }
}

bool CalibrationLibrary::import(const fs::path& source, const std::string& name, std::string& error) {
  try {
    if (!validName(name)) { error = "invalid table name"; return false; }
    const fs::path target = pathOf(name);
    std::error_code ec;
    const bool exists = fs::exists(target, ec);
    if (ec) { error = "cannot read " + dir_.string(); return false; }
    if (exists) { error = "a table named \"" + name + "\" exists"; return false; }
    const std::string srcName = source.filename().string();
    std::string text;
    switch (readFile(source, text)) {
      case Read::Unreadable: error = srcName + ": cannot read"; return false;
      case Read::TooLarge: error = srcName + ": too large"; return false;
      case Read::Ok: break;
    }
    std::string why;
    const auto table = silentway::parse(text, why);
    if (!table) { error = srcName + ": " + why; return false; }
    if (!enoughNotes(*table, srcName, error)) return false;
    fs::create_directories(dir_, ec);
    if (ec) { error = "cannot create " + dir_.string(); return false; }
    // The source's own bytes, never silentway::format (which drops blank lines and folds duplicates).
    const fs::path tmp = writeTemp(dir_, text);
    if (tmp.empty()) { error = "cannot write " + target.string(); return false; }
    // RENAME_EXCL fails with EEXIST rather than replacing a table that appeared since the pre-check above.
    bool placed = ::renamex_np(tmp.c_str(), target.c_str(), RENAME_EXCL) == 0;
    const int renameErrno = errno;
    if (!placed && renameErrno == ENOTSUP) {   // a file system without exclusive rename: the plain rename
      fs::rename(tmp, target, ec);
      placed = !ec;
    }
    if (!placed) {
      std::error_code ignored;
      fs::remove(tmp, ignored);
      error = renameErrno == EEXIST ? "a table named \"" + name + "\" exists" : "cannot write " + target.string();
      return false;
    }
    error.clear();
    rescan();
    return true;
  } catch (...) {
    error = "out of memory";
    return false;
  }
}

bool CalibrationLibrary::remove(const std::string& name, std::string& error) {
  try {
    if (!validName(name)) { error = "invalid table name"; return false; }
    const fs::path file = pathOf(name);
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(file, ec);
    if (ec == std::errc::no_such_file_or_directory || (!ec && st.type() == fs::file_type::not_found)) {
      error = "no such table";
      return false;
    }
    if (ec) { error = "cannot remove " + file.string(); return false; }
    // Only what rescan() lists (a regular file) or a link to one; a directory named "x.txt" is not a table.
    if (st.type() != fs::file_type::regular && st.type() != fs::file_type::symlink) {
      error = "no such table";
      return false;
    }
    const bool removed = fs::remove(file, ec);
    rescan();
    if (ec) { error = "cannot remove " + file.string(); return false; }
    if (!removed) { error = "no such table"; return false; }
    error.clear();
    return true;
  } catch (...) {
    error = "out of memory";
    return false;
  }
}

}  // namespace rackbridge::bridge
