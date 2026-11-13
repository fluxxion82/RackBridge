#include "doctest/doctest.h"
#include "rackbridge/port_registry.h"
using namespace rackbridge;

static const PortId kOut1{V01Port::Es8Out, 1};
static const PortId kOut7{V01Port::Es8Out, 7};
static const PortId kGate1{V01Port::Es5Gate, 1};

TEST_CASE("a free port can be claimed once") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  CHECK(reg.claim(kGate1, Claim{1, "Clock", "clock", "clock"}) == ClaimResult::Ok);
  CHECK(reg.claim(kGate1, Claim{2, "Drums", "triggers", "gate 1"}) == ClaimResult::Taken);
  REQUIRE(reg.owner(kGate1).has_value());
  CHECK(reg.owner(kGate1)->instanceId == 1);
  CHECK(reg.owner(kGate1)->label == "Clock");
}

TEST_CASE("re-claiming your own port is fine and release frees it") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  CHECK(reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Ok);
  CHECK(reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Ok);
  reg.release(kOut1, 1);
  CHECK_FALSE(reg.owner(kOut1).has_value());
  CHECK(reg.claim(kOut1, Claim{2, "B", "cv", "cv 1"}) == ClaimResult::Ok);
}

TEST_CASE("releaseAll drops every port of an instance") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"});
  reg.claim(kGate1, Claim{1, "A", "cv", "gate"});
  reg.releaseAll(1);
  CHECK_FALSE(reg.owner(kOut1).has_value());
  CHECK_FALSE(reg.owner(kGate1).has_value());
}

TEST_CASE("reserved ports cannot be claimed and say why") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.reserve(kOut7, "ES-5 data");
  CHECK(reg.claim(kOut7, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Reserved);
  CHECK(reg.reservedReason(kOut7) == "ES-5 data");
  reg.unreserve(kOut7);
  CHECK(reg.claim(kOut7, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Ok);
}

TEST_CASE("snapshot lists all sixteen ports in order with owners") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.claim(kGate1, Claim{1, "Clock", "clock", "clock"});
  const auto s = reg.snapshot();
  REQUIRE(s.size() == 16);
  CHECK(s[0].id == kOut1);
  CHECK_FALSE(s[0].owner.has_value());
  CHECK(s[8].id == kGate1);
  CHECK(s[8].owner->label == "Clock");
}

TEST_CASE("instance id 0 cannot claim") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  CHECK(reg.claim(kOut1, Claim{0, "x", "cv", "cv 1"}) == ClaimResult::Invalid);
  CHECK_FALSE(reg.owner(kOut1).has_value());
}

TEST_CASE("reserve evicts and returns the claim") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.claim(kOut7, Claim{3, "Lead", "voice", "pitch 1"});
  const auto evicted = reg.reserve(kOut7, "ES-5 data");
  REQUIRE(evicted.has_value());
  CHECK(evicted->instanceId == 3);
  CHECK(evicted->label == "Lead");
  CHECK_FALSE(reg.owner(kOut7).has_value());
  CHECK(reg.claim(kOut7, Claim{3, "Lead", "voice", "pitch 1"}) == ClaimResult::Reserved);
  reg.unreserve(kOut7);
  CHECK(reg.claim(kOut7, Claim{3, "Lead", "voice", "pitch 1"}) == ClaimResult::Ok);
}

TEST_CASE("reserve on an unclaimed or invalid port returns nothing") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  CHECK_FALSE(reg.reserve(kOut7, "ES-5 data").has_value());
  CHECK_FALSE(reg.reserve(PortId{V01Port::Es8Out, 9}, "x").has_value());
}

TEST_CASE("invalid ports are rejected") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  CHECK(reg.claim(PortId{V01Port::Es8Out, 9}, Claim{1, "A", "cv", "x"}) == ClaimResult::Invalid);
  CHECK(reg.claim(PortId{V01Port::Es5Gate, 0}, Claim{1, "A", "cv", "x"}) == ClaimResult::Invalid);
}

