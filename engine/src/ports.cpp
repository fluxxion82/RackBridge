#include "rackbridge/ports.h"

namespace rackbridge {

std::string portName(PortId id) {
  if (id.kind != PortKind::Es8Out && id.kind != PortKind::Es5Gate) return "invalid";
  return (id.kind == PortKind::Es8Out ? "es8.out" : "es5.gate") + std::to_string(int(id.index));
}

std::optional<PortId> parsePort(std::string_view text) {
  auto parseIndex = [](std::string_view digits, int max) -> std::optional<uint8_t> {
    if (digits.empty() || digits.size() > 2 || digits[0] == '0') return std::nullopt;
    int v = 0;
    for (char c : digits) { if (c < '0' || c > '9') return std::nullopt; v = v * 10 + (c - '0'); }
    if (v < 1 || v > max) return std::nullopt;
    return uint8_t(v);
  };
  if (text.rfind("es8.out", 0) == 0) {
    if (auto i = parseIndex(text.substr(7), kEs8Outs)) return PortId{PortKind::Es8Out, *i};
  } else if (text.rfind("es5.gate", 0) == 0) {
    if (auto i = parseIndex(text.substr(8), kEs5Gates)) return PortId{PortKind::Es5Gate, *i};
  }
  return std::nullopt;
}

std::vector<PortId> allPorts() {
  std::vector<PortId> v;
  for (int i = 1; i <= kEs8Outs; ++i) v.push_back({PortKind::Es8Out, uint8_t(i)});
  for (int i = 1; i <= kEs5Gates; ++i) v.push_back({PortKind::Es5Gate, uint8_t(i)});
  return v;
}

int portOrdinal(PortId id) {
  if (id.kind != PortKind::Es8Out && id.kind != PortKind::Es5Gate) return -1;
  if (id.index < 1) return -1;
  if (id.kind == PortKind::Es8Out) return id.index <= kEs8Outs ? id.index - 1 : -1;
  return id.index <= kEs5Gates ? kEs8Outs + id.index - 1 : -1;
}

}  // namespace rackbridge
