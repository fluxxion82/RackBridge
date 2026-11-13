#include "doctest/doctest.h"
#include "rackbridge/es5.h"
#include "rackbridge/esx8cv.h"
#include "rackbridge/renderer.h"
#include "rackbridge/studio_table.h"
#include <algorithm>
#include <cmath>
#include <random>
#include <vector>
using namespace rackbridge;

namespace {

// Expert Sleepers' esx8cvencoder~ (MIT, (c) 2014 Expert Sleepers Ltd), its perform loop without "SMUX proof", for one
// sample: the golden reference the multiplexer must match byte for byte.
struct Reference {
  int phase{0};
  uint32_t value{0};
  uint8_t step(const double (&values)[8]) {
    phase = phase & ~1;
    const int state = (phase >> 1) & 3;
    const int dac = (phase >> 3) & 7;
    if (state == 0) value = 2048 + uint32_t(int32_t(std::max(-2048.0, std::min(2047.0, values[dac]))));
    phase += 2;
    if ((phase & 7) == 6) phase += 2;
    phase = phase & 63;
    const uint32_t out = state == 0 ? (0x80 | (value & 0x1f))
                       : state == 1 ? ((value >> 5) & 0x1f)
                                    : (((dac > 3) ? 0x40u : 0x20u) | (value >> 10) | (uint32_t(dac & 3) << 2));
    return uint8_t(out);
  }
};

// The DAC and code three bytes of one group carry (the inverse of cv12Byte).
struct Group { int dac; int code; };
Group decode(uint8_t b0, uint8_t b1, uint8_t b2) {
  return Group{((b2 >> 2) & 3) + ((b2 & 0x40) ? 4 : 0), (b0 & 0x1f) | ((b1 & 0x1f) << 5) | ((b2 & 3) << 10)};
}
uint8_t header3(float leftWord) { return uint8_t(int32_t(std::lround(double(leftWord) * es5::kScale)) & 0xff); }

// An ES-8 (outs 1..8) with its ES-5 on pair 4 and an ESX-8CV (calibrated) on header 3: the left word's low byte.
struct Rig {
  Studio studio;
  StudioTable table;
  Renderer r;
  int frames;
  std::vector<std::vector<float>> data;
  std::vector<float*> ptrs;
  explicit Rig(int bufferFrames = 24, double scale = 1.0, CvRange range = CvRange::Calibrated)
      : frames(bufferFrames), data(16, std::vector<float>(size_t(bufferFrames), 0.f)) {
    studio.devices.push_back({"dev1", "ES8-UID", "ES-8"});
    studio.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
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
    StudioModule cv;
    cv.id = "esx8cv";
    cv.type = ModuleType::Esx8Cv;
    cv.label = "ESX-8CV";
    cv.host = "es5";
    cv.header = 3;
    cv.range = range;
    studio.modules = {es8, es5, cv};
    REQUIRE(studioError(studio) == "");
    table = StudioTable(studio);
    DeviceOutputTable t;
    OutputTrims trims;
    if (scale != 1.0) trims["esx8cv.out2"] = OutputTrim{scale, 0.0};
    REQUIRE(deviceOutputTable(studio, table, "dev1", trims, t) == "");
    r.setSampleRate(48000.0);
    r.setOutputTable(t);
    for (auto& v : data) ptrs.push_back(v.data());
  }
  PortId port(const char* name) const { return PortId(table.outputOrdinal(name)); }
  void gate(const char* name, bool on, uint32_t id = 1) {
    Command c;
    c.type = CommandType::SetGate;
    c.port = port(name);
    c.value = on ? 1.f : 0.f;
    c.instanceId = id;
    r.applyNow(c);
  }
  void cv(const char* name, float fraction, uint32_t id = 1) {
    Command c;
    c.type = CommandType::SetCv;
    c.port = port(name);
    c.value = fraction;
    c.instanceId = id;
    r.applyNow(c);
  }
  // Renders `n` frames in buffers of `frames`; returns the header-3 bytes and whether each buffer said "all zeros".
  std::vector<uint8_t> run(int n, std::vector<bool>* silent = nullptr) {
    std::vector<uint8_t> bytes;
    int64_t start = 0;
    while (n > 0) {
      const int k = std::min(n, frames);
      const bool s = r.render(start, k, ptrs.data(), 16);
      if (silent) silent->push_back(s);
      for (int f = 0; f < k; ++f) bytes.push_back(header3(data[6][size_t(f)]));
      start += k;
      n -= k;
    }
    return bytes;
  }
};

// The codes of the complete groups in a byte stream that starts at a round boundary.
std::vector<Group> groups(const std::vector<uint8_t>& b, size_t from = 0) {
  std::vector<Group> g;
  for (size_t i = from; i + 2 < b.size(); i += 3) g.push_back(decode(b[i], b[i + 1], b[i + 2]));
  return g;
}

}  // namespace

