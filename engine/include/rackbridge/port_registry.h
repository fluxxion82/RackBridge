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

// Main-thread object (the bridge guards it with a mutex). Never touched by the audio thread. M7: sized by the studio
// table (ordinals 0..size()-1); a port outside that range is Invalid.
class PortRegistry {
public:
  explicit PortRegistry(int ports = 0)
      : owners_(size_t(ports < 0 ? 0 : ports > kMaxPorts ? kMaxPorts : ports)), reserved_(owners_.size()) {}
  // M7 (design §6.2): a new studio epoch: `ports` ordinals exist, nobody holds or reserves any (the bridge re-takes the
  // old claims by name, in instance order). Counts as a change.
  void reset(int ports);
  int size() const { return int(owners_.size()); }
  ClaimResult claim(PortId id, const Claim& c);
  void release(PortId id, uint32_t instanceId);
  void releaseAll(uint32_t instanceId);
  // A reservation wins over a claim: the evicted claim is returned so the bridge can report it.
  std::optional<Claim> reserve(PortId id, std::string reason);
  void unreserve(PortId id);
  std::optional<Claim> owner(PortId id) const;
  std::optional<std::string> reservedReason(PortId id) const;
  std::vector<PortStatus> snapshot() const;   // every port, in ordinal order
  // Mutation revision: starts at 0 and increments by one on every claim, release, releaseAll,
  // reserve or unreserve that changes the registry (an owner or a reservation). A call that
  // leaves everything as it was (re-claiming your own port with the same claim, releasing a
  // port you do not hold, a failed claim) does not count. Lets a waiting instance notice that
  // another instance changed its ports without leaving.
  uint64_t revision() const { return revision_; }
private:
  std::optional<size_t> index(PortId id) const;
  std::vector<std::optional<Claim>> owners_;
  std::vector<std::optional<std::string>> reserved_;
  uint64_t revision_{0};
};

}  // namespace rackbridge
