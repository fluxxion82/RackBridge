#include "doctest/doctest.h"
#include "rackbridge/module_catalogue.h"
#include "rackbridge/studio.h"
using namespace rackbridge;

namespace {

StudioModule base(const char* id, ModuleType t, const char* label, std::vector<int> outs, std::vector<int> ins, const char* device = "dev1") {
  StudioModule m;
  m.id = id;
  m.type = t;
  m.label = label;
  m.device = device;
  m.outs = std::move(outs);
  m.ins = std::move(ins);
  return m;
}
StudioModule hosted(const char* id, ModuleType t, const char* label, const char* host, int pairOrHeader) {
  StudioModule m;
  m.id = id;
  m.type = t;
  m.label = label;
  m.host = host;
  if (t == ModuleType::Es5) m.pair = pairOrHeader;
  else m.header = pairOrHeader;
  return m;
}
// Topology A (design §3): ES-8 on USB with an ES-3 on its ADAT out, an ES-5 on the ES-8 and two expanders.
Studio topologyA() {
  Studio s;
  s.devices.push_back({"dev1", "AppleUSBAudioEngine:Expert Sleepers:ES-8:1", "ES-8"});
  s.liveDevice = {"Clarett-UID", "Clarett 8Pre", 1};
  StudioModule es8 = base("es8", ModuleType::Es8, "ES-8", {1, 2, 3, 4, 5, 6, 7, 8}, {1, 2, 3, 4});
  es8.link = Es8Link::Usb;
  s.modules.push_back(es8);
  s.modules.push_back(base("es3", ModuleType::Es3, "ES-3", {9, 10, 11, 12, 13, 14, 15, 16}, {}));
  s.modules.push_back(hosted("es5", ModuleType::Es5, "ES-5", "es8", 4));
  s.modules.push_back(hosted("esx8gt", ModuleType::Esx8Gt, "ESX-8GT", "es5", 2));
  StudioModule cv = hosted("esx8cv", ModuleType::Esx8Cv, "ESX-8CV", "es5", 3);
  s.modules.push_back(cv);
  return s;
}
LegacyKeys v01Keys() { return LegacyKeys{}; }   // the v0.1 defaults: Clarett, outs 11-18, ins 13-16, ES-5 on

}  // namespace

TEST_CASE("catalogue: every type, its jacks and its rates") {
  CHECK(moduleTypeInfo(ModuleType::Es8).outputs == 8);
  CHECK(moduleTypeInfo(ModuleType::Es8).inputs == 4);
  CHECK(moduleTypeInfo(ModuleType::Es9).inputs == 14);
  CHECK(moduleTypeInfo(ModuleType::Es6).outputs == 0);
  CHECK(moduleTypeInfo(ModuleType::Es5).outputKind == JackKind::Gate);
  CHECK(std::string(moduleTypeInfo(ModuleType::Es5).outputWord) == "gate");
  CHECK(moduleTypeInfo(ModuleType::Esx8Cv).outputKind == JackKind::Cv12);
  CHECK(std::string(moduleTypeInfo(ModuleType::Esx8Cv).outputWord) == "out");
  for (int i = 0; i < kModuleTypes; ++i) {
    const ModuleTypeInfo& t = moduleTypeInfo(ModuleType(i));
    CHECK(int(t.type) == i);
    CHECK(moduleTypeFromId(t.id) == t.type);
  }
  CHECK_FALSE(moduleTypeFromId("esx8md").has_value());   // not supported (design §1)
  CHECK(moduleRateAllowed(ModuleType::Es8, Es8Link::Usb, 96000.0));
  CHECK_FALSE(moduleRateAllowed(ModuleType::Es8, Es8Link::Adat, 96000.0));
  CHECK(moduleRateAllowed(ModuleType::Es9, Es8Link::Usb, 88200.0));
  CHECK_FALSE(moduleRateAllowed(ModuleType::Es3, Es8Link::Usb, 88200.0));
  CHECK_FALSE(moduleRateAllowed(ModuleType::Es5, Es8Link::Usb, 96000.0));   // encoded data: one word per physical sample
  CHECK(moduleRateAllowed(ModuleType::Esx8Cv, Es8Link::Usb, 44100.0));
  CHECK_FALSE(moduleRateAllowed(ModuleType::Es8, Es8Link::Usb, 32000.0));
}

TEST_CASE("catalogue: default channels") {
  const DefaultChannels usb = defaultChannels(ModuleType::Es8, Es8Link::Usb);
  REQUIRE(usb.found);
  CHECK(usb.outs[0] == 1);
  CHECK(usb.outs[7] == 8);
  CHECK(usb.ins[3] == 4);
  CHECK_FALSE(defaultChannels(ModuleType::Es8, Es8Link::Adat).found);   // Phase G: no interface's ADAT channels assumed
  const DefaultChannels es9 = defaultChannels(ModuleType::Es9, Es8Link::Usb);
  CHECK(es9.outs[0] == 9);
  CHECK(es9.ins[13] == 14);
  CHECK_FALSE(defaultChannels(ModuleType::Es3, Es8Link::Usb).found);
  CHECK(cv12RangeVolts(CvRange::Calibrated) == doctest::Approx(5.3333).epsilon(1e-4));
}

