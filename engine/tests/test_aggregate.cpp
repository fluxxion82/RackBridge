// M7 (design §8.6): aggregate facts against the studio: encoded data refused on a resampled sub-device, notices,
// nested aggregates, unreadable facts.
#include "doctest/doctest.h"
#include "rackbridge/aggregate.h"
#include <string>
#include <vector>

using namespace rackbridge;

namespace {
// Topology C: an aggregate "Clarett + ES-8" of the Clarett (20 outs) then the ES-8 (16 outs); the studio's ES-8 module
// on aggregate outputs 21-28 (the ES-8's 1-8), its ES-5 on pair 4 (aggregate 27/28), an ES-3 on the Clarett's ADAT
// (aggregate 11-18).
Studio topologyC() {
  Studio s;
  s.devices = {StudioDevice{"dev1", "agg-uid", "Clarett + ES-8"}};
  s.liveDevice = LiveDevice{"agg-uid", "Clarett + ES-8", 1};
  StudioModule es8;
  es8.id = "es8"; es8.type = ModuleType::Es8; es8.label = "ES-8"; es8.device = "dev1"; es8.link = Es8Link::Usb;
  es8.outs = {21, 22, 23, 24, 25, 26, 27, 28};
  es8.ins = {21, 22, 23, 24};
  StudioModule es3;
  es3.id = "es3"; es3.type = ModuleType::Es3; es3.label = "ES-3"; es3.device = "dev1";
  es3.outs = {11, 12, 13, 14, 15, 16, 17, 18};
  StudioModule es5;
  es5.id = "es5"; es5.type = ModuleType::Es5; es5.label = "ES-5"; es5.host = "es8"; es5.pair = 4;
  s.modules = {es8, es3, es5};
  return s;
}
AggregateFacts facts(bool es8Drift, bool clarettDrift, const std::string& master) {
  AggregateFacts f;
  f.isAggregate = true;
  f.clockMasterUid = master;
  f.subs = {SubDeviceFacts{"clarett-uid", "Clarett 8Pre", 20, clarettDrift, true, false},
            SubDeviceFacts{"es8-uid", "ES-8", 16, es8Drift, true, false}};
  return f;
}
}  // namespace

TEST_CASE("aggregate: channels map onto the sub-devices in list order") {
  const AggregateFacts f = facts(false, false, "clarett-uid");
  int sc = 0;
  REQUIRE(subDeviceOfChannel(f, 20, &sc) != nullptr);
  CHECK(subDeviceOfChannel(f, 20, &sc)->uid == "clarett-uid");
  CHECK(sc == 20);
  CHECK(subDeviceOfChannel(f, 21, &sc)->uid == "es8-uid");
  CHECK(sc == 1);
  CHECK(subDeviceOfChannel(f, 37) == nullptr);
  CHECK(subDeviceOfChannel(f, 0) == nullptr);
}

TEST_CASE("aggregate: ES-5 data on a drift-corrected sub-device that is not the clock master is refused") {
  const Studio s = topologyC();
  REQUIRE(studioError(s) == "");
  // The Clarett is the clock master and the ES-8 is drift-corrected: refused.
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", facts(true, false, "clarett-uid")).error ==
        "ES-5 data on ES-8: turn drift correction off and lock its clock, or make it the clock source");
  // Drift correction off (hardware-locked by the cable): accepted.
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", facts(false, false, "clarett-uid")).error == "");
  // The ES-8 is the clock master: its drift correction does nothing to it; accepted.
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", facts(true, false, "es8-uid")).error == "");
}

TEST_CASE("aggregate: level ports on a resampled sub-device work, with a notice") {
  const Studio s = topologyC();
  const AggregateCheck c = aggregateCheck(s, "dev1", "Clarett + ES-8", facts(false, true, "es8-uid"));
  CHECK(c.error == "");
  CHECK(c.notices == std::vector<std::string>{"ES-3 on Clarett 8Pre: drift correction resamples its outputs"});
}

TEST_CASE("aggregate: unreadable facts refuse encoded data; nested aggregates are refused; a plain device passes") {
  const Studio s = topologyC();
  AggregateFacts f = facts(false, false, "clarett-uid");
  f.readable = false;
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on Clarett + ES-8: the aggregate's clock and drift settings cannot be read (restart RackBridge, or "
        "check the aggregate in Audio MIDI Setup)");
  f = facts(false, false, "clarett-uid");
  f.subs[1].readable = false;
  CHECK_FALSE(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error.empty());
  f = facts(false, false, "clarett-uid");
  f.subs[0].isAggregate = true;
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "nested aggregate devices are not supported ('Clarett 8Pre' inside 'Clarett + ES-8')");
  CHECK(aggregateCheck(s, "dev1", "ES-8", AggregateFacts{}).error == "");
  // Without an ES-5 nothing is encoded: unreadable facts only lose the notices.
  Studio levels = s;
  levels.modules.pop_back();
  f = facts(true, true, "x");
  f.readable = false;
  const AggregateCheck c = aggregateCheck(levels, "dev1", "Clarett + ES-8", f);
  CHECK(c.error == "");
  CHECK(c.notices.empty());
}

