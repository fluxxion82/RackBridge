#include "doctest/doctest.h"
#include "rackbridge/input_trim.h"
#include <cmath>
#include <limits>
#include <string>
#include <vector>
using namespace rackbridge;

namespace {
// An ES-8 input as the loopback sees it: sample = (volts - offset) / gain, plus a fixed error per point.
std::vector<TrimPoint> loop(double gain, double offset, std::vector<double> errorVolts = {}) {
  std::vector<TrimPoint> p;
  for (size_t i = 0; i < kTrimFitVolts.size(); ++i) {
    const double v = kTrimFitVolts[i];
    const double e = i < errorVolts.size() ? errorVolts[i] : 0.0;
    p.push_back(TrimPoint{v, (v + e - offset) / gain});
  }
  return p;
}
InputTrim trim(const std::string& uid, int input, double gain = 10.05, double offset = -0.012) {
  InputTrim t;
  t.deviceUid = uid;
  t.input = input;
  t.gain = gain;
  t.offset = offset;
  t.reference = "es8.out2";
  t.referenceScale = 1.004;
  t.referenceOffset = -0.0012;
  t.checkMv = {{0.4, -1.25}};
  t.date = "2026-10-30T12:00:00Z";
  return t;
}
}  // namespace

TEST_CASE("input trim: the fit recovers gain and offset; the checks measure the residual") {
  const std::vector<TrimPoint> p = loop(10.21, 0.034);
  InputTrimFit f;
  REQUIRE(fitInputTrim(p.data(), p.size(), f));
  CHECK(f.gain == doctest::Approx(10.21).epsilon(1e-12));
  CHECK(f.offset == doctest::Approx(0.034).epsilon(1e-12));
  // A check point read 3 mV high at +3 V: its residual is -3 mV (the fit says the sample means 3 mV less).
  const TrimPoint hi{3.0, (3.0 + 0.003 - 0.034) / 10.21};
  CHECK(trimResidual(f, hi) * 1000.0 == doctest::Approx(3.0));
  CHECK(std::fabs(trimResidual(f, TrimPoint{-3.0, (-3.0 - 0.034) / 10.21})) < 1e-12);
  CHECK(trimmedVolts(f, 0.1) == doctest::Approx(10.21 * 0.1 + 0.034));
  // Noise on the points averages out in the line; a bent input shows at the checks, not in the fit's refusal.
  const std::vector<TrimPoint> noisy = loop(9.8, -0.02, {0.0004, -0.0003, 0.0002, -0.0001, 0.0003});
  REQUIRE(fitInputTrim(noisy.data(), noisy.size(), f));
  CHECK(f.gain == doctest::Approx(9.8).epsilon(1e-4));
  CHECK(f.offset == doctest::Approx(-0.02).epsilon(0.05));
}

TEST_CASE("input trim: the fit refuses a flat or implausible line and bad input") {
  InputTrimFit f{12.0, 0.5};
  const std::vector<TrimPoint> flat = {{-4, 0.001}, {-2, 0.001}, {0, 0.001}, {2, 0.001}, {4, 0.001}};   // nothing patched
  CHECK_FALSE(fitInputTrim(flat.data(), flat.size(), f));
  const std::vector<TrimPoint> weak = loop(40.0, 0.0);   // a quarter of the signal: not the ES-8's 10 V/FS
  CHECK_FALSE(fitInputTrim(weak.data(), weak.size(), f));
  const std::vector<TrimPoint> inverted = loop(-10.0, 0.0);
  CHECK_FALSE(fitInputTrim(inverted.data(), inverted.size(), f));
  const std::vector<TrimPoint> shifted = loop(10.0, 1.5);   // 1.5 V off: beyond kMaxTrimOffset
  CHECK_FALSE(fitInputTrim(shifted.data(), shifted.size(), f));
  std::vector<TrimPoint> nan = loop(10.0, 0.0);
  nan[2].sample = std::numeric_limits<double>::quiet_NaN();
  CHECK_FALSE(fitInputTrim(nan.data(), nan.size(), f));
  CHECK_FALSE(fitInputTrim(nan.data(), 1, f));
  CHECK_FALSE(fitInputTrim(nullptr, 5, f));
  CHECK(f.gain == 12.0);   // untouched by every refusal
  CHECK(f.offset == 0.5);
}

