#pragma once
#include <cstdint>

namespace rackbridge::es5 {

// Interface category A (Focusrite, most interfaces): both scale factors are 0x800000.
constexpr float kScale = 8388608.0f;

// Signed 24-bit two's complement word -> float sample, exactly as ES_BITSTOFLOAT in
// github.com/expertsleepersltd/vcvrack-encoders (MIT). Upper 8 bits of bits24 are ignored.
constexpr float wordToFloat(uint32_t bits24) noexcept {
  bits24 &= 0xffffffu;
  if (bits24 & 0x800000u) {
    const uint32_t mag = 0xffffffu & (0u - bits24);  // two's complement magnitude
    return -static_cast<float>(mag) / kScale;
  }
  return static_cast<float>(bits24) / kScale;
}

// Left word of the pair: byte0 = ES-5's own 8 gates (expander channel 1), then channels 2, 3.
constexpr float leftWord(uint8_t ch1, uint8_t ch2, uint8_t ch3) noexcept {
  return wordToFloat((uint32_t(ch1) << 16) | (uint32_t(ch2) << 8) | ch3);
}
// Right word: expander channels 4, 5, 6.
constexpr float rightWord(uint8_t ch4, uint8_t ch5, uint8_t ch6) noexcept {
  return wordToFloat((uint32_t(ch4) << 16) | (uint32_t(ch5) << 8) | ch6);
}

// gate i -> bit i
constexpr uint8_t packGates(const bool (&gates)[8]) noexcept {
  uint8_t b = 0;
  for (int i = 0; i < 8; ++i) if (gates[i]) b = uint8_t(b | (1u << i));
  return b;
}

}  // namespace rackbridge::es5

static_assert(rackbridge::es5::wordToFloat(0x800000u) == -1.0f, "ES-5 scale");
