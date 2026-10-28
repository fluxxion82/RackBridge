#include "doctest/doctest.h"
#include <cmath>
#include "io_core_fixture.h"
#include "rackbridge/bridge/cv_producer.h"
#include "rackbridge/pitch.h"

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {
constexpr uint32_t kId = 0x31;
constexpr uint32_t kGeneration = 9;

RoleSettings cvSettings() {
  RoleSettings s;
  s.serial = 1;
  s.generation = kGeneration;
  s.revision = 2;
  s.role = Role::Cv;
  s.cv[0].port = out(1); s.cv[0].range = CvRangeMode::Zero5; s.cv[0].slewMs = 5.0;
  s.cv[3].port = out(4); s.cv[3].range = CvRangeMode::Pm10;  s.cv[3].slewMs = 250.0;
  return s;
}

CvBlockInput input(const RoleSettings& s) {
  CvBlockInput in;
  in.instanceId = kId;
  in.generation = kGeneration;
  in.hostNanos = 1'000'000;
  in.cycleOffset = 256;
  in.settings = &s;
  in.values[0] = 0.5;
  in.values[3] = 0.25;
  return in;
}
}  // namespace

TEST_CASE("cv producer: the first block sends every slot with a port; later blocks only the changed ones, with the slot's slew") {
  CvProducer p;
  const RoleSettings s = cvSettings();
  CvBlockInput in = input(s);
  CvBlockOutput o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[0].type == CommandType::SetCv);
  CHECK(o.commands[0].port == out(1));
  CHECK(o.commands[0].value == doctest::Approx(0.25f));
  CHECK(o.commands[0].slewMs == 5.0);
  CHECK(o.commands[0].cycleOffset == 256);
  CHECK(o.commands[0].instanceId == kId);
  CHECK(o.commands[0].generation == kGeneration);
  CHECK(o.commands[0].hostNanos == 1'000'000);
  CHECK(o.commands[1].port == out(4));
  CHECK(o.commands[1].value == doctest::Approx(-0.5f));
  CHECK(o.commands[1].slewMs == 250.0);
  CHECK(p.process(in).count == 0);
  in.values[3] = 0.75;
  o = p.process(in);
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].port == out(4));
  CHECK(o.commands[0].value == doctest::Approx(0.5f));
  in.values[3] = 2.0;   // clamped to 1: a change from 0.75
  o = p.process(in);
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].value == 1.f);
}

TEST_CASE("cv producer: a new generation, a reset, a new settings serial or a lift re-sends every slot; offline and another role send nothing") {
  CvProducer p;
  RoleSettings s = cvSettings();
  CvBlockInput in = input(s);
  REQUIRE(p.process(in).count == 2);
  in.generation = kGeneration + 1;
  CHECK(p.process(in).count == 0);   // settings of another generation are no settings
  s.generation = kGeneration + 1;    // main re-pushed them for the new generation
  CHECK(p.process(in).count == 2);
  CHECK(p.process(in).count == 0);
  in.resetPending = true;
  CHECK(p.process(in).count == 2);
  in.resetPending = false;
  s.serial = 2;
  CHECK(p.process(in).count == 2);
  in.offline = true;
  CHECK(p.process(in).count == 0);
  in.offline = false;
  CHECK(p.process(in).count == 2);   // the lift
  s.role = Role::Voice;
  s.serial = 3;
  CHECK(p.process(in).count == 0);
  s.role = Role::Cv;
  s.serial = 4;
  CHECK(p.process(in).count == 2);
}

TEST_CASE("cv producer: nothing without an instance, a generation or settings; at most eight commands") {
  CvProducer p;
  RoleSettings s = cvSettings();
  for (int i = 0; i < CvSettings::kSlots; ++i) s.cv[size_t(i)].port = out(1 + i);
  CvBlockInput in = input(s);
  in.instanceId = 0;
  CHECK(p.process(in).count == 0);
  in.instanceId = kId;
  in.generation = 0;
  CHECK(p.process(in).count == 0);
  in.generation = kGeneration;
  in.settings = nullptr;
  CHECK(p.process(in).count == 0);
  in.settings = &s;
  const CvBlockOutput o = p.process(in);
  CHECK(o.count == CvBlockOutput::kMaxCommands);
  CHECK(CvBlockOutput::kMaxCommands == 8);
  for (int i = 0; i < o.count; ++i) CHECK(o.slotOf[size_t(i)] == i);
}

TEST_CASE("cv producer: every command carries the settings' revision; markUnsent re-sends one slot") {
  CvProducer p;
  RoleSettings s = cvSettings();     // slots 1 and 4 (out 1, out 4)
  CvBlockInput in = input(s);
  CvBlockOutput o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.slotOf[0] == 0);
  CHECK(o.slotOf[1] == 3);
  CHECK(o.commands[0].revision == 2);
  CHECK(p.process(in).count == 0);   // unchanged values: nothing
  p.markUnsent(o.slotOf[1]);         // the caller's push of slot 4's command failed
  o = p.process(in);
  REQUIRE(o.count == 1);
  CHECK(o.commands[0].port == out(4));
  CHECK(o.slotOf[0] == 3);
  p.markUnsent(99);                  // out of range: ignored
  CHECK(p.process(in).count == 0);
}

TEST_CASE("cv producer: a NaN host value sends nothing and holds the last level; a resync it hid stays owed") {
  CvProducer p;
  const RoleSettings s = cvSettings();   // slot 4 is Pm10
  CvBlockInput in = input(s);
  in.values[3] = 0.75;
  CvBlockOutput o = p.process(in);
  REQUIRE(o.count == 2);
  CHECK(o.commands[1].value == cvFraction(0.75, CvRangeMode::Pm10));
  in.values[3] = std::nan("");
  CHECK(p.process(in).count == 0);   // not the range bottom, not a send
  in.values[3] = 0.75;
  CHECK(p.process(in).count == 0);   // the held level is still the level
  in.values[3] = std::nan("");
  in.resetPending = true;
  o = p.process(in);                 // the reset re-sends slot 1, but slot 4 has nothing finite to send
  REQUIRE(o.count == 1);
  CHECK(o.slotOf[0] == 0);
  in.resetPending = false;
  CHECK(p.process(in).count == 0);
  in.values[3] = 0.25;
  o = p.process(in);                 // the owed slot goes out with the first finite value
  REQUIRE(o.count == 1);
  CHECK(o.slotOf[0] == 3);
  CHECK(o.commands[0].value == cvFraction(0.25, CvRangeMode::Pm10));
}
