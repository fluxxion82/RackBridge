#pragma once
#include <cstdint>

namespace rackbridge::es5 {

// Interface category A (Focusrite, most interfaces): both scale factors are 0x800000.
constexpr float kScale = 8388608.0f;

// Signed 24-bit two's complement word -> float sample, exactly as ES_BITSTOFLOAT in
// github.com/expertsleepersltd/vcvrack-encoders (MIT).
float wordToFloat(uint32_t bits24);

// Left word of the pair: byte0 = ES-5's own 8 gates (expander channel 1), then channels 2, 3.
float leftWord(uint8_t ch1, uint8_t ch2, uint8_t ch3);
// Right word: expander channels 4, 5, 6.
float rightWord(uint8_t ch4, uint8_t ch5, uint8_t ch6);

uint8_t packGates(const bool gates[8]);  // gate i -> bit i

}  // namespace rackbridge::es5
