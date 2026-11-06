// SuspensionGate (suspension_gate.h): the host sequences that suspend and resume an instance's clock.
#include "doctest/doctest.h"
#include "rackbridge/bridge/io_core.h"
#include "rackbridge/bridge/process_watchdog.h"
#include "rackbridge/bridge/suspension_gate.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>

using rackbridge::bridge::SuspensionGate;
using rackbridge::bridge::suspensionActionName;
using Action = SuspensionGate::Action;

static std::string name(Action a) { return suspensionActionName(a); }

TEST_CASE("suspension gate: the VST3 export sequence lifts only on the first real-time block after it") {
  SuspensionGate g;
  // setProcessing(false), setActive(false), setupProcessing(kOffline), setActive(true), setProcessing(true)
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");   // activation never lifts: the first offline block has not come yet
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(true)) == "suspend");
  // ... and back: setActive(false), setupProcessing(kRealtime), setActive(true)
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "lift");      // the first real-time block
  CHECK(name(g.onBlock(false)) == "none");      // once
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: a plain start is unsuspended and never lifts") {
  SuspensionGate g;
  CHECK(g.active());
  for (int i = 0; i < 4; ++i) CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: an activation at start lifts (harmlessly) on the first real-time block") {
  SuspensionGate g;
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: a re-activation while playing (buffer-size or rate change) lifts on its first block") {
  SuspensionGate g;
  for (int i = 0; i < 4; ++i) CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: the AU offline toggle without an activation") {
  SuspensionGate g;
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: the AU export seen from the render thread (activate, real time, offline, real time)") {
  SuspensionGate g;
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: a real-time block while deactivated lifts nothing; the next activation's first block does") {
  SuspensionGate g;
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onBlock(false)) == "none");   // races in after the deactivation
  CHECK(name(g.onBlock(false)) == "none");
  CHECK_FALSE(g.active());
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(g.active());
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: an offline block while deactivated keeps the next activation's first block armed") {
  SuspensionGate g;
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "lift");
}

TEST_CASE("suspension gate: bypass (AU) suspends, and un-bypassing resumes on the first real-time block") {
  SuspensionGate g;
  CHECK(name(g.onActivate(false)) == "suspend");   // bypass on: IPlugAU calls OnActivate(false)
  CHECK(name(g.onActivate(true)) == "none");       // bypass off
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: two activations in a row, then one block: one lift only") {
  SuspensionGate g;
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onBlock(false)) == "none");
}

// M4 fixes (R19): the process watchdog's suspension (process_watchdog.h).
TEST_CASE("suspension gate: the watchdog's arm lifts on the next real-time block, once") {
  SuspensionGate g;
  for (int i = 0; i < 4; ++i) CHECK(name(g.onBlock(false)) == "none");
  g.armAfterStall();   // main: setSuspended(id, true) first, then this
  CHECK(g.active());   // a stall is not a deactivation: blocks keep sending the host's own transport (M5's hold)
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: the watchdog's arm while deactivated waits for the activation") {
  SuspensionGate g;
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK_FALSE(g.armed());
  g.armAfterStall();
  CHECK(g.armed());                              // the arm itself (no activation or offline block set it)
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(g.armed());                              // a block while deactivated does not consume it
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK_FALSE(g.armed());
}

