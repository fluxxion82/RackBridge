#pragma once
// M7 (design §6.1): an output port is an ordinal into the current StudioTable (studio_table.h): module order, then
// jack order, valid for one studio epoch only. Persisted state and editor commands carry names; main resolves them
// (PortResolver, config.h) and everything after that (claims, leases, commands, the renderer) carries the ordinal.
// What a port carries (its kind) and where it is (device, channel, ES-5 header and bit) come from the table.
#include <cstdint>
#include "rackbridge/module_catalogue.h"
#include "rackbridge/nonblocking.h"
#include "rackbridge/studio_limits.h"

namespace rackbridge {

// Design §4.4's kinds: Level (any signal, ±10 V), Gate (an ES-5 header bit: 0 or 5 V only; the design's "GateBit"),
// Cv12 (an ESX-8CV DAC).
using PortKind = JackKind;

// v0.1's two port families, for tests and fixtures written against the migrated studio (ES-8 outs 1..8, then ES-5
// gates 1..8, the ordinals 0..15 that studio gives them). Never for production code: there the table decides.
enum class V01Port : uint8_t { Es8Out = 0, Es5Gate = 1 };
inline constexpr int kEs8Outs = 8;    // v0.1's ES-8 outputs: the editor's wire numbers 1..8 (route_commands.h, wants.h)
inline constexpr int kEs5Gates = 8;

inline constexpr uint16_t kNoPortOrdinal = 0xFFFF;

struct PortId {
  uint16_t ordinal{kNoPortOrdinal};   // 0..kMaxPorts-1; kNoPortOrdinal: no port
  constexpr PortId() noexcept = default;
  constexpr explicit PortId(int o) noexcept : ordinal(o >= 0 && o < kMaxPorts ? uint16_t(o) : kNoPortOrdinal) {}
  // The migrated studio's v0.1 port (tests): ES-8 out n is ordinal n-1, ES-5 gate n is 8+n-1; n outside 1..8: no port.
  constexpr PortId(V01Port family, int n) noexcept
      : ordinal(n < 1 || n > 8 ? kNoPortOrdinal : uint16_t((family == V01Port::Es5Gate ? 8 : 0) + n - 1)) {}
  constexpr bool operator==(const PortId& o) const noexcept { return ordinal == o.ordinal; }
  constexpr bool operator!=(const PortId& o) const noexcept { return ordinal != o.ordinal; }
};

// 0..kMaxPorts-1, -1 if not a port. io-thread safe.
constexpr int portOrdinal(PortId id) noexcept RB_NONBLOCKING { return id.ordinal < kMaxPorts ? int(id.ordinal) : -1; }

}  // namespace rackbridge