TEST_CASE("catalogue: the NTX-8CV, generic interfaces, volts at full scale and the verified flag") {
  const ModuleTypeInfo& ntx = moduleTypeInfo(ModuleType::Ntx8Cv);
  CHECK(std::string(ntx.id) == "ntx8cv");
  CHECK(std::string(ntx.displayName) == "NTX-8CV");
  CHECK(ntx.placement == Placement::Device);
  CHECK(ntx.outputs == 8);
  CHECK(ntx.inputs == 0);
  CHECK(ntx.outputKind == JackKind::Level);
  CHECK(ntx.voltsFs == 10.0);
  CHECK_FALSE(ntx.verified);
  const ModuleTypeInfo& g = moduleTypeInfo(ModuleType::Generic);
  CHECK(std::string(g.id) == "generic");
  CHECK(g.voltsFs == 0.0);   // the user's (design §4.5)
  CHECK_FALSE(g.verified);
  CHECK(moduleRateAllowed(ModuleType::Ntx8Cv, Es8Link::Usb, 96000.0));
  CHECK(moduleRateAllowed(ModuleType::Generic, Es8Link::Usb, 88200.0));
  // Verified on a rig (design §4.3): ES-8, ES-3, ES-5; not ES-9, ES-6, ESX-8GT, ESX-8CV.
  CHECK(moduleTypeInfo(ModuleType::Es8).verified);
  CHECK(moduleTypeInfo(ModuleType::Es3).verified);
  CHECK(moduleTypeInfo(ModuleType::Es5).verified);
  CHECK_FALSE(moduleTypeInfo(ModuleType::Es9).verified);
  CHECK_FALSE(moduleTypeInfo(ModuleType::Es6).verified);
  CHECK_FALSE(moduleTypeInfo(ModuleType::Esx8Gt).verified);
  CHECK_FALSE(moduleTypeInfo(ModuleType::Esx8Cv).verified);
  CHECK(moduleTypeInfo(ModuleType::Es9).voltsFs == 10.0);
  CHECK(moduleTypeInfo(ModuleType::Es5).voltsFs == 0.0);      // gates
  CHECK(moduleTypeInfo(ModuleType::Esx8Cv).voltsFs == 0.0);   // codes by its range (§7.3)
  const DefaultChannels d = defaultChannels(ModuleType::Ntx8Cv, Es8Link::Usb);
  REQUIRE(d.found);
  CHECK(d.outs[0] == 1);
  CHECK(d.outs[7] == 8);
  CHECK(d.ins[0] == 0);
  CHECK_FALSE(defaultChannels(ModuleType::Generic, Es8Link::Usb).found);
}