TEST_CASE("suspension gate: the watchdog's arm during an offline render changes nothing; the next arm still lifts") {
  SuspensionGate g;
  CHECK(name(g.onBlock(true)) == "suspend");
  g.armAfterStall();
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(false)) == "lift");       // one lift for the render and the arm together
  CHECK(name(g.onBlock(false)) == "none");
  CHECK_FALSE(g.armed());
  g.armAfterStall();                             // a stall after the render: only the arm sets W now
  CHECK(g.armed());
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: the lift after an offline render waits for real-time blocks covering the watchdog's timeout") {
  // M6 Phase 0, L14 step 7. Live's freeze (snapshots log, 2026-11-05 09:44:49): offline passes, then three real-time
  // blocks of 512 frames, then no call at all (the track is frozen). Each lift after the render brought the routes back for
  // the watchdog's 0.25 s (CH2 +2.5 V for about 0.3 s) before the stall suspended them again.
  using rackbridge::bridge::ProcessWatchdog;
  constexpr int kBlock = 512;
  constexpr double kRate = 44100.0;
  const int64_t need = SuspensionGate::offlineLiftFrames(kBlock, kRate);
  CHECK(need == 11025);   // the watchdog's timeout at this block size and rate: 0.25 s
  CHECK(need == int64_t(std::ceil(std::chrono::duration<double>(ProcessWatchdog::timeout(kBlock, kRate)).count() * kRate)));
  CHECK(SuspensionGate::offlineLiftFrames(8192, 44100.0) == 4 * 8192);   // four host blocks when they are longer
  CHECK(SuspensionGate::offlineLiftFrames(0, 0.0) == 12000);             // unknown: 0.25 s at 48 kHz
  SuspensionGate g;
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");
  for (int i = 0; i < 100; ++i) CHECK(name(g.onBlock(true, kBlock, need)) == "suspend");
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");
  for (int i = 0; i < 3; ++i) CHECK(name(g.onBlock(false, kBlock, need)) == "none");   // the freeze's last calls: no lift
  g.armAfterStall();                                                                    // the watchdog's stall (already suspended)
  // Unfreeze: Live calls in real time again. The lift comes once the real-time frames since the render reach `need`:
  // 3 blocks above, then 18 more (21 x 512 = 10752 < 11025), and the 22nd block lifts.
  for (int i = 0; i < 18; ++i) CHECK(name(g.onBlock(false, kBlock, need)) == "none");
  CHECK(name(g.onBlock(false, kBlock, need)) == "lift");
  CHECK(name(g.onBlock(false, kBlock, need)) == "none");
  // An export's lift waits the same way; a new offline block starts the count again.
  for (int i = 0; i < 4; ++i) CHECK(name(g.onBlock(true, kBlock, need)) == "suspend");
  for (int i = 0; i < 10; ++i) CHECK(name(g.onBlock(false, kBlock, need)) == "none");
  CHECK(name(g.onBlock(true, kBlock, need)) == "suspend");
  for (int i = 0; i < 21; ++i) CHECK(name(g.onBlock(false, kBlock, need)) == "none");
  CHECK(name(g.onBlock(false, kBlock, need)) == "lift");
  // An activation or a watchdog arm without an offline block still lifts on the first real-time block (bypass, a
  // re-activation while playing, Live's device activator).
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false, kBlock, need)) == "lift");
  g.armAfterStall();
  CHECK(name(g.onBlock(false, kBlock, need)) == "lift");
}

namespace {
// One instance's two sides on a real IoCore slot, single-threaded so each interleaving is exact. block() is
// ProcessBlock's real-time path (it performs the gate's Action); stall() is OnIdle's, through
// SuspensionGate::suspendAfterStall as RackBridge.mm calls it, with `beforeStore` / `afterStore` run on either side of
// main's setSuspended(id, true): a render block landing there.
struct Instance {
  std::unique_ptr<rackbridge::bridge::IoCore> io = std::make_unique<rackbridge::bridge::IoCore>();
  uint32_t id = io->allocate();
  SuspensionGate g;

  void block() {
    switch (g.onBlock(false)) {
      case Action::Lift:
        io->setSuspended(id, false);
        if (!g.active()) io->setSuspended(id, true);
        break;
      case Action::Suspend: io->setSuspended(id, true); break;
      case Action::None: break;
    }
  }
  template <class Before, class After>
  void stall(Before beforeStore, After afterStore) {
    g.suspendAfterStall([&] {
      beforeStore();
      io->setSuspended(id, true);
      afterStore();
    });
  }
  void stall() {
    stall([] {}, [] {});
  }
  bool suspended() const { return io->suspended(id); }
};
}  // namespace

