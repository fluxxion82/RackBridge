#include "doctest/doctest.h"
#include "rackbridge/bridge/calibration_library.h"
#include "rackbridge/calibration_format.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>   // mkdtemp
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

TEST_CASE("calibration library: the default directory is the config directory's calibrations folder") {
  CHECK(CalibrationLibrary::defaultDir().filename() == "calibrations");
}