TEST_CASE("aggregate (review round 1): a clock device overrides the main sub-device and resamples every other one") {
  const Studio s = topologyC();
  // The ES-8 is the main sub-device, its drift correction off, but a clock device (the Clarett's clock) is set: the HAL
  // drift-corrects every sub-device against it, so the ES-8 is resampled.
  AggregateFacts f = facts(false, false, "es8-uid");
  f.clockDeviceUid = "clarett-uid";
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on ES-8: the aggregate's clock device resamples it: clear the clock device, or make ES-8 the clock");
  CHECK(resampled(f, f.subs[1]));
  CHECK_FALSE(resampled(f, f.subs[0]));
  f.clockDeviceUid = "es8-uid";   // the ES-8 is the clock: its words pass
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error == "");
  f.clockDeviceUid = "some-other-clock";   // a clock that is none of the sub-devices: all are resampled
  CHECK_FALSE(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error.empty());
}

TEST_CASE("aggregate (review round 1): a missing master, an unknown channel or an unwatched aggregate refuses encoded data") {
  const Studio s = topologyC();
  AggregateFacts f = facts(false, false, "");   // the main sub-device read as nothing
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on Clarett + ES-8: the aggregate's clock and drift settings cannot be read (restart RackBridge, or "
        "check the aggregate in Audio MIDI Setup)");
  f = facts(false, false, "clarett-uid");
  f.subs[1].outputs = 4;                         // the ES-8's count read short: its pair-4 channels are on no sub-device
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error == "ES-5 data on Clarett + ES-8: channel 27 is on none of its sub-devices (is one missing "
                                                                  "or unplugged? check the aggregate in Audio MIDI Setup)");
  f = facts(false, false, "clarett-uid");
  f.watched = false;                             // a listener could not be installed: a change would go unseen
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error == "ES-5 data on Clarett + ES-8: the aggregate's changes cannot be watched (restart RackBridge, or check the "
                                                                  "aggregate in Audio MIDI Setup)");
  Studio levels = s;
  levels.modules.pop_back();                     // without the ES-5 the level ports run, watched or not
  CHECK(aggregateCheck(levels, "dev1", "Clarett + ES-8", f).error == "");
  CHECK(facts(false, false, "x") == facts(false, false, "x"));
  CHECK(facts(false, false, "x") != facts(true, false, "x"));
}

TEST_CASE("aggregate (review round 2): an unreadable earlier sub-device hides where every later channel is") {
  const Studio s = topologyC();
  // The Clarett's count could not be read (it reads 0), the ES-8 is readable and the clock master: without the rule,
  // channels 27/28 would land on the ES-8's 27/28 and pass; they cannot be placed, so the ES-5 is refused.
  AggregateFacts f = facts(false, false, "es8-uid");
  f.subs[0].readable = false;
  f.subs[0].outputs = 0;
  CHECK(subDeviceOfChannel(f, 27) == nullptr);
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on Clarett + ES-8: the aggregate's clock and drift settings cannot be read (restart RackBridge, or "
        "check the aggregate in Audio MIDI Setup)");
}

TEST_CASE("phase D fixes (T14-1): a multi-output (stacked) aggregate refuses encoded data; its level ports run") {
  // A stacked aggregate gives every sub-device the same channels: its own output count is not the sum of its
  // sub-devices'. The ES-5 pair would map to the first sub-device while the drift-corrected ES-8 gets the data too.
  const Studio s = topologyC();
  AggregateFacts f = facts(true, false, "clarett-uid");
  f.outputs = 20;   // the aggregate reports 20 outputs for 20 + 16 of its sub-devices
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on Clarett + ES-8: its sub-devices' outputs (36) do not add up to its own (20): a multi-output aggregate "
        "cannot carry encoded data");
  f.outputs = 36;   // a plain aggregate: the rule as before
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error.find("turn drift correction off") != std::string::npos);
  f = facts(false, false, "es8-uid");
  f.outputs = 36;
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error == "");
  f.outputs = -1;   // not read (a test's facts): not checked
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error == "");
  Studio levels = s;
  levels.modules.pop_back();
  f.outputs = 20;
  CHECK(aggregateCheck(levels, "dev1", "Clarett + ES-8", f).error == "");
}

TEST_CASE("phase D fixes (T14-4): each refusal says what to do") {
  const Studio s = topologyC();
  AggregateFacts f = facts(false, false, "es8-uid");
  f.clockDeviceUid = "clarett-uid";   // the clock device forces drift correction on every other sub-device
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on ES-8: the aggregate's clock device resamples it: clear the clock device, or make ES-8 the clock");
  f = facts(true, false, "clarett-uid");
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on ES-8: turn drift correction off and lock its clock, or make it the clock source");
  f = facts(false, false, "");
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on Clarett + ES-8: the aggregate's clock and drift settings cannot be read (restart RackBridge, or check "
        "the aggregate in Audio MIDI Setup)");
  f = facts(false, false, "clarett-uid");
  f.watched = false;
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on Clarett + ES-8: the aggregate's changes cannot be watched (restart RackBridge, or check the aggregate in "
        "Audio MIDI Setup)");
  f = facts(false, false, "clarett-uid");
  f.subs[1].outputs = 4;
  CHECK(aggregateCheck(s, "dev1", "Clarett + ES-8", f).error ==
        "ES-5 data on Clarett + ES-8: channel 27 is on none of its sub-devices (is one missing or unplugged? check the aggregate "
        "in Audio MIDI Setup)");
}
