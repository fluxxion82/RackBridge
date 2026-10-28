#pragma once
// The plug-in's lease bookkeeping (main thread): what the renderer was told (the lease: the (signal, port) pairs it
// covers, its generation and revision), what the registry gave us (claimed), and the wants the last completed
// ApplyPorts pass applied. Pure: nothing here touches the bridge or the registry (ApplyPorts does, and calls in), so
// tests/lease_book_test.cpp drives the orders a full ring can produce. The protocol: design §9 and §14.
#include "rackbridge/ports.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rackbridge::plugin {

class LeaseBook {
public:
  using Held = std::pair<std::string, PortId>;   // (signal id, port)

  // Step 1 of ApplyPorts: with new wants, the pairs the lease keeps. A value when some leave (a shrink is due: push
  // it before the registry frees them); nullopt when nothing leaves, or there is no lease under this generation.
  std::optional<std::vector<Held>> shrinkFor(const std::vector<Held>& wanted, uint32_t gen) const {
    if (gen == 0 || gen != generation_) return std::nullopt;
    std::vector<Held> keep;
    for (const Held& h : leased_)
      if (std::find(wanted.begin(), wanted.end(), h) != wanted.end()) keep.push_back(h);
    if (keep == leased_) return std::nullopt;
    return keep;
  }
  // A SetLease the ring took: the renderer will hold this grant (revision: the plug-in's mClaimRevision after the push).
  void granted(std::vector<Held> covered, uint32_t gen, uint32_t revision) {
    leased_ = std::move(covered); generation_ = gen; revision_ = revision;
  }
  // Step 2 done: the registry gave us `claimed` for `wanted` (the wants as WantedPorts() returned them).
  void applied(std::vector<Held> wanted, std::vector<Held> claimed) { wanted_ = std::move(wanted); claimed_ = std::move(claimed); }
  // Step 3: a new grant is due when the generation or the (signal, port) set changed.
  bool grantDue(uint32_t gen) const { return gen != 0 && (gen != generation_ || claimed_ != leased_); }
  // The publication guard (settings, test level): the lease in force covers exactly what we hold, the pass that
  // produced it applied the wants we have now, and the renderer reports the grant. False while any step of an
  // ApplyPorts pass is still owed: a shrink the ring refused (nothing recorded, the wants differ), a final grant it
  // refused (claimed != leased), a grant the io thread has not drained yet (reported != revision).
  bool current(const std::vector<Held>& wanted, uint32_t gen, uint32_t reported) const {
    return gen != 0 && gen == generation_ && claimed_ == leased_ && wanted == wanted_ && reported == revision_;
  }
  const std::vector<Held>& claimed() const { return claimed_; }
  const std::vector<Held>& leased() const { return leased_; }
  uint32_t revision() const { return revision_; }
  static uint16_t maskOf(const std::vector<Held>& v) {
    uint16_t m = 0;
    for (const Held& h : v) m |= uint16_t(1u << portOrdinal(h.second));
    return m;
  }

private:
  std::vector<Held> leased_, claimed_, wanted_;
  uint32_t generation_{0};
  uint32_t revision_{0};   // 0: no grant yet (the renderer reports 0 too; mClaimRevision starts at 1, so the first grant is 2)
};

}  // namespace rackbridge::plugin