TEST_CASE("studio: a generic interface and an NTX-8CV") {
  Studio s = topologyA();
  s.devices.push_back({"dev2", "MOTU-UID", "UltraLite-mk5"});
  StudioModule g = base("generic", ModuleType::Generic, "MOTU UltraLite", {3, 4, 5, 6, 7, 8, 9, 10}, {}, "dev2");
  g.outVolts = 8.5;
  s.modules.push_back(g);
  CHECK(studioError(s) == "");
  StudioModule& m = s.modules.back();
  CHECK(moduleOutputs(m) == 8);
  CHECK(moduleInputs(m) == 0);
  CHECK(moduleOutVolts(m) == 8.5);
  CHECK(moduleOutVolts(s.modules[0]) == 10.0);   // ES-8
  CHECK(moduleOutVolts(s.modules[2]) == 0.0);    // ES-5 gates
  CHECK(moduleInVolts(s.modules[0]) == 10.0);
  CHECK(deviceRates(s, "dev2") == std::vector<double>{44100.0, 48000.0, 88200.0, 96000.0});
  // Volts at full scale: required for the jacks it has, 1 to 20 V, no default.
  m.outVolts = 0.0;
  CHECK(studioError(s) == "MOTU UltraLite: its outputs need volts at full scale from 1 to 20");
  m.outVolts = 20.5;
  CHECK(studioError(s) == "MOTU UltraLite: its outputs need volts at full scale from 1 to 20");
  m.outVolts = 1.0;
  CHECK(studioError(s) == "");
  m.ins = {1, 2};
  CHECK(studioError(s) == "MOTU UltraLite: its inputs need volts at full scale from 1 to 20");
  m.inVolts = 5.0;
  CHECK(studioError(s) == "");
  CHECK(moduleInputs(m) == 2);
  CHECK(moduleInVolts(m) == 5.0);
  CHECK_FALSE(moduleInputsDc(m));   // AC-coupled unless the user says DC (design §4.5)
  m.inDc = true;
  CHECK(moduleInputsDc(m));
  CHECK(moduleInputsDc(s.modules[0]));
  // Its own counts: 0-32 outputs, 0-24 inputs, at least one.
  m.outs.assign(33, 0);
  CHECK(studioError(s) == "MOTU UltraLite: at most 32 outputs");
  m.outs.clear();
  m.ins.assign(25, 0);
  CHECK(studioError(s) == "MOTU UltraLite: at most 24 inputs");
  m.ins.clear();
  CHECK(studioError(s) == "MOTU UltraLite needs at least one output or input");
  m.ins = {1};
  m.outVolts = 30.0;   // given without outputs: still 1 to 20 V
  CHECK(studioError(s) == "MOTU UltraLite: its outputs need volts at full scale from 1 to 20");
  // Volts and the DC flag belong to a generic interface only.
  s = topologyA();
  s.modules[1].outVolts = 5.0;
  CHECK(studioError(s) == "ES-3: only an interface takes volts and a DC flag");
  s.modules[1].outVolts = 0.0;
  s.modules[1].inDc = true;
  CHECK(studioError(s) == "ES-3: only an interface takes volts and a DC flag");
  // Level ports only: no ES-5 on it, no ESX through it, its channels are not an ES-5's (design §4.5).
  s = topologyA();
  StudioModule same = base("generic", ModuleType::Generic, "Clarett lines", {17, 18}, {}, "dev1");
  same.outVolts = 6.0;
  s.modules.push_back(same);
  CHECK(studioError(s) == "");
  s.modules.push_back(hosted("es5-2", ModuleType::Es5, "ES-5 2", "generic", 1));
  CHECK(studioError(s) == "ES-5 2 needs an ES-8, ES-3 or ES-9 as its host");
  s.modules.back() = hosted("esx8gt-2", ModuleType::Esx8Gt, "ESX-8GT 2", "generic", 2);
  CHECK(studioError(s) == "ESX-8GT 2 needs an ES-5 as its host");
  s.modules.pop_back();
  s.modules.back().outs[0] = 7;   // the ES-5's data (ES-8 out 7)
  CHECK(studioError(s) == "device output 7 is mapped twice (ES-8 out 7 and Clarett lines out 1)");
  // A generic interface is no clock for an ES-6.
  Studio c;
  c.devices.push_back({"dev1", "MOTU-UID", "UltraLite-mk5"});
  c.liveDevice = {"MOTU-UID", "UltraLite-mk5", 1};
  c.modules.push_back(g);
  c.modules[0].device = "dev1";
  c.modules.push_back(base("es6", ModuleType::Es6, "ES-6", {}, {11, 12, 13, 14, 15, 16}));
  CHECK(studioError(c) == "ES-6 needs the ES-8 or ES-3 whose header it is on");   // Phase H: the header recorded
  c.modules.back().host = c.modules[0].id;
  CHECK(studioError(c) == "ES-6 connects to the header of an ES-8 or ES-3, not " + c.modules[0].label);
  // Ids stop at generic-9 (a port name stays within 15 characters: generic-9.out32).
  CHECK(validModuleId("generic-9", ModuleType::Generic));
  CHECK_FALSE(validModuleId("generic-10", ModuleType::Generic));
  CHECK(validModuleId("es3-10", ModuleType::Es3));
  CHECK(freeModuleId(c, ModuleType::Generic) == "generic-2");
  for (int n = 2; n <= 9; ++n) c.modules.push_back(base(("generic-" + std::to_string(n)).c_str(), ModuleType::Generic, "x", {}, {}));
  CHECK(freeModuleId(c, ModuleType::Generic) == "");
  // The NTX-8CV: eight level outputs at 10 V, no inputs, up to 96 kHz, no host for an ES-5.
  Studio n;
  n.devices.push_back({"dev1", "NTX-UID", "NTX-8CV"});
  n.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  n.modules.push_back(base("ntx8cv", ModuleType::Ntx8Cv, "NTX-8CV", {1, 2, 3, 4, 5, 6, 7, 8}, {}));
  CHECK(studioError(n) == "");
  CHECK(moduleOutVolts(n.modules[0]) == 10.0);
  CHECK(deviceRates(n, "dev1") == std::vector<double>{44100.0, 48000.0, 88200.0, 96000.0});
  n.modules.push_back(hosted("es5", ModuleType::Es5, "ES-5", "ntx8cv", 4));
  CHECK(studioError(n) == "ES-5 needs an ES-8, ES-3 or ES-9 as its host");
  n.modules.pop_back();
  n.modules[0].ins = {1};
  CHECK(studioError(n) == "NTX-8CV needs 0 input channels");
  // Beside an ES-8 and an ES-3 on the Clarett, and on a device of its own.
  Studio a = topologyA();
  a.modules[0].outs = {11, 12, 13, 14, 15, 16, 17, 18};
  a.modules[1].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  same.outs = {19, 20};   // beside the ES-8's 11-18
  a.modules.push_back(same);
  a.devices.push_back({"dev2", "NTX-UID", "NTX-8CV"});
  a.modules.push_back(base("ntx8cv", ModuleType::Ntx8Cv, "NTX-8CV", {1, 2, 3, 4, 5, 6, 7, 8}, {}, "dev2"));
  CHECK(studioError(a) == "");
}

