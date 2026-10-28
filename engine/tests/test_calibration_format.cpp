#include "doctest/doctest.h"
#include "rackbridge/calibration_format.h"
using namespace rackbridge;

namespace {
const char* kSample =
    "Silent Way Calibration Data\n"
    "version: 1\n"
    "36 -0.20000000\n"
    "48 -0.10000000\n"
    "60 0.00000000\n"
    "72 0.10500000\n";
}

TEST_CASE("silent way: parse keeps only the notes present, format writes them back verbatim") {
  std::string err;
  const auto t = silentway::parse(kSample, err);
  REQUIRE(t);
  CHECK(t->count() == 4);
  CHECK(t->present[48]);
  CHECK(!t->present[49]);
  CHECK(t->cv[72] == doctest::Approx(0.105f));
  CHECK(silentway::format(*t) == std::string(kSample));
}

TEST_CASE("silent way: CRLF, blank lines and a trailing newline are tolerated; the last duplicate wins") {
  std::string err;
  const auto t = silentway::parse("Silent Way Calibration Data\r\nversion: 1\r\n\r\n60 0.1\r\n60 0.2\r\n\r\n", err);
  REQUIRE(t);
  CHECK(t->count() == 1);
  CHECK(t->cv[60] == doctest::Approx(0.2f));
}

TEST_CASE("silent way: bad files are refused with a reason") {
  std::string err;
  CHECK(!silentway::parse("", err));
  CHECK(!silentway::parse("Some other file\nversion: 1\n60 0.1\n", err));
  CHECK(err.find("header") != std::string::npos);
  CHECK(!silentway::parse("Silent Way Calibration Data\nversion: 2\n60 0.1\n", err));
  CHECK(err.find("version") != std::string::npos);
  CHECK(!silentway::parse("Silent Way Calibration Data\nversion: 1\n128 0.1\n", err));
  CHECK(!silentway::parse("Silent Way Calibration Data\nversion: 1\n60 abc\n", err));
  CHECK(!silentway::parse("Silent Way Calibration Data\nversion: 1\n60 0.1 extra\n", err));
  CHECK(!silentway::parse("Silent Way Calibration Data\nversion: 1\n60 nan\n", err));
  CHECK(!silentway::parse("Silent Way Calibration Data\nversion: 1\n60 3.0\n", err));   // beyond full scale: not a fraction
}
