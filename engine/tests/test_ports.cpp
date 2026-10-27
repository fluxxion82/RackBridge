#include "doctest/doctest.h"
#include "rackbridge/ports.h"
using namespace rackbridge;

TEST_CASE("port ids round-trip through their names") {
  CHECK(portName(PortId{PortKind::Es8Out, 3}) == "es8.out3");
  CHECK(portName(PortId{PortKind::Es5Gate, 8}) == "es5.gate8");
  CHECK(parsePort("es8.out1") == PortId{PortKind::Es8Out, 1});
  CHECK(parsePort("es5.gate2") == PortId{PortKind::Es5Gate, 2});
  CHECK_FALSE(parsePort("es8.out0").has_value());
  CHECK_FALSE(parsePort("es8.out9").has_value());
  CHECK_FALSE(parsePort("es5.gate9").has_value());
  CHECK_FALSE(parsePort("es8.out01").has_value());   // only the canonical spelling round-trips
  CHECK_FALSE(parsePort("bogus").has_value());
}

TEST_CASE("all ports enumerate in panel order") {
  const auto all = allPorts();
  REQUIRE(all.size() == 16);
  CHECK(all.front() == PortId{PortKind::Es8Out, 1});
  CHECK(all[8] == PortId{PortKind::Es5Gate, 1});
  CHECK(all.back() == PortId{PortKind::Es5Gate, 8});
}

TEST_CASE("port ordinals follow panel order and reject invalid ids") {
  const auto all = allPorts();
  for (size_t i = 0; i < all.size(); ++i) CHECK(portOrdinal(all[i]) == int(i));
  CHECK(portOrdinal(PortId{PortKind::Es8Out, 0}) == -1);
  CHECK(portOrdinal(PortId{PortKind::Es5Gate, 9}) == -1);
  CHECK(portOrdinal(PortId{PortKind(7), 1}) == -1);
}
