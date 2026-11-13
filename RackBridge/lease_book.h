#pragma once
// The plug-in's lease bookkeeping (main thread): what the renderer was told (the lease: the (signal, port) pairs it
// covers, its generation and revision), what the registry gave us (claimed), and the wants the last completed
// ApplyPorts pass applied. Pure: nothing here touches the bridge or the registry (ApplyPorts does, and calls in), so
// tests/lease_book_test.cpp drives the orders a full ring can produce. The protocol: design §9 and §14.
#include "rackbridge/port_set.h"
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
  // `fence` (M3): the calibrating voice the grant was made with (0: none). A change of it is a grant of its own, like
  // a port change, so the renderer fences every command built before it (RackBridge::CalibrationFence).
  void granted(std::vector<Held> covered, uint32_t gen, uint32_t revision, int fence = 0) {
    leased_ = std::move(covered); generation_ = gen; revision_ = revision; fence_ = fence;
  }
  // Step 2 done: the registry gave us `claimed` for `wanted` (the wants as WantedPorts() returned them).
  void applied(std::vector<Held> wanted, std::vector<Held> claimed) { wanted_ = std::move(wanted); claimed_ = std::move(claimed); }
  // Step 3: a new grant is due when the generation, the (signal, port) set or the fence changed.
  bool grantDue(uint32_t gen, int fence = 0) const {
    return gen != 0 && (gen != generation_ || claimed_ != leased_ || fence != fence_);
  }
  // The publication guard (settings, test level): the lease in force covers exactly what we hold, the pass that
  // produced it applied the wants we have now, and the renderer reports the grant. False while any step of an
  // ApplyPorts pass is still owed: a shrink the ring refused (nothing recorded, the wants differ), a final grant it
  // refused (claimed != leased), a grant the io thread has not drained yet (reported != revision), a grant made with
  // another calibrating voice (fence, M3).
  bool current(const std::vector<Held>& wanted, uint32_t gen, uint32_t reported, int fence = 0) const {
    return gen != 0 && gen == generation_ && claimed_ == leased_ && wanted == wanted_ && reported == revision_ && fence == fence_;
  }
  const std::vector<Held>& claimed() const { return claimed_; }
  const std::vector<Held>& leased() const { return leased_; }
  uint32_t revision() const { return revision_; }
  int fence() const { return fence_; }
  static PortSet maskOf(const std::vector<Held>& v) {   // M7: the grant's ports (SetLease carries a PortSet)
    PortSet m;
    for (const Held& h : v) m.set(portOrdinal(h.second));
    return m;
  }
  // Phase D fixes E: the grant's gate identity (SetGatePorts): the ports held for a voice gate ("gate1".."gate4"). Clock
  // lines are the clock loop's (never lowered by a cleanup); CV, pitch, velocity, mod, aux and mixer ports are levels.
  static PortSet gateMaskOf(const std::vector<Held>& v) {
    PortSet m;
    for (const Held& h : v)
      if (h.first.rfind("gate", 0) == 0) m.set(portOrdinal(h.second));
    return m;
  }
  // M3: the port a held set gives `signal`, if any (ApplyPorts' epoch cause: portLost only when the calibrated voice's
  // pitch claim moved).
  static std::optional<PortId> claimOf(const std::vector<Held>& held, const std::string& signal) {
    for (const Held& h : held)
      if (h.first == signal) return h.second;
    return std::nullopt;
  }
  // M3: do two held sets differ in anything but the Output-trim Test claim (signal "test") and, M4, the input trim
  // run's reference (signal "reference")? ApplyPorts bumps the calibration epoch on this, not on a plain inequality:
  // arming Test during a run must not abort it, and a trim run's own claim must not end the trim run.
  static bool voicePortsDiffer(std::vector<Held> a, std::vector<Held> b) {
    const auto isTest = [](const Held& h) { return h.first == "test" || h.first == "reference"; };
    a.erase(std::remove_if(a.begin(), a.end(), isTest), a.end());
    b.erase(std::remove_if(b.begin(), b.end(), isTest), b.end());
    return a != b;
  }

private:
  std::vector<Held> leased_, claimed_, wanted_;
  uint32_t generation_{0};
  int fence_{0};           // the calibrating voice the grant was made with, 0 none (M3)
  uint32_t revision_{0};   // 0: no grant yet (the renderer reports 0 too; mClaimRevision starts at 1, so the first grant is 2)
};

}  // namespace rackbridge::plugin
