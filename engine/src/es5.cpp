#include "rackbridge/es5.h"

namespace rackbridge::es5 {

float wordToFloat(uint32_t bits) {
  bits &= 0xffffffu;
  if (bits & 0x800000u) {
    const uint32_t mag = 0xffffffu & (0u - bits);   // two's complement magnitude
    return -static_cast<float>(mag) / kScale;
  }
  return static_cast<float>(bits) / kScale;
}

float leftWord(uint8_t ch1, uint8_t ch2, uint8_t ch3) {
  return wordToFloat((uint32_t(ch1) << 16) | (uint32_t(ch2) << 8) | ch3);
}

float rightWord(uint8_t ch4, uint8_t ch5, uint8_t ch6) {
  return wordToFloat((uint32_t(ch4) << 16) | (uint32_t(ch5) << 8) | ch6);
}

uint8_t packGates(const bool gates[8]) {
  uint8_t b = 0;
  for (int i = 0; i < 8; ++i) if (gates[i]) b |= uint8_t(1u << i);
  return b;
}

}  // namespace rackbridge::es5
