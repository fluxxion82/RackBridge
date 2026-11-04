// SuspensionGate (suspension_gate.h): the host sequences that suspend and resume an instance's clock.
#include "doctest/doctest.h"
#include "rackbridge/bridge/io_core.h"
#include "rackbridge/bridge/suspension_gate.h"
#include <atomic>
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
  g.armAfterStall();
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: the watchdog's arm during an offline render changes nothing") {
  SuspensionGate g;
  CHECK(name(g.onBlock(true)) == "suspend");
  g.armAfterStall();
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(false)) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
}

TEST_CASE("suspension gate: the watchdog racing real-time blocks never leaves a called instance suspended") {
  // The plug-in's two sides on a real slot: main suspends, then arms (OnIdle); the render thread performs each Lift as
  // ProcessBlock does. Whatever the interleaving, one more block after both stop must leave the slot unsuspended.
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
  for (int i = 0; i < kStalls; ++i) {
    io->setSuspended(id, true);
    g.armAfterStall();
  }
  render.join();
  block();   // the host calls once more
  CHECK_FALSE(io->suspended(id));
  CHECK(io->suspensions(id) == uint32_t(kStalls));
}