TEST_CASE("studio: topology A and the migrated default are valid") {
  CHECK(studioError(topologyA()) == "");
  CHECK(studioError(migratedStudio(v01Keys())) == "");
  LegacyKeys off = v01Keys();
  off.es5Enabled = false;
  CHECK(studioError(migratedStudio(off)) == "");
}

TEST_CASE("studio: ids are generated and typed") {
  CHECK(validModuleId("es3", ModuleType::Es3));
  CHECK(validModuleId("es3-2", ModuleType::Es3));
  CHECK(validModuleId("es3-99", ModuleType::Es3));
  CHECK_FALSE(validModuleId("es3-1", ModuleType::Es3));
  CHECK_FALSE(validModuleId("es3-100", ModuleType::Es3));
  CHECK_FALSE(validModuleId("es3-02", ModuleType::Es3));
  CHECK_FALSE(validModuleId("es8", ModuleType::Es3));    // a reference can never resolve to another type
  CHECK_FALSE(validModuleId("es3x", ModuleType::Es3));
  Studio s = topologyA();
  CHECK(freeModuleId(s, ModuleType::Es3) == "es3-2");
  CHECK(freeModuleId(s, ModuleType::Es9) == "es9");
  s.modules[1].id = "es3-2";
  CHECK(freeModuleId(s, ModuleType::Es3) == "es3");     // a deleted id comes back first
  CHECK(freeDeviceId(s) == "dev2");
  s.modules[1].id = "bass";
  CHECK(studioError(s).find("is not a ES-3 id") != std::string::npos);
}

TEST_CASE("studio: device, label and reference rules") {
  Studio s = topologyA();
  s.devices[0].id = "device1";
  CHECK(studioError(s).find("not of the form dev<n>") != std::string::npos);
  s = topologyA();
  s.devices.push_back({"dev2", s.devices[0].uid, "ES-8 twin"});
  CHECK(studioError(s) == "devices dev1 and dev2 have the same UID");
  s = topologyA();
  s.modules[1].label = "";
  CHECK(studioError(s) == "module es3: the label needs 1 to 24 characters");
  s.modules[1].label = "Ünïcödé label of 24 chrs";   // 24 code points, more bytes
  CHECK(studioError(s) == "");
  s.modules[1].label += "x";
  CHECK(studioError(s) == "module es3: the label needs 1 to 24 characters");
  s = topologyA();
  s.modules[1].device = "dev9";
  CHECK(studioError(s) == "ES-3: no device 'dev9'");
  s = topologyA();
  s.modules[1].outs.pop_back();
  CHECK(studioError(s) == "ES-3 needs 8 output channels");
  s = topologyA();
  s.liveDevice = {};
  CHECK(studioError(s) == "Live's device has neither a UID nor a name");
}

TEST_CASE("studio: channel ownership, the ES-5 alias and inputs") {
  Studio s = topologyA();
  s.modules[1].outs[0] = 3;   // ES-3 out 1 onto ES-8 out 3's channel
  CHECK(studioError(s) == "device output 3 is mapped twice (ES-8 out 3 and ES-3 out 1)");
  s = topologyA();
  s.modules[0].outs[1] = 1;
  CHECK(studioError(s) == "device output 1 is mapped twice (ES-8 out 1 and out 2)");   // v0.1's text
  s = topologyA();
  s.modules[1].outs[0] = 0;   // unmapped: allowed, the port is unavailable (StudioTable)
  CHECK(studioError(s) == "");
  // The ES-5's data is its host's out 7 (the alias): no overlap, whatever the right word does.
  s = topologyA();
  s.modules[4].header = 4;    // the ESX-8CV on header 4: the right word (out 8) is in use, still the host's own channel
  CHECK(studioError(s) == "");
  // On an ES-9 the ES-5 has channels of its own: a level output there is an overlap.
  Studio n;
  n.devices.push_back({"dev1", "ES9-UID", "ES-9"});
  n.liveDevice = {"ES9-UID", "ES-9", 1};
  std::vector<int> ins;
  for (int i = 1; i <= 14; ++i) ins.push_back(i);
  n.modules.push_back(base("es9", ModuleType::Es9, "ES-9", {9, 10, 11, 12, 13, 14, 15, 16}, ins));
  StudioModule es5 = hosted("es5", ModuleType::Es5, "ES-5", "es9", 0);
  es5.dataChannels = {7, 8};
  n.modules.push_back(es5);
  CHECK(studioError(n) == "");
  n.modules[0].outs[0] = 7;
  CHECK(studioError(n) == "device output 7 is mapped twice (ES-9 out 1 and ES-5 data)");
  n.modules[0].outs[0] = 8;   // the right channel is free while headers 4-6 are empty
  CHECK(studioError(n) == "");
  n.modules.push_back(hosted("esx8gt", ModuleType::Esx8Gt, "ESX-8GT", "es5", 5));
  CHECK(studioError(n) == "device output 8 is mapped twice (ES-9 out 1 and ES-5 data)");
  // Inputs: one module per channel; at most 24 per device.
  s = topologyA();
  StudioModule es6 = base("es6", ModuleType::Es6, "ES-6", {}, {1, 5, 6, 7, 8, 9});
  es6.host = "es8";   // Phase H: on the ES-8's header
  s.modules.push_back(es6);
  CHECK(studioError(s) == "device input 1 is read twice (ES-8 in 1 and ES-6 in 1)");
  s.modules.back().ins = {5, 6, 7, 8, 9, 10};
  CHECK(studioError(s) == "");
  s.modules.back().es7 = true;
  CHECK(studioError(s) == "ES-6 needs 8 input channels");
  s.modules.back().ins = {5, 6, 7, 8, 9, 10, 11, 12};
  CHECK(studioError(s) == "");
  n.modules.pop_back();
  n.modules.push_back(base("es6", ModuleType::Es6, "ES-6", {}, {15, 16, 17, 18, 19, 20, 21, 22}));
  n.modules.back().es7 = true;
  CHECK(studioError(n) == "ES-6 needs the ES-8 or ES-3 whose header it is on");
  n.modules.back().host = "es3";
  CHECK(studioError(n) == "ES-6: no host module 'es3'");
  n.modules.push_back(base("es3", ModuleType::Es3, "ES-3", {1, 2, 3, 4, 5, 6, 0, 0}, {}));
  CHECK(studioError(n) == "");   // 14 + 8 inputs
  n.modules.back() = base("es8", ModuleType::Es8, "ES-8", {1, 2, 3, 4, 5, 6, 0, 0}, {23, 24, 25, 26});
  n.modules[n.modules.size() - 2].host = "es8";
  CHECK(studioError(n) == "at most 24 inputs on one device");   // 14 + 8 + 4
}

