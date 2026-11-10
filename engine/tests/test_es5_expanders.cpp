#include "doctest/doctest.h"
#include "rackbridge/es5.h"
#include "rackbridge/renderer.h"
#include "rackbridge/studio_table.h"
#include <vector>
using namespace rackbridge;

namespace {
constexpr int kChans = 16;
// The ES-8 on USB outs 1..8 with its ES-5 on pair 4 (outs 7/8) and two ESX-8GTs: header 2 (the left word) and header 5
// (the right word: ES-8 out 8 becomes the ES-5's too).
Studio expanders() {
  Studio s;
  s.devices.push_back({"dev1", "ES8-UID", "ES-8"});
  s.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  StudioModule es8;
  es8.id = "es8";
  es8.label = "ES-8";
  es8.device = "dev1";
  es8.outs = {1, 2, 3, 4, 5, 6, 7, 8};
  es8.ins = {1, 2, 3, 4};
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
  StudioModule gt2 = gt;
  gt2.id = "esx8gt-2";
  gt2.label = "ESX-8GT 2";
  gt2.header = 5;
  s.modules = {es8, es5, gt, gt2};
  REQUIRE(studioError(s) == "");
  return s;
}
struct Rig {
  Studio studio = expanders();
  StudioTable table{studio};
  Renderer r;
  std::vector<std::vector<float>> data = std::vector<std::vector<float>>(kChans, std::vector<float>(32, 42.f));
  std::vector<float*> ptrs;
  Rig() {
    DeviceOutputTable t;
    REQUIRE(deviceOutputTable(studio, table, "dev1", {}, t) == "");
    r.setSampleRate(48000.0);
    r.setOutputTable(t);
    for (auto& v : data) ptrs.push_back(v.data());
  }
  PortId port(const char* name) const { return PortId(table.outputOrdinal(name)); }
  void gate(const char* name, bool on) {
    Command c;
    c.type = CommandType::SetGate;
    c.port = port(name);
    c.value = on ? 1.f : 0.f;
    c.instanceId = 1;
    r.applyNow(c);
  }
  void render() { r.render(0, 32, ptrs.data(), kChans); }
};
}  // namespace