TEST_CASE("ESX-8CV: the multiplexer matches Expert Sleepers' encoder byte for byte (golden sequence)") {
  Reference ref;
  Cv12Mux mux;
  mux.reset();
  std::mt19937 rng(7);
  std::uniform_int_distribution<int> code(0, 4095), hold(1, 9);
  double values[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  int until = 0;
  for (int n = 0; n < 5000; ++n) {
    if (n >= until) {   // the inputs change at random frames, mid-group included
      for (int d = 0; d < 8; ++d) {
        const int c = code(rng);
        values[d] = double(c - 2048);
        mux.setCode(d, uint16_t(c));
      }
      until = n + hold(rng);
    }
    REQUIRE(mux.step() == ref.step(values));
  }
}

TEST_CASE("ESX-8CV: codes from volts, and the bytes of one group") {
  CHECK(cv12Code(0.0, kCv12CalibratedVolts) == 2048);
  CHECK(cv12Code(1.0, kCv12CalibratedVolts) == 2432);   // 384 steps of 2.6 mV
  CHECK(cv12Code(16.0 / 3.0, kCv12CalibratedVolts) == 4095);
  CHECK(cv12Code(-16.0 / 3.0, kCv12CalibratedVolts) == 0);
  CHECK(cv12Code(-9.3, kCv12WideVolts) == 0);
  CHECK(cv12Code(std::nan(""), kCv12WideVolts) == 2048);
  const Group g = decode(cv12Byte(6, 0, 2432), cv12Byte(6, 1, 2432), cv12Byte(6, 2, 2432));
  CHECK(g.dac == 6);
  CHECK(g.code == 2432);
}

TEST_CASE("ESX-8CV in the renderer: each output's level becomes its DAC's code, through its trim") {
  Rig g(24, 1.05);
  g.cv("esx8cv.out1", 0.1f);        // 1 V
  g.cv("esx8cv.out2", -0.2f);       // -2 V through a 1.05 trim: -2.1 V
  const std::vector<Group> gs = groups(g.run(48), 24);   // the second round: every code latched after the commands
  REQUIRE(gs.size() == 8);
  for (int d = 0; d < 8; ++d) CHECK(gs[size_t(d)].dac == d);
  CHECK(gs[0].code == 2432);
  CHECK(gs[1].code == cv12Code(-2.1, kCv12CalibratedVolts));
  for (int d = 2; d < 8; ++d) CHECK(gs[size_t(d)].code == 2048);   // never zero bytes: 0 V
}

TEST_CASE("ESX-8CV silence (design §7.3): suspension holds, removal sends 2048, the shutdown flushes before 'all zeros'") {
  Rig g(16);                        // buffers shorter than one round
  g.cv("esx8cv.out3", 0.25f, 1);    // instance 1: 2.5 V
  g.cv("esx8cv.out4", 0.1f, 2);     // instance 2: 1 V
  g.run(48);
  g.r.silenceInstance(1);           // an export or a bypass: its CVs hold
  std::vector<Group> gs = groups(g.run(48), 0);
  CHECK(gs[2].code == cv12Code(2.5, kCv12CalibratedVolts));
  g.r.dropInstance(1);              // removal: its outputs go to 0 V at once, the other owner's stay
  gs = groups(g.run(48), 0);
  CHECK(gs[2].code == 2048);
  CHECK(gs[3].code == 2432);
  // The engine's stop: every DAC gets 2048 for the round in progress and two complete rounds; render() says "all zeros"
  // only for a buffer that carried none of it.
  g.run(10);                        // the round is mid-way (position 10 of 24): 14 frames to its end, then 48
  g.r.setSilenced(true);
  std::vector<bool> silent;
  const std::vector<uint8_t> flush = g.run(14 + 48 + 16, &silent);
  REQUIRE(silent.size() == 5);
  CHECK(silent == std::vector<bool>{false, false, false, false, true});   // 62 flush frames span four 16-frame buffers
  const std::vector<Group> last = groups(flush, 14);                        // the two rounds after the one in progress
  REQUIRE(last.size() >= 16);
  for (size_t i = 0; i < 16; ++i) CHECK(last[i].code == 2048);
  for (size_t f = 62; f < flush.size(); ++f) CHECK(flush[f] == 0);          // then digital silence
  CHECK(g.data[6][15] == 0.f);
  // A studio without an ESX-8CV silences at once, as before.
  Rig plain(16);
  plain.studio.modules.pop_back();
  plain.table = StudioTable(plain.studio);
  DeviceOutputTable t;
  REQUIRE(deviceOutputTable(plain.studio, plain.table, "dev1", {}, t) == "");
  plain.r.setOutputTable(t);
  plain.r.setSilenced(true);
  silent.clear();
  plain.run(16, &silent);
  CHECK(silent == std::vector<bool>{true});
}

TEST_CASE("ESX-8CV outputs take routes (review round 1): a Mixer slot and a modulated CV slot, decoded from the bytes") {
  // The same bank drives an ES-8 level output and an ESX-8CV output from the same inputs: each DAC's code is the code of
  // the volts the level output carries (the routed value through the trim, before the conversion).
  Rig g(64);
  const int out3 = g.table.outputOrdinal("es8.out3"), out4 = g.table.outputOrdinal("es8.out4");
  const int cv1 = g.table.outputOrdinal("esx8cv.out1"), cv2 = g.table.outputOrdinal("esx8cv.out2");
  g.cv("es8.out4", 0.1f);       // the CV slots' own levels: 1 V
  g.cv("esx8cv.out2", 0.1f);
  RouteBank b;
  b.mixerOutput[0] = int16_t(out3);
  b.mixerOutput[1] = int16_t(cv1);
  b.cv[0].out = int16_t(out4);
  b.cv[1].out = int16_t(cv2);
  const auto route = [](uint16_t id, RouteDest d, uint8_t index, uint8_t source, float amount) {
    Route r;
    r.id = id;
    r.dest = d;
    r.index = index;
    r.source = source;
    r.amount = amount;
    return r;
  };
  b.routes[0] = route(1, RouteDest::Mixer, 1, 1, 1.f);
  b.routes[1] = route(2, RouteDest::Mixer, 2, 1, 1.f);
  b.routes[2] = route(3, RouteDest::CvLevel, 1, 2, 0.5f);
  b.routes[3] = route(4, RouteDest::CvLevel, 2, 2, 0.5f);
  b.count = 4;
  REQUIRE(normaliseBank(b) == 0);
  g.r.setRoutes(1, &b);
  std::vector<float> in1(64, 2.0f), in2(64, -1.0f);
  RouteInputs ri;
  ri.volts[0] = in1.data();
  ri.volts[1] = in2.data();
  ri.valid = 0b11;
  std::vector<uint8_t> bytes;
  for (int64_t s = 0; s < 64 * 24; s += 64) {   // 1536 frames: the 10 ms fades are over, then whole rounds
    g.r.render(s, 64, g.ptrs.data(), 16, ri);
    for (int f = 0; f < 64; ++f) bytes.push_back(header3(g.data[6][size_t(f)]));
  }
  const double mixVolts = double(g.data[2][63]) / kFsPerVolt, cvVolts = double(g.data[3][63]) / kFsPerVolt;
  CHECK(mixVolts == doctest::Approx(2.0));
  CHECK(cvVolts != doctest::Approx(1.0));   // the route moved the CV slot's level
  const std::vector<Group> gs = groups(std::vector<uint8_t>(bytes.end() - 24, bytes.end()));   // the last round
  REQUIRE(gs.size() == 8);
  CHECK(gs[0].code == cv12Code(mixVolts, kCv12CalibratedVolts));
  CHECK(gs[1].code == cv12Code(cvVolts, kCv12CalibratedVolts));
  CHECK(gs[0].code != 2048);
  CHECK(g.r.outputVolts()[size_t(cv1)] != g.r.outputVolts()[size_t(cv1)]);   // NaN: Cv12 ports report no volts
}


TEST_CASE("ESX-8CV review fixes: the wide range is carried from the module to the code; gates at 5 V (Opus Tasks 7-9 #8)") {
  for (const CvRange range : {CvRange::Calibrated, CvRange::Wide}) {
    Rig g(24, 1.0, range);
    g.cv("esx8cv.out1", 0.1f);       // 1 V
    g.gate("esx8cv.out3", true);     // a gate on a Cv12 output: 5 V
    const std::vector<Group> gs = groups(g.run(48), 24);
    REQUIRE(gs.size() == 8);
    const double volts = range == CvRange::Wide ? kCv12WideVolts : kCv12CalibratedVolts;
    CHECK(gs[0].code == cv12Code(1.0, volts));
    CHECK(gs[2].code == (range == CvRange::Wide ? 3149 : 3968));
    CHECK(gs[2].code == cv12Code(5.0, volts));
  }
}