TEST_CASE("studio: hosts and headers") {
  Studio s = topologyA();
  s.modules[2].host = "esx8gt";
  CHECK(studioError(s) == "ES-5 needs an ES-8, ES-3 or ES-9 as its host");
  s = topologyA();
  s.modules[2].pair = 5;
  CHECK(studioError(s) == "ES-5: the pair must be 1 to 4");
  s = topologyA();
  s.modules.push_back(hosted("es5-2", ModuleType::Es5, "ES-5 2", "es8", 2));
  CHECK(studioError(s) == "ES-8 already hosts ES-5");
  s.modules.back().host = "es3";   // one on the ES-3 too (design §3): allowed
  CHECK(studioError(s) == "");
  s = topologyA();
  s.modules[4].header = 2;
  CHECK(studioError(s) == "ES-5 header 2 already holds ESX-8GT");
  s.modules[4].header = 1;
  CHECK(studioError(s) == "ESX-8CV: the header must be 2 to 6");
  s = topologyA();
  s.modules[3].host = "es8";
  CHECK(studioError(s) == "ESX-8GT needs an ES-5 as its host");
  s = topologyA();
  s.modules[0].outs[6] = 0;   // the ES-5's data output unmapped
  CHECK(studioError(s) == "ES-5: its data output (ES-8 out 7) is not mapped");
  s = topologyA();
  s.modules[1].range = CvRange::Wide;
  CHECK(studioError(s) == "ES-3: only an ESX-8CV has a range");
  s = topologyA();
  s.modules[2].device = "dev1";
  CHECK(studioError(s) == "ES-5 sits on a host, not on a device's channels");
}

TEST_CASE("studio: limits, present devices and rates") {
  Studio s = topologyA();
  for (int i = 2; i <= 14; ++i) s.modules.push_back(hosted(("es5-" + std::to_string(i)).c_str(), ModuleType::Es5, "ES-5 n", "es9", 0));
  CHECK(studioError(s) == "at most 16 modules");
  s = topologyA();
  std::vector<DeviceFacts> facts{{"dev1", "ES8-UID", 16, 12, 48000.0}};
  CHECK(studioError(s, facts) == "");
  facts[0].outputs = 12;
  CHECK(studioError(s, facts) == "ES-3 out 5 is mapped to device output 13, but the device has 12 outputs");
  facts[0].outputs = 16;
  facts[0].rate = 96000.0;
  CHECK(studioError(s, facts) == "ES-3 needs 44.1 or 48 kHz");
  s.modules.erase(s.modules.begin() + 1, s.modules.end());   // the ES-8 on USB alone runs at 96 kHz
  CHECK(studioError(s, facts) == "");
  s.modules[0].link = Es8Link::Adat;
  CHECK(studioError(s, facts) == "ES-8 over ADAT needs 44.1 or 48 kHz");
  Studio two = topologyA();
  two.devices.push_back({"dev2", "", "ES-8 alias"});
  CHECK(studioError(two, {{"dev1", "X", 16, 12, 48000}, {"dev2", "X", 16, 12, 48000}}) == "devices dev1 and dev2 are the same CoreAudio device");
  CHECK(deviceRates(topologyA(), "dev1") == std::vector<double>{44100.0, 48000.0});
  Studio usb = topologyA();
  usb.modules.erase(usb.modules.begin() + 1, usb.modules.end());
  CHECK(deviceRates(usb, "dev1") == std::vector<double>{44100.0, 48000.0, 88200.0, 96000.0});
}

