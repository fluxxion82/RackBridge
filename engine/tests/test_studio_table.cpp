#include "doctest/doctest.h"
#include "rackbridge/port_set.h"
#include "rackbridge/studio_table.h"
using namespace rackbridge;

namespace {
Studio migrated(bool es5 = true) {
  LegacyKeys k;
  k.es5Enabled = es5;
  k.ins = {{13, 0, 15, 16}};
  return migratedStudio(k);
}
// Topology A, one device: es8 (USB), es3, es5 on es8, an ESX-8GT on header 2.
Studio topologyA() {
  Studio s;
  s.devices.push_back({"dev1", "ES8-UID", "ES-8"});
  s.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  StudioModule es8;
  es8.id = "es8";
  es8.label = "ES-8";
  es8.device = "dev1";
  es8.outs = {1, 2, 3, 4, 5, 6, 7, 8};
  es8.ins = {1, 2, 3, 4};
  StudioModule es3 = es8;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "Bass rack";
  es3.outs = {9, 10, 11, 12, 13, 14, 15, 0};
  es3.ins.clear();
  StudioModule es5;
  es5.id = "es5";
  es5.type = ModuleType::Es5;
  es5.label = "ES-5";
  es5.host = "es8";
  es5.pair = 4;
  StudioModule gt;
  gt.id = "esx8gt";
  gt.type = ModuleType::Esx8Gt;
  gt.label = "ESX-8GT";
  gt.host = "es5";
  gt.header = 2;
  s.modules = {es8, es3, es5, gt};
  REQUIRE(studioError(s) == "");
  return s;
}
}  // namespace

TEST_CASE("port set: bits, bounds and algebra") {
  PortSet s;
  CHECK(s.none());
  s.set(0);
  s.set(64);
  s.set(127);
  s.set(128);   // out of range: ignored
  s.set(-1);
  CHECK(s.test(0));
  CHECK(s.test(64));
  CHECK(s.test(127));
  CHECK_FALSE(s.test(128));
  CHECK_FALSE(s.test(1));
  s.reset(64);
  CHECK_FALSE(s.test(64));
  CHECK((s & PortSet::of(127)) == PortSet::of(127));
  CHECK((s | PortSet::of(3)).test(3));
  CHECK((~s).test(5));
  CHECK_FALSE((~s).test(0));
  CHECK(PortSet::all().test(100));
  s.clear();
  CHECK(s.none());
}

TEST_CASE("studio table: the migrated studio has v0.1's sixteen ports in v0.1's order and texts") {
  const StudioTable t(migrated());
  REQUIRE(t.outputs().size() == 16);
  for (int i = 0; i < 8; ++i) {
    const TableOutput& o = t.outputs()[size_t(i)];
    CHECK(o.name == "es8.out" + std::to_string(i + 1));
    CHECK(o.label == "ES-8 out " + std::to_string(i + 1));
    CHECK(o.kind == JackKind::Level);
    CHECK(o.channel == 11 + i);
    CHECK(o.available);
    const TableOutput& g = t.outputs()[size_t(8 + i)];
    CHECK(g.name == "es5.gate" + std::to_string(i + 1));
    CHECK(g.label == "ES-5 gate " + std::to_string(i + 1));
    CHECK(g.kind == JackKind::Gate);
    CHECK(g.header == 1);
    CHECK(g.bit == i);
    CHECK(g.available);
  }
  CHECK(t.outputs()[6].reserved == kEs5DataReason);   // ES-8 out 7 carries the ES-5's data
  CHECK(t.outputs()[7].reserved == "");               // out 8 stays a level while headers 4-6 are empty
  CHECK(t.outputOrdinal("es5.gate3") == 10);
  CHECK(t.outputOrdinal("es3.out1") == -1);
  REQUIRE(t.inputs().size() == 4);
  CHECK(t.inputs()[1].name == "es8.in2");
  CHECK(t.inputs()[1].label == "ES-8 in 2");
  CHECK_FALSE(t.inputs()[1].available);               // channel 0: not mapped
  CHECK(t.deviceInputIndex("es8.in3", "dev1") == 2);
  CHECK(t.deviceInputIndex("es8.in3", "dev2") == -1);
  // Without the ES-5 its gates do not exist, and out 7 is a level again (v0.1's "ES-5 disabled" goes away).
  const StudioTable off(migrated(false));
  CHECK(off.outputs().size() == 8);
  CHECK(off.outputs()[6].reserved == "");
}