TEST_CASE("suspension gate: interleaving (a) suspend, arm, then a block: a host that calls again runs") {
  Instance s;
  REQUIRE(s.id != 0);
  s.block();
  s.stall();
  CHECK(s.suspended());   // a host that stays stopped stays suspended
  CHECK(s.g.active());    // a stall is no deactivation
  s.block();
  CHECK_FALSE(s.suspended());
}

TEST_CASE("suspension gate: interleaving (b) suspend, a block, arm, a block: unsuspended") {
  Instance s;
  REQUIRE(s.id != 0);
  s.block();
  s.stall([] {}, [&] { s.block(); });   // the block finds no arm yet: nothing to lift
  CHECK(s.suspended());
  s.block();                            // the next block finds the arm
  CHECK_FALSE(s.suspended());
}

TEST_CASE("suspension gate: interleaving (c) a block lifting on an old arm lands just before main's suspension") {
  // An older arm is pending (the previous stall's, or an activation's); a block consumes it and its lift lands, then
  // main suspends and arms. The arm stored after the suspension makes the next block lift. Main arming first fails
  // here: the block would consume the new arm itself, main's suspension would land after its lift, and the next
  // block would find nothing to lift.
  Instance s;
  REQUIRE(s.id != 0);
  s.g.armAfterStall();   // the old arm
  s.stall([&] { s.block(); }, [] {});
  CHECK(s.suspended());
  s.block();
  CHECK_FALSE(s.suspended());
}

TEST_CASE("suspension gate: interleaving (c') no old arm: a block just before main's suspension lifts nothing") {
  // Main arming first fails here too: the block consumes that arm and lifts, the suspension lands after it, and the
  // next block lifts nothing.
  Instance s;
  REQUIRE(s.id != 0);
  s.block();
  s.stall([&] { s.block(); }, [] {});
  CHECK(s.suspended());
  s.block();
  CHECK_FALSE(s.suspended());
}

TEST_CASE("suspension gate: interleaving (d), the order main must not use: arm, a block, suspend leaves it suspended") {
  // For contrast (decision 4): arming before suspending lets a block consume the arm and lift before the suspension
  // lands; the host keeps calling and the slot stays suspended until the watchdog's next stall (that block moved the
  // count). suspendAfterStall never does this.
  Instance s;
  REQUIRE(s.id != 0);
  s.block();
  s.g.armAfterStall();
  s.block();
  s.io->setSuspended(s.id, true);
  s.block();
  CHECK(s.suspended());
  s.stall();   // the next stall recovers it
  s.block();
  CHECK_FALSE(s.suspended());
}

TEST_CASE("suspension gate: the watchdog racing real-time blocks never leaves a called instance suspended") {
  // A smoke and TSan test (the interleavings above pin the order): the plug-in's two sides on a real slot, main
  // suspending, then arming (OnIdle), the render thread performing each Lift as ProcessBlock does. Whatever the
  // interleaving, one more block after both stop must leave the slot unsuspended.
  auto io = std::make_unique<rackbridge::bridge::IoCore>();
  const uint32_t id = io->allocate();
  REQUIRE(id != 0);
  SuspensionGate g;
  auto block = [&] {
    if (g.onBlock(false) == Action::Lift) {
      io->setSuspended(id, false);
      if (!g.active()) io->setSuspended(id, true);
    }
  };
  constexpr int kStalls = 20000;
  std::atomic<bool> go{false};
  std::thread render([&] {
    while (!go.load()) {}
    for (int i = 0; i < 4 * kStalls; ++i) block();
  });
  go.store(true);
  for (int i = 0; i < kStalls; ++i) g.suspendAfterStall([&] { io->setSuspended(id, true); });
  render.join();
  block();   // the host calls once more
  CHECK_FALSE(io->suspended(id));
  CHECK(io->suspensions(id) == uint32_t(kStalls));
}