TEST_CASE("studio: the name rule resolves only a unique device") {
  const std::vector<std::string> names{"Clarett 8Pre", "ES-8", "ES-8 (2)"};
  CHECK(matchDeviceName(names, "clarett") == std::vector<size_t>{0});
  CHECK(matchDeviceName(names, "es-8") == std::vector<size_t>{1});      // an exact name wins over a longer one
  CHECK(matchDeviceName(names, "ES") == std::vector<size_t>{1, 2});     // two: does not resolve
  CHECK(matchDeviceName(names, "").empty());
}

TEST_CASE("studio: migration from the v2 keys") {
  LegacyKeys k;
  k.deviceName = "Clarett";
  k.outs = {{1, 2, 3, 4, 5, 6, 7, 8}};
  k.ins = {{0, 14, 0, 16}};
  k.scale[2] = 1.01;
  k.offset[5] = -0.002;
  const Studio s = migratedStudio(k);
  REQUIRE(s.devices.size() == 1);
  CHECK(s.devices[0].id == "dev1");
  CHECK(s.devices[0].uid == "");
  CHECK(s.devices[0].name == "Clarett");
  CHECK(s.liveDevice.name == "Clarett");
  REQUIRE(s.modules.size() == 2);
  CHECK(s.modules[0].id == "es8");
  CHECK(s.modules[0].link == Es8Link::Adat);
  CHECK(s.modules[0].outs == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8});
  CHECK(s.modules[0].ins == std::vector<int>{0, 14, 0, 16});
  CHECK(s.modules[1].id == "es5");
  CHECK(s.modules[1].host == "es8");
  CHECK(s.modules[1].pair == 4);
  const OutputTrims t = migratedOutputTrims(k);
  CHECK(t.size() == 2);
  CHECK(t.at("es8.out3").scale == 1.01);
  CHECK(t.at("es8.out6").offset == -0.002);
  // v0.1 on the ES-8 itself (F7): the migrated ES-8 is the USB one.
  k.deviceName = "es-8";
  CHECK(migratedStudio(k).modules[0].link == Es8Link::Usb);
  k.deviceName = "Clarett 8Pre";
  CHECK(migratedStudio(k).modules[0].link == Es8Link::Adat);
}

TEST_CASE("studio: the editor's v0.1 view") {
  const LegacyKeys k = v01Keys();
  const OutputTrims trims{{"es8.out1", {1.02, 0.001}}, {"es3.out1", {0.98, 0.0}}};
  LegacyKeys p = v2View(migratedStudio(k), trims);
  CHECK(p.deviceName == "Clarett");
  CHECK(p.outs == k.outs);
  CHECK(p.ins == k.ins);
  CHECK(p.es5Enabled);
  CHECK(p.scale[0] == 1.02);
  CHECK(p.offset[0] == 0.001);
  CHECK(p.scale[1] == 1.0);
  Studio a = topologyA();
  p = v2View(a, {});
  CHECK(p.deviceName == "ES-8");
  CHECK(p.outs == std::array<int, 8>{{1, 2, 3, 4, 5, 6, 7, 8}});
  // No module es8: the first device's name, the v0.1 default channels, no ES-5.
  a.modules.erase(a.modules.begin());
  p = v2View(a, {});
  CHECK(p.deviceName == "ES-8");
  CHECK(p.outs == LegacyKeys{}.outs);
  CHECK_FALSE(p.es5Enabled);
  CHECK(v2View(Studio{}, {}).deviceName == "");
}

// ---- review fix batch A ---------------------------------------------------------------------------------------------

TEST_CASE("studio review fixes: the rules run in ordered passes over the whole studio (Decision 2, Codex A6)") {
  // Module 0 breaks a placement rule, module 1 an id rule: the module pass comes first, whichever module is first.
  Studio s = topologyA();
  s.modules[0].host = "es3";
  s.modules[1].id = "bass";
  CHECK(studioError(s).find("'bass' is not a ES-3 id") != std::string::npos);
  // A host fault before a later module's placement fault: placement fields come before hosts.
  s = topologyA();
  s.modules[2].pair = 9;               // hosts pass (pair 1-4)
  s.modules[4].device = "dev1";        // placement pass
  CHECK(studioError(s) == "ESX-8CV sits on a host, not on a device's channels");
  // A limit (inputs per device) after channel ownership, whichever module comes first.
  s = topologyA();
  // Phase H: one ES-6 per ES-8 or ES-3 header, so the third input module is an interface of its own.
  s.modules.push_back(base("es6", ModuleType::Es6, "ES-6", {}, {9, 10, 11, 12, 13, 14, 15, 16}));
  s.modules.back().es7 = true;
  s.modules.back().host = "es8";
  s.modules.back().adatPort = "es8";   // the ES-8's ADAT input; the second ES-6's absent port is the interface's own
  // (an aggregate's: on a record that is one ES-8, its own ADAT input is the ES-8's, already the first ES-6's).
  s.devices[0].name = "ES-8 + Clarett";
  s.modules.push_back(base("es6-2", ModuleType::Es6, "ES-6 2", {}, {17, 18, 19, 20, 21, 22, 23, 24}));
  s.modules.back().es7 = true;
  s.modules.back().host = "es3";
  StudioModule lines = base("generic", ModuleType::Generic, "Lines", {}, {25, 26, 27, 28, 29, 30, 31, 1});
  lines.inVolts = 10.0;
  s.modules.push_back(lines);   // 4 + 2 x 8 + 8 = 28 inputs; Lines in 8 reads ES-8 in 1's channel
  CHECK(studioError(s) == "device input 1 is read twice (ES-8 in 1 and Lines in 8)");
  s.modules.back().ins.back() = 32;
  CHECK(studioError(s) == "at most 24 inputs on one device");
  // The present devices: ranges, then rates, then identity (the ES-8 over ADAT at 96 kHz comes before the ES-3).
  s = topologyA();
  s.modules[0].link = Es8Link::Adat;
  std::vector<DeviceFacts> facts{{"dev1", "ES8-UID", 12, 12, 96000.0}};
  CHECK(studioError(s, facts) == "ES-3 out 5 is mapped to device output 13, but the device has 12 outputs");
  facts[0].outputs = 16;
  CHECK(studioError(s, facts) == "ES-8 over ADAT needs 44.1 or 48 kHz");
}

