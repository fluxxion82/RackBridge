#pragma once
// M7 (design §2, §7.3): the ESX-8CV's time-multiplexed header byte. Eight 12-bit DACs, sent one after the other, three
// bytes each (24 per round), as Expert Sleepers' MIT-licensed esx8cvencoder~ does without "SMUX proof"; a DAC changes only
// when it has received its three bytes, so digital silence (zero bytes) updates nothing and an ESX-8CV keeps its last
// voltage until it is sent code 2048. Pure, constexpr where it can be, io-thread safe.
#include <array>
#include <cmath>
#include <cstdint>
#include "rackbridge/nonblocking.h"

namespace rackbridge {

inline constexpr int kCv12Dacs = 8;
inline constexpr int kCv12States = 3;
inline constexpr int kCv12Round = kCv12Dacs * kCv12States;   // 24 bytes: one update of every DAC
inline constexpr uint16_t kCv12Zero = 2048;                    // 0 V

// The byte of `dac` (0..7) in `state` (0..2) for a 12-bit code (0..4095), esx8cvencoder~'s formula.
constexpr uint8_t cv12Byte(int dac, int state, uint16_t code) noexcept RB_NONBLOCKING {
  const uint32_t v = code & 0xFFFu;
  return state == 0 ? uint8_t(0x80u | (v & 0x1Fu))
       : state == 1 ? uint8_t((v >> 5) & 0x1Fu)
                    : uint8_t((dac > 3 ? 0x40u : 0x20u) | (v >> 10) | (uint32_t(dac & 3) << 2));
}

// Design §7.3: code = round(volts x 2048 / range) + 2048, clamped to 0..4095 (range: the volts at full scale, ±5.333 V
// calibrated or ±9.3 V wide); a non-finite value reads 0 V.
inline uint16_t cv12Code(double volts, double rangeVolts) noexcept RB_NONBLOCKING {
  if (!std::isfinite(volts) || !(rangeVolts > 0.0)) return kCv12Zero;
  const double c = std::round(volts * 2048.0 / rangeVolts) + 2048.0;
  return uint16_t(c < 0.0 ? 0.0 : c > 4095.0 ? 4095.0 : c);
}

// One ESX-8CV header's multiplexer: the eight codes and the position in the round. step() gives the frame's byte and
// moves on; a DAC's code is latched at its group's first byte (state 0), so a code set while its group is being sent
// takes effect at its next group.
class Cv12Mux {
public:
  void reset() noexcept RB_NONBLOCKING {
    pos_ = 0;
    latched_ = kCv12Zero;
    codes_.fill(kCv12Zero);
  }
  void setCode(int dac, uint16_t code) noexcept RB_NONBLOCKING {
    if (dac >= 0 && dac < kCv12Dacs) codes_[size_t(dac)] = code > 4095 ? uint16_t(4095) : code;
  }
  void setAll(uint16_t code) noexcept RB_NONBLOCKING {
    for (int d = 0; d < kCv12Dacs; ++d) setCode(d, code);
  }
  uint8_t step() noexcept RB_NONBLOCKING {
    const int dac = pos_ / kCv12States, state = pos_ % kCv12States;
    if (state == 0) latched_ = codes_[size_t(dac)];
    pos_ = (pos_ + 1) % kCv12Round;
    return cv12Byte(dac, state, latched_);
  }
  int position() const noexcept RB_NONBLOCKING { return pos_; }                 // 0..23: the next byte's
  int dacDue() const noexcept RB_NONBLOCKING { return pos_ % kCv12States == 0 ? pos_ / kCv12States : -1; }   // the DAC latched by the next step, -1 mid-group
  int framesToRoundEnd() const noexcept RB_NONBLOCKING { return pos_ == 0 ? 0 : kCv12Round - pos_; }
private:
  int pos_{0};
  uint16_t latched_{kCv12Zero};
  std::array<uint16_t, kCv12Dacs> codes_{{kCv12Zero, kCv12Zero, kCv12Zero, kCv12Zero, kCv12Zero, kCv12Zero, kCv12Zero, kCv12Zero}};
};

}  // namespace rackbridge
