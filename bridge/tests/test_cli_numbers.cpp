#include "doctest/doctest.h"
#include "rackbridge/bridge/cli_numbers.h"
#include <climits>
using namespace rackbridge::bridge::cli;

TEST_CASE("cli numbers: a whole-token finite number, nothing else") {
  CHECK(parseDouble("5") == 5.0);
  CHECK(parseDouble("-0.25") == -0.25);
  CHECK(parseDouble("1e3") == 1000.0);
  for (const char* bad : {"", "5x", "x5", " 5", "5 ", "nan", "inf", "0x10", "1,5", "-", "+", "5e", "1e", "1e400"}) {
    CAPTURE(bad);
    CHECK(!parseDouble(bad));
  }
  CHECK(!parseDouble(nullptr));
  CHECK(parseDouble("+5") == 5.0);
  CHECK(parseInt("1", 1, 8) == 1);
  CHECK(parseInt("8", 1, 8) == 8);
  CHECK(parseInt("+5", 1, 8) == 5);
  CHECK(parseInt("2147483647", 1, INT_MAX) == INT_MAX);
  CHECK(parseInt("-3", -4, 4) == -3);
  for (const char* bad : {"", "9", "0", "1.5", "2x", " 2", "0x2", "-", "+", "5e", "1e"}) {
    CAPTURE(bad);
    CHECK(!parseInt(bad, 1, 8));
  }
  for (const char* big : {"2147483648", "99999999999", "99999999999999999999"}) {
    CAPTURE(big);
    CHECK(!parseInt(big, 1, INT_MAX));
  }
}