TEST_CASE("ES-5 (design §7.2): six header bytes, the left word always, the right word while a header 4-6 is in use") {
  Rig g;
  CHECK(g.table.outputs()[7].reserved == kEs5DataReason);   // ES-8 out 8: the right word's
  g.gate("es5.gate1", true);         // header 1 bit 0
  g.gate("esx8gt.gate3", true);      // header 2 bit 2
  g.gate("esx8gt-2.gate8", true);    // header 5 bit 7
  g.render();
  for (int f = 0; f < 32; ++f) {
    CHECK(g.data[6][size_t(f)] == es5::leftWord(0b0000'0001, 0b0000'0100, 0));
    CHECK(g.data[7][size_t(f)] == es5::rightWord(0, 0b1000'0000, 0));
  }
  CHECK(g.data[8][0] == 0.f);        // a channel nobody owns
  g.gate("esx8gt.gate3", false);
  g.gate("esx8gt-2.gate1", true);
  g.render();
  CHECK(g.data[6][31] == es5::leftWord(0b0000'0001, 0, 0));
  CHECK(g.data[7][31] == es5::rightWord(0, 0b1000'0001, 0));
  // The words are bit-exact 24-bit samples: header n's byte comes back from the float as written.
  const auto bytes = [](float v) {
    const int32_t w = int32_t(std::lround(double(v) * es5::kScale)) & 0xffffff;
    return std::array<int, 3>{{(w >> 16) & 0xff, (w >> 8) & 0xff, w & 0xff}};
  };
  CHECK(bytes(g.data[6][0]) == std::array<int, 3>{{1, 0, 0}});
  CHECK(bytes(g.data[7][0]) == std::array<int, 3>{{0, 0x81, 0}});
}

TEST_CASE("ES-5: a level on the right word's output is never written; without headers 4-6 out 8 is a level again") {
  Rig g;
  Command c;
  c.type = CommandType::SetCv;
  c.port = g.port("es8.out8");
  c.value = 0.5f;
  c.instanceId = 1;
  g.r.applyNow(c);
  g.render();
  CHECK(g.data[7][0] == es5::rightWord(0, 0, 0));   // the encoder's, not 0.5
  Studio s = expanders();
  s.modules.pop_back();   // no expander on 4-6
  const StudioTable t(s);
  DeviceOutputTable d;
  REQUIRE(deviceOutputTable(s, t, "dev1", {}, d) == "");
  Renderer r;
  r.setSampleRate(48000.0);
  r.setOutputTable(d);
  std::vector<std::vector<float>> data(kChans, std::vector<float>(8, 42.f));
  std::vector<float*> ptrs;
  for (auto& v : data) ptrs.push_back(v.data());
  c.port = PortId(t.outputOrdinal("es8.out8"));
  r.applyNow(c);
  r.render(0, 8, ptrs.data(), kChans);
  CHECK(data[7][0] == 0.5f);
}


TEST_CASE("ES-5 review fixes: headers 3, 4 and 6 carry their bytes; an ES-5 on an ES-3 (Opus Tasks 7-9 #9)") {
  Studio s = expanders();
  s.modules[2].header = 3;           // esx8gt: the left word's low byte
  s.modules[3].header = 6;           // esx8gt-2: the right word's low byte
  StudioModule gt3 = s.modules[2];
  gt3.id = "esx8gt-3";
  gt3.label = "ESX-8GT 3";
  gt3.header = 4;                    // the right word's high byte
  s.modules.push_back(gt3);
  REQUIRE(studioError(s) == "");
  const StudioTable table(s);
  DeviceOutputTable t;
  REQUIRE(deviceOutputTable(s, table, "dev1", {}, t) == "");
  Renderer r;
  r.setSampleRate(48000.0);
  r.setOutputTable(t);
  std::vector<std::vector<float>> data(kChans, std::vector<float>(32, 0.f));
  std::vector<float*> ptrs;
  for (auto& v : data) ptrs.push_back(v.data());
  const auto gate = [&](const char* name) {
    Command c;
    c.type = CommandType::SetGate;
    c.port = PortId(table.outputOrdinal(name));
    c.value = 1.f;
    c.instanceId = 1;
    r.applyNow(c);
  };
  gate("esx8gt.gate1");    // header 3 bit 0
  gate("esx8gt-3.gate2");  // header 4 bit 1
  gate("esx8gt-2.gate8");  // header 6 bit 7
  r.render(0, 32, ptrs.data(), kChans);
  CHECK(data[6][0] == es5::leftWord(0, 0, 0b0000'0001));
  CHECK(data[7][0] == es5::rightWord(0b0000'0010, 0, 0b1000'0000));
  // An ES-5 on an ES-3's pair 4: its data on the ES-3's outs 7/8, the right one only with a header 4-6 in use.
  Studio e3 = expanders();
  StudioModule es3 = e3.modules[0];
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.outs = {9, 10, 11, 12, 13, 14, 15, 16};
  es3.ins.clear();
  e3.modules.insert(e3.modules.begin() + 1, es3);
  e3.modules[2].host = "es3";        // the ES-5
  REQUIRE(studioError(e3) == "");
  DeviceOutputTable t3;
  REQUIRE(deviceOutputTable(e3, StudioTable(e3), "dev1", {}, t3) == "");
  REQUIRE(t3.es5Count == 1);
  CHECK(t3.es5[0].left == 14);       // ES-3 out 7: device channel 15
  CHECK(t3.es5[0].rightUsed);        // esx8gt-2 on header 5
  CHECK(t3.es5[0].right == 15);
}