TEST_CASE("input trim: an input port is read with its stored trim when it fits the port, else at its own volts (Decision 56)") {
  InputTrim t = trim("d", 1);   // gain 10.05
  AppliedInputTrim a = appliedInputTrim(10.0, &t);
  CHECK(a.trimmed);
  CHECK(a.gain == 10.05);
  CHECK(a.offset == -0.012);
  a = appliedInputTrim(10.0, nullptr);
  CHECK_FALSE(a.trimmed);
  CHECK(a.gain == kUntrimmedGain);   // an Expert Sleepers input: 10 V per full scale, as before
  CHECK(a.offset == 0.0);
  a = appliedInputTrim(4.0, &t);     // a 4 V generic input: 10.05 is beyond 2 x 4 V
  CHECK_FALSE(a.trimmed);
  CHECK(a.gain == 4.0);
  t.gain = 4.1;
  CHECK(appliedInputTrim(4.0, &t).trimmed);
  CHECK_FALSE(appliedInputTrim(10.0, &t).trimmed);   // below 10 / 2
}

TEST_CASE("input trim: window statistics add up; refusal names") {
  SampleStats a{100, 25.0, -0.1f, 0.6f, 0};
  SampleStats b{50, -5.0, -0.3f, 0.2f, 2};
  SampleStats w;
  w.add(a);
  CHECK(w.frames == 100);
  CHECK(w.min == -0.1f);
  w.add(b);
  w.add(SampleStats{});   // an empty cycle changes nothing
  CHECK(w.frames == 150);
  CHECK(w.sum == 20.0);
  CHECK(w.mean() == doctest::Approx(20.0 / 150.0));
  CHECK(w.min == -0.3f);
  CHECK(w.max == 0.6f);
  CHECK(w.clipped == 2);
  CHECK(SampleStats{}.mean() == 0.0);
  CHECK(std::string(trimRefusalName(TrimRefusal::CheckFailed)) == "checkFailed");
  CHECK(std::string(trimRefusalName(TrimRefusal::NoSignal)) == "noSignal");
  CHECK(std::string(trimRefusalName(TrimRefusal::None)).empty());
}

TEST_CASE("input trim: the ES-8 inputs' device channels map like the outputs") {
  StudioConfig c;
  CHECK(c.es8InDeviceChannels == std::array<int, 4>{{13, 14, 15, 16}});   // Clarett ADAT 1..4
  HardwareMap m = c.hardwareMap();
  CHECK(m.es8InChannel == std::array<int, 4>{{12, 13, 14, 15}});
  c.es8InDeviceChannels = {{0, 20, 65, -2}};
  m = c.hardwareMap();
  CHECK(m.es8InChannel == std::array<int, 4>{{-1, 19, -1, -1}});
  CHECK(HardwareMap{}.es8InChannel == std::array<int, 4>{{-1, -1, -1, -1}});
}

TEST_CASE("input trim: put, find and remove keep one trim per device and input") {
  StudioConfig c;
  CHECK(putInputTrim(c, trim("clarett", 1)));
  CHECK(putInputTrim(c, trim("clarett", 2, 9.9, 0.0)));
  CHECK(putInputTrim(c, trim("other", 1, 10.0, 0.1)));
  CHECK(putInputTrim(c, trim("clarett", 1, 10.3, 0.02)));   // replaces
  REQUIRE(c.inputTrims.size() == 3);
  REQUIRE(findInputTrim(c, "clarett", 1));
  CHECK(findInputTrim(c, "clarett", 1)->gain == 10.3);
  CHECK(findInputTrim(c, "clarett", 3) == nullptr);
  CHECK(findInputTrim(c, "", 1) == nullptr);
  CHECK_FALSE(putInputTrim(c, trim("", 1)));
  CHECK_FALSE(putInputTrim(c, trim("clarett", 5)));
  CHECK_FALSE(putInputTrim(c, trim("clarett", 1, 30.0, 0.0)));
  CHECK_FALSE(putInputTrim(c, trim("clarett", 1, 10.0, std::numeric_limits<double>::infinity())));
  CHECK(findInputTrim(c, "clarett", 1)->gain == 10.3);
  CHECK(removeInputTrim(c, "clarett", 1));
  CHECK_FALSE(removeInputTrim(c, "clarett", 1));
  CHECK(c.inputTrims.size() == 2);
}

