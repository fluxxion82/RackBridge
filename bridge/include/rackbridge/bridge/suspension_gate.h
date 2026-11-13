#pragma once
// When a plug-in instance suspends its clock on the bridge and when it lifts that suspension: the decision logic of
// ProcessBlock and OnActivate, host-independent so it can be unit-tested (bridge/tests/test_suspension_gate.cpp).
// The gate only decides; the caller performs the returned Action with Bridge::setSuspended(id, ...).
//
// Rules:
//  - An offline block suspends (re-asserted on every offline block) and arms the next real-time block.
//  - A deactivation suspends.
//  - An activation never lifts. It only records that the instance is active and arms the next real-time block.
//    Live's export sequence is setActive(false) -> setupProcessing(kOffline) -> setActive(true): a lift at the
//    activation would let the io thread run the clock on the last transport until the first offline block
//    re-suspends.
//  - The first real-time block of an activation, and the first real-time block after an offline block, lift on the
//    render thread, while the instance is active. M6 (Phase 0, L14): after an offline block the lift also waits until
//    real-time blocks have covered offlineLiftFrames (the process watchdog's timeout in frames) since the last offline
//    block. Live's freeze renders offline, then calls a frozen track's device for a few real-time blocks and stops: a
//    lift on the first of them brought the routes back for the watchdog's timeout before its stall suspended them
//    again. A host that keeps calling (after an export, an unfreeze) lifts once that much audio has played. A real-time block that arrives while the instance is inactive
//    lifts nothing and leaves the next block armed. So the clock resumes on the first real-time block after an
//    activation, a bypass or an export (VST3 and AU's offline toggle without an activation alike), with no idle
//    tick: a re-activation while Live keeps playing (a buffer-size or sample-rate change) holds no Transport.
//
// Transition table (A = active, W = awaiting the first real-time block; a new gate is A, !W, matching a bridge slot,
// which starts unsuspended):
//   onActivate(true)    A = true (seq_cst), W = true                       -> None
//   onActivate(false)   A = false (seq_cst)                                -> Suspend
//   onBlock(offline)    W = true, owed = liftFrames                        -> Suspend
//   onBlock(real time)  owed -= frames; if owed > 0                        -> None
//                       else if A (seq_cst load) and W exchanged true -> false -> Lift, otherwise None
//   armAfterStall()     W = true (seq_cst)                                 -> (the caller suspended first)
//
// The process watchdog (process_watchdog.h, M4 fixes R19): a host that stops calling process() without a deactivation
// (Live's device activator on an instrument, a frozen track). Main suspends the slot (setSuspended(id, true)) and
// then calls armAfterStall(), in that order (suspendAfterStall does both), so the next real-time block lifts as after
// an activation. The arm is a
// seq_cst store and onBlock's exchange is seq_cst: a block whose exchange reads this arm synchronises with it, so
// main's suspension happens before the block's lift and the lift lands last (a host that calls again runs). A block
// whose exchange came before the arm either lifted on an older arm (its lift and main's suspension race; whichever
// lands last, the arm stored after both makes the next block lift) or found nothing (the next block lifts). So a host
// that calls process() again is never left suspended, and one that does not stays suspended until it does (an older
// lift that landed last is caught by the watchdog's next stall: the block it came from moved the count).
//
// Performing a Lift (caller, render thread): setSuspended(id, false), then if (!active()) setSuspended(id, true).
// Performing a deactivation (caller, main thread): onActivate(false) (stores A = false), then setSuspended(id, true),
// in that order.
//
// Ordering: IoCore::setSuspended stores with std::memory_order_seq_cst and A is seq_cst, so the render thread does
// "store S=false; load A" and the main thread does "store A=false; store S=true". In the single total order of
// seq_cst operations: if the render load reads A=true, it precedes the main store of A, which precedes the main
// store S=true, which therefore follows the render store S=false in the modification order of S: final S=true. If
// it reads A=false, the render thread stores S=true itself. Either way a deactivation concurrent with a lift leaves
// the slot suspended. (For this the io thread's load of S needs only eventual visibility; it is an acquire for the stop
// request and the timeline mark stored before S, M7 Task 12c, io_core.h.) The suspend
// of an offline block and the lift of a real-time block both run on the render thread, one after the other, so
// they never race; the only concurrent writer of S is the deactivation.
//
// M7 Task 12a (Decision 28): a block held for Live's timeline (a foreign engine whose FrameLock is not locked:
// `held`, a real-time block) suspends like an offline one but owes no frames of its own (a freeze's owed frames still
// owed are re-armed, as an offline block re-arms them, so a freeze followed by a timeline hold waits as before). It
// opens a hold with the next sequence number (holdSequence()); the caller publishes that number with
// IoCore::requestSuspendAck() after its suspension, and the io thread echoes it (IoCore::suspendAck()) once it has run a
// suspended cycle's handling for the slot with its render ring drained (io_core.h). The lift that ends the hold waits for
// that echo (`ackSeen`, read by the caller each block) besides everything above: the io thread has stopped the clock,
// silenced the instance, faded its routes and dropped every command stamped before the loss before any recovery command
// is pushed, however short the hold and whatever the two devices' buffers. The render thread pushes nothing while held,
// so nothing can overtake the acknowledgement. Rows added to the table:
//   onBlock(held)       W = true, a hold opens (seq + 1) unless open, owed = liftFrames only if owed > 0 -> Suspend
//   onBlock(real time)  after the owed count: while a hold is open, ackSeen != seq -> None (W stays); otherwise the
//                       hold closes, then the lift as above
//
// Threads: onActivate() on the main thread; onBlock() on the render thread (noexcept RB_NONBLOCKING: atomics only,
// no allocation); active() from any thread.
#include <atomic>
#include <cmath>
#include <cstdint>
#include "rackbridge/bridge/nonblocking.h"

