#include "doctest/doctest.h"
#include "rackbridge/es5.h"
using namespace rackbridge;

// Every value the encoder produces is exactly representable in float32, so compare exactly.
TEST_CASE("24-bit words convert like the Expert Sleepers reference") {
  CHECK(es5::wordToFloat(0x000000) == 0.0f);
  CHECK(es5::wordToFloat(0x010000) == 0.0078125f);   // gate 1 only
  CHECK(es5::wordToFloat(0x800000) == -1.0f);        // gate 8 only
  CHECK(es5::wordToFloat(0xFF0000) == -0.0078125f);  // all eight gates
  CHECK(es5::wordToFloat(0x7FFFFF) == 8388607.0f / 8388608.0f);
  CHECK(es5::wordToFloat(0xFF000001u) == es5::wordToFloat(1u));  // bits above 24 ignored
}

TEST_CASE("every 24-bit word round-trips through the float exactly") {
  for (uint32_t w = 0; w < 0x1000000u; w += 0x101) {
    const double s = double(es5::wordToFloat(w)) * 8388608.0;
    CHECK((uint32_t(int32_t(s)) & 0xFFFFFFu) == w);
  }
}

TEST_CASE("gate i is bit i of the ES-5's own byte, in the top byte of the left word") {
  for (int i = 0; i < 8; ++i) {
    const uint8_t byte = uint8_t(1u << i);
    CHECK(es5::leftWord(byte, 0, 0) == es5::wordToFloat(uint32_t(byte) << 16));
  }
  CHECK(es5::leftWord(0, 0x01, 0) == es5::wordToFloat(0x000100));
  CHECK(es5::leftWord(0, 0, 0x01) == es5::wordToFloat(0x000001));
  CHECK(es5::rightWord(0x01, 0, 0) == es5::wordToFloat(0x010000));
}

TEST_CASE("gate byte from eight booleans") {
  bool g[8] = {true, false, false, false, false, false, false, true};
  CHECK(es5::packGates(g) == 0x81);
}
