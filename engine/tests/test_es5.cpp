#include "doctest/doctest.h"
#include "rackbridge/es5.h"
using namespace rackbridge;

TEST_CASE("24-bit words convert like the Expert Sleepers reference") {
  CHECK(es5::wordToFloat(0x000000) == doctest::Approx(0.0f));
  CHECK(es5::wordToFloat(0x010000) == doctest::Approx(0.0078125f));   // gate 1 only
  CHECK(es5::wordToFloat(0x800000) == doctest::Approx(-1.0f));        // gate 8 only
  CHECK(es5::wordToFloat(0xFF0000) == doctest::Approx(-0.0078125f));  // all eight gates
  CHECK(es5::wordToFloat(0x7FFFFF) == doctest::Approx(0.99999988f));
}

TEST_CASE("gate i is bit i of the ES-5's own byte, in the top byte of the left word") {
  for (int i = 0; i < 8; ++i) {
    const uint8_t byte = uint8_t(1u << i);
    CHECK(es5::leftWord(byte, 0, 0) == doctest::Approx(es5::wordToFloat(uint32_t(byte) << 16)));
  }
  CHECK(es5::leftWord(0, 0x01, 0) == doctest::Approx(es5::wordToFloat(0x000100)));
  CHECK(es5::leftWord(0, 0, 0x01) == doctest::Approx(es5::wordToFloat(0x000001)));
  CHECK(es5::rightWord(0x01, 0, 0) == doctest::Approx(es5::wordToFloat(0x010000)));
}

TEST_CASE("gate byte from eight booleans") {
  bool g[8] = {true, false, false, false, false, false, false, true};
  CHECK(es5::packGates(g) == 0x81);
}
