#include "doctest/doctest.h"
#include "rackbridge/bridge/cli_numbers.h"
using namespace rackbridge::bridge::cli;

TEST_CASE("cli numbers: a whole-token finite number, nothing else") {
  CHECK(parseDouble("5") == 5.0);
  CHECK(parseDouble("-0.25") == -0.25);
  CHECK(parseDouble("1e3") == 1000.0);
  for (const char* bad : {"", "5x", "x5", " 5", "5 ", "nan", "inf", "0x10", "1,5"}) {
    CAPTURE(bad);
    CHECK(!parseDouble(bad));
  }
  CHECK(!parseDouble(nullptr));
  CHECK(parseInt("8", 1, 8) == 8);
  CHECK(parseInt("-3", -4, 4) == -3);
  for (const char* bad : {"", "9", "0", "1.5", "2x", " 2", "0x2"}) {
    CAPTURE(bad);
    CHECK(!parseInt(bad, 1, 8));
  }
}