TEST_CASE("studio review fixes: rate texts follow each module's own rule (Codex A7, Opus Phase A #8)") {
  Studio s = topologyA();
  s.modules.erase(s.modules.begin() + 1, s.modules.end());   // the ES-8 on USB alone
  CHECK(studioError(s, {{"dev1", "U", 16, 12, 32000.0}}) == "ES-8 needs 44.1, 48, 88.2 or 96 kHz");
  CHECK(studioError(s, {{"dev1", "U", 16, 12, 192000.0}}) == "ES-8 needs 44.1, 48, 88.2 or 96 kHz");
  s.modules[0].link = Es8Link::Adat;
  CHECK(studioError(s, {{"dev1", "U", 16, 12, 96000.0}}) == "ES-8 over ADAT needs 44.1 or 48 kHz");
  Studio n;
  n.devices.push_back({"dev1", "ES9-UID", "ES-9"});
  n.liveDevice = {"ES9-UID", "ES-9", 1};
  std::vector<int> ins;
  for (int i = 1; i <= 14; ++i) ins.push_back(i);
  n.modules.push_back(base("es9", ModuleType::Es9, "ES-9", {9, 10, 11, 12, 13, 14, 15, 16}, ins));
  CHECK(studioError(n, {{"dev1", "ES9-UID", 16, 16, 192000.0}}) == "ES-9 needs 44.1, 48, 88.2 or 96 kHz");
  CHECK(studioError(n, {{"dev1", "ES9-UID", 16, 16, 96000.0}}) == "");
}

TEST_CASE("studio review fixes: labels are not blank and carry no control characters (Opus Phase A #10)") {
  Studio s = topologyA();
  for (const char* bad : {" ", "   "}) {
    s.modules[1].label = bad;
    CHECK(studioError(s) == "module es3: the label needs 1 to 24 characters");
  }
  for (const std::string bad : {std::string("a\nb"), std::string("a\tb"), std::string("a\0b", 3), std::string("a\x7f")}) {
    s.modules[1].label = bad;
    CHECK(studioError(s) == "module es3: the label cannot contain control characters");
  }
  s.modules[1].label = "Bass ES-3";
  CHECK(studioError(s) == "");
  s.modules[1].label = "e\xcc\x81t\xc3\xa9";   // "e" + a combining acute: 4 code points (Task 18 counts unicodeScalars)
  CHECK(studioError(s) == "");
}

TEST_CASE("studio review fixes: two jacks of one module may read one input channel; two modules may not (Opus Tasks 7-9 #7)") {
  LegacyKeys k = v01Keys();
  k.ins = {{13, 13, 15, 16}};   // v0.1 accepted it
  CHECK(studioError(migratedStudio(k)) == "");
  Studio s = topologyA();
  s.modules[0].ins = {1, 1, 3, 4};
  CHECK(studioError(s) == "");
  s.modules.push_back(base("es6", ModuleType::Es6, "ES-6", {}, {5, 6, 7, 8, 9, 1}));
  s.modules.back().host = "es8";
  CHECK(studioError(s) == "device input 1 is read twice (ES-8 in 1 and ES-6 in 6)");
}

TEST_CASE("studio review fixes: a studio device declaring the UID another resolved to is the same device (Opus Phase A #9)") {
  Studio s = topologyA();
  s.devices[0].uid = "U";
  s.devices.push_back({"dev2", "", "ES-8"});
  s.modules[1].device = "dev2";
  // dev1 (UID "U") is not present; dev2 resolved by its name to the CoreAudio device "U".
  CHECK(studioError(s, {{"dev2", "U", 16, 12, 48000.0}}) == "devices dev1 and dev2 are the same CoreAudio device");
  CHECK(studioError(s, {{"dev2", "V", 16, 12, 48000.0}}) == "");
}

