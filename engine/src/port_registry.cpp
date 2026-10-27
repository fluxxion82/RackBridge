#include "rackbridge/port_registry.h"

namespace rackbridge {

ClaimResult PortRegistry::claim(PortId id, const Claim& c) {
  const int i = portOrdinal(id);
  if (i < 0) return ClaimResult::Invalid;
  if (reserved_[i]) return ClaimResult::Reserved;
  if (owners_[i] && owners_[i]->instanceId != c.instanceId) return ClaimResult::Taken;
  owners_[i] = c;
  return ClaimResult::Ok;
}

void PortRegistry::release(PortId id, uint32_t instanceId) {
  const int i = portOrdinal(id);
  if (i >= 0 && owners_[i] && owners_[i]->instanceId == instanceId) owners_[i].reset();
}

void PortRegistry::releaseAll(uint32_t instanceId) {
  for (auto& o : owners_) if (o && o->instanceId == instanceId) o.reset();
}

void PortRegistry::reserve(PortId id, std::string reason) {
  const int i = portOrdinal(id);
  if (i >= 0) reserved_[i] = std::move(reason);
}

void PortRegistry::unreserve(PortId id) {
  const int i = portOrdinal(id);
  if (i >= 0) reserved_[i].reset();
}

std::optional<Claim> PortRegistry::owner(PortId id) const {
  const int i = portOrdinal(id);
  return i >= 0 ? owners_[i] : std::nullopt;
}

std::optional<std::string> PortRegistry::reservedReason(PortId id) const {
  const int i = portOrdinal(id);
  return i >= 0 ? reserved_[i] : std::nullopt;
}

std::vector<PortStatus> PortRegistry::snapshot() const {
  std::vector<PortStatus> v;
  for (PortId id : allPorts()) {
    const int i = portOrdinal(id);
    v.push_back(PortStatus{id, owners_[i], reserved_[i]});
  }
  return v;
}

}  // namespace rackbridge
