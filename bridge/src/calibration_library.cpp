#include "rackbridge/bridge/calibration_library.h"
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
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

bool readFile(const fs::path& p, std::string& out) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return !in.bad();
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
  for (const char c : name)
    if (c == '/' || c == '\0' || c == '\r' || c == '\n') return false;
  if (name.front() == '.') return false;
  const auto blank = [](char c) { return c == ' ' || c == '\t'; };
  return !blank(name.front()) && !blank(name.back());
}

void CalibrationLibrary::rescan() {
  try {
    std::vector<std::string> found;
    std::error_code ec;
    fs::directory_iterator it(dir_, ec);   // a missing directory lists nothing
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
      const fs::path& p = it->path();
      std::error_code typeEc;
      if (p.extension() != ".txt" || !it->is_regular_file(typeEc) || typeEc) continue;
      std::string stem = p.stem().string();
      if (validName(stem)) found.push_back(std::move(stem));
    }
    std::sort(found.begin(), found.end());
    names_ = std::move(found);
  } catch (...) {   // bad_alloc and friends: the contract is "never throws"; names_ keeps the last good listing
  }
}

std::optional<CalibrationTable> CalibrationLibrary::load(const std::string& name, std::string& error) const {
  try {
    if (!validName(name)) { error = "invalid table name"; return std::nullopt; }
    const fs::path file = pathOf(name);
    std::error_code ec;
    if (!fs::exists(file, ec)) { error = ec ? "cannot read " + file.string() : "no such table"; return std::nullopt; }
    std::string text;
    if (!readFile(file, text)) { error = "cannot read " + file.string(); return std::nullopt; }
    return silentway::parse(text, error);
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
    if (fs::exists(target, ec) || ec) { error = "a table named \"" + name + "\" exists"; return false; }
    const std::string srcName = source.filename().string();
    std::string text;
    if (!readFile(source, text)) { error = srcName + ": cannot read"; return false; }
    std::string why;
    const auto table = silentway::parse(text, why);
    if (!table) { error = srcName + ": " + why; return false; }
    if (const int n = table->count(); n < kMinNotes) {
      error = srcName + ": " + std::to_string(n) + (n == 1 ? " calibrated note" : " calibrated notes") +
              " (a table needs at least " + std::to_string(kMinNotes) + ")";
      return false;
    }
    fs::create_directories(dir_, ec);
    if (ec) { error = "cannot create " + dir_.string(); return false; }
    // The source's own bytes, never silentway::format (which drops blank lines and folds duplicates).
    const fs::path tmp = writeTemp(dir_, text);
    if (tmp.empty()) { error = "cannot write " + target.string(); return false; }
    fs::rename(tmp, target, ec);
    if (ec) {
      std::error_code ignored;
      fs::remove(tmp, ignored);
      error = "cannot write " + target.string();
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
    std::error_code ec;
    const bool removed = fs::remove(pathOf(name), ec);
    rescan();
    if (ec) { error = "cannot remove " + pathOf(name).string(); return false; }
    if (!removed) { error = "no such table"; return false; }
    error.clear();
    return true;
  } catch (...) {
    error = "out of memory";
    return false;
  }
}

}  // namespace rackbridge::bridge
