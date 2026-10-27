// SuspensionGate (suspension_gate.h): the host sequences that suspend and resume an instance's clock.
#include "doctest/doctest.h"
#include "rackbridge/bridge/suspension_gate.h"
#include <string>

using rackbridge::bridge::SuspensionGate;
using rackbridge::bridge::suspensionActionName;
using Action = SuspensionGate::Action;

static std::string name(Action a) { return suspensionActionName(a); }

TEST_CASE("suspension gate: the VST3 export sequence lifts only after the first real-time block and an idle tick") {
  SuspensionGate g;
  // setProcessing(false), setActive(false), setupProcessing(kOffline), setActive(true), setProcessing(true)
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onIdle()) == "none");
  CHECK(name(g.onActivate(true)) == "none");   // activation never lifts: the first offline block has not come yet
  CHECK(name(g.onIdle()) == "none");            // an idle tick between the activation and the first offline block
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onIdle()) == "none");
  CHECK(name(g.onBlock(true)) == "suspend");
  // ... and back: setActive(false), setupProcessing(kRealtime), setActive(true)
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onIdle()) == "none");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(g.liftPending());
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "lift");
  CHECK_FALSE(g.liftPending());
  CHECK(name(g.onIdle()) == "none");             // once
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "none");             // later real-time blocks raise nothing
}

TEST_CASE("suspension gate: the export sequence as given (offline blocks directly after the activation)") {
  SuspensionGate g;
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(g.liftPending());
  CHECK(name(g.onIdle()) == "lift");
}

TEST_CASE("suspension gate: a deactivation between the pending lift and the idle tick wins") {
  SuspensionGate g;
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(g.liftPending());
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onIdle()) == "none");
  // A real-time block that races in after the deactivation raises a lift the inactive gate refuses.
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "none");
  CHECK_FALSE(g.active());
  // The next activation resumes as usual.
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "lift");
}

TEST_CASE("suspension gate: a plain start is unsuspended and never lifts") {
  SuspensionGate g;
  CHECK(g.active());
  CHECK_FALSE(g.liftPending());
  for (int i = 0; i < 4; ++i) CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "none");
}

TEST_CASE("suspension gate: an activation at start lifts harmlessly on the first block and idle tick") {
  SuspensionGate g;
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onIdle()) == "none");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "lift");
}

TEST_CASE("suspension gate: bypass (AU) suspends, and un-bypassing resumes on the first real-time block and idle tick") {
  SuspensionGate g;
  CHECK(name(g.onActivate(false)) == "suspend");   // bypass on: IPlugAU calls OnActivate(false)
  CHECK(name(g.onIdle()) == "none");
  CHECK(name(g.onActivate(true)) == "none");       // bypass off
  CHECK(name(g.onIdle()) == "none");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "lift");
}

TEST_CASE("suspension gate: the AU offline toggle without an activation") {
  SuspensionGate g;
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onIdle()) == "none");
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(g.liftPending());
  CHECK(name(g.onIdle()) == "lift");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "none");
}

TEST_CASE("suspension gate: an offline block cancels a lift that is still pending") {
  SuspensionGate g;
  CHECK(name(g.onBlock(true)) == "suspend");
  CHECK(name(g.onBlock(false)) == "none");   // pending
  CHECK(name(g.onBlock(true)) == "suspend"); // offline again before the idle tick
  CHECK_FALSE(g.liftPending());
  CHECK(name(g.onIdle()) == "none");
  CHECK(name(g.onBlock(false)) == "none");
  CHECK(name(g.onIdle()) == "lift");
}
