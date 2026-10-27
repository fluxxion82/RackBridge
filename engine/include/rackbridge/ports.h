#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "rackbridge/nonblocking.h"

namespace rackbridge {

enum class PortKind : uint8_t { Es8Out = 0, Es5Gate = 1 };

constexpr int kEs8Outs = 8;
constexpr int kEs5Gates = 8;

struct PortId {
  PortKind kind{PortKind::Es8Out};
  uint8_t index{1};  // 1-based, as printed on the panel
  bool operator==(const PortId& o) const { return kind == o.kind && index == o.index; }
  bool operator!=(const PortId& o) const { return !(*this == o); }
};

// Named portName, not toString: doctest finds a toString(PortId) by ADL and fails to compile.
std::string portName(PortId id);
std::optional<PortId> parsePort(std::string_view text);
std::vector<PortId> allPorts();   // es8.out1..8 then es5.gate1..8
// 0..15 in allPorts() order, -1 if invalid. io-thread safe.
constexpr int portOrdinal(PortId id) noexcept RB_NONBLOCKING {
  if (id.kind != PortKind::Es8Out && id.kind != PortKind::Es5Gate) return -1;
  if (id.index < 1) return -1;
  if (id.kind == PortKind::Es8Out) return id.index <= kEs8Outs ? id.index - 1 : -1;
  return id.index <= kEs5Gates ? kEs8Outs + id.index - 1 : -1;
}

}  // namespace rackbridge