TEST_CASE("input trim: config.json round-trips the input map and the trims") {
  StudioConfig c;
  c.es8InDeviceChannels = {{13, 14, 0, 16}};
  REQUIRE(putInputTrim(c, trim("AppleUSBAudioEngine:Focusrite:Clarett", 1)));
  REQUIRE(putInputTrim(c, trim("AppleUSBAudioEngine:Focusrite:Clarett", 4, 9.97, 0.002)));
  std::string err;
  const auto back = studioConfigFromJson(toJson(c), err);
  REQUIRE(back);
  CHECK(back->es8InDeviceChannels == c.es8InDeviceChannels);
  REQUIRE(back->inputTrims.size() == 2);
  const InputTrim& t = back->inputTrims[0];
  CHECK(t.deviceUid == "AppleUSBAudioEngine:Focusrite:Clarett");
  CHECK(t.input == 1);
  CHECK(t.gain == 10.05);
  CHECK(t.offset == -0.012);
  CHECK(t.reference == "es8.out2");
  CHECK(t.referenceScale == 1.004);
  CHECK(t.referenceOffset == -0.0012);
  CHECK(t.checkMv == std::array<double, 2>{{0.4, -1.25}});
  CHECK(t.date == "2026-10-30T12:00:00Z");
  CHECK(back->inputTrims[1].input == 4);
  // An older file without the keys: the Clarett map and no trims.
  const auto old = studioConfigFromJson(R"({"version":2,"deviceName":"Clarett"})", err);
  REQUIRE(old);
  CHECK(old->es8InDeviceChannels == std::array<int, 4>{{13, 14, 15, 16}});
  CHECK(old->inputTrims.empty());
}

TEST_CASE("input trim: unusable stored entries are skipped, never repaired; the first of a pair wins") {
  std::string err;
  const auto c = studioConfigFromJson(R"({"es8InDeviceChannels":[13,"x",99,0],"inputTrims":[
      {"deviceUid":"d","input":1,"gain":10.1,"offset":0.01,"checkMv":[1,"x"],"referenceScale":7},
      {"deviceUid":"d","input":1,"gain":9.0,"offset":0.0},
      {"deviceUid":"d","input":2,"gain":10.0},
      {"deviceUid":"","input":3,"gain":10.0,"offset":0.0},
      {"deviceUid":"d","input":5,"gain":10.0,"offset":0.0},
      {"deviceUid":"d","input":3,"gain":25.0,"offset":0.0},
      {"deviceUid":"d","input":4,"gain":10.0,"offset":2.0},
      "nonsense", 7]})", err);
  REQUIRE(c);
  CHECK(c->es8InDeviceChannels == std::array<int, 4>{{13, 14, 15, 0}});   // a bad entry keeps its default
  REQUIRE(c->inputTrims.size() == 1);
  CHECK(c->inputTrims[0].gain == 10.1);
  CHECK(c->inputTrims[0].checkMv == std::array<double, 2>{{1.0, 0.0}});
  CHECK(c->inputTrims[0].referenceScale == StudioConfig::kMaxScale);   // clamped like the output trims
  const auto notArray = studioConfigFromJson(R"({"inputTrims":{"deviceUid":"d"}})", err);
  REQUIRE(notArray);
  CHECK(notArray->inputTrims.empty());
}

TEST_CASE("input trim: an unmapped input channel round-trips as 0, whatever the config held") {
  StudioConfig c;
  c.es8InDeviceChannels = {{-2, 65, 0, 16}};   // none but the last is a device input
  std::string err;
  const auto back = studioConfigFromJson(toJson(c), err);
  REQUIRE(back);
  CHECK(back->es8InDeviceChannels == std::array<int, 4>{{0, 0, 0, 16}});
  CHECK(back->hardwareMap().es8InChannel == c.hardwareMap().es8InChannel);
}