TEST_CASE("studio table: topology A ordinals, labels, availability and the right word's alias") {
  Studio s = topologyA();
  StudioTable t(s);
  REQUIRE(t.outputs().size() == 32);   // es8 8, es3 8, es5 8, esx8gt 8
  CHECK(t.outputOrdinal("es3.out1") == 8);
  CHECK(t.outputs()[8].label == "Bass rack out 1");
  CHECK_FALSE(t.outputs()[15].available);   // es3.out8 on channel 0
  CHECK(t.outputOrdinal("es5.gate1") == 16);
  CHECK(t.outputOrdinal("esx8gt.gate8") == 31);
  CHECK(t.outputs()[31].header == 2);
  CHECK(t.outputs()[31].bit == 7);
  CHECK(t.outputs()[31].es5 == 2);
  CHECK(t.outputs()[7].reserved == "");
  s.modules[3].header = 4;   // headers 4-6: the right word, ES-8 out 8, is the ES-5's too
  t = StudioTable(s);
  CHECK(t.outputs()[7].reserved == kEs5DataReason);
  s.modules[0].outs[6] = 0;   // the data unmapped (studioError refuses it; the table still names the ports)
  t = StudioTable(s);
  CHECK_FALSE(t.outputs()[16].available);
}

TEST_CASE("studio table: volts at full scale per port, a generic interface's ports, AC-coupled inputs (Decision 56)") {
  Studio s = topologyA();
  s.devices.push_back({"dev2", "MOTU-UID", "UltraLite-mk5"});
  StudioModule g;
  g.id = "generic";
  g.type = ModuleType::Generic;
  g.label = "MOTU";
  g.device = "dev2";
  g.outs = {3, 4, 0};
  g.ins = {1, 2};
  g.outVolts = 8.5;
  g.inVolts = 5.0;
  s.modules.push_back(g);
  REQUIRE(studioError(s) == "");
  StudioTable t(s);
  REQUIRE(t.outputs().size() == 35);   // topology A's 32 and the interface's 3
  CHECK(t.outputOrdinal("generic.out1") == 32);
  CHECK(t.outputs()[32].label == "MOTU out 1");
  CHECK(t.outputs()[32].kind == JackKind::Level);
  CHECK(t.outputs()[32].channel == 3);
  CHECK(t.outputs()[32].voltsFs == 8.5);
  CHECK_FALSE(t.outputs()[34].available);   // channel 0
  CHECK(t.outputs()[0].voltsFs == 10.0);    // es8.out1
  CHECK(t.outputs()[16].voltsFs == 0.0);    // es5.gate1
  const TableInput* in = t.input(t.inputOrdinal("generic.in1"));
  REQUIRE(in);
  CHECK(in->voltsFs == 5.0);
  CHECK_FALSE(in->dc);                      // AC-coupled unless the user says DC (design §4.5)
  CHECK_FALSE(in->available);
  CHECK(t.deviceInputs("dev2").size() == 2);   // the inputs exist, at their device-local indices
  CHECK(t.input(t.inputOrdinal("es8.in1"))->voltsFs == 10.0);
  s.modules.back().inDc = true;
  t = StudioTable(s);
  CHECK(t.input(t.inputOrdinal("generic.in1"))->available);
  CHECK(t.deviceInputIndex("generic.in2", "dev2") == 1);
  // The device table: gain 10 / voltsFs on a level port; the inputs' volts.
  DeviceOutputTable d;
  REQUIRE(deviceOutputTable(s, t, "dev2", {}, d) == "");
  CHECK(d.port[32].here);
  CHECK(d.port[32].channel == 2);
  CHECK(d.port[32].gain == doctest::Approx(10.0 / 8.5));
  CHECK(d.inputs == 2);
  CHECK(d.inputVolts[0] == 5.f);
  // Every 10 V port's gain is exactly 1 and every Expert Sleepers input reads 10 V: the migrated studio is untouched.
  const Studio m = migrated();
  REQUIRE(deviceOutputTable(m, StudioTable(m), "dev1", {}, d) == "");
  for (int i = 0; i < 8; ++i) CHECK(d.port[size_t(i)].gain == 1.f);
  CHECK(d.inputVolts[0] == 10.f);
  CHECK(DeviceOutputTable{}.inputVolts[23] == 10.f);
}

