#pragma once
// M7 (design §6.4): a set of output ports by ordinal, kMaxPorts bits in two words. Trivially copyable (16 bytes): it
// replaces the 16-bit lease masks (Command, Renderer::Lease, LeaseBook::maskOf) and the 8-bit output masks (route
// banks, clips, holds). Every member is constexpr and io-thread safe; an ordinal outside 0..kMaxPorts-1 is never set
// and never tested true.
#include <array>
#include <cstdint>
#include <type_traits>
#include "rackbridge/nonblocking.h"
#include "rackbridge/studio_limits.h"

namespace rackbridge {

struct PortSet {
  static constexpr int kBits = kMaxPorts;
  static_assert(kBits == 128, "two 64-bit words");
  std::array<uint64_t, 2> w{};

  static constexpr bool valid(int o) noexcept RB_NONBLOCKING { return o >= 0 && o < kBits; }
  constexpr void set(int o) noexcept RB_NONBLOCKING {
    if (valid(o)) w[size_t(o >> 6)] |= uint64_t(1) << (o & 63);
  }
  constexpr void reset(int o) noexcept RB_NONBLOCKING {
    if (valid(o)) w[size_t(o >> 6)] &= ~(uint64_t(1) << (o & 63));
  }
  constexpr bool test(int o) const noexcept RB_NONBLOCKING { return valid(o) && ((w[size_t(o >> 6)] >> (o & 63)) & 1u) != 0; }
  constexpr bool any() const noexcept RB_NONBLOCKING { return (w[0] | w[1]) != 0; }
  constexpr bool none() const noexcept RB_NONBLOCKING { return !any(); }
  constexpr void clear() noexcept RB_NONBLOCKING { w = {}; }
  static constexpr PortSet all() noexcept RB_NONBLOCKING { return PortSet{{{~uint64_t(0), ~uint64_t(0)}}}; }
  static constexpr PortSet of(int o) noexcept RB_NONBLOCKING {
    PortSet s;
    s.set(o);
    return s;
  }
  constexpr PortSet operator|(const PortSet& o) const noexcept RB_NONBLOCKING { return PortSet{{{w[0] | o.w[0], w[1] | o.w[1]}}}; }
  constexpr PortSet operator&(const PortSet& o) const noexcept RB_NONBLOCKING { return PortSet{{{w[0] & o.w[0], w[1] & o.w[1]}}}; }
  constexpr PortSet operator~() const noexcept RB_NONBLOCKING { return PortSet{{{~w[0], ~w[1]}}}; }
  constexpr PortSet& operator|=(const PortSet& o) noexcept RB_NONBLOCKING {
    w[0] |= o.w[0];
    w[1] |= o.w[1];
    return *this;
  }
  constexpr PortSet& operator&=(const PortSet& o) noexcept RB_NONBLOCKING {
    w[0] &= o.w[0];
    w[1] &= o.w[1];
    return *this;
  }
  constexpr bool operator==(const PortSet& o) const noexcept RB_NONBLOCKING { return w[0] == o.w[0] && w[1] == o.w[1]; }
  constexpr bool operator!=(const PortSet& o) const noexcept RB_NONBLOCKING { return !(*this == o); }
};

static_assert(sizeof(PortSet) == 16);
static_assert(std::is_trivially_copyable_v<PortSet>);
static_assert(std::is_standard_layout_v<PortSet>);

}  // namespace rackbridge
