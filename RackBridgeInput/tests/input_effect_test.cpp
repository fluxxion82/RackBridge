#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "input_effect_core.h"

#include <array>
#include <atomic>
#include <thread>

using namespace rackbridge;
using namespace rackbridge::input;

namespace {
InputTrim trim(const char* uid, int input, double gain, double offset)
{
  InputTrim t;
  t.deviceUid = uid;
  t.input = input;
  t.gain = gain;
  t.offset = offset;
  t.reference = "es8.out2";
  t.date = "2026-10-30T09:05:00";
  return t;
}
}  // namespace

TEST_CASE("input effect: config.json is where the bridge keeps it") {
  CHECK(configPath("/tmp/rb", "/Users/x") == "/tmp/rb/config.json");
  CHECK(configPath("", "/Users/x") == "/Users/x/Library/Application Support/RackBridge/config.json");
  CHECK(configPath(nullptr, nullptr).empty());
}

TEST_CASE("input effect: the device rule is the bridge's") {
  const std::vector<std::string> names = {"MacBook Pro Speakers", "Clarett 8Pre USB", "Clarett 8Pre"};
  CHECK(matchDevice(names, "clarett 8pre") == 2);   // exact (case-insensitive) first
  CHECK(matchDevice(names, "Clarett") == 1);        // else the first containing it
  CHECK(matchDevice(names, "ES-8") == -1);
}

TEST_CASE("input effect: the trim an input gets") {
  StudioConfig c;
  CHECK_FALSE(pickTrim(c, 1, "").trimmed);
  CHECK(pickTrim(c, 1, "").gain == kUntrimmedGain);
  c.inputTrims = {trim("Clarett:uid", 1, 10.4, -0.012), trim("Other:uid", 1, 9.9, 0.0), trim("Other:uid", 3, 10.1, 0.02)};
  Pick p = pickTrim(c, 1, "Clarett:uid");
  CHECK(p.trimmed);
  CHECK(p.gain == 10.4);
  CHECK(p.offset == -0.012);
  CHECK_FALSE(p.otherDevice);
  CHECK_FALSE(pickTrim(c, 1, "").trimmed);     // two devices' trims and no UID: neither
  p = pickTrim(c, 3, "Clarett:uid");           // the only trim of input 3 is another device's
  CHECK(p.trimmed);
  CHECK(p.otherDevice);
  p = pickTrim(c, 3, "");                      // RACKBRIDGE_NO_DEVICE: the only one, nothing to compare
  CHECK(p.trimmed);
  CHECK_FALSE(p.otherDevice);
  CHECK_FALSE(pickTrim(c, 2, "Clarett:uid").trimmed);
}

TEST_CASE("input effect: the device identity is resolved again at every poll, not only when config.json changes") {
  // Two interfaces named "Clarett": A's and B's trims of input 1. The config stays the same throughout.
  TrimChoice t;
  t.config.deviceName = "Clarett";
  t.config.inputTrims = {trim("A:uid", 1, 10.4, -0.012), trim("B:uid", 1, 9.6, 0.004)};
  std::string present;   // the UID the fake CoreAudio resolves "Clarett" to
  std::vector<std::string> asked;
  const auto lookup = [&](const std::string& name) {
    asked.push_back(name);
    return present;
  };
  CHECK(t.refresh(lookup, true));   // the first read: no device yet, two trims, neither picked
  CHECK_FALSE(t.picks[0].trimmed);
  CHECK(asked.back() == "Clarett");
  CHECK_FALSE(t.refresh(lookup, false));   // nothing changed: nothing to republish
  present = "A:uid";                       // the device appears later
  CHECK(t.refresh(lookup, false));
  CHECK(t.deviceUid == "A:uid");
  CHECK(t.picks[0].gain == 10.4);
  CHECK_FALSE(t.refresh(lookup, false));
  present = "B:uid";                       // A swapped for B, same name, config.json untouched
  CHECK(t.refresh(lookup, false));
  CHECK(t.picks[0].gain == 9.6);
  CHECK(t.picks[0].offset == 0.004);
  CHECK_FALSE(t.picks[0].otherDevice);
  present.clear();                         // B unplugged: back to neither
  CHECK(t.refresh(lookup, false));
  CHECK_FALSE(t.picks[0].trimmed);
  CHECK(t.picks[0].gain == kUntrimmedGain);
  CHECK(t.refresh(lookup, true));          // a config change picks again even with the same UID
}

