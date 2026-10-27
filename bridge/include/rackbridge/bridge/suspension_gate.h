#pragma once
// When a plug-in instance suspends its clock on the bridge and when it lifts that suspension: the decision logic of
// ProcessBlock / OnActivate / OnIdle, host-independent so it can be unit-tested (bridge/tests/test_suspension_gate.cpp).
// The gate only decides; the caller performs the returned Action with Bridge::setSuspended(id, ...).
//
// Rules:
//  - An offline block suspends (re-asserted on every offline block) and cancels a pending lift.
//  - A deactivation suspends and cancels a pending lift.
//  - An activation never lifts. It only records that the instance is active and that the next real-time block
//    starts a new run. Live's export sequence is setActive(false) -> setupProcessing(kOffline) -> setActive(true):
//    a lift at the activation would let the io thread run the clock on the last transport until the first offline
//    block re-suspends.
//  - The first real-time block of an activation, and the first real-time block after an offline block, raise a
//    pending lift. The render thread never lifts by itself (a lift there and a concurrent deactivation would be two
//    unordered stores to the same flag).
//  - The idle tick (main thread, serialized with onActivate) lifts when a lift is pending and the instance is
//    active. So the clock resumes after a deactivation or an export on the first real-time block plus one idle tick.
//
// Transition table (A = active, W = awaiting the first real-time block, P = lift pending; a new gate is A, !W, !P,
// matching a bridge slot, which starts unsuspended):
//   onActivate(true)    A = true,  W = true                    -> None
//   onActivate(false)   A = false, P = false                   -> Suspend
//   onBlock(offline)    W = true,  P = false                   -> Suspend
//   onBlock(real time)  if W: W = false, P = true              -> None
//   onIdle()            P' = P, P = false; P' && A             -> Lift, otherwise None
//
// Residual window, accepted: an idle tick that consumed the pending lift may store the lift just after a
// concurrent offline block re-asserted the suspension (AU toggles offline rendering without a deactivation); the
// next offline block re-asserts it again, so the clock may run for at most one block of an export in that race.
//
// Threads: onActivate() and onIdle() on the main thread (the caller serialises them); onBlock() on the render thread
// (noexcept RB_NONBLOCKING: atomics only, no allocation); active() from any thread.
#include <atomic>
#include <cstdint>
#include "rackbridge/bridge/nonblocking.h"

namespace rackbridge::bridge {

class SuspensionGate {
public:
  enum class Action : uint8_t { None = 0, Suspend, Lift };

  Action onActivate(bool active) noexcept {
    active_.store(active, std::memory_order_relaxed);
    if (active) {
      awaitingRealtime_.store(true, std::memory_order_relaxed);
      return Action::None;   // never lifts: the first real-time block and the next idle tick do
    }
    liftPending_.store(false, std::memory_order_relaxed);
    return Action::Suspend;
  }

  Action onBlock(bool offline) noexcept RB_NONBLOCKING {
    if (offline) {
      awaitingRealtime_.store(true, std::memory_order_relaxed);
      liftPending_.store(false, std::memory_order_relaxed);
      return Action::Suspend;
    }
    if (awaitingRealtime_.load(std::memory_order_relaxed) && awaitingRealtime_.exchange(false, std::memory_order_relaxed))
      liftPending_.store(true, std::memory_order_relaxed);
    return Action::None;
  }

  Action onIdle() noexcept {
    if (liftPending_.exchange(false, std::memory_order_relaxed) && active_.load(std::memory_order_relaxed))
      return Action::Lift;
    return Action::None;
  }

  bool active() const noexcept RB_NONBLOCKING { return active_.load(std::memory_order_relaxed); }
  bool liftPending() const noexcept RB_NONBLOCKING { return liftPending_.load(std::memory_order_relaxed); }   // diagnostics, tests

private:
  std::atomic<bool> active_{true};
  std::atomic<bool> awaitingRealtime_{false};   // the next real-time block starts a run (after an activation or an offline block)
  std::atomic<bool> liftPending_{false};        // render -> idle
};

const char* suspensionActionName(SuspensionGate::Action a) noexcept;   // "none", "suspend", "lift" (logs, tests)

}  // namespace rackbridge::bridge