TEST_CASE("studio port resolver: an AC-coupled input does not resolve and says why (Decision 56)") {
  Studio s = migrated();   // es8 ins 13, 0, 15, 16 on dev1
  StudioModule g;
  g.id = "generic";
  g.type = ModuleType::Generic;
  g.label = "Clarett lines";
  g.device = "dev1";
  g.ins = {1, 2};
  g.inVolts = 10.0;
  s.modules.push_back(g);
  REQUIRE(studioError(s) == "");
  const StudioPortResolver r(s, "dev1");
  CHECK(r.input("generic.in1") == -1);
  CHECK(r.inputReason("generic.in1") == "AC-coupled: cannot carry CV");
  s.modules.back().inDc = true;
  const StudioPortResolver dc(s, "dev1");
  CHECK(dc.input("generic.in2") == 5);   // after the ES-8's four inputs
  CHECK(dc.inputReason("generic.in2") == "");
}

TEST_CASE("device output table: levels, the ES-5 encoder, trims and inputs") {
  const Studio s = migrated();
  const StudioTable t(s);
  DeviceOutputTable d;
  const OutputTrims trims{{"es8.out1", {1.02, 0.001}}, {"es8.out2", {5.0, 1.0}}};
  REQUIRE(deviceOutputTable(s, t, "dev1", trims, d) == "");
  CHECK(d.ports == 16);
  CHECK(d.port[0].here);
  CHECK(d.port[0].channel == 10);
  CHECK(d.port[0].scale == doctest::Approx(1.02));
  CHECK(d.port[0].offset == doctest::Approx(0.001));
  CHECK(d.port[1].scale == doctest::Approx(1.1));   // bounded
  CHECK(d.port[1].offset == doctest::Approx(0.05));
  CHECK(d.port[6].channel == -1);                    // the ES-5's data: written by the encoder
  REQUIRE(d.es5Count == 1);
  CHECK(d.es5[0].left == 16);
  CHECK(d.es5[0].right == -1);
  CHECK_FALSE(d.es5[0].rightUsed);
  CHECK(d.es5[0].header[0] == HeaderKind::Gates);
  CHECK(d.port[9].kind == JackKind::Gate);
  CHECK(d.port[9].es5 == 0);
  CHECK(d.port[9].header == 1);
  CHECK(d.port[9].bit == 1);
  CHECK(d.inputs == 4);
  CHECK(d.inputChannel[0] == 12);
  CHECK(d.inputChannel[1] == -1);
  // Another device: nothing of this studio is here.
  REQUIRE(deviceOutputTable(s, t, "dev2", trims, d) == "");
  CHECK_FALSE(d.port[0].here);
  CHECK(d.es5Count == 0);
  CHECK(d.inputs == 0);
  // Phase C: an ESX-8GT on header 2 is that header's gates.
  const Studio a = topologyA();
  REQUIRE(deviceOutputTable(a, StudioTable(a), "dev1", {}, d) == "");
  CHECK(d.es5[0].header[1] == HeaderKind::Gates);
  CHECK(d.es5[0].header[2] == HeaderKind::None);
  CHECK(d.port[31].es5 == 0);
  CHECK(d.port[31].header == 2);
  CHECK(d.port[31].bit == 7);
}

TEST_CASE("studio port resolver: names on the instance's device and the reasons it gives (design §6.3)") {
  Studio s = topologyA();
  s.modules.pop_back();   // phase B: no expander
  s.devices.push_back({"dev2", "ES9-UID", "ES-9"});
  StudioModule es9;
  es9.id = "es9";
  es9.type = ModuleType::Es9;
  es9.label = "ES-9";
  es9.device = "dev2";
  es9.outs = {9, 10, 11, 12, 13, 14, 15, 16};
  for (int i = 1; i <= 14; ++i) es9.ins.push_back(i);
  s.modules.push_back(es9);
  REQUIRE(studioError(s) == "");
  const StudioPortResolver r(s, defaultInstanceDevice(s));
  CHECK(r.device() == "dev1");
  CHECK(r.output("es3.out1") == PortId(8));
  std::string why;
  CHECK_FALSE(r.output("es3-2.out1", &why).has_value());
  CHECK(why == "not in this studio");
  CHECK_FALSE(r.output("es9.out1", &why).has_value());
  CHECK(why == "on ES-9; this instance plays on ES-8");
  CHECK_FALSE(r.output("es3.out8", &why).has_value());
  CHECK(why == "not mapped");
  CHECK(r.output("es8.out7") == PortId(6));   // reserved (the ES-5's data), but a port: the registry refuses the claim
  CHECK(r.input("es8.in2") == 1);
  CHECK(r.input("es9.in1") == -1);
  CHECK(r.carriesLevels(PortId(8)));
  CHECK_FALSE(r.carriesLevels(PortId(16)));   // es5.gate1
  CHECK_FALSE(r.carriesLevels(PortId(127)));
  CHECK(r.inputReason("es8.in2") == "");
  CHECK(r.inputReason("es9.in1") == "on ES-9; this instance plays on ES-8");
  CHECK(r.inputReason("es6.in1") == "not in this studio");
  // Review round 1: an input that is not mapped does not resolve (a route on it stays inactive, an envelope reads low).
  const StudioPortResolver m(migrated(), "dev1");   // ins 13, 0, 15, 16
  CHECK(m.input("es8.in2") == -1);
  CHECK(m.inputReason("es8.in2") == "not mapped");
  CHECK(m.input("es8.in3") == 2);
  const StudioPortResolver nine(s, "dev2");
  CHECK(nine.input("es9.in14") == 13);
  CHECK(nine.output("es9.out8") == PortId(31));
}