TEST_CASE("input trim: a stored check residual is bounded as the writer bounds it") {
  std::string err;
  const auto c = studioConfigFromJson(R"({"inputTrims":[
      {"deviceUid":"d","input":1,"gain":10.0,"offset":0.0,"checkMv":[1e300,-1e9]}]})", err);
  REQUIRE(c);
  REQUIRE(c->inputTrims.size() == 1);
  CHECK(c->inputTrims[0].checkMv == std::array<double, 2>{{1e6, -1e6}});
  const auto again = studioConfigFromJson(toJson(*c), err);
  REQUIRE(again);
  REQUIRE(again->inputTrims.size() == 1);
  CHECK(again->inputTrims[0].checkMv == c->inputTrims[0].checkMv);
}

TEST_CASE("input trim: toJson skips a trim a reader would refuse") {
  StudioConfig c;
  REQUIRE(putInputTrim(c, trim("d", 1)));
  InputTrim bad = trim("d", 2);
  bad.gain = 30.0;                       // outside 5..20 V/FS: putInputTrim refuses it, so it goes in by hand
  c.inputTrims.push_back(bad);
  InputTrim nan = trim("d", 3);
  nan.offset = std::numeric_limits<double>::quiet_NaN();
  c.inputTrims.push_back(nan);
  const std::string text = toJson(c);
  CHECK(text.find("\"input\":2") == std::string::npos);
  CHECK(text.find("\"input\":3") == std::string::npos);
  std::string err;
  const auto back = studioConfigFromJson(text, err);
  REQUIRE(back);
  REQUIRE(back->inputTrims.size() == 1);
  CHECK(back->inputTrims[0].input == 1);
}

TEST_CASE("input trim (M7 Task 17a): the levels scale to the narrower port; the fit is bounded by the input's volts") {
  // Decision 56: two Expert Sleepers ports keep today's levels; a 5 V input (or reference) halves them.
  CHECK(trimLevelScale(10.0, 10.0) == 1.0);
  CHECK(trimLevelScale(5.0, 10.0) == 0.5);
  CHECK(trimLevelScale(10.0, 5.0) == 0.5);
  CHECK(trimLevelScale(20.0, 20.0) == 1.0);   // never above today's levels
  // A 5 V input read through scaled points: gain 5.02 recovered, accepted at voltsFs 5 (2.5..10) and at 10 (5..20).
  const double scale = trimLevelScale(5.0, 10.0);
  std::vector<TrimPoint> p;
  for (const double v : kTrimFitVolts) p.push_back(TrimPoint{v * scale, (v * scale - 0.01) / 5.02});
  InputTrimFit f;
  REQUIRE(fitInputTrim(p.data(), p.size(), f, 5.0));
  CHECK(f.gain == doctest::Approx(5.02).epsilon(1e-12));
  CHECK(f.offset == doctest::Approx(0.01).epsilon(1e-9));
  InputTrimFit g;
  CHECK(fitInputTrim(p.data(), p.size(), g, 10.0));   // 5.02 lies within 10 / 2 .. 10 x 2 (Codex item 80)
  CHECK(fitInputTrim(p.data(), p.size(), g));         // the default is an Expert Sleepers input's (kUntrimmedGain)
  // A 4 V input recovering 4.02: accepted at voltsFs 4, refused at 10 (below 10 / 2).
  std::vector<TrimPoint> q;
  for (const double v : kTrimFitVolts) q.push_back(TrimPoint{v * trimLevelScale(4.0, 10.0), v * trimLevelScale(4.0, 10.0) / 4.02});
  InputTrimFit h;
  REQUIRE(fitInputTrim(q.data(), q.size(), h, 4.0));
  CHECK(h.gain == doctest::Approx(4.02).epsilon(1e-12));
  InputTrimFit k{7.0, 0.1};
  CHECK_FALSE(fitInputTrim(q.data(), q.size(), k, 10.0));
  CHECK(k.gain == 7.0);   // untouched
}
