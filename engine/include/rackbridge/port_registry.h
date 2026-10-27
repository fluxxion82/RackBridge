#pragma once
#include <array>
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
  void reserve(PortId id, std::string reason);
  void unreserve(PortId id);
  std::optional<Claim> owner(PortId id) const;
  std::optional<std::string> reservedReason(PortId id) const;
  std::vector<PortStatus> snapshot() const;
private:
  std::array<std::optional<Claim>, 16> owners_{};
  std::array<std::optional<std::string>, 16> reserved_{};
};

}  // namespace rackbridge
