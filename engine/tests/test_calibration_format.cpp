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

TEST_CASE("silent way: parse keeps only the notes present, format writes them back") {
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

TEST_CASE("silent way: notes are parsed strictly") {
  std::string err;
  const std::string h = "Silent Way Calibration Data\nversion: 1\n";
  CHECK(!silentway::parse(h + "4294967356 0.1\n", err));   // would wrap to note 60 through %d
  CHECK(!silentway::parse(h + "99999999999999999999 0.1\n", err));
  CHECK(!silentway::parse(h + "60.1\n", err));              // no separator: not note 60 with value 0.1
  CHECK(!silentway::parse(h + "60,0.1\n", err));
  CHECK(!silentway::parse(h + "60 0.1 x\n", err));
  CHECK(!silentway::parse(h + "+60 0.1\n", err));
  CHECK(!silentway::parse(h + "-1 0.1\n", err));
  CHECK(!silentway::parse(h + "60\n", err));
  const auto tab = silentway::parse(h + "60\t0.1\n", err);
  REQUIRE(tab);
  CHECK(tab->cv[60] == doctest::Approx(0.1f));
  const auto exp = silentway::parse(h + "60 1e-3\n127 -1.5   \n", err);
  REQUIRE(exp);
  CHECK(exp->cv[60] == doctest::Approx(0.001f));
  CHECK(exp->present[127]);
}

TEST_CASE("silent way: an embedded NUL in a data line is refused, not taken as the line's end") {
  std::string err;
  const std::string text = "Silent Way Calibration Data\nversion: 1\n48 -0.1\n" + std::string("60 0.1\0junk", 11) + "\n72 0.105\n";
  CHECK(!silentway::parse(text, err));
  CHECK(err.find("line 4") != std::string::npos);
}