// ---- review fix batch A ---------------------------------------------------------------------------------------------

TEST_CASE("studio table review fixes: a refused studio's ports past kMaxPorts and ES-5s past kMaxModules (Opus Task 6 #3, #4)") {
  Studio big = topologyA();
  big.modules.resize(1);   // es8: ordinals 0-7
  for (int g = 0; g < 4; ++g) {
    StudioModule m;
    m.id = g == 0 ? "generic" : "generic-" + std::to_string(g + 1);
    m.type = ModuleType::Generic;
    m.label = "G";
    m.device = "dev1";
    for (int k = 0; k < 32; ++k) m.outs.push_back(9 + 32 * g + k);
    m.outVolts = 10.0;
    big.modules.push_back(m);
  }
  REQUIRE(studioError(big) == "at most 128 output ports");
  const StudioPortResolver r(big, "dev1");
  std::string why;
  CHECK(r.output("generic-4.out24", &why) == PortId(127));   // the last ordinal a PortSet holds
  CHECK_FALSE(r.output("generic-4.out25", &why).has_value());
  CHECK(why == "at most 128 output ports");
  Studio es5s = topologyA();
  es5s.modules.resize(1);
  for (int e = 0; e < kMaxModules + 1; ++e) {
    StudioModule m;
    m.id = e == 0 ? "es5" : "es5-" + std::to_string(e + 1);
    m.type = ModuleType::Es5;
    m.label = "ES-5";
    m.host = "es8";
    m.pair = 4;
    es5s.modules.push_back(m);
  }
  DeviceOutputTable t;
  CHECK_FALSE(deviceOutputTable(es5s, StudioTable(es5s), "dev1", {}, t).empty());   // refused (ports or encoders), never overrun
  CHECK(t.es5Count == 0);
  CHECK(t.ports == 0);
}

TEST_CASE("studio table review fixes: an ES-9's ES-5 reserves no host output (Decision 3)") {
  Studio s;
  s.devices.push_back({"dev1", "ES9-UID", "ES-9"});
  s.liveDevice = {"ES9-UID", "ES-9", 1};
  StudioModule es9;
  es9.id = "es9";
  es9.type = ModuleType::Es9;
  es9.label = "ES-9";
  es9.device = "dev1";
  es9.outs = {9, 10, 11, 12, 13, 14, 15, 16};
  for (int i = 1; i <= 14; ++i) es9.ins.push_back(i);
  StudioModule es5;
  es5.id = "es5";
  es5.type = ModuleType::Es5;
  es5.label = "ES-5";
  es5.host = "es9";
  es5.dataChannels = {7, 8};
  s.modules = {es9, es5};
  REQUIRE(studioError(s) == "");
  const StudioTable t(s);
  for (int o = 0; o < 8; ++o) {
    REQUIRE(t.output(o));
    CHECK(t.output(o)->reserved.empty());
    CHECK(t.output(o)->available);
  }
  DeviceOutputTable d;
  REQUIRE(deviceOutputTable(s, t, "dev1", {}, d) == "");
  REQUIRE(d.es5Count == 1);
  CHECK(d.es5[0].left == 6);   // its own channel 7
  CHECK_FALSE(d.es5[0].rightUsed);
}