TEST_CASE("releaseAll and release only touch the named instance") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"});
  reg.claim(kOut7, Claim{2, "B", "cv", "cv 7"});
  reg.releaseAll(1);
  CHECK_FALSE(reg.owner(kOut1).has_value());
  REQUIRE(reg.owner(kOut7).has_value());
  reg.releaseAll(99);
  CHECK(reg.owner(kOut7).has_value());
  reg.release(kOut7, 1);
  REQUIRE(reg.owner(kOut7).has_value());
  CHECK(reg.owner(kOut7)->instanceId == 2);
}

TEST_CASE("a second claim by the same instance relabels") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"});
  reg.claim(kOut1, Claim{1, "Renamed", "cv", "cv 1"});
  CHECK(reg.owner(kOut1)->label == "Renamed");
}

TEST_CASE("snapshot shows the reservation reason") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.reserve(kOut7, "ES-5 data");
  CHECK(reg.snapshot()[6].reserved == "ES-5 data");
}

TEST_CASE("revision counts every claim and release that changes the registry") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  CHECK(reg.revision() == 0);
  CHECK(reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Ok);
  CHECK(reg.revision() == 1);
  CHECK(reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Ok);  // same claim again
  CHECK(reg.revision() == 1);
  CHECK(reg.claim(kOut1, Claim{1, "Renamed", "cv", "cv 1"}) == ClaimResult::Ok);  // relabel
  CHECK(reg.revision() == 2);
  CHECK(reg.claim(kOut1, Claim{2, "B", "cv", "cv 1"}) == ClaimResult::Taken);
  CHECK(reg.claim(PortId{V01Port::Es8Out, 9}, Claim{1, "A", "cv", "x"}) == ClaimResult::Invalid);
  CHECK(reg.revision() == 2);
  reg.release(kOut1, 2);  // not the holder
  reg.release(kGate1, 1);  // not held
  CHECK(reg.revision() == 2);
  reg.release(kOut1, 1);
  CHECK(reg.revision() == 3);
  reg.release(kOut1, 1);
  CHECK(reg.revision() == 3);
}

TEST_CASE("revision counts releaseAll only when it drops something") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"});
  reg.claim(kGate1, Claim{1, "A", "cv", "gate"});
  CHECK(reg.revision() == 2);
  reg.releaseAll(99);
  CHECK(reg.revision() == 2);
  reg.releaseAll(1);
  CHECK(reg.revision() == 3);
  reg.releaseAll(1);
  CHECK(reg.revision() == 3);
}

TEST_CASE("revision counts reserve and unreserve that change the registry") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  reg.reserve(kOut7, "ES-5 data");
  CHECK(reg.revision() == 1);
  reg.reserve(kOut7, "ES-5 data");  // same reservation again
  CHECK(reg.revision() == 1);
  reg.reserve(kOut7, "other");
  CHECK(reg.revision() == 2);
  reg.unreserve(kOut7);
  CHECK(reg.revision() == 3);
  reg.unreserve(kOut7);
  CHECK(reg.revision() == 3);
  reg.claim(kOut7, Claim{3, "Lead", "voice", "pitch 1"});
  CHECK(reg.revision() == 4);
  reg.reserve(PortId{V01Port::Es8Out, 9}, "x");
  CHECK(reg.revision() == 4);
}

TEST_CASE("a holder moving to another port bumps the revision a waiting instance sees") {
  PortRegistry reg(16);   // M7: v0.1's sixteen ports (the migrated studio's table)
  CHECK(reg.claim(kGate1, Claim{1, "A", "clock", "clock"}) == ClaimResult::Ok);
  CHECK(reg.claim(kGate1, Claim{2, "B", "clock", "clock"}) == ClaimResult::Taken);
  const uint64_t seenByB = reg.revision();
  reg.release(kGate1, 1);
  CHECK(reg.claim(kOut1, Claim{1, "A", "clock", "clock"}) == ClaimResult::Ok);
  CHECK(reg.revision() != seenByB);
  CHECK(reg.claim(kGate1, Claim{2, "B", "clock", "clock"}) == ClaimResult::Ok);
}
