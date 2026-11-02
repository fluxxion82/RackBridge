#include "doctest/doctest.h"
#include "rackbridge/bridge/calibration_library.h"
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/calibration_format.h"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>   // mkdtemp, truncate
#include <vector>
using namespace rackbridge;
using namespace rackbridge::bridge;

namespace {
// Copied from test_config_store.cpp (static there): a new, empty directory unique to this call (mkdtemp).
std::filesystem::path fresh(const char* name) {
  std::string tmpl = (std::filesystem::temp_directory_path() / (std::string(name) + ".XXXXXX")).string();
  REQUIRE(mkdtemp(tmpl.data()) != nullptr);
  return std::filesystem::path(tmpl);
}
std::string slurp(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
void spit(const std::filesystem::path& p, const char* text) {
  FILE* f = fopen(p.c_str(), "w");
  REQUIRE(f != nullptr);
  fputs(text, f);
  fclose(f);
}
const char* kSw = "Silent Way Calibration Data\nversion: 1\n48 -0.10000000\n60 0.00000000\n72 0.10200000\n";
}  // namespace

TEST_CASE("calibration library: import copies a Silent Way file under its name; it is listed, loaded and removed") {
  const auto dir = fresh("rb-cal");
  const auto src = dir / "source.txt";
  spit(src, kSw);
  CalibrationLibrary lib(dir / "calibrations");   // does not exist yet: import creates it
  CHECK(lib.names().empty());
  std::string err;
  CHECK(lib.import(src, "out2 Cwejman VCO-6 green", err));
  CHECK(err.empty());
  CHECK(lib.names() == std::vector<std::string>{"out2 Cwejman VCO-6 green"});
  CHECK(std::filesystem::exists(dir / "calibrations" / "out2 Cwejman VCO-6 green.txt"));
  const auto t = lib.load("out2 Cwejman VCO-6 green", err);
  REQUIRE(t);
  CHECK(t->count() == 3);
  CHECK(t->cv[72] == doctest::Approx(0.102f));
  CHECK(lib.remove("out2 Cwejman VCO-6 green", err));
  CHECK(lib.names().empty());
  CHECK(!lib.remove("out2 Cwejman VCO-6 green", err));
  CHECK(!err.empty());
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: names are validated, an existing name is refused, a bad source is refused with a reason") {
  const auto dir = fresh("rb-cal");
  const auto srcDir = dir / "src";   // sources live outside the library: a rescan lists every valid .txt in it
  std::filesystem::create_directories(srcDir);
  const auto src = srcDir / "source.txt";
  spit(src, kSw);
  CalibrationLibrary lib(dir / "lib");
  std::string err;
  for (const char* bad : {"", ".hidden", "a/b", " lead", "trail ", "x\ny"}) {
    CAPTURE(bad);
    CHECK(!CalibrationLibrary::validName(bad));
    CHECK(!lib.import(src, bad, err));
    CHECK(!err.empty());
  }
  CHECK(!CalibrationLibrary::validName(std::string("a\0b", 3)));
  CHECK(!CalibrationLibrary::validName("\tlead"));
  CHECK(!CalibrationLibrary::validName("cr\r"));
  for (const char* ctl : {"a\tb", "a\x1b" "b", "a\x7f" "b", "a\x01", "a\x1f" "b"}) {
    CAPTURE(ctl);
    CHECK(!CalibrationLibrary::validName(ctl));
    CHECK(!lib.import(src, ctl, err));
  }
  CHECK(CalibrationLibrary::validName("a b"));
  CHECK(CalibrationLibrary::validName("caf\xc3\xa9"));   // UTF-8 bytes are above 0x7F: allowed
  CHECK(!CalibrationLibrary::validName(std::string(65, 'a')));
  CHECK(CalibrationLibrary::validName(std::string(64, 'a')));
  CHECK(CalibrationLibrary::validName("Cwejman VCO-6 (green)"));
  CHECK(lib.import(src, "one", err));
  CHECK(!lib.import(src, "one", err));
  CHECK(err.find("exists") != std::string::npos);
  spit(srcDir / "bad.txt", "not a calibration\n");
  CHECK(!lib.import(srcDir / "bad.txt", "two", err));
  CHECK(err.find("header") != std::string::npos);
  CHECK(!lib.import(srcDir / "missing.txt", "three", err));
  CHECK(!err.empty());
  CHECK(lib.names() == std::vector<std::string>{"one"});
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: import refuses a file with fewer than two calibrated notes, naming the count") {
  const auto dir = fresh("rb-cal");
  const auto srcDir = dir / "src";
  std::filesystem::create_directories(srcDir);
  spit(srcDir / "one.txt", "Silent Way Calibration Data\nversion: 1\n60 0.00000000\n");
  spit(srcDir / "none.txt", "Silent Way Calibration Data\nversion: 1\n\n");
  spit(srcDir / "dup.txt", "Silent Way Calibration Data\nversion: 1\n60 0.0\n60 0.01\n");   // one note, twice
  CalibrationLibrary lib(dir / "lib");
  std::string err;
  CHECK(!lib.import(srcDir / "one.txt", "one", err));
  CHECK(err.find("1 calibrated note") != std::string::npos);
  CHECK(err.find("at least 2") != std::string::npos);
  CHECK(!lib.import(srcDir / "none.txt", "none", err));
  CHECK(err.find("0 calibrated notes") != std::string::npos);
  CHECK(!lib.import(srcDir / "dup.txt", "dup", err));
  CHECK(err.find("1 calibrated note") != std::string::npos);
  CHECK(lib.names().empty());
  CHECK(!std::filesystem::exists(dir / "lib" / "one.txt"));
  CHECK(!std::filesystem::exists(dir / "lib" / "none.txt"));
  CHECK(!std::filesystem::exists(dir / "lib" / "dup.txt"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: load and remove validate the name before touching a path") {
  const auto dir = fresh("rb-cal");
  std::filesystem::create_directories(dir / "lib");
  spit(dir / "victim.txt", kSw);   // "../victim" from lib/ would reach it
  CalibrationLibrary lib(dir / "lib");
  std::string err;
  CHECK(!lib.remove("../victim", err));
  CHECK(err.find("invalid table name") != std::string::npos);
  CHECK(std::filesystem::exists(dir / "victim.txt"));
  err.clear();
  CHECK(!lib.load("../victim", err));
  CHECK(err.find("invalid table name") != std::string::npos);
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: rescan lists files copied by hand, sorted; load reports a missing or unparsable table") {
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir);
  spit(dir / "b table.txt", kSw);
  spit(dir / "a table.txt", kSw);
  spit(dir / "notes.md", "ignored\n");
  spit(dir / ".hidden.txt", kSw);
  lib.rescan();
  CHECK(lib.names() == std::vector<std::string>{"a table", "b table"});
  std::string err;
  CHECK(!lib.load("missing", err));
  CHECK(err.find("no such") != std::string::npos);
  spit(dir / "broken.txt", "garbage\n");
  lib.rescan();
  CHECK(lib.names().size() == 3);
  CHECK(!lib.load("broken", err));
  CHECK(err.find("header") != std::string::npos);
  // A hand-copied one-note file is listed, but load refuses it exactly as import does.
  spit(dir / "one.txt", "Silent Way Calibration Data\nversion: 1\n60 0.00000000\n");
  lib.rescan();
  const auto names = lib.names();
  CHECK(std::find(names.begin(), names.end(), "one") != names.end());
  err.clear();
  CHECK(!lib.load("one", err));
  CHECK(err.find("1 calibrated note") != std::string::npos);
  CHECK(err.find("at least 2") != std::string::npos);
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: rescan lists lowercase .txt only; remove takes only files; load clears error; size cap") {
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir);
  spit(dir / "Up.TXT", kSw);
  spit(dir / "ok.txt", kSw);
  std::filesystem::create_directory(dir / "dirt.txt");
  lib.rescan();
  CHECK(lib.names() == std::vector<std::string>{"ok"});   // not Up.TXT (load would look for Up.txt), not the directory
  std::string err = "stale";
  CHECK(lib.load("ok", err));
  CHECK(err.empty());
  CHECK(!lib.remove("dirt", err));
  CHECK(err.find("no such table") != std::string::npos);
  CHECK(std::filesystem::is_directory(dir / "dirt.txt"));
  CHECK(lib.remove("ok", err));
  CHECK(err.empty());
  // A file one byte over 1 MiB (sparse, so cheap) is refused before it is read, by load and by import.
  const auto big = dir / "big.txt";
  spit(big, kSw);
  REQUIRE(truncate(big.c_str(), (1 << 20) + 1) == 0);
  CHECK(!lib.load("big", err));
  CHECK(err.find("big.txt: too large") != std::string::npos);
  CalibrationLibrary other(dir / "other");
  CHECK(!other.import(big, "big", err));
  CHECK(err.find("big.txt: too large") != std::string::npos);
  REQUIRE(truncate(big.c_str(), 1 << 20) == 0);   // exactly 1 MiB passes the cap (then fails to parse: NULs after the table)
  CHECK(!lib.load("big", err));
  CHECK(err.find("too large") == std::string::npos);
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: rescan keeps the last listing when the directory cannot be read") {
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir);
  spit(dir / "a.txt", kSw);
  std::string err;
  REQUIRE(lib.rescan(err));
  CHECK(err.empty());
  REQUIRE(lib.names() == std::vector<std::string>{"a"});
  REQUIRE(chmod(dir.c_str(), 0000) == 0);   // opendir fails with EACCES, not ENOENT
  const bool ok = lib.rescan(err);
  chmod(dir.c_str(), 0755);
  CHECK(!ok);
  CHECK(err.find("cannot read") != std::string::npos);
  CHECK(lib.names() == std::vector<std::string>{"a"});
  CalibrationLibrary missing(dir / "absent");
  CHECK(missing.rescan(err));   // ENOENT is not a failure
  CHECK(err.empty());
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: import into an unwritable directory fails and leaves it empty") {
  const auto dir = fresh("rb-cal");
  const auto src = dir / "source.txt";
  spit(src, kSw);
  const auto lib = dir / "lib";
  std::filesystem::create_directories(lib);
  CalibrationLibrary cl(lib);
  std::string err;
  REQUIRE(chmod(lib.c_str(), 0555) == 0);
  const bool ok = cl.import(src, "x", err);
  chmod(lib.c_str(), 0755);
  CHECK(!ok);
  CHECK(err.find("cannot write") != std::string::npos);
  CHECK(cl.names().empty());
  CHECK(std::filesystem::is_empty(lib));
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: rescan of a missing directory lists nothing") {
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir / "absent");
  lib.rescan();
  CHECK(lib.names().empty());
  CHECK(!std::filesystem::exists(dir / "absent"));   // the constructor and rescan create nothing
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: import keeps the source's bytes") {
  const auto dir = fresh("rb-cal");
  const auto src = dir / "src.txt";
  const std::string text = "Silent Way Calibration Data\nversion: 1\n36 -0.2\n84 0.2\n\n";   // a trailing blank line format() would not write
  spit(src, text.c_str());
  CalibrationLibrary lib(dir / "lib");
  std::string err;
  REQUIRE(lib.import(src, "copy", err));
  CHECK(slurp(dir / "lib" / "copy.txt") == text);
  CHECK_FALSE(lib.import(src, "copy", err));   // exists
  CHECK(err.find("exists") != std::string::npos);
  REQUIRE(lib.load("copy", err));
  // Nothing but the table is left in the library directory (the temporary was renamed into place).
  std::vector<std::string> entries;
  for (const auto& e : std::filesystem::directory_iterator(dir / "lib")) entries.push_back(e.path().filename().string());
  CHECK(entries == std::vector<std::string>{"copy.txt"});
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: a FIFO is refused at once, by load and by import, with no writer ever attached") {
  const auto dir = fresh("rb-cal");
  const auto lib = dir / "lib";
  std::filesystem::create_directories(lib);
  const auto inLib = lib / "pipe.txt";
  const auto source = dir / "source.fifo";
  REQUIRE(mkfifo(inLib.c_str(), 0644) == 0);
  REQUIRE(mkfifo(source.c_str(), 0644) == 0);
  CalibrationLibrary cl(lib);
  // The call runs on a thread: a read that blocks on the FIFO fails the check instead of hanging the suite. Only on
  // that failure path is a writer opened and closed, so the blocked reader sees end of file and the thread joins.
  const auto prompt = [](const std::filesystem::path& fifo, const std::function<bool()>& call) {
    std::promise<bool> done;
    std::future<bool> result = done.get_future();
    std::thread t([&] { done.set_value(call()); });
    const bool ready = result.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
    for (int i = 0; !ready && i < 100 && result.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready; ++i) {
      const int w = ::open(fifo.c_str(), O_WRONLY | O_NONBLOCK);
      if (w >= 0) ::close(w);
    }
    t.join();
    CHECK_FALSE(result.get());   // refused
    return ready;
  };
  std::string err;
  CHECK(prompt(inLib, [&] { return cl.load("pipe", err).has_value(); }));
  CHECK(err == "pipe.txt: not a regular file");
  CHECK(prompt(source, [&] { return cl.import(source, "copy", err); }));
  CHECK(err == "source.fifo: not a regular file");
  CHECK(!std::filesystem::exists(lib / "copy.txt"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: rescan fails and keeps its listing when a listed link's target cannot be examined") {
  if (::getuid() == 0) return;   // root reads through mode 0000
  const auto dir = fresh("rb-cal");
  const auto lib = dir / "lib";
  const auto target = dir / "target";
  std::filesystem::create_directories(lib);
  std::filesystem::create_directories(target);
  spit(target / "table.txt", kSw);
  spit(lib / "plain.txt", kSw);
  std::filesystem::create_symlink(target / "table.txt", lib / "linked.txt");
  CalibrationLibrary cl(lib);
  std::string err;
  REQUIRE(cl.rescan(err));
  REQUIRE(cl.names() == std::vector<std::string>{"linked", "plain"});
  REQUIRE(chmod(target.c_str(), 0000) == 0);   // stat through the link fails with EACCES, not ENOENT
  const bool ok = cl.rescan(err);
  chmod(target.c_str(), 0755);
  CHECK(!ok);
  CHECK(err == "cannot read " + lib.string());
  CHECK(cl.names() == std::vector<std::string>{"linked", "plain"});   // not a partial listing
  std::filesystem::remove(target / "table.txt");   // a dangling link (ENOENT) is simply not a table
  CHECK(cl.rescan(err));
  CHECK(cl.names() == std::vector<std::string>{"plain"});
  std::filesystem::remove_all(dir);
}

namespace {
int notSupported(const char*, const char*) { errno = ENOTSUP; return -1; }
}

TEST_CASE("calibration library: the exclusive move never replaces its target, on the exclusive rename and on the link fallback") {
  const auto dir = fresh("rb-cal");
  const auto from = dir / ".import.a";
  const auto to = dir / "t.txt";
  for (const RenameExclusive rename : {RenameExclusive{nullptr}, &notSupported}) {
    CAPTURE(rename == nullptr);
    spit(from, "new");
    CHECK(moveExclusive(from.c_str(), to.c_str(), rename) == 0);
    CHECK(slurp(to) == "new");
    CHECK(!std::filesystem::exists(from));   // moved, not copied
    spit(from, "newer");
    CHECK(moveExclusive(from.c_str(), to.c_str(), rename) == EEXIST);   // a table that appeared meanwhile
    CHECK(slurp(to) == "new");
    CHECK(slurp(from) == "newer");          // left for the caller to remove
    std::filesystem::remove(from);
    std::filesystem::remove(to);
  }
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: the default directory is the config directory's calibrations folder") {
  CHECK(CalibrationLibrary::defaultDir() == ConfigStore::defaultDir() / "calibrations");
}

namespace {
// A table and its sidecar as a calibrator run hands them over.
CalibrationTable runTable() {
  CalibrationTable t;
  for (int n = 36; n <= 96; ++n) { t.cv[size_t(n)] = float((n - 60) / 120.0 + 0.0015); t.present[size_t(n)] = true; }
  return t;
}
CalibrationSidecar runSidecar() {
  CalibrationSidecar s;
  s.date = "2026-10-29T14:03:00";
  s.outputPort = 1;
  s.inputDevice = "Clarett 8Pre";
  s.inputUid = "clarett-uid";
  s.inputChannel = 13;   // ADAT 1: ES-8 in 1 over ADAT
  s.points = {{-2.0, 65.4, 0.01}, {3.0, 2093.0, -0.02}};
  s.drift = {{0.0, 0.0}, {12.5, 3.4}};
  s.absent = {{70, AbsentReason::OctaveJump}};
  return s;
}
bool hasTemporaries(const std::filesystem::path& dir) {
  for (const auto& e : std::filesystem::directory_iterator(dir))
    if (e.path().filename().string().rfind(".import.", 0) == 0) return true;
  return false;
}
}  // namespace

TEST_CASE("calibration library: save writes the table and its sidecar; the listing shows the table once") {
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir / "calibrations");   // created by the save
  std::string err;
  REQUIRE(lib.save("Bass voice 1 2026-10-29", runTable(), runSidecar(), err));
  CHECK(err.empty());
  CHECK(lib.names() == std::vector<std::string>{"Bass voice 1 2026-10-29"});
  CHECK(slurp(dir / "calibrations" / "Bass voice 1 2026-10-29.txt") == silentway::format(runTable()));
  CHECK(slurp(dir / "calibrations" / "Bass voice 1 2026-10-29.json") == toJson(runSidecar()));
  const auto t = lib.load("Bass voice 1 2026-10-29", err);
  REQUIRE(t);
  CHECK(t->count() == 61);
  const auto s = lib.sidecar("Bass voice 1 2026-10-29", err);
  REQUIRE(s);
  CHECK(err.empty());
  CHECK(s->inputChannel == 13);
  CHECK(s->points.size() == 2);
  CHECK(s->absent[0].note == 70);
  CHECK(s->drift == runSidecar().drift);
  CHECK_FALSE(hasTemporaries(dir / "calibrations"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: save refuses an existing table, a bad name and a table under two notes, writing nothing") {
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir);
  spit(dir / "taken.txt", kSw);
  std::string err;
  CHECK_FALSE(lib.save("taken", runTable(), runSidecar(), err));
  CHECK(err.find("exists") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(dir / "taken.json"));
  CHECK_FALSE(lib.save("../escape", runTable(), runSidecar(), err));
  CHECK(err.find("invalid table name") != std::string::npos);
  CalibrationTable one;
  one.cv[60] = 0.f;
  one.present[60] = true;
  CHECK_FALSE(lib.save("one", one, runSidecar(), err));
  CHECK(err.find("1 calibrated note") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(dir / "one.txt"));
  CHECK_FALSE(std::filesystem::exists(dir / "one.json"));
  std::filesystem::create_directories(dir / "blocked.json");   // a directory where the sidecar goes
  CHECK_FALSE(lib.save("blocked", runTable(), runSidecar(), err));
  CHECK(err == "name in use: blocked.json exists");
  CHECK_FALSE(std::filesystem::exists(dir / "blocked.txt"));
  CHECK(std::filesystem::is_directory(dir / "blocked.json"));
  CHECK_FALSE(hasTemporaries(dir));
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: remove deletes the table and its sidecar; an imported table has none") {
  const auto dir = fresh("rb-cal");
  const auto src = dir / "src.txt";
  spit(src, kSw);
  CalibrationLibrary lib(dir / "lib");
  std::string err;
  REQUIRE(lib.save("made", runTable(), runSidecar(), err));
  REQUIRE(lib.import(src, "imported", err));
  CHECK_FALSE(lib.sidecar("imported", err));
  CHECK(err == "no sidecar");
  CHECK_FALSE(lib.sidecar("../made", err));
  CHECK(err == "invalid table name");
  REQUIRE(lib.remove("made", err));
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "made.txt"));
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "made.json"));
  REQUIRE(lib.remove("imported", err));
  CHECK(lib.names().empty());
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: a sidecar without its table keeps its name: save and import refuse it and leave it") {
  // A lone "<name>.json" may be another save between its two steps (sidecar placed, table not yet): deleting it
  // would break that save, so the name is refused instead, and the file stays. Sidecars are never listed.
  const auto dir = fresh("rb-cal");
  const auto src = dir / "src.txt";
  spit(src, kSw);
  CalibrationLibrary lib(dir / "lib");
  std::filesystem::create_directories(dir / "lib");
  spit(dir / "lib" / "a.json", "{\"version\":1,\"inputChannel\":3}");
  lib.rescan();
  CHECK(lib.names().empty());
  std::string err;
  CHECK_FALSE(lib.save("a", runTable(), runSidecar(), err));
  CHECK(err == "name in use: a.json exists");
  CHECK_FALSE(lib.import(src, "a", err));
  CHECK(err == "name in use: a.json exists");
  CHECK(slurp(dir / "lib" / "a.json") == "{\"version\":1,\"inputChannel\":3}");
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "a.txt"));
  CHECK(lib.names().empty());
  REQUIRE(lib.save("b", runTable(), runSidecar(), err));
  spit(dir / "lib" / "b.json", "not json");
  CHECK_FALSE(lib.sidecar("b", err));
  CHECK(err.find("b.json") != std::string::npos);
  CHECK_FALSE(hasTemporaries(dir / "lib"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: a save in two steps: prepare writes only temporaries, commit places both, discard leaves nothing") {
  // The plug-in's Save (M3 design §13): the files are prepared outside its state mutex and placed under it.
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir / "lib");
  std::string err;
  CalibrationLibrary::PreparedSave p;
  REQUIRE(lib.prepare("two", runTable(), runSidecar(), p, err));
  CHECK(hasTemporaries(dir / "lib"));
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "two.txt"));
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "two.json"));
  REQUIRE(lib.commit(p, err));
  CHECK(lib.names().empty());   // commit() does not rescan
  lib.rescan();
  CHECK(lib.names() == std::vector<std::string>{"two"});
  CHECK(slurp(dir / "lib" / "two.json") == toJson(runSidecar()));
  CHECK_FALSE(hasTemporaries(dir / "lib"));
  CHECK_FALSE(lib.commit(p, err));   // committed: nothing is prepared any more
  CHECK(err == "nothing prepared");
  REQUIRE(lib.prepare("dropped", runTable(), runSidecar(), p, err));
  lib.discard(p);
  CHECK_FALSE(hasTemporaries(dir / "lib"));
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "dropped.json"));
  // A table placed between the two steps (another process's import): the commit refuses and leaves nothing of its own.
  REQUIRE(lib.prepare("raced", runTable(), runSidecar(), p, err));
  spit(dir / "lib" / "raced.txt", kSw);
  CHECK_FALSE(lib.commit(p, err));
  CHECK(err == "a table named \"raced\" exists");
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "raced.json"));
  CHECK(slurp(dir / "lib" / "raced.txt") == kSw);
  CHECK_FALSE(hasTemporaries(dir / "lib"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: a reused PreparedSave and a changed name leave no file behind, in the library or outside it") {
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir / "lib");
  std::string err;
  CalibrationLibrary::PreparedSave p;
  // prepare() into a PreparedSave that still holds temporaries: the first pair goes, not leaked for good.
  REQUIRE(lib.prepare("first", runTable(), runSidecar(), p, err));
  REQUIRE(lib.prepare("second", runTable(), runSidecar(), p, err));
  lib.discard(p);
  CHECK_FALSE(hasTemporaries(dir / "lib"));
  // A refused prepare() also takes back what the PreparedSave held.
  REQUIRE(lib.prepare("third", runTable(), runSidecar(), p, err));
  CHECK_FALSE(lib.prepare("../bad", runTable(), runSidecar(), p, err));
  CHECK_FALSE(hasTemporaries(dir / "lib"));
  // commit() checks the name as save() does: never a path out of the library.
  REQUIRE(lib.prepare("h", runTable(), runSidecar(), p, err));
  p.name = "../escaped";
  CHECK_FALSE(lib.commit(p, err));
  CHECK(err == "invalid table name");
  CHECK_FALSE(std::filesystem::exists(dir / "escaped.json"));
  CHECK_FALSE(std::filesystem::exists(dir / "escaped.txt"));
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "h.json"));
  CHECK_FALSE(hasTemporaries(dir / "lib"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("calibration library: a sidecar placed between prepare and commit keeps its name: commit refuses and leaves it") {
  // Another save holds the name between its two steps (or a leftover does): nothing of this save is placed.
  const auto dir = fresh("rb-cal");
  CalibrationLibrary lib(dir / "lib");
  std::string err;
  CalibrationLibrary::PreparedSave p;
  REQUIRE(lib.prepare("x", runTable(), runSidecar(), p, err));
  spit(dir / "lib" / "x.json", "{\"version\":1}");
  CHECK_FALSE(lib.commit(p, err));
  CHECK(err == "name in use: x.json exists");
  CHECK(slurp(dir / "lib" / "x.json") == "{\"version\":1}");
  CHECK_FALSE(std::filesystem::exists(dir / "lib" / "x.txt"));
  CHECK_FALSE(hasTemporaries(dir / "lib"));
  std::filesystem::remove_all(dir);
}
