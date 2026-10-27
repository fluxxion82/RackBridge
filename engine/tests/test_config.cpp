#include "doctest/doctest.h"
#include "rackbridge/config.h"
using namespace rackbridge;

TEST_CASE("studio config defaults describe the Clarett + ES-8 + ES-5 rig") {
  const StudioConfig c;
  CHECK(c.deviceName == "Clarett");
  CHECK(c.es8OutDeviceChannels == std::array<int, 8>{11, 12, 13, 14, 15, 16, 17, 18});
  CHECK(c.es5Enabled);
  CHECK(c.trimMs == doctest::Approx(0.0));
}

TEST_CASE("studio config round-trips through JSON and tolerates unknown keys") {
  StudioConfig c; c.deviceName = "ES-8"; c.es5Enabled = false; c.trimMs = 1.5;
  std::string err;
  auto back = studioConfigFromJson(toJson(c), err);
  REQUIRE(back.has_value());
  CHECK(back->deviceName == "ES-8"); CHECK_FALSE(back->es5Enabled); CHECK(back->trimMs == 1.5);
  auto loose = studioConfigFromJson(R"({"version":1,"deviceName":"X","future":true})", err);
  REQUIRE(loose.has_value());
  CHECK(loose->deviceName == "X");
  CHECK(loose->es5Enabled);
}

TEST_CASE("bad JSON reports an error and returns nothing") {
  std::string err;
  CHECK_FALSE(studioConfigFromJson("{not json", err).has_value());
  CHECK_FALSE(err.empty());
}

TEST_CASE("hardware map derives from the config and clamps bad channels") {
  StudioConfig c;
  c.es8OutDeviceChannels[2] = 0;
  const HardwareMap m = c.hardwareMap();
  CHECK(m.es8OutChannel[0] == 10);
  CHECK(m.es8OutChannel[2] == -1);
  CHECK(m.es5Channel() == 16);
  CHECK(m.es5Enabled);
}

TEST_CASE("instance state round-trips, defaults to the clock role, and reads null ports") {
  InstanceState s;
  CHECK(s.role == Role::Clock);
  s.label = "Clock"; s.clock.clockPort = PortId{PortKind::Es5Gate, 1}; s.clock.resetPort = PortId{PortKind::Es5Gate, 3};
  std::string err;
  auto back = instanceStateFromJson(toJson(s), err);
  REQUIRE(back.has_value());
  CHECK(back->label == "Clock");
  CHECK(back->clock.clockPort == PortId{PortKind::Es5Gate, 1});
  CHECK_FALSE(back->clock.runPort.has_value());
  CHECK(back->clock.resetPort == PortId{PortKind::Es5Gate, 3});
  auto unknown = instanceStateFromJson(R"({"version":1,"role":"clock","label":"x","clock":{"clockPort":"es9.out1"}})", err);
  REQUIRE(unknown.has_value());
  CHECK_FALSE(unknown->clock.clockPort.has_value());
}