namespace rackbridge::bridge {

class SuspensionGate {
public:
  enum class Action : uint8_t { None = 0, Suspend, Lift };

  Action onActivate(bool active) noexcept {
    active_.store(active, std::memory_order_seq_cst);
    if (active) {
      awaitingRealtime_.store(true, std::memory_order_relaxed);
      return Action::None;   // never lifts: the first real-time block does
    }
    return Action::Suspend;
  }

  // M6: the real-time frames a lift after an offline block waits for: the process watchdog's timeout in frames,
  // max(0.25 s, four host blocks) (process_watchdog.h); 0.25 s at 48 kHz while the rate is unknown.
  static int64_t offlineLiftFrames(int hostBlockFrames, double sampleRate) noexcept RB_NONBLOCKING {
    const double rate = sampleRate > 0.0 && sampleRate < 1e7 ? sampleRate : 48000.0;
    const int64_t minimum = int64_t(std::ceil(0.25 * rate));
    const int64_t blocks = hostBlockFrames > 0 ? 4 * int64_t(hostBlockFrames) : 0;
    return blocks > minimum ? blocks : minimum;
  }

  // frames: this block's length; liftFrames: offlineLiftFrames() for the host's block size and rate (0: lift on the
  // first real-time block after an offline one, as before M6). Render thread only, as the owed count it keeps.
  // M7 Task 12a: held, a real-time block held for Live's timeline (offline false); ackSeen, the io thread's echo of the
  // slot's hold sequence (IoCore::suspendAck), read this block. Both are ignored while no hold is open.
  Action onBlock(bool offline, int frames = 0, int64_t liftFrames = 0, bool held = false, uint32_t ackSeen = 0) noexcept RB_NONBLOCKING {
    if (held && !offline) {
      if (!holdOpen_) {
        ++holdSeq_;
        holdOpen_ = true;
      }
      if (owedFrames_ > 0) owedFrames_ = liftFrames > 0 ? liftFrames : 0;   // a freeze's lift still owed: as an offline block
      awaitingRealtime_.store(true, std::memory_order_relaxed);
      return Action::Suspend;
    }
    if (offline) {
      owedFrames_ = liftFrames > 0 ? liftFrames : 0;
      awaitingRealtime_.store(true, std::memory_order_relaxed);
      return Action::Suspend;
    }
    if (owedFrames_ > 0) {
      owedFrames_ -= frames > 0 ? frames : 0;
      if (owedFrames_ > 0) return Action::None;   // W stays set: the block that covers the rest lifts
    }
    if (holdOpen_) {
      if (ackSeen != holdSeq_) return Action::None;   // W stays set: the io thread has not handled the hold yet
      holdOpen_ = false;
    }
    // W stays set while inactive, so a block arriving while deactivated does not consume it.
    if (awaitingRealtime_.load(std::memory_order_relaxed) && active_.load(std::memory_order_seq_cst) &&
        awaitingRealtime_.exchange(false, std::memory_order_seq_cst))   // seq_cst: armAfterStall()
      return Action::Lift;
    return Action::None;
  }

  // Main thread, the process watchdog's stall: `suspend()` (the caller's setSuspended(id, true)), then the arm, in
  // that order (see above). The plug-in calls this rather than the two steps, so test_suspension_gate.cpp's
  // single-thread interleavings on a real IoCore slot pin the order.
  template <class Suspend>
  void suspendAfterStall(Suspend&& suspend) noexcept(noexcept(suspend())) {
    suspend();
    armAfterStall();
  }

  // Main thread, after setSuspended(id, true): the next real-time block (while active) lifts (see above).
  void armAfterStall() noexcept { awaitingRealtime_.store(true, std::memory_order_seq_cst); }

  bool active() const noexcept RB_NONBLOCKING { return active_.load(std::memory_order_seq_cst); }
  // W: the next real-time block while active lifts (tests).
  bool armed() const noexcept RB_NONBLOCKING { return awaitingRealtime_.load(std::memory_order_seq_cst); }
  // M7 Task 12a: the newest timeline hold's sequence (0: none yet) and whether its lift still waits for the io thread's echo.
  // Render thread (the caller publishes the sequence after its suspension).
  uint32_t holdSequence() const noexcept RB_NONBLOCKING { return holdSeq_; }
  bool holdOpen() const noexcept RB_NONBLOCKING { return holdOpen_; }

private:
  std::atomic<bool> active_{true};
  std::atomic<bool> awaitingRealtime_{false};   // the next real-time block starts a run (after an activation or an offline block)
  int64_t owedFrames_{0};                       // M6: real-time frames still owed before a lift after an offline block (render thread)
  uint32_t holdSeq_{0};                         // M7 Task 12a: timeline holds opened (render thread)
  bool holdOpen_{false};                        // M7 Task 12a: the newest hold's lift waits for the io thread's echo (render thread)
};

const char* suspensionActionName(SuspensionGate::Action a) noexcept;   // "none", "suspend", "lift" (logs, tests)

}  // namespace rackbridge::bridge
