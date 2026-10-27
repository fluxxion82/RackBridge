// SuspensionGate (suspension_gate.h): the host sequences that suspend and resume an instance's clock.
#include "doctest/doctest.h"
#include "rackbridge/bridge/suspension_gate.h"
#include <string>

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