TEST_CASE("studio review fixes: the v0.1 view's ES-5 is the one on es8 pair 4 only (Opus Phase A #4)") {
  Studio s = topologyA();
  CHECK(v2View(s, {}).es5Enabled);
  s.modules[2].pair = 2;
  CHECK_FALSE(v2View(s, {}).es5Enabled);
}

TEST_CASE("studio review fixes: each rule refuses with its text (Opus Phase A #3)") {
  struct Case { const char* text; void (*mutate)(Studio&); };
  Studio es9;
  es9.devices.push_back({"dev1", "ES9-UID", "ES-9"});
  es9.liveDevice = {"ES9-UID", "ES-9", 1};
  std::vector<int> ins;
  for (int i = 1; i <= 14; ++i) ins.push_back(i);
  es9.modules.push_back(base("es9", ModuleType::Es9, "ES-9", {9, 10, 11, 12, 13, 14, 15, 16}, ins));
  StudioModule e5 = hosted("es5", ModuleType::Es5, "ES-5", "es9", 0);
  e5.dataChannels = {7, 8};
  es9.modules.push_back(e5);
  REQUIRE(studioError(es9) == "");
  const Case onA[] = {
      {"ES-3: only an ES-8 has a link", [](Studio& s) { s.modules[1].link = Es8Link::Adat; }},
      {"ES-3: only an ES-6 takes an ES-7", [](Studio& s) { s.modules[1].es7 = true; }},
      {"ES-3 sits on a device, not on a host", [](Studio& s) { s.modules[1].header = 2; }},
      {"ES-5 has no header of its own", [](Studio& s) { s.modules[2].header = 2; }},
      {"ES-5 on ES-8 takes a pair, not data channels", [](Studio& s) { s.modules[2].dataChannels = {7, 8}; }},
      {"ESX-8GT sits on a header, not on a pair", [](Studio& s) { s.modules[3].pair = 1; }},
      {"device id dev1 is used twice", [](Studio& s) { s.devices.push_back({"dev1", "OTHER", "x"}); }},
      {"module id es3 is used twice", [](Studio& s) { s.modules.push_back(s.modules[1]); }},
      {"Live's main output channel is out of range", [](Studio& s) { s.liveDevice.channel = 0; }},
      {"at most 4 devices", [](Studio& s) { for (int i = 2; i <= 5; ++i) s.devices.push_back({"dev" + std::to_string(i), "U" + std::to_string(i), "d"}); }},
      {"ES-3 out 1 has an invalid device channel", [](Studio& s) { s.modules[1].outs[0] = 257; }},
      {"ES-5: headers 4 to 6 need its right data channel mapped", [](Studio& s) { s.modules[0].outs[7] = 0; s.modules[4].header = 4; }},
      {"ES-5: no host module 'es7'", [](Studio& s) { s.modules[2].host = "es7"; }},
      {"device dev1 has neither a UID nor a name", [](Studio& s) { s.devices[0] = {"dev1", "", ""}; }},
  };
  for (const Case& c : onA) {
    Studio s = topologyA();
    c.mutate(s);
    CHECK(studioError(s) == c.text);
  }
  const Case onEs9[] = {
      {"ES-5 on an ES-9 takes data channels, not a pair", [](Studio& s) { s.modules[1].pair = 4; }},
      {"ES-5 on an ES-9 needs two data channels", [](Studio& s) { s.modules[1].dataChannels = {7}; }},
      {"ES-5 has an invalid data channel", [](Studio& s) { s.modules[1].dataChannels = {7, 300}; }},
      {"ES-5: its data channel is not mapped", [](Studio& s) { s.modules[1].dataChannels = {0, 8}; }},
  };
  for (const Case& c : onEs9) {
    Studio s = es9;
    c.mutate(s);
    CHECK(studioError(s) == c.text);
  }
  // Limits and the present devices' input range and data channels.
  Studio many = topologyA();
  many.modules.resize(1);
  for (int i = 0; i < 4; ++i) {
    StudioModule g = base(i == 0 ? "generic" : ("generic-" + std::to_string(i + 1)).c_str(), ModuleType::Generic, "G", {}, {});
    for (int k = 0; k < 32; ++k) g.outs.push_back(0);
    g.outVolts = 10.0;
    many.modules.push_back(g);
  }
  CHECK(studioError(many) == "at most 128 output ports");   // 8 + 4 x 32
  Studio a = topologyA();
  CHECK(studioError(a, {{"dev1", "ES8-UID", 16, 2, 0.0}}) == "");   // batch B: an input beyond the device is not delivered, not refused
  CHECK(studioError(es9, {{"dev1", "ES9-UID", 6, 14, 0.0}}).find("ES-9 out 1 is mapped to device output 9") == 0);
  es9.modules[0].outs = {1, 2, 3, 4, 5, 6, 0, 0};
  CHECK(studioError(es9, {{"dev1", "ES9-UID", 6, 14, 0.0}}) == "ES-5's data channel 7 is beyond the device's 6 outputs");
}