TEST_CASE("input effect: a block becomes volts / 10 and its facts") {
  std::array<double, 4> in0{0.25, -0.1, 0.0, 0.5};
  std::array<double, 4> outL{}, outR{};
  double* outs[] = {outL.data(), outR.data()};
  BlockFacts f;
  processBlock(in0.data(), nullptr, outs, 2, 4, 10.4, -0.012, f);
  CHECK(outL[0] == doctest::Approx((10.4 * 0.25 - 0.012) / 10.0));
  CHECK(outR[3] == doctest::Approx((10.4 * 0.5 - 0.012) / 10.0));
  CHECK(f.peakVolts == doctest::Approx(5.188));
  CHECK(f.frames == 4);
  CHECK(f.sumVolts / f.frames == doctest::Approx((10.4 * 0.65 - 4 * 0.012) / 4));
  CHECK(warningText(f).empty());
  // Untrimmed: the raw sample, 10 V per full scale: volts / 10 is the sample itself.
  BlockFacts raw;
  processBlock(in0.data(), in0.data(), outs, 1, 4, kUntrimmedGain, 0.0, raw);
  CHECK(outL[1] == doctest::Approx(-0.1));
  CHECK_FALSE(raw.channelsDiffer);   // a mono input twice
  std::array<double, 4> in1{0.25, 0.3, 0.0, 0.5};
  BlockFacts stereo;
  processBlock(in0.data(), in1.data(), outs, 2, 4, 10.0, 0.0, stereo);
  CHECK(stereo.channelsDiffer);
  CHECK(warningText(stereo) == "The two channels differ: give the track one mono input (13-16)");
  std::array<double, 2> hot{0.9995, 0.2};
  BlockFacts clip;
  processBlock(hot.data(), nullptr, outs, 1, 2, 10.0, 0.0, clip);
  CHECK(clip.clipped);
  CHECK(warningText(clip) == "The input reaches full scale: is there gain before this effect?");
  std::array<double, 1> big{0.9};
  BlockFacts range;
  processBlock(big.data(), nullptr, outs, 1, 1, 12.0, 0.0, range);
  CHECK(range.outOfRange);
  CHECK(warningText(range) == "Beyond the ES-8's range: is there gain before this effect?");
  BlockFacts none;
  processBlock(nullptr, nullptr, outs, 2, 2, 10.0, 0.5, none);   // no input connected: the offset alone
  CHECK(outL[0] == doctest::Approx(0.05));
}

TEST_CASE("input effect: in place (outputs aliasing the inputs), a mono input twice is not a stereo pair") {
  // A host may hand the same buffers in and out. Both channels of a frame are read before either is written, so the
  // left output (the trimmed volts / 10) is never compared with the right input.
  std::array<double, 4> left{0.25, -0.1, 0.0, 0.5}, right = left;
  double* io[] = {left.data(), right.data()};
  BlockFacts f;
  processBlock(left.data(), right.data(), io, 2, 4, 10.4, -0.012, f);
  CHECK_FALSE(f.channelsDiffer);
  CHECK(warningText(f).empty());
  CHECK(left[0] == doctest::Approx((10.4 * 0.25 - 0.012) / 10.0));
  CHECK(right[0] == doctest::Approx((10.4 * 0.25 - 0.012) / 10.0));
  CHECK(right[3] == doctest::Approx((10.4 * 0.5 - 0.012) / 10.0));
  // A real stereo pair in place still warns.
  std::array<double, 2> l2{0.25, 0.3}, r2{0.25, 0.1};
  double* io2[] = {l2.data(), r2.data()};
  BlockFacts stereo;
  processBlock(l2.data(), r2.data(), io2, 2, 2, 10.4, -0.012, stereo);
  CHECK(stereo.channelsDiffer);
}

TEST_CASE("input effect: a trim's gain and offset are published and read as one pair") {
  TrimCell cell;
  double g = 0.0, o = 0.0;
  cell.load(g, o);
  CHECK(g == kUntrimmedGain);
  CHECK(o == 0.0);
  cell.store(10.5, -0.1);
  cell.load(g, o);
  CHECK(g == double(10.5f));
  CHECK(o == double(-0.1f));
  cell.store(std::nan(""), 0.2);   // not finite: untrimmed
  cell.load(g, o);
  CHECK(g == kUntrimmedGain);
  CHECK(o == 0.0);
  // One writer alternates between two deliberately distinct pairs (a config refresh racing the render thread); every
  // read is exactly one of them, never one's gain with the other's offset.
  const double ga = 10.25, oa = -0.5, gb = 9.75, ob = 0.375;   // exact in float
  cell.store(ga, oa);
  std::atomic<bool> stop{false};
  std::thread writer([&] {
    for (int i = 0; i < 200000; ++i)
      cell.store(i % 2 ? gb : ga, i % 2 ? ob : oa);
    stop.store(true);
  });
  long mixed = 0, reads = 0;
  while (!stop.load())
  {
    cell.load(g, o);
    ++reads;
    if (!((g == ga && o == oa) || (g == gb && o == ob)))
      ++mixed;
  }
  writer.join();
  CHECK(reads > 0);
  CHECK(mixed == 0);
}

TEST_CASE("input effect: the editor's texts") {
  Pick p;
  CHECK(statusText(p, 3) == "ES-8 in 3: not trimmed (raw, 10 V per full scale)");
  p.trimmed = true;
  p.reference = "es8.out2";
  p.date = "2026-10-30T09:05:00";
  CHECK(statusText(p, 1) == "ES-8 in 1: trimmed 2026-10-30 against ES-8 out 2");
  p.otherDevice = true;
  CHECK(statusText(p, 1) == "ES-8 in 1: trimmed 2026-10-30 against ES-8 out 2 (another device)");
  CHECK(voltsText(2.25) == "+2.250 V");
  CHECK(voltsText(-0.0042) == "-0.004 V");
  CHECK(voltsText(0.0002) == "0.000 V");
  CHECK(voltsText(-0.0002) == "0.000 V");
}
