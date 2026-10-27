#include "rackbridge/port_registry.h"
#include <utility>

namespace rackbridge {

namespace {
bool sameClaim(const Claim& a, const Claim& b) {
  return a.instanceId == b.instanceId && a.label == b.label && a.role == b.role && a.signal == b.signal;
}
}  // namespace

std::optional<size_t> PortRegistry::index(PortId id) {
  const int i = portOrdinal(id);
  if (i < 0) return std::nullopt;
  return static_cast<size_t>(i);
}

ClaimResult PortRegistry::claim(PortId id, const Claim& c) {
  const auto i = index(id);
  if (!i || c.instanceId == 0) return ClaimResult::Invalid;
  if (reserved_[*i]) return ClaimResult::Reserved;
  if (owners_[*i] && owners_[*i]->instanceId != c.instanceId) return ClaimResult::Taken;
  if (owners_[*i] && sameClaim(*owners_[*i], c)) return ClaimResult::Ok;
  owners_[*i] = c;
  ++revision_;
  return ClaimResult::Ok;
}

void PortRegistry::release(PortId id, uint32_t instanceId) {
  const auto i = index(id);
  if (i && owners_[*i] && owners_[*i]->instanceId == instanceId) {
    owners_[*i].reset();
    ++revision_;
  }
}

void PortRegistry::releaseAll(uint32_t instanceId) {
  bool changed = false;
  for (auto& o : owners_) {
    if (o && o->instanceId == instanceId) {
      o.reset();
      changed = true;
    }
  }
  if (changed) ++revision_;
}

std::optional<Claim> PortRegistry::reserve(PortId id, std::string reason) {
  const auto i = index(id);
  if (!i) return std::nullopt;
  const bool changed = owners_[*i].has_value() || reserved_[*i] != reason;
  reserved_[*i] = std::move(reason);
  std::optional<Claim> evicted = std::move(owners_[*i]);
  owners_[*i].reset();
  if (changed) ++revision_;
  return evicted;
}

void PortRegistry::unreserve(PortId id) {
  const auto i = index(id);
  if (i && reserved_[*i]) {
    reserved_[*i].reset();
    ++revision_;
  }
}

std::optional<Claim> PortRegistry::owner(PortId id) const {
  const auto i = index(id);
  return i ? owners_[*i] : std::nullopt;
}

std::optional<std::string> PortRegistry::reservedReason(PortId id) const {
  const auto i = index(id);
  return i ? reserved_[*i] : std::nullopt;
}

std::vector<PortStatus> PortRegistry::snapshot() const {
  std::vector<PortStatus> v;
  for (PortId id : allPorts()) {
    const auto i = index(id);
    if (i) v.push_back(PortStatus{id, owners_[*i], reserved_[*i]});
  }
  return v;
}

}  // namespace rackbridge
