#include "rackbridge/bridge/calibration_library.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <system_error>
#include <utility>
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/calibration_format.h"

namespace rackbridge::bridge {

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxNameBytes = 64;
constexpr int kMinNotes = 2;
constexpr size_t kMaxFileBytes = 1 << 20;   // a Silent Way table is a few KB; refuse anything above 1 MiB

enum class Read { Ok, Unreadable, NotRegular, TooLarge };

// Owns a descriptor for the length of a read.
struct Fd {
  int fd;
  ~Fd() { if (fd >= 0) ::close(fd); }
};

// Bounded in time and size: O_NONBLOCK so opening a FIFO never waits for a writer, the opened descriptor must be a
// regular file (a FIFO, device, socket or directory is refused before any read), and at most kMaxFileBytes + 1 bytes
// are read, the extra byte only to detect a file that is (or grew) too large.
Read readFile(const fs::path& p, std::string& out) {
  const Fd f{::open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
  if (f.fd < 0) return Read::Unreadable;
  struct stat st;
  if (::fstat(f.fd, &st) != 0) return Read::Unreadable;
  if (!S_ISREG(st.st_mode)) return Read::NotRegular;
  if (st.st_size > static_cast<off_t>(kMaxFileBytes)) return Read::TooLarge;
  out.assign(kMaxFileBytes + 1, '\0');
  size_t got = 0;
  while (got < out.size()) {
    const ssize_t n = ::read(f.fd, out.data() + got, out.size() - got);
    if (n > 0) { got += static_cast<size_t>(n); continue; }
    if (n == 0) break;                    // end of file
    if (errno == EINTR) continue;
    return Read::Unreadable;              // EAGAIN included: a regular file never returns it
  }
  if (got > kMaxFileBytes) return Read::TooLarge;
  out.resize(got);
  return Read::Ok;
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

// Lowercase only: load(), remove() and import() build "<name>.txt", which on a case-sensitive volume is not "x.TXT".
bool isTxt(const fs::path& p) { return p.extension() == ".txt"; }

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

int renameExcl(const char* from, const char* to) { return ::renamex_np(from, to, RENAME_EXCL); }

// remove()'s sidecar: a regular file or a link only. True when nothing is left at `p`. Nothing else deletes a
// sidecar: save() and import() refuse a name whose "<name>.json" exists instead.
bool removeSidecarFile(const fs::path& p) {
  std::error_code ec;
  const fs::file_status st = fs::symlink_status(p, ec);
  if (ec == std::errc::no_such_file_or_directory || (!ec && st.type() == fs::file_type::not_found)) return true;
  if (ec || (st.type() != fs::file_type::regular && st.type() != fs::file_type::symlink)) return false;
  fs::remove(p, ec);
  return !ec;
}

}  // namespace

int moveExclusive(const char* from, const char* to, RenameExclusive rename) {
  if (!rename) rename = renameExcl;
  if (rename(from, to) == 0) return 0;
  if (errno != ENOTSUP) return errno;
  // No exclusive rename on this file system: link() refuses an existing `to` (EEXIST) atomically on any POSIX file
  // system. Never a plain rename, which would replace a table created since the caller's existence check.
  if (::link(from, to) != 0) return errno;
  ::unlink(from);   // placed either way; a failed unlink leaves a hidden ".import.*" that rescan() ignores
  return 0;
}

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
      if (!isTxt(p)) continue;
      std::string stem = p.stem().string();
      if (!validName(stem)) continue;
      std::error_code typeEc;
      const bool regular = it->is_regular_file(typeEc);   // follows a symlink
      // A link to nothing (ENOENT, ENOTDIR) is not a table; any other error (EACCES, EIO...) fails the scan, which
      // keeps the last listing rather than dropping a table it could not examine.
      if (typeEc && typeEc != std::errc::no_such_file_or_directory && typeEc != std::errc::not_a_directory) {
        ec = typeEc;
        break;
      }
      if (regular) found.push_back(std::move(stem));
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
      case Read::NotRegular: error = file.filename().string() + ": not a regular file"; return std::nullopt;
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
      case Read::NotRegular: error = srcName + ": not a regular file"; return false;
      case Read::TooLarge: error = srcName + ": too large"; return false;
      case Read::Ok: break;
    }
    std::string why;
    const auto table = silentway::parse(text, why);
    if (!table) { error = srcName + ": " + why; return false; }
    if (!enoughNotes(*table, srcName, error)) return false;
    fs::create_directories(dir_, ec);
    if (ec) { error = "cannot create " + dir_.string(); return false; }
    {
      // A sidecar without its table: possibly a save in progress (save() places the sidecar first). Never deleted.
      const fs::path side = sidecarOf(name);
      const fs::file_status st = fs::symlink_status(side, ec);
      if (!ec && st.type() != fs::file_type::not_found) { error = "name in use: " + side.filename().string() + " exists"; return false; }
      if (ec && ec != std::errc::no_such_file_or_directory) { error = "cannot read " + dir_.string(); return false; }
    }
    // The source's own bytes, never silentway::format (which drops blank lines and folds duplicates).
    const fs::path tmp = writeTemp(dir_, text);
    if (tmp.empty()) { error = "cannot write " + target.string(); return false; }
    // Never replaces a table that appeared since the pre-check above: EEXIST instead (moveExclusive).
    const int renameErrno = moveExclusive(tmp.c_str(), target.c_str());
    if (renameErrno != 0) {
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
    if (!removeSidecarFile(sidecarOf(name))) { error = "cannot remove " + sidecarOf(name).string(); return false; }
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

bool CalibrationLibrary::save(const std::string& name, const CalibrationTable& table, const CalibrationSidecar& sidecar,
                              std::string& error) {
  PreparedSave p;
  if (!prepare(name, table, sidecar, p, error) || !commit(p, error)) return false;
  rescan();
  return true;
}

bool CalibrationLibrary::prepare(const std::string& name, const CalibrationTable& table, const CalibrationSidecar& sidecar,
                                 PreparedSave& out, std::string& error) {
  try {
    discard(out);   // a reused PreparedSave's temporaries go now: nothing else would ever remove them
    out.name.clear();
    if (!validName(name)) { error = "invalid table name"; return false; }
    if (!enoughNotes(table, name + ".txt", error)) return false;
    const fs::path target = pathOf(name), side = sidecarOf(name);
    std::error_code ec;
    const bool exists = fs::exists(target, ec);
    if (ec) { error = "cannot read " + dir_.string(); return false; }
    if (exists) { error = "a table named \"" + name + "\" exists"; return false; }
    {
      const fs::file_status st = fs::symlink_status(side, ec);
      if (!ec && st.type() != fs::file_type::not_found) { error = "name in use: " + side.filename().string() + " exists"; return false; }
      if (ec && ec != std::errc::no_such_file_or_directory) { error = "cannot read " + dir_.string(); return false; }
    }
    fs::create_directories(dir_, ec);
    if (ec) { error = "cannot create " + dir_.string(); return false; }
    const fs::path tmpSide = writeTemp(dir_, toJson(sidecar));
    if (tmpSide.empty()) { error = "cannot write " + side.string(); return false; }
    const fs::path tmpTable = writeTemp(dir_, silentway::format(table));
    if (tmpTable.empty()) {
      std::error_code ignored;
      fs::remove(tmpSide, ignored);
      error = "cannot write " + target.string();
      return false;
    }
    out = PreparedSave{name, tmpSide, tmpTable};
    error.clear();
    return true;
  } catch (...) {
    error = "out of memory";
    return false;
  }
}

bool CalibrationLibrary::commit(PreparedSave& p, std::string& error) {
  try {
    if (p.tmpSide.empty() || p.tmpTable.empty()) { error = "nothing prepared"; return false; }
    // The fields are public: the name is checked again, as save() checks it, so no path leaves the library.
    if (!validName(p.name)) { discard(p); error = "invalid table name"; return false; }
    const fs::path target = pathOf(p.name), side = sidecarOf(p.name);
    std::error_code ignored;
    // A table placed since prepare() (another process's import or save): refused before a sidecar of ours lands next
    // to it. Step 2 still catches one placed after this check.
    {
      std::error_code ec;
      const bool exists = fs::exists(target, ec);
      if (ec || exists) {
        discard(p);
        error = ec ? "cannot read " + dir_.string() : "a table named \"" + p.name + "\" exists";
        return false;
      }
    }
    // 1. The sidecar, create-exclusive: EEXIST means another save (or a leftover) holds the name; nothing of ours
    //    is placed.
    int e = moveExclusive(p.tmpSide.c_str(), side.c_str());
    if (e != 0) {
      discard(p);
      error = e == EEXIST ? "name in use: " + side.filename().string() + " exists" : "cannot write " + side.string();
      return false;
    }
    p.tmpSide.clear();
    // 2. The table, create-exclusive. On failure the sidecar placed in step 1 is ours (created exclusively by this
    //    call), and goes again: a failed save leaves no file behind.
    e = moveExclusive(p.tmpTable.c_str(), target.c_str());
    if (e != 0) {
      discard(p);
      fs::remove(side, ignored);
      error = e == EEXIST ? "a table named \"" + p.name + "\" exists" : "cannot write " + target.string();
      return false;
    }
    p.tmpTable.clear();
    error.clear();
    return true;
  } catch (...) {
    discard(p);
    error = "out of memory";
    return false;
  }
}

void CalibrationLibrary::discard(PreparedSave& p) noexcept {
  std::error_code ignored;
  if (!p.tmpSide.empty()) fs::remove(p.tmpSide, ignored);
  if (!p.tmpTable.empty()) fs::remove(p.tmpTable, ignored);
  p.tmpSide.clear();
  p.tmpTable.clear();
}

std::optional<CalibrationSidecar> CalibrationLibrary::sidecar(const std::string& name, std::string& error) const {
  try {
    if (!validName(name)) { error = "invalid table name"; return std::nullopt; }
    const fs::path file = sidecarOf(name);
    std::error_code ec;
    if (!fs::exists(file, ec)) { error = ec ? "cannot read " + file.string() : "no sidecar"; return std::nullopt; }
    std::string text;
    switch (readFile(file, text)) {
      case Read::Unreadable: error = "cannot read " + file.string(); return std::nullopt;
      case Read::NotRegular: error = file.filename().string() + ": not a regular file"; return std::nullopt;
      case Read::TooLarge: error = file.filename().string() + ": too large"; return std::nullopt;
      case Read::Ok: break;
    }
    std::string why;
    auto s = sidecarFromJson(text, why);
    if (!s) { error = file.filename().string() + ": " + why; return std::nullopt; }
    error.clear();
    return s;
  } catch (...) {
    error = "out of memory";
    return std::nullopt;
  }
}

}  // namespace rackbridge::bridge
