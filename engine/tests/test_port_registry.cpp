#include "doctest/doctest.h"
#include "rackbridge/port_registry.h"
using namespace rackbridge;

static const PortId kOut1{PortKind::Es8Out, 1};
static const PortId kOut7{PortKind::Es8Out, 7};
static const PortId kGate1{PortKind::Es5Gate, 1};

TEST_CASE("a free port can be claimed once") {
  PortRegistry reg;
  CHECK(reg.claim(kGate1, Claim{1, "Clock", "clock", "clock"}) == ClaimResult::Ok);
  CHECK(reg.claim(kGate1, Claim{2, "Drums", "triggers", "gate 1"}) == ClaimResult::Taken);
  REQUIRE(reg.owner(kGate1).has_value());
  CHECK(reg.owner(kGate1)->instanceId == 1);
  CHECK(reg.owner(kGate1)->label == "Clock");
}

TEST_CASE("re-claiming your own port is fine and release frees it") {
  PortRegistry reg;
  CHECK(reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Ok);
  CHECK(reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Ok);
  reg.release(kOut1, 1);
  CHECK_FALSE(reg.owner(kOut1).has_value());
  CHECK(reg.claim(kOut1, Claim{2, "B", "cv", "cv 1"}) == ClaimResult::Ok);
}

TEST_CASE("releaseAll drops every port of an instance") {
  PortRegistry reg;
  reg.claim(kOut1, Claim{1, "A", "cv", "cv 1"});
  reg.claim(kGate1, Claim{1, "A", "cv", "gate"});
  reg.releaseAll(1);
  CHECK_FALSE(reg.owner(kOut1).has_value());
  CHECK_FALSE(reg.owner(kGate1).has_value());
}

TEST_CASE("reserved ports cannot be claimed and say why") {
  PortRegistry reg;
  reg.reserve(kOut7, "ES-5 data");
  CHECK(reg.claim(kOut7, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Reserved);
  CHECK(reg.reservedReason(kOut7) == "ES-5 data");
  reg.unreserve(kOut7);
  CHECK(reg.claim(kOut7, Claim{1, "A", "cv", "cv 1"}) == ClaimResult::Ok);
}

TEST_CASE("snapshot lists all sixteen ports in order with owners") {
  PortRegistry reg;
  reg.claim(kGate1, Claim{1, "Clock", "clock", "clock"});
  const auto s = reg.snapshot();
  REQUIRE(s.size() == 16);
  CHECK(s[0].id == kOut1);
  CHECK_FALSE(s[0].owner.has_value());
  CHECK(s[8].id == kGate1);
  CHECK(s[8].owner->label == "Clock");
}
