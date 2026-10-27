#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/ports.h"

namespace rackbridge {

struct Claim {
  uint32_t instanceId{0};
  std::string label;    // instance label, e.g. track name
  std::string role;     // "clock", "voice", ...
  std::string signal;   // "clock", "pitch 1", ...
};

enum class ClaimResult { Ok, Taken, Reserved, Invalid };

struct PortStatus {
  PortId id;
  std::optional<Claim> owner;
  std::optional<std::string> reserved;
};

// Main-thread object (the bridge guards it with a mutex). Never touched by the audio thread.
class PortRegistry {
public:
  ClaimResult claim(PortId id, const Claim& c);
  void release(PortId id, uint32_t instanceId);
  void releaseAll(uint32_t instanceId);
  // A reservation wins over a claim: the evicted claim is returned so the bridge can report it.
  std::optional<Claim> reserve(PortId id, std::string reason);
  void unreserve(PortId id);
  std::optional<Claim> owner(PortId id) const;
  std::optional<std::string> reservedReason(PortId id) const;
  std::vector<PortStatus> snapshot() const;
private:
  static constexpr size_t kPorts = size_t(kEs8Outs) + size_t(kEs5Gates);
  static std::optional<size_t> index(PortId id);
  std::array<std::optional<Claim>, kPorts> owners_{};
  std::array<std::optional<std::string>, kPorts> reserved_{};
};

}  // namespace rackbridge
