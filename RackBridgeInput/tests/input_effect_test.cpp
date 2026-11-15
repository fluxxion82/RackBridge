#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "input_effect_core.h"
#include "rackbridge/bridge/capture_hub.h"   // the real hub on a fake HAL (19a-R1, R2): no device is opened

#include <array>
#include <cmath>
#include <optional>
#include <sstream>
#include <streambuf>
#include <vector>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <new>
#include <thread>

using namespace rackbridge;
using namespace rackbridge::input;

namespace {
InputTrim trim(const char* uid, int input, double gain, double offset)
{
  InputTrim t;
  t.deviceUid = uid;
  t.input = input;
  t.inputPort = "es8.in" + std::to_string(input);   // as the config reader fills it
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

TEST_CASE("Phase G: before a config.json reads, the effect has the first-run setup: no input port, no rig assumed") {
  // RackBridgeInput's mConfig starts as firstRunConfig() and LoadConfig keeps it while readConfigText gives nothing: a
  // broken file without "modules" and an unreadable one (read as "") at the first load.
  const StudioConfig first = firstRunConfig();
  CHECK(effectTable(first).inputs().empty());
  CHECK(effectTable(first).outputs().empty());
  CHECK_FALSE(readConfigText("{broken").has_value());
  CHECK_FALSE(readConfigText("").has_value());
  CHECK(studioRefusal(first) == "");
}

namespace {
// A file whose read fails part way: its first bytes, then an I/O error (the stream sets badbit).
struct FailingBuf : std::streambuf
{
  std::string head;
  bool given = false;
  explicit FailingBuf(std::string h) : head(std::move(h)) {}
  int_type underflow() override
  {
    if (given)
      throw std::ios_base::failure("read error");
    given = true;
    setg(head.data(), head.data(), head.data() + head.size());
    return traits_type::to_int_type(head[0]);
  }
};
}  // namespace

TEST_CASE("Phase G review round 3: config.json is taken only when read whole; partial text is a failed read") {
  const std::string whole = R"({"version":3,"devices":[],"liveDevice":{"uid":"","name":"","channel":1},"modules":[]})";
  const std::string head = whole.substr(0, whole.find("[]}") + 1);   // names "modules", does not parse
  REQUIRE(readConfigText(head).has_value());                          // the hazard: taken as a refused studio
  FailingBuf buf(head);
  std::istream failing(&buf);
  CHECK_FALSE(readWholeText(failing, (long long) whole.size()).has_value());
  CHECK(failing.bad());
  std::istringstream shorter(head);   // fewer bytes than stat said (the file replaced in between)
  CHECK_FALSE(readWholeText(shorter, (long long) whole.size()).has_value());
  std::istringstream full(whole);
  REQUIRE(readWholeText(full, (long long) whole.size()).has_value());
  std::istringstream again(whole);
  CHECK(*readWholeText(again, (long long) whole.size()) == whole);
  std::istringstream empty("");
  CHECK(readWholeText(empty, 0) == std::optional<std::string>(""));
}

TEST_CASE("input effect: a studio device's UID is the bridge's: its record's, else the one device its name places") {
  StudioConfig c;   // the migrated studio: dev1 {uid "", name "Clarett"}
  const std::vector<NamedDevice> present = {{"spk", "MacBook Pro Speakers"}, {"cl8", "Clarett 8Pre"}};
  CHECK(studioDeviceUid(c.studio, "dev1", present) == "cl8");
  const std::vector<NamedDevice> two = {{"a", "Clarett 8Pre USB"}, {"b", "Clarett 8Pre"}};
  CHECK(studioDeviceUid(c.studio, "dev1", two).empty());      // "Clarett" places two devices: none
  c.studio.devices[0].name = "clarett 8pre";
  CHECK(studioDeviceUid(c.studio, "dev1", two) == "b");       // an exact (case-insensitive) name first
  CHECK(studioDeviceUid(c.studio, "dev1", {}).empty());
  c.studio.devices[0].uid = "rec:uid";
  CHECK(studioDeviceUid(c.studio, "dev1", {}) == "rec:uid");  // a recorded UID, present or not
  CHECK(studioDeviceUid(c.studio, "dev9", present).empty());
}

TEST_CASE("input effect: the trim an input port gets") {
  StudioConfig c;
  CHECK_FALSE(pickTrim(c, "es8.in1", 10.0, "").trimmed);
  CHECK(pickTrim(c, "es8.in1", 10.0, "").gain == kUntrimmedGain);
  c.inputTrims = {trim("Clarett:uid", 1, 10.4, -0.012), trim("Other:uid", 1, 9.9, 0.0), trim("Other:uid", 3, 10.1, 0.02)};
  Pick p = pickTrim(c, "es8.in1", 10.0, "Clarett:uid");
  CHECK(p.trimmed);
  CHECK(p.gain == 10.4);
  CHECK(p.offset == -0.012);
  CHECK_FALSE(p.otherDevice);
  CHECK_FALSE(pickTrim(c, "es8.in1", 10.0, "").trimmed);     // two devices' trims and no UID: neither
  p = pickTrim(c, "es8.in3", 10.0, "Clarett:uid");           // the only trim of input 3 is another device's
  CHECK(p.trimmed);
  CHECK(p.otherDevice);
  p = pickTrim(c, "es8.in3", 10.0, "");                      // RACKBRIDGE_NO_DEVICE: the only one, nothing to compare
  CHECK(p.trimmed);
  CHECK_FALSE(p.otherDevice);
  CHECK_FALSE(pickTrim(c, "es8.in2", 10.0, "Clarett:uid").trimmed);
  // A trim written by M4-M6 code (no inputPort) is es8.in<input>'s.
  InputTrim old = trim("Old:uid", 2, 10.2, 0.0);
  old.inputPort.clear();
  c.inputTrims.push_back(old);
  CHECK(pickTrim(c, "es8.in2", 10.0, "").gain == 10.2);
}

TEST_CASE("input effect: the device identity is resolved again at every poll, not only when config.json changes") {
  // Two interfaces named "Clarett": A's and B's trims of input 1. The config stays the same throughout.
  StudioConfig c;
  c.inputTrims = {trim("A:uid", 1, 10.4, -0.012), trim("B:uid", 1, 9.6, 0.004)};
  const StudioTable t(c.studio);
  std::vector<NamedDevice> present;   // what the fake CoreAudio lists
  PortView v = portView(c, t, present, "es8.in1");
  CHECK(v.deviceUid.empty());         // no device yet, two trims: neither picked
  CHECK_FALSE(v.pick.trimmed);
  present = {{"A:uid", "Clarett 8Pre"}};   // the device appears later
  v = portView(c, t, present, "es8.in1");
  CHECK(v.deviceUid == "A:uid");
  CHECK(v.processing.gain == 10.4f);
  present = {{"B:uid", "Clarett 8Pre"}};   // A swapped for B, same name, config.json untouched
  v = portView(c, t, present, "es8.in1");
  CHECK(v.processing.gain == 9.6f);
  CHECK(v.processing.offset == 0.004f);
  CHECK_FALSE(v.pick.otherDevice);
  present.clear();                         // B unplugged: back to neither
  v = portView(c, t, present, "es8.in1");
  CHECK_FALSE(v.pick.trimmed);
  CHECK(v.processing.gain == float(kUntrimmedGain));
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

TEST_CASE("input effect: the editor's texts") {
  Pick p;
  CHECK(statusText(p, "ES-8 in 3") == "ES-8 in 3: not trimmed (raw, 10 V per full scale)");
  p.voltsFs = 8.5;
  CHECK(statusText(p, "MOTU in 1") == "MOTU in 1: not trimmed (raw, 8.5 V per full scale)");
  p.trimmed = true;
  p.reference = "es8.out2";
  p.date = "2026-10-30T09:05:00";
  CHECK(statusText(p, "ES-8 in 1") == "ES-8 in 1: trimmed 2026-10-30 against ES-8 out 2");
  p.otherDevice = true;
  CHECK(statusText(p, "ES-8 in 1") == "ES-8 in 1: trimmed 2026-10-30 against ES-8 out 2 (another device)");
  CHECK(voltsText(2.25) == "+2.250 V");
  CHECK(voltsText(-0.0042) == "-0.004 V");
  CHECK(voltsText(0.0002) == "0.000 V");
  CHECK(voltsText(-0.0002) == "0.000 V");
}

namespace {
// A stand-in for the graphics' text measure: a fixed advance of 0.56 em per byte (Roboto's average is under 0.52 em, and a
// multi-byte character such as the em dash counts once per byte), so what fits here fits on screen.
float fakeWidth(const std::string& t, float size) { return 0.56f * size * float(t.size()); }
std::string joined(const FittedText& f)
{
  std::string s;
  for (const std::string& l : f.lines)
    s += (s.empty() ? "" : " ") + l;
  return s;
}
// A text fits its box: whole (the lines rejoin to the text), within the box's lines and width, at its own size.
void checkFits(const std::string& text, const TextBox& box, bool mayShrink = false)
{
  INFO(text);
  const FittedText f = fitText(text, kEditorTextWidth, box.maxLines, box.size, box.minSize, fakeWidth);
  CHECK_FALSE(f.truncated);
  CHECK((mayShrink ? f.size >= box.minSize : f.size == box.size));
  CHECK(int(f.lines.size()) <= box.maxLines);
  CHECK(joined(f) == text);
  for (const std::string& l : f.lines)
    CHECK(fakeWidth(l, f.size) <= kEditorTextWidth);
}
}  // namespace

TEST_CASE("input effect: the status is shown whole: the port and trim, then the capture state, each fitted to its box") {
  // The line seen cut off in Live: one centred line overflowed both sides. Now two rows.
  Pick p;
  p.trimmed = true;
  p.reference = "es8.out2";
  p.date = "2026-11-03T09:05:00";
  p.otherDevice = true;
  SourceChoice direct;
  direct.known = true;
  direct.source = InputSource::Direct;
  direct.deviceName = "ES-8";
  const std::string trimLine = statusText(p, "ES-8 in 1"), sourceLine = sourceText(direct, 15.6);
  CHECK(trimLine == "ES-8 in 1: trimmed 2026-11-03 against ES-8 out 2 (another device)");
  CHECK(sourceLine == "direct from ES-8, ~16 ms");
  const FittedText wide = fitText(trimLine, kEditorTextWidth, kStatusBox.maxLines, kStatusBox.size, kStatusBox.minSize, fakeWidth);
  CHECK(wide.lines.size() == 2);   // too long for one line at 13: it wraps, at a space, instead of overflowing
  CHECK(wide.lines[0] == "ES-8 in 1: trimmed 2026-11-03 against ES-8 out");
  CHECK(wide.lines[1] == "2 (another device)");
  CHECK(wide.size == 13.f);
  // The capture state is its own row: the short one stays on one line.
  CHECK(fitText(sourceLine, kEditorTextWidth, kSourceBox.maxLines, kSourceBox.size, kSourceBox.minSize, fakeWidth).lines.size() == 1);

  // The port and trim row: every text the code writes, with the longest labels a studio makes.
  for (const char* label : {"ES-8 in 1", "Clarett 8Pre in 12", "Interface in 1", "ESX-8CV in 8", "Universal Audio Apollo Twin X in 2"})
  {
    Pick t;
    t.trimmed = true;
    t.reference = "es8.out2";
    t.date = "2026-11-03T09:05:00";
    const bool longest = std::string(label).size() > 20;   // a name that long may take a smaller size
    checkFits(statusText(t, label), kStatusBox, longest);
    t.otherDevice = true;
    checkFits(statusText(t, label), kStatusBox, longest);
    t.reference = "es8.out12";
    checkFits(statusText(t, label), kStatusBox, longest);
    Pick raw;
    raw.voltsFs = 8.5;
    checkFits(statusText(raw, label), kStatusBox, longest);
  }
  // A port that plays 0 V: "<label> — <reason> (0 V)", for the reasons the code writes.
  for (const std::string& reason : {std::string("not in this studio"), std::string(rackbridge::kAcCoupledReason),
                                   std::string("on ES-9; this instance plays on ES-8"), std::string("not mapped")})
  {
    PortView v;
    v.label = "Clarett 8Pre in 12";
    v.reason = reason;
    checkFits(statusText(v), kStatusBox);
  }

  // The capture state row: the direct line with a latency, for a long device name too; "from Live's input".
  for (const char* name : {"ES-8", "Clarett 8Pre USB", "Universal Audio Apollo Twin X USB"})
  {
    SourceChoice c = direct;
    c.deviceName = name;
    checkFits(sourceText(c, 15.6), kSourceBox);
    checkFits(sourceText(c, 0.0), kSourceBox);
    checkFits(sourceText(c, 123.4), kSourceBox);
  }
  checkFits(sourceText(SourceChoice{}, 0.0), kSourceBox);

  // The warnings (orange row).
  BlockFacts f;
  f.channelsDiffer = true;
  checkFits(warningText(f), kWarningBox);
  f = {};
  f.clipped = true;
  checkFits(warningText(f), kWarningBox);
  f = {};
  f.outOfRange = true;
  checkFits(warningText(f), kWarningBox);
  checkFits(kBounceWarning, kWarningBox);

  // The reason row (the 0 V lines and the counts): every DirectReason, a long device name, the hub's longest errors.
  SourceChoice c = direct;
  c.deviceName = "Universal Audio Apollo Twin X USB";
  c.label = "Universal Audio Apollo Twin X in 12";
  c.channel = 12;
  c.unresolved = "Universal Audio Apollo Twin X";
  c.unresolvedMatches = 2;
  const std::vector<std::string> errors = {
      std::string(rackbridge::bridge::kMicrophoneDenied), std::string(rackbridge::bridge::kMicrophoneAsking),
      "'Universal Audio Apollo Twin X USB' is not connected", "'Universal Audio Apollo Twin X USB' was lost",
      "'Universal Audio Apollo Twin X USB' is hogged by pid 12345",
      "the buffer of 'Universal Audio Apollo Twin X USB' is 4096 frames (direct capture takes 1 to 1024)",
      "unsupported input format on 'Universal Audio Apollo Twin X USB' (float32 only)"};
  for (int r = int(DirectReason::None) + 1; r <= int(DirectReason::Asking); ++r)
    for (const std::string& error : errors)
      for (const bool liveUnresolved : {false, true})
      {
        c.liveUnresolved = liveUnresolved;
        checkFits(directReasonText(DirectReason(r), c, error, 12, 96000.0, 44100.0, 8192), kDirectBox);
      }
  checkFits(driftText(4294967295u, 4294967295u, 4294967295u, 4294967295u), kDirectBox);
  checkFits(driftText(0, 0, 0, 0), kDirectBox);

  // What cannot fit is shrunk, then cut with an ellipsis (a studio's refusal text can be any length), never overflowed.
  const std::string refusal = "ES-8 in 1 — config.json: studio refused: " + std::string(400, 'x') + " (0 V)";
  const FittedText cut = fitText(refusal, kEditorTextWidth, 2, 13.f, 9.f, fakeWidth);
  CHECK(cut.truncated);
  CHECK(cut.size == 9.f);
  CHECK(cut.lines.size() == 2);
  CHECK(cut.lines.back().size() >= 3);
  CHECK(cut.lines.back().substr(cut.lines.back().size() - 3) == "\xE2\x80\xA6");
  for (const std::string& l : cut.lines)
    CHECK(fakeWidth(l, cut.size) <= kEditorTextWidth);
  // A word wider than the box breaks by characters; a text that needs 3 lines in a 1-line box shrinks until it fits.
  const std::string mid(120, 'a');   // one 120-character word: breaks by characters (and shrinks to fit two lines)
  const FittedText broken = fitText(mid, kEditorTextWidth, 2, 13.f, 9.f, fakeWidth);
  CHECK_FALSE(broken.truncated);
  CHECK(broken.size < 13.f);
  CHECK(broken.lines.size() == 2);
  CHECK(broken.lines[0] + broken.lines[1] == mid);
  const std::string spaced = "word " + std::string(36, 'b') + " " + std::string(36, 'c') + " tail words";
  const FittedText shrunk = fitText(spaced, kEditorTextWidth, 1, 13.f, 9.f, fakeWidth);
  CHECK(shrunk.size < 13.f);
  CHECK(fakeWidth(shrunk.lines[0], shrunk.size) <= kEditorTextWidth);
  CHECK(fitText("", kEditorTextWidth, 2, 13.f, 9.f, fakeWidth).lines.empty());
}

namespace {
// A UTF-8-aware measure: 10 units per code point at any size (an incomplete trailing sequence counts nothing, as the
// renderer's does), so a prefix cut inside a code point is measured short: the error the byte-counting measure cannot see.
float cpWidth(const std::string& t, float)
{
  size_t n = 0;
  for (size_t i = 0; i < t.size(); ++i)
  {
    const unsigned char c = static_cast<unsigned char>(t[i]);
    if (c < 0x80 || c >= 0xC0)
    {
      const size_t len = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
      if (i + len <= t.size())
        ++n;
    }
  }
  return 10.f * float(n);
}
bool validUtf8(const std::string& t)
{
  for (size_t i = 0; i < t.size();)
  {
    const unsigned char c = static_cast<unsigned char>(t[i]);
    const size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (len == 0 || i + len > t.size())
      return false;
    for (size_t k = 1; k < len; ++k)
      if ((static_cast<unsigned char>(t[i + k]) & 0xC0) != 0x80)
        return false;
    i += len;
  }
  return true;
}
void checkCodePointFit(const std::string& text, int maxLines, float minSize = 13.f)
{
  INFO(text);
  const FittedText f = fitText(text, 340.f, maxLines, 13.f, minSize, cpWidth);
  for (const std::string& l : f.lines)
  {
    CHECK(validUtf8(l));
    CHECK(cpWidth(l, f.size) <= 340.f);
  }
}
}  // namespace

TEST_CASE("input effect: text fitting measures whole code points only") {
  // The reviewer's input: 34 characters fit 340 units; the 35th is a three-byte dash that must go to the next line.
  const std::string dash = "\xE2\x80\x94";   // em dash
  const FittedText f = fitText(std::string(34, 'A') + dash + "b", 340.f, 2, 13.f, 13.f, cpWidth);
  CHECK_FALSE(f.truncated);
  REQUIRE(f.lines.size() == 2);
  CHECK(f.lines[0] == std::string(34, 'A'));
  CHECK(f.lines[1] == dash + "b");
  checkCodePointFit(std::string(34, 'A') + dash + "b", 2);
  // Only multi-byte characters: 34 per line, never half of one.
  std::string only;
  for (int i = 0; i < 70; ++i)
    only += "\xC3\xA9";   // e acute (two bytes)
  const FittedText o = fitText(only, 340.f, 3, 13.f, 13.f, cpWidth);
  REQUIRE(o.lines.size() == 3);
  CHECK(cpWidth(o.lines[0], 13.f) == 340.f);
  CHECK(cpWidth(o.lines[1], 13.f) == 340.f);
  CHECK(o.lines[0] + o.lines[1] + o.lines[2] == only);
  std::string cjk;
  for (int i = 0; i < 40; ++i)
    cjk += "\xE6\x97\xA5";   // three bytes
  checkCodePointFit(cjk, 2);
  // A middle dot, an en dash, a curly quote and a four-byte character at every cut position.
  for (const char* mark : {"\xC2\xB7", "\xE2\x80\x93", "\xE2\x80\x99", "\xF0\x9F\x8E\x9B"})
    for (int before = 30; before <= 36; ++before)
    {
      const std::string word = std::string(size_t(before), 'x') + mark + std::string(5, 'y');
      checkCodePointFit(word, 2);
      checkCodePointFit(word + " tail", 2);
    }
  // The ellipsis cut and the shrink step: the cut line ends on a whole code point and still fits with the ellipsis.
  std::string long1;
  for (int i = 0; i < 200; ++i)
    long1 += "ab\xE2\x80\x94 ";
  const FittedText cut = fitText(long1, 340.f, 2, 13.f, 9.f, cpWidth);
  CHECK(cut.truncated);
  CHECK(cpWidth(cut.lines.back(), cut.size) <= 340.f);
  CHECK(validUtf8(cut.lines.back()));
  CHECK(cut.lines.back().substr(cut.lines.back().size() - 3) == "\xE2\x80\xA6");
  // The measure is size-independent here, so the shrink step ends at the minimum, truncated, never over.
  for (const std::string& l : cut.lines)
    CHECK(cpWidth(l, cut.size) <= 340.f);
}

TEST_CASE("M7: the state chunk: framed, round trip, v0.1 states, refusals before anything is committed")
{
  std::vector<uint8_t> c = chunkHeader(std::string("es9.in11"));
  const double params[2] = {2.0, 0.5};
  const uint8_t* pb = reinterpret_cast<const uint8_t*>(params);
  c.insert(c.end(), pb, pb + sizeof params);
  ChunkState st;
  std::string error;
  REQUIRE(parseChunk(c.data(), c.size(), 0, st, error));
  CHECK(st.framed);
  CHECK(st.inputPort == std::optional<std::string>("es9.in11"));
  CHECK(paramsFinite(c.data(), c.size(), st.paramsAt, 2));
  // null: the parameter decides
  std::vector<uint8_t> n = chunkHeader(std::nullopt);
  REQUIRE(parseChunk(n.data(), n.size(), 0, st, error));
  CHECK(st.framed);
  CHECK_FALSE(st.inputPort);
  // a v0.1 state: parameters only
  std::vector<uint8_t> old(pb, pb + sizeof params);
  REQUIRE(parseChunk(old.data(), old.size(), 0, st, error));
  CHECK_FALSE(st.framed);
  CHECK(st.paramsAt == 0);
  // refusals
  std::vector<uint8_t> bad = chunkHeader(std::string("es9.in11"));
  bad[4] = 2;
  CHECK_FALSE(parseChunk(bad.data(), bad.size(), 0, st, error));
  CHECK(error == "unknown version 2");
  bad = chunkHeader(std::string("es9.in11"));
  bad[5] = 0xff; bad[6] = 0xff;   // length past the end
  CHECK_FALSE(parseChunk(bad.data(), bad.size(), 0, st, error));
  std::vector<uint8_t> port = chunkHeader(std::string("es3.out1"));   // not an input
  CHECK_FALSE(parseChunk(port.data(), port.size(), 0, st, error));
  const double nan[1] = {std::nan("")};
  const uint8_t* nb = reinterpret_cast<const uint8_t*>(nan);
  CHECK_FALSE(paramsFinite(nb, sizeof nan, 0, 1));
  CHECK_FALSE(paramsFinite(nb, sizeof nan, 0, 2));   // too short
}

TEST_CASE("M7: the Input parameter follows an es8 input and ignores another module's")
{
  CHECK(inputParamOf(std::string("es8.in3")) == 2);
  CHECK(inputParamOf(std::string("es9.in3")) == -1);
  CHECK(inputParamOf(std::nullopt) == -1);
  CHECK(portOfInputParam(0) == "es8.in1");
  CHECK(portOfInputParam(9) == "es8.in4");
}

TEST_CASE("M7: every pick that moves the saved port tells the host, whatever the port (gate F #1)")
{
  // Codex's sequence: a set saved with es8.in1 (the parameter 0), then the picker selects es9.in11: the chunk changes
  // while the parameter does not, so the host must be told (MarkStateDirty) or it may discard the selection unasked.
  // pickStep is what the picker's PickPort applies, under the state mutex.
  const auto saved = [](const std::optional<std::string>& port, int req, int param) {
    std::vector<uint8_t> b = chunkHeader(foldRequest(port, req));   // SerializeState's header, then the parameter
    b.push_back(uint8_t(param));
    return b;
  };
  PickStep st = pickStep(std::string("es8.in1"), -1, 0, "es9.in11");
  CHECK(st.port == std::optional<std::string>("es9.in11"));
  CHECK(st.es8 == -1);   // the parameter stays: another module's port
  CHECK(st.stateMoved);
  CHECK(saved(std::string("es8.in1"), -1, 0) != saved(st.port, -1, 0));
  // The same port again: nothing moved, nothing to tell.
  st = pickStep(std::string("es9.in11"), -1, 0, "es9.in11");
  CHECK_FALSE(st.stateMoved);
  // Between two non-ES-8 ports: told.
  CHECK(pickStep(std::string("es9.in11"), -1, 0, "generic.in2").stateMoved);
  // A v0.1 state (no port, the parameter decides es8.in3) picking es8.in3: the chunk now names it: told.
  st = pickStep(std::nullopt, -1, 2, "es8.in3");
  CHECK(st.es8 == 2);
  CHECK(st.stateMoved);
  // es8.in2 picked while the port is es8.in2: unchanged.
  CHECK_FALSE(pickStep(std::string("es8.in2"), -1, 1, "es8.in2").stateMoved);
  // Automation asked for es8.in4 (not folded yet: the saved state already says es8.in4); picking es8.in4 changes nothing,
  // picking es8.in1 does (port and parameter).
  CHECK_FALSE(pickStep(std::string("es8.in2"), 3, 3, "es8.in4").stateMoved);
  st = pickStep(std::string("es8.in2"), 3, 3, "es8.in1");
  CHECK(st.es8 == 0);
  CHECK(st.stateMoved);
  // From another module's port back to the es8 input the parameter already names: the chunk moves (told).
  CHECK(pickStep(std::string("es9.in11"), -1, 0, "es8.in1").stateMoved);
}

namespace {
// Live on the Clarett; an ES-8 over USB, an ES-9 found by its name, a MOTU with two DC inputs at 5 V and an ADAT-less
// generic interface with two AC-coupled inputs.
const char* kStudio = R"({
  "version": 3, "inputsAllowed": true,
  "devices": [ { "id": "dev1", "uid": "ES8-UID", "name": "ES-8" }, { "id": "dev2", "name": "ES-9" },
               { "id": "dev3", "uid": "MOTU-UID", "name": "UltraLite-mk5" }, { "id": "dev4", "uid": "AC-UID", "name": "Scarlett" } ],
  "liveDevice": { "uid": "CL-UID", "name": "Clarett 8Pre", "channel": 1 },
  "modules": [
    { "id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4] },
    { "id": "es9", "type": "es9", "label": "ES-9", "device": "dev2", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4,5,6,7,8,9,10,11,12,13,0] },
    { "id": "generic", "type": "generic", "label": "MOTU", "device": "dev3", "outs": [], "ins": [1,2], "inVolts": 5, "inDc": true },
    { "id": "generic-2", "type": "generic", "label": "Scarlett", "device": "dev4", "outs": [], "ins": [1,2], "inVolts": 8.5, "inDc": false }
  ]
})";

StudioConfig studioConfig(const char* text = kStudio)
{
  std::string err;
  std::optional<StudioConfig> c = studioConfigFromJson(text, err);
  REQUIRE_MESSAGE(c.has_value(), err);
  return *c;
}

InputTrim portTrim(const char* uid, const char* port, double gain, double offset)
{
  InputTrim t = trim(uid, 0, gain, offset);
  t.input = 0;
  t.inputPort = port;
  return t;
}

// Fields of one publication carry its serial three times more (channel, gain and Task 19a's captureChannel), so a
// mixed read shows.
InputProcessing stamped(uint32_t serial, int salt)
{
  InputProcessing p;
  p.valid = true;
  p.channel = int16_t((serial + uint32_t(salt)) % 30000);
  p.gain = float(serial % 100000) + float(salt) / 8.f;
  p.offset = -float(salt);
  p.es8Index = int8_t(salt == 0 ? 0 : salt - 1);   // the current port is an es8 input: automation applies
  p.captureChannel = int16_t((3 * serial + uint32_t(salt)) % 30000);   // Task 19a: the direct fields travel too
  return p;
}
bool onePublication(const InputProcessing& cur, const std::array<InputProcessing, 4>& es8)
{
  const auto ok = [](const InputProcessing& p, uint32_t serial, int salt) {
    const InputProcessing want = stamped(serial, salt);
    return p.selectionSerial == serial && p.channel == want.channel && p.gain == want.gain && p.offset == want.offset &&
           p.es8Index == want.es8Index && p.captureChannel == want.captureChannel;
  };
  const uint32_t s = cur.selectionSerial;
  if (!ok(cur, s, 0))
    return false;
  for (int i = 0; i < 4; ++i)
    if (!ok(es8[size_t(i)], s, i + 1))
      return false;
  return true;
}
void publishStamped(InputProcessingCell& cell)
{
  const uint32_t next = cell.serial() + 1;
  std::array<InputProcessing, 4> es8;
  for (int i = 0; i < 4; ++i)
    es8[size_t(i)] = stamped(next, i + 1);
  cell.publish(stamped(next, 0), es8);
}
}  // namespace

TEST_CASE("M7: a port's view: its label, device, trim at its volts and snapshot; a port the studio lacks plays 0 V") {
  StudioConfig c = studioConfig();
  CHECK(c.studioRefused == "");
  const StudioTable t(c.studio);
  const std::vector<NamedDevice> present = {{"ES9-UID", "ES-9"}, {"CL-UID", "Clarett 8Pre"}};
  PortView v = portView(c, t, present, "es9.in11");
  CHECK(v.known);
  CHECK(v.label == "ES-9 in 11");
  CHECK(v.deviceUid == "ES9-UID");                   // its record has no UID: the name rule
  CHECK(v.processing.valid);
  CHECK(v.processing.channel == 10);
  CHECK(v.processing.es8Index == -1);
  CHECK(v.processing.gain == 10.f);
  CHECK(statusText(v) == "ES-9 in 11: not trimmed (raw, 10 V per full scale)");
  CHECK(pickerText(v) == "Port: ES-9 in 11 · ±10 V");
  c.inputTrims = {portTrim("ES9-UID", "es9.in11", 10.3, 0.01)};
  v = portView(c, t, present, "es9.in11");
  CHECK(v.processing.gain == 10.3f);
  CHECK(v.processing.offset == 0.01f);
  // es9.in14 is not mapped: Live still hands the track its audio, so it plays (no device channel).
  v = portView(c, t, present, "es9.in14");
  CHECK(v.processing.valid);
  CHECK(v.processing.channel == -1);
  // The es8 inputs carry automation's identity.
  v = portView(c, t, present, "es8.in3");
  CHECK(v.processing.es8Index == 2);
  CHECK(v.processing.channel == 2);
  CHECK(v.deviceUid == "ES8-UID");
  // A name the studio does not have (renamed, removed): kept, not valid, says why.
  v = portView(c, t, present, "es3.in1");
  CHECK_FALSE(v.known);
  CHECK_FALSE(v.processing.valid);
  CHECK(statusText(v) == "es3.in1 — not in this studio (0 V)");
  CHECK(pickerText(v) == "Port: es3.in1 (not in this studio)");
}

TEST_CASE("M7 (Decision 56): volts per input port; an AC-coupled port is not valid and not a choice") {
  StudioConfig c = studioConfig();
  const StudioTable t(c.studio);
  // A 5 V DC generic input untrimmed reads 5 V per full scale.
  PortView v = portView(c, t, {}, "generic.in1");
  CHECK(v.processing.valid);
  CHECK(v.processing.gain == 5.f);
  CHECK(statusText(v) == "MOTU in 1: not trimmed (raw, 5 V per full scale)");
  // A stored 5.1 trim fits it; a stored 10.05 (beyond 2 x 5 V) does not: untrimmed at 5.
  c.inputTrims = {portTrim("MOTU-UID", "generic.in1", 5.1, 0.02), portTrim("MOTU-UID", "generic.in2", 10.05, 0.0)};
  v = portView(c, t, {}, "generic.in1");
  CHECK(v.processing.gain == 5.1f);
  CHECK(v.processing.offset == 0.02f);
  v = portView(c, t, {}, "generic.in2");
  CHECK(v.processing.gain == 5.f);
  CHECK_FALSE(v.pick.trimmed);
  // The four es8 snapshots stay at 10 V.
  const Publication p = publication(c, t, {}, "generic.in1");
  for (const InputProcessing& e : p.es8)
  {
    CHECK(e.valid);
    CHECK(e.gain == 10.f);
  }
  CHECK(p.current.gain == 5.1f);
  // An AC-coupled port named by a recalled state: the name survives, the snapshot is not valid, the reason shows.
  v = portView(c, t, {}, "generic-2.in1");
  CHECK(v.known);
  CHECK_FALSE(v.processing.valid);
  CHECK(v.reason == kAcCoupledReason);
  CHECK(statusText(v) == "Scarlett in 1 — AC-coupled: cannot carry CV (0 V)");
  // The picker: every input with its range, grouped by module; an AC-coupled one greyed and left out of the choices.
  const std::vector<PickerRow> rows = pickerRows(c, t);
  REQUIRE(rows.size() == 4 + 14 + 2 + 2);
  CHECK(rows[0].port == "es8.in1");
  CHECK(rows[0].title == "ES-8 in 1 · ±10 V");
  CHECK(rows[0].group == "ES-8");
  CHECK(rows[4 + 13].title == "ES-9 in 14 · ±10 V · not mapped");
  CHECK(rows[18].title == "MOTU in 1 · ±5 V");
  CHECK(rows[18].group == "MOTU");
  CHECK(rows[20].title == "Scarlett in 1 · ±8.5 V — AC-coupled: cannot carry CV");
  CHECK_FALSE(rows[20].selectable);
  CHECK(rows[20].reason == kAcCoupledReason);
  const std::vector<PickerRow> choices = pickerChoices(rows);
  CHECK(choices.size() == 20);
  for (const PickerRow& r : choices)
    CHECK(r.port.rfind("generic-2.", 0) == std::string::npos);
}

TEST_CASE("M7: a recall followed by a processed block before any idle tick plays the recalled port") {
  const StudioConfig c = studioConfig();
  const StudioTable t(c.studio);
  InputProcessingCell cell;
  RenderView view;
  std::optional<std::string> inputPort;   // a new instance: the parameter (In 1) decides
  int param = 0;
  const auto publish = [&] {
    const Publication p = publication(c, t, {}, effectivePort(inputPort, param));
    cell.publish(p.current, p.es8);
  };
  publish();
  REQUIRE(view.update(cell));
  CHECK(view.chosen(-1).channel == 0);   // es8.in1
  // The host's state thread recalls a framed state naming es9.in11 (UnserializeState publishes at once).
  std::vector<uint8_t> chunk = chunkHeader(std::string("es9.in11"));
  const double params[1] = {3.0};
  const uint8_t* pb = reinterpret_cast<const uint8_t*>(params);
  chunk.insert(chunk.end(), pb, pb + sizeof params);
  ChunkState st;
  std::string error;
  REQUIRE(parseChunk(chunk.data(), chunk.size(), 0, st, error));
  REQUIRE(paramsFinite(chunk.data(), chunk.size(), st.paramsAt, 1));
  inputPort = st.framed ? st.inputPort : std::nullopt;
  param = 3;
  publish();
  // The next block, no idle tick in between: es9.in11.
  REQUIRE(view.update(cell));
  CHECK(view.chosen(-1).valid);
  CHECK(view.chosen(-1).channel == 10);
  CHECK(view.chosen(3).channel == 10);   // automation's request is ignored: not an es8 port
  BlockFacts f;
  std::array<double, 2> in{0.25, 0.25}, out{9, 9};
  double* outs[] = {out.data()};
  playBlock(view.chosen(-1), in.data(), nullptr, outs, 1, 2, f);
  CHECK(out[0] == doctest::Approx(0.25));
  // A legacy (parameters only) recall clears the port: the parameter decides again.
  std::vector<uint8_t> old(pb, pb + sizeof params);
  REQUIRE(parseChunk(old.data(), old.size(), 0, st, error));
  inputPort = st.framed ? st.inputPort : std::nullopt;
  CHECK_FALSE(inputPort);
  publish();
  REQUIRE(view.update(cell));
  CHECK(view.chosen(-1).channel == 3);   // es8.in4
  CHECK(view.chosen(-1).es8Index == 3);
}

TEST_CASE("M7: automation plays an es8 input at once and is ignored while the port is es9.in11") {
  const StudioConfig c = studioConfig();
  const StudioTable t(c.studio);
  InputProcessingCell cell;
  RenderView view;
  Publication p = publication(c, t, {}, "es8.in1");
  cell.publish(p.current, p.es8);
  REQUIRE(view.update(cell));
  CHECK(view.chosen(2).channel == 2);    // the request for es8.in3 plays es8.in3 in this very block
  CHECK(view.chosen(-1).channel == 0);
  // The writers' fold: an es8 port follows, none stays none, another module's port ignores it.
  CHECK(foldRequest(std::string("es8.in1"), 2) == std::optional<std::string>("es8.in3"));
  CHECK(foldRequest(std::nullopt, 2) == std::nullopt);
  CHECK(foldRequest(std::string("es9.in11"), 2) == std::optional<std::string>("es9.in11"));
  CHECK(foldRequest(std::string("es8.in1"), -1) == std::optional<std::string>("es8.in1"));
  p = publication(c, t, {}, "es9.in11");
  cell.publish(p.current, p.es8);
  REQUIRE(view.update(cell));
  CHECK(view.chosen(2).channel == 10);   // ignored
  CHECK(view.chosen(0).channel == 10);
}

TEST_CASE("M7: after a studio change a recalled port plays 0 V with a reason, never a stale channel") {
  StudioConfig c = studioConfig();
  StudioTable t(c.studio);
  Publication p = publication(c, t, {}, "es9.in11");
  CHECK(p.current.valid);
  CHECK(p.current.channel == 10);
  // The ES-9 renamed es9-2 (the module removed and added again): es9.in11 is no port of the studio any more.
  c.studio.modules[1].id = "es9-2";
  t = StudioTable(c.studio);
  PortView v = portView(c, t, {}, "es9.in11");
  CHECK_FALSE(v.processing.valid);
  CHECK(v.processing.channel == -1);
  CHECK(statusText(v) == "es9.in11 — not in this studio (0 V)");
  BlockFacts f;
  std::array<double, 2> in{0.25, 0.25}, out{9, 9};
  double* outs[] = {out.data()};
  InputProcessing silent = v.processing;
  silent.offset = 0.5f;   // never the offset: literal silence
  playBlock(silent, in.data(), nullptr, outs, 1, 2, f);
  CHECK(out[0] == 0.0);
  CHECK(out[1] == 0.0);
  // The ES-8 moved to another device (the MOTU's): es8.in1 keeps its name, reads that device's channel and trim.
  c = studioConfig();
  c.inputTrims = {portTrim("ES8-UID", "es8.in1", 10.4, 0.0), portTrim("MOTU-UID", "es8.in1", 9.8, 0.0)};
  c.studio.modules[0].device = "dev3";
  c.studio.modules[0].ins = {3, 4, 5, 6};
  t = StudioTable(c.studio);
  v = portView(c, t, {}, "es8.in1");
  CHECK(v.deviceUid == "MOTU-UID");
  CHECK(v.processing.channel == 2);
  CHECK(v.processing.gain == 9.8f);
  // The generic input made AC-coupled: the name stays, 0 V, the reason.
  c = studioConfig();
  c.studio.modules[2].inDc = false;
  t = StudioTable(c.studio);
  v = portView(c, t, {}, "generic.in1");
  CHECK_FALSE(v.processing.valid);
  CHECK(v.reason == kAcCoupledReason);
}

TEST_CASE("M7 concurrency: a reader paused between its two sequence loads across two publishes never mixes them") {
  StudioConfig c = studioConfig();
  StudioTable t(c.studio);
  InputProcessingCell cell;
  Publication first = publication(c, t, {}, "es9.in11");
  cell.publish(first.current, first.es8);
  // The two publishes that land while the reader is paused: a reordered port list (es9 before es8, other channels),
  // then a shrunk one (the ES-9 gone).
  StudioConfig reordered = c;
  std::swap(reordered.studio.modules[0], reordered.studio.modules[1]);
  reordered.studio.modules[0].ins = {14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};
  StudioConfig shrunk = c;
  shrunk.studio.modules.erase(shrunk.studio.modules.begin() + 1);
  const Publication second = publication(reordered, StudioTable(reordered.studio), {}, "es9.in11");
  const Publication third = publication(shrunk, StudioTable(shrunk.studio), {}, "es9.in11");
  CHECK(second.current.channel == 3);
  CHECK_FALSE(third.current.valid);
  InputProcessing cur;
  std::array<InputProcessing, 4> es8;
  int pauses = 0;
  REQUIRE(cell.read(cur, es8, [&] {
    if (pauses++ == 0)
    {
      cell.publish(second.current, second.es8);
      cell.publish(third.current, third.es8);
    }
  }));
  CHECK(pauses == 2);                     // the first try saw the publishes and retried
  CHECK(cur.selectionSerial == 3);
  CHECK_FALSE(cur.valid);                 // the third publication, whole
  for (const InputProcessing& e : es8)
    CHECK(e.selectionSerial == 3);
  // A reader interrupted on every try gives up (bounded) and the render view keeps its last good copy.
  RenderView view;
  REQUIRE(view.update(cell));
  const InputProcessing before = view.current();
  CHECK(before.selectionSerial == 3);
  CHECK_FALSE(view.update(cell, [&] { publishStamped(cell); }));   // every try sees a publish land
  CHECK(cell.serial() == 3 + uint32_t(InputProcessingCell::kReadTries));
  CHECK(view.current().selectionSerial == 3);                      // the last good copy, whole
  CHECK_FALSE(view.current().valid);
  CHECK(view.chosen(2).selectionSerial == 3);
  REQUIRE(view.update(cell));                                      // the next block reads the newest publication
  CHECK(view.current().selectionSerial == cell.serial());
}

TEST_CASE("M7 concurrency: 1e6 blocks against automation, the AU state thread and the config poll") {
  InputProcessingCell cell;
  std::mutex stateMutex;   // the plug-in's mStateMutex: every writer
  std::atomic<int8_t> requested{-1};
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    publishStamped(cell);
  }
  // The view's first read before any writer runs: its default snapshot (serial 0, not valid) is no publication, and under
  // TSan all four tries of a first read against running writers can tear (Task 19 review #1).
  RenderView view;
  REQUIRE(view.update(cell));
  std::atomic<bool> stop{false};
  std::atomic<long> writes{0};
  const auto writer = [&](int pauseEvery) {
    long n = 0;
    while (!stop.load(std::memory_order_relaxed))
    {
      {
        std::lock_guard<std::mutex> lock(stateMutex);
        publishStamped(cell);
        requested.store(-1, std::memory_order_relaxed);
      }
      ++n;
      if (n % pauseEvery == 0)
        std::this_thread::yield();
    }
    writes.fetch_add(n);
  };
  std::thread stateThread(writer, 1);   // AU's SetState on the host's state thread (UnserializeState publishes)
  std::thread mainThread(writer, 3);    // the config poll and OnIdle's reconciliation
  std::thread automation([&] {          // OnParamChange on the render side: one atomic store
    int8_t v = 0;
    while (!stop.load(std::memory_order_relaxed))
    {
      requested.store(v, std::memory_order_relaxed);
      v = int8_t((v + 1) % 4);
    }
  });
  long torn = 0, mixed = 0;
  uint32_t lastSerial = 0;
  bool backwards = false;
  for (long block = 0; block < 1000000; ++block)
  {
    if (!view.update(cell))
      ++torn;
    // The copy the view holds (the current snapshot and, through chosen(0..3), the four es8 ones) is one publication's,
    // whole, and the snapshot this block plays (automation's request applied) is one of them.
    const InputProcessing cur = view.current();
    const std::array<InputProcessing, 4> es8 = {view.chosen(0), view.chosen(1), view.chosen(2), view.chosen(3)};
    const InputProcessing& played = view.chosen(requested.load(std::memory_order_relaxed));
    if (!onePublication(cur, es8) || played.selectionSerial != cur.selectionSerial)
      ++mixed;
    if (cur.selectionSerial < lastSerial)
      backwards = true;
    lastSerial = cur.selectionSerial;
  }
  stop.store(true);
  stateThread.join();
  mainThread.join();
  automation.join();
  CHECK(mixed == 0);
  CHECK_FALSE(backwards);
  CHECK(writes.load() > 0);
  MESSAGE("writes " << writes.load() << ", torn reads " << torn);
}

// ---- M7 Task 19a (design §9.3): the source rule, the hub plan, the 0 V reasons, the direct block, the texts ----
namespace {
// Topology A: the ES-8 on USB (dev1), an ES-6 on the Clarett's ADAT (dev2), Live on the Clarett.
Studio directStudio()
{
  Studio s;
  s.devices.push_back({"dev1", "ES8-UID", "ES-8"});
  s.devices.push_back({"dev2", "CL-UID", "Clarett 8Pre"});
  s.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  StudioModule es8;
  es8.id = "es8";
  es8.type = ModuleType::Es8;
  es8.label = "ES-8";
  es8.device = "dev1";
  es8.link = Es8Link::Usb;
  es8.outs = {1, 2, 3, 4, 5, 6, 7, 8};
  es8.ins = {1, 2, 0, 40};   // in 3 not mapped; in 4 past what the ring keeps
  s.modules.push_back(es8);
  StudioModule es6;
  es6.id = "es6";
  es6.type = ModuleType::Es6;
  es6.label = "ES-6";
  es6.device = "dev2";
  es6.ins = {13, 14, 15, 16, 17, 18};
  s.modules.push_back(es6);
  return s;
}
const std::vector<NamedDevice> kPresent{{"CL-UID", "Clarett 8Pre Thunderbolt"}, {"ES8-UID", "ES-8"}, {"MBP-UID", "MacBook Pro Speakers"}};
}  // namespace

TEST_CASE("M7: direct capture: a port on Live's device is host audio, any other is direct")
{
  Studio s = directStudio();
  StudioTable t(s);
  SourceChoice c = sourceOf(s, t, "es8.in1", kPresent);
  CHECK(c.known);
  CHECK(c.source == InputSource::Direct);
  CHECK(c.deviceUid == "ES8-UID");
  CHECK(c.deviceName == "ES-8");
  CHECK(c.label == "ES-8 in 1");
  CHECK(c.channel == 1);
  c = sourceOf(s, t, "es6.in2", kPresent);
  CHECK(c.source == InputSource::Host);   // the Clarett is Live's device
  CHECK(c.channel == 14);
  // Live moved to the ES-8: its ports become host audio, the Clarett's direct.
  s.liveDevice = {"ES8-UID", "ES-8", 1};
  CHECK(sourceOf(s, StudioTable(s), "es8.in1", kPresent).source == InputSource::Host);
  CHECK(sourceOf(s, StudioTable(s), "es6.in1", kPresent).source == InputSource::Direct);
  // liveDevice unset: everything is Live's (v0.1).
  s.liveDevice = {};
  CHECK(sourceOf(s, StudioTable(s), "es8.in1", kPresent).source == InputSource::Host);
  CHECK(sourceOf(s, StudioTable(s), "es6.in1", kPresent).source == InputSource::Host);
  // A port this studio does not have: not known, Task 19's rule (silence) decides.
  c = sourceOf(s, StudioTable(s), "es9.in1", kPresent);
  CHECK_FALSE(c.known);
  CHECK(c.source == InputSource::Host);
}

TEST_CASE("M7: direct capture: two accepted names of one device are one device; an ambiguous or absent name decides nothing")
{
  Studio s = directStudio();
  // The studio's record has no UID and says "Clarett"; Live's says "Clarett 8Pre" with no UID either: both place the
  // one present Clarett (substring rule), so its ports are Live's.
  s.devices[1] = {"dev2", "", "Clarett"};
  s.liveDevice = {"", "Clarett 8Pre", 1};
  CHECK(sourceOf(s, StudioTable(s), "es6.in1", kPresent).source == InputSource::Host);
  CHECK(sourceOf(s, StudioTable(s), "es6.in1", kPresent).deviceUid == "CL-UID");
  // One side by UID, the other by a different accepted name: still one device.
  s.liveDevice = {"CL-UID", "Clarett 8Pre Thunderbolt", 1};
  CHECK(sourceOf(s, StudioTable(s), "es6.in1", kPresent).source == InputSource::Host);
  CHECK(sourceOf(s, StudioTable(s), "es8.in1", kPresent).source == InputSource::Direct);
  // Two devices match "Clarett": the name places none, the rule cannot tell, nothing is opened.
  std::vector<NamedDevice> two = kPresent;
  two.push_back({"CL2-UID", "Clarett 4Pre"});
  SourceChoice c = sourceOf(s, StudioTable(s), "es6.in1", two);
  CHECK(c.source == InputSource::Unresolved);
  CHECK(c.unresolved == "Clarett");
  CHECK_FALSE(c.liveUnresolved);
  CHECK(planDirect(c, "", true, true).want.empty());
  // The same record name on both sides, neither placed: one record, host audio (v0.1's single-device studio).
  s.devices[1] = {"dev2", "", "Babyface"};
  s.liveDevice = {"", "babyface", 1};
  CHECK(sourceOf(s, StudioTable(s), "es6.in1", kPresent).source == InputSource::Host);
  // Live's name places nothing while the port's device is known: Unresolved, naming Live's device.
  s.devices[1] = {"dev2", "CL-UID", "Clarett 8Pre"};
  s.liveDevice = {"", "Babyface", 1};
  c = sourceOf(s, StudioTable(s), "es8.in1", kPresent);
  CHECK(c.source == InputSource::Unresolved);
  CHECK(c.liveUnresolved);
  CHECK(directReasonText(directReason(c, rackbridge::bridge::CaptureDeviceState::Closed, 0, 0, 0, 256, false), c, "", 0, 0, 0) ==
        "0 V: Live's device 'Babyface' is not found by name (retrying)");
}

TEST_CASE("M7: a refused studio (partially parsed) publishes 0 V with its reason and releases the capture (gate F #3)")
{
  // Codex's file: a v3 studio with a valid ES-8 (its own USB device) followed by a module the reader does not know, and
  // liveDevice after the modules. The reader stops at the unknown module: studioRefused, a partial studio holding the
  // ES-8 and no Live device (so the partial studio would make es8.in1 host audio: some other device's track audio).
  const std::string text =
      R"({"version":3,"devices":[{"id":"dev1","uid":"ES8-UID","name":"ES-8"}],"modules":[)"
      R"({"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]},)"
      R"({"id":"x1","type":"es99","label":"X","device":"dev1"}],)"
      R"("liveDevice":{"uid":"CL-UID","name":"Clarett 8Pre","channel":1}})";
  const std::optional<StudioConfig> read = readConfigText(text);
  REQUIRE(read);
  const StudioConfig& c = *read;
  REQUIRE_FALSE(c.studioRefused.empty());
  REQUIRE(StudioTable(c.studio).inputOrdinal("es8.in1") >= 0);   // the partial studio still names the ES-8's inputs
  const std::string reason = "config.json: studio refused: " + c.studioRefused;
  CHECK(studioRefusal(c) == reason);
  // The effect's table of a refused studio has no ports: nothing resolves, nothing is captured, nothing plays.
  const StudioTable t = effectTable(c);
  CHECK(t.inputs().empty());
  for (const std::string port : {"es8.in1", "es8.in2", "es9.in11"})
  {
    const PortView v = portView(c, t, kPresent, port);
    CHECK_FALSE(v.processing.valid);
    CHECK(v.reason == reason);
    CHECK(statusText(v) == port + " — " + reason + " (0 V)");
    CHECK(pickerText(v) == "Port: " + port + " (" + reason + ")");
    const SourceChoice src = sourceOf(c.studio, t, port, kPresent);
    CHECK_FALSE(src.known);
    CHECK(directUid(src).empty());
    const Publication p = directPublication(c, t, kPresent, port, src, "ES8-UID", nullptr);
    CHECK_FALSE(p.current.valid);
    CHECK(p.current.source != 1);   // never a capture
    for (const InputProcessing& e : p.es8)
    {
      CHECK_FALSE(e.valid);
      CHECK(e.source != 1);
    }
    // A reference held from before the refusal goes back (main releases it once the render pins drained).
    const DirectPlan plan = planDirect(src, "ES8-UID", true, true);
    CHECK(plan.want.empty());
    CHECK(plan.release);
  }
  CHECK(pickerRows(c, t).empty());
  // Render plays literal 0 V for it, whatever the host hands the track.
  const Publication p = directPublication(c, t, kPresent, "es8.in1", sourceOf(c.studio, t, "es8.in1", kPresent), "", nullptr);
  std::array<double, 8> in{0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5}, out{};
  double* outs[1] = {out.data()};
  BlockFacts f;
  playBlock(p.current, in.data(), nullptr, outs, 1, 8, f);
  CHECK(std::all_of(out.begin(), out.end(), [](double v) { return v == 0.0; }));
  // A file naming "modules" that does not parse is refused too (the bridge's ConfigStore rule); any other unreadable
  // text keeps the last config read (nullopt).
  const std::optional<StudioConfig> broken = readConfigText(R"({"version":3,"modules":[)");
  REQUIRE(broken);
  CHECK(broken->studioRefused.rfind("config.json does not parse: ", 0) == 0);
  CHECK(effectTable(*broken).inputs().empty());
  CHECK_FALSE(readConfigText("{\"version\":2,"));
  // A valid studio is the studio's table, nothing refused.
  StudioConfig ok;
  ok.studio = directStudio();
  CHECK(studioRefusal(ok).empty());
  CHECK(effectTable(ok).inputs().size() == StudioTable(ok.studio).inputs().size());
}

TEST_CASE("M7: direct capture: equal names never override a failed resolution when one side's identity is known (gate F #6)")
{
  // Codex's sequence: the studio device has a known UID and the name "Clarett"; Live is identified by the name "Clarett"
  // only; two Claretts are connected. Live's name is ambiguous: the source cannot be told, so the port is refused (0 V,
  // nothing opened) with the reason, never host audio by the equal names.
  Studio s = directStudio();
  s.devices[1] = {"dev2", "CL-A", "Clarett"};
  s.liveDevice = {"", "Clarett", 1};
  const std::vector<NamedDevice> two{{"CL-A", "Clarett"}, {"CL-B", "Clarett"}, {"ES8-UID", "ES-8"}};
  SourceChoice c = sourceOf(s, StudioTable(s), "es6.in1", two);
  CHECK(c.source == InputSource::Unresolved);
  CHECK(c.liveUnresolved);
  CHECK(c.unresolved == "Clarett");
  CHECK(c.deviceUid == "CL-A");
  CHECK(processingSource(c) == 2);
  CHECK(planDirect(c, "", true, true).want.empty());
  CHECK(directReason(c, rackbridge::bridge::CaptureDeviceState::Closed, 0, 0, 48000.0, 256, false) == DirectReason::Unresolved);
  CHECK(directReasonText(DirectReason::Unresolved, c, "", 0, 0, 0) ==
        "0 V: Live's device 'Clarett' matches 2 devices by name (retrying)");
  // The published snapshot of that port is source 2 (literal 0 V), not host audio.
  StudioConfig cfg;
  cfg.studio = s;
  const StudioTable t(s);
  const Publication p = directPublication(cfg, t, two, "es6.in1", c, "", nullptr);
  CHECK(p.current.source == 2);
  // The other way round: Live known by UID, the studio's record by the ambiguous name only.
  s.devices[1] = {"dev2", "", "Clarett"};
  s.liveDevice = {"CL-A", "Clarett", 1};
  c = sourceOf(s, StudioTable(s), "es6.in1", two);
  CHECK(c.source == InputSource::Unresolved);
  CHECK_FALSE(c.liveUnresolved);
  CHECK(c.unresolved == "Clarett");
  CHECK(directReasonText(DirectReason::Unresolved, c, "", 0, 0, 0) == "0 V: 'Clarett' matches 2 devices by name (retrying)");
  // Neither side known, the same record name: one record (v0.1's single-device studio), host audio as before.
  s.liveDevice = {"", "Clarett", 1};
  CHECK(sourceOf(s, StudioTable(s), "es6.in1", two).source == InputSource::Host);
  // One side known and placed, the other's name placing exactly that device: one device, host audio.
  s.devices[1] = {"dev2", "CL-A", "Clarett"};
  const std::vector<NamedDevice> one{{"CL-A", "Clarett"}, {"ES8-UID", "ES-8"}};
  CHECK(sourceOf(s, StudioTable(s), "es6.in1", one).source == InputSource::Host);
}

TEST_CASE("M7: direct capture: a background recall never opens a device; main does, and picks up a device that appears later")
{
  Studio s = directStudio();
  s.devices[0] = {"dev1", "", "ES-8"};   // a record without a UID: the name rule places it
  const StudioTable t(s);
  // AU's state thread recalls es8.in1 while the instance plays a host-audio port: the cached list has no ES-8 yet.
  const std::vector<NamedDevice> noEs8{{"CL-UID", "Clarett 8Pre"}};
  SourceChoice c = sourceOf(s, t, "es8.in1", noEs8);
  CHECK(c.source == InputSource::Unresolved);   // the ES-8's name places no device yet: the rule cannot tell
  CHECK(c.deviceUid.empty());
  CHECK(directReasonText(DirectReason::Unresolved, c, "", 0, 0, 0) == "0 V: 'ES-8' is not found by name (retrying)");
  DirectPlan p = planDirect(c, "", false, true);
  CHECK(p.pending);   // queued for main although held and wanted are both ""
  CHECK_FALSE(p.acquire);
  CHECK(directReason(c, rackbridge::bridge::CaptureDeviceState::Closed, 0, 0, 48000.0, 256, false) == DirectReason::Unresolved);
  // Main's next tick, the list still without it: nothing to acquire, still pending (retried at every config poll).
  p = planDirect(sourceOf(s, t, "es8.in1", noEs8), "", true, true);
  CHECK(p.pending);
  CHECK_FALSE(p.acquire);
  // The ES-8 is plugged in: the next poll's list places it, main acquires it.
  p = planDirect(sourceOf(s, t, "es8.in1", kPresent), "", true, true);
  CHECK(p.want == "ES8-UID");
  CHECK(p.acquire);
  CHECK_FALSE(p.release);
  CHECK_FALSE(p.pending);
  // A background recall to a host-audio port while ES8-UID is held: main releases it at its next tick.
  p = planDirect(sourceOf(s, t, "es6.in1", kPresent), "ES8-UID", false, true);
  CHECK(p.pending);
  CHECK_FALSE(p.release);
  p = planDirect(sourceOf(s, t, "es6.in1", kPresent), "ES8-UID", true, true);
  CHECK(p.release);
  CHECK_FALSE(p.acquire);
  // The same device held: nothing to do.
  p = planDirect(sourceOf(s, t, "es8.in2", kPresent), "ES8-UID", true, true);
  CHECK_FALSE(p.acquire);
  CHECK_FALSE(p.release);
  CHECK_FALSE(p.pending);
}

TEST_CASE("M7: direct capture: why a direct port plays 0 V, in order, and the editor's texts")
{
  using S = rackbridge::bridge::CaptureDeviceState;
  const Studio s = directStudio();
  const StudioTable t(s);
  const SourceChoice in1 = sourceOf(s, t, "es8.in1", kPresent);
  CHECK(directReason(in1, S::Running, 12, 48000.0, 48000.0, 256, false) == DirectReason::None);
  CHECK(directReason(sourceOf(s, t, "es8.in3", kPresent), S::Running, 12, 48000.0, 48000.0, 256, false) == DirectReason::NotMapped);
  CHECK(directReason(sourceOf(s, t, "es8.in4", kPresent), S::Running, 12, 48000.0, 48000.0, 256, false) == DirectReason::PastCapture);
  CHECK(directReason(in1, S::Closed, 0, 0.0, 48000.0, 256, false) == DirectReason::Opening);
  CHECK(directReason(in1, S::Disabled, 0, 0.0, 48000.0, 256, false) == DirectReason::Disabled);
  CHECK(directReason(in1, S::Denied, 0, 0.0, 48000.0, 256, false) == DirectReason::Denied);
  CHECK(directReason(in1, S::Missing, 0, 0.0, 48000.0, 256, true) == DirectReason::Missing);
  CHECK(directReason(in1, S::Lost, 12, 48000.0, 48000.0, 256, false) == DirectReason::Lost);
  CHECK(directReason(in1, S::Refused, 0, 0.0, 48000.0, 256, false) == DirectReason::Refused);
  CHECK(directReason(in1, S::Running, 0, 48000.0, 48000.0, 256, false) == DirectReason::PastDevice);
  CHECK(directReason(in1, S::Running, 12, 96000.0, 48000.0, 256, true) == DirectReason::RateDiffers);
  CHECK(directReason(in1, S::Running, 12, 48000.0, 48000.0, 8192, true) == DirectReason::BlockTooLarge);
  CHECK(directReason(in1, S::Running, 12, 48000.0, 48000.0, 4096, true) == DirectReason::Offline);

  CHECK(directReasonText(DirectReason::None, in1, "", 12, 0, 0).empty());
  CHECK(directReasonText(DirectReason::NotMapped, sourceOf(s, t, "es8.in3", kPresent), "", 12, 0, 0) == "0 V: ES-8 in 3 is not mapped");
  CHECK(directReasonText(DirectReason::PastCapture, sourceOf(s, t, "es8.in4", kPresent), "", 12, 0, 0) ==
        "0 V: ES-8 in 4 is on channel 40; direct capture reads channels 1-32");
  SourceChoice in14 = in1;
  in14.label = "ES-8 in 14";
  in14.channel = 14;
  CHECK(directReason(in14, S::Running, 12, 48000.0, 48000.0, 256, false) == DirectReason::PastDevice);
  CHECK(directReasonText(DirectReason::PastDevice, in14, "", 12, 0, 0) == "0 V: ES-8 in 14 is on channel 14; 'ES-8' has 12 inputs");
  CHECK(directReasonText(DirectReason::Opening, in1, "", 0, 0, 0) == "0 V: opening ES-8...");
  CHECK(directReasonText(DirectReason::Disabled, in1, "", 0, 0, 0) == "0 V: direct capture is off (RACKBRIDGE_NO_DEVICE)");
  CHECK(directReasonText(DirectReason::Missing, in1, "'ES-8' is not connected", 0, 0, 0) == "0 V: 'ES-8' is not connected (retrying)");
  CHECK(directReasonText(DirectReason::Denied, in1, std::string(rackbridge::bridge::kMicrophoneDenied), 0, 0, 0) ==
        "0 V: microphone access for Live is denied or restricted: allow Live in System Settings > Privacy & Security > "
        "Microphone (retrying)");
  // 19a-R2: while macOS's prompt is up.
  CHECK(directReason(in1, S::Asking, 0, 0.0, 48000.0, 256, false) == DirectReason::Asking);
  CHECK(directReasonText(DirectReason::Asking, in1, std::string(rackbridge::bridge::kMicrophoneAsking), 0, 0, 0) ==
        "0 V: asking for microphone access for Live (answer macOS's prompt)");
  CHECK(directReasonText(DirectReason::RateDiffers, in1, "", 12, 96000.0, 48000.0) ==
        "0 V: ES-8 runs at 96000 Hz, Live at 48000 Hz (no resampling)");
  CHECK(directReasonText(DirectReason::BlockTooLarge, in1, "", 12, 48000.0, 48000.0, 8192) ==
        "0 V: Live's buffer is 8192 frames; direct capture takes up to 4096");
  CHECK(directReasonText(DirectReason::Offline, in1, "", 12, 48000.0, 48000.0) ==
        "0 V in a bounce: ES-8 in 1 is captured directly (real time only)");
  // 19a-R3: render's hold bound passed (the editor shows it from render's bit until the hub's watchdog says Lost).
  CHECK(directReasonText(DirectReason::Stalled, in1, "", 12, 48000.0, 48000.0) == "0 V: no input from ES-8");
  CHECK(directReasonText(DirectReason::Lost, in1, "no input from 'ES-8'", 12, 48000.0, 48000.0) ==
        "0 V: no input from 'ES-8' (retrying)");

  // Latency: input latency + the target fill. ES-8 at 48 kHz, 256-frame blocks and buffers: 6.4 ms + 608 frames.
  const uint32_t target = rackbridge::bridge::driftParams(256, 256).target;
  CHECK(target == 608);
  CHECK(directLatencyMs(0.0064, target, 48000.0) == doctest::Approx(19.07).epsilon(0.001));
  CHECK(directLatencyMs(0.0064, target, 0.0) == 0.0);
  CHECK(sourceText(in1, 19.07) == "direct from ES-8, ~19 ms");
  CHECK(sourceText(in1, 0.0) == "direct from ES-8");
  CHECK(sourceText(sourceOf(s, t, "es6.in1", kPresent), 19.0) == "from Live's input");
  CHECK(driftText(12, 0, 0, 1) == "CV only: 12 skips, 0 repeats, 0 underruns, 1 resync");
  // The checklist's ppm: counter deltas over the frames between two readings, skips minus repeats.
  CHECK(driftPpm(100, 0, 676, 0, 600.0 * 48000.0) == doctest::Approx(20.0));
  CHECK(driftPpm(0, 10, 0, 586, 600.0 * 48000.0) == doctest::Approx(-20.0));
}

TEST_CASE("M7: direct capture: a refused direct block is literal 0 V, never the trim's offset; a good one is trimmed")
{
  using rackbridge::bridge::CaptureReader;
  using rackbridge::bridge::CaptureRing;
  CaptureRing ring;
  ring.open(4, 48000.0, 128);   // the device has 4 inputs
  const auto feed = [&](uint32_t frames) {
    const uint64_t f0 = ring.begin(frames);
    for (uint32_t i = 0; i < frames; ++i)
      for (uint32_t c = 0; c < 4; ++c) ring.put(f0 + i, c, 0.25f);
    ring.end(frames);
  };
  feed(1024);
  CaptureReader reader;
  std::vector<double> scratch(rackbridge::bridge::kMaxReadBlock);
  std::array<double, 64> l{}, r{};
  double* outs[2] = {l.data(), r.data()};
  BlockFacts f;
  double last = 7.0;
  const double gain = 10.0, offset = 0.5;   // a trim whose offset alone would read 0.05 out
  const auto allZero = [&] { return std::all_of(l.begin(), l.end(), [](double v) { return v == 0.0; }) &&
                                    std::all_of(r.begin(), r.end(), [](double v) { return v == 0.0; }); };
  const auto block = [&](const CaptureRing* rg, int ch, double rate, int hostBlock, bool offline) {
    l.fill(9.0);
    r.fill(9.0);
    return directBlock(reader, rg, ch, gain, offset, rate, hostBlock, offline, scratch.data(), outs, 2, 64, f, last);
  };
  // The mapping asks for channel 7 of a 4-input device: refused before the trim.
  CHECK(block(&ring, 6, 48000.0, 64, false) == kDirectNoChannel);
  CHECK(allZero());
  CHECK(last == 0.0);
  CHECK(f.frames == 64);   // gate F #8: a refused block's facts say 0 V (the meter never keeps a stale reading)
  CHECK(f.sumVolts == 0.0);
  CHECK(f.peakVolts == 0.0);
  CHECK(block(&ring, 1, 48000.0, 64, true) == kDirectOffline);
  CHECK(allZero());
  CHECK(block(&ring, 1, 96000.0, 64, false) == kDirectRate);
  CHECK(allZero());
  CHECK(block(nullptr, 1, 48000.0, 64, false) == kDirectNotRunning);
  ring.setLost();
  CHECK(block(&ring, 1, 48000.0, 64, false) == kDirectNotRunning);
  CHECK(allZero());
  // Reopened and not yet at its target: no sample to hold, literal 0 V (not 0.05).
  ring.open(4, 48000.0, 128);
  feed(64);
  CHECK(block(&ring, 1, 48000.0, 64, false) == kDirectPriming);
  CHECK(allZero());
  CHECK(f.frames == 6 * 64);   // every refused block metered as 0 V
  CHECK(f.sumVolts == 0.0);
  f = BlockFacts{};
  // Running, channel 2 of 4: (10 x 0.25 + 0.5) / 10 = 0.3 on both outputs.
  feed(1024);
  CHECK(block(&ring, 1, 48000.0, 64, false) == 0);
  CHECK(l[0] == doctest::Approx(0.3));
  CHECK(r[63] == doctest::Approx(0.3));
  CHECK(last == doctest::Approx(0.3));
  CHECK(f.frames == 64);
  // A host block past kMaxReadBlock is refused whole (one read is one host block), literal 0 V.
  std::vector<double> big0(8192, 9.0), big1(8192, 9.0);
  double* bigOuts[2] = {big0.data(), big1.data()};
  CHECK(directBlock(reader, &ring, 1, gain, offset, 48000.0, 8192, false, scratch.data(), bigOuts, 2, 8192, f, last) ==
        kDirectBlockTooLarge);
  CHECK(std::all_of(big0.begin(), big0.end(), [](double v) { return v == 0.0; }));
  // A host that announces 8192 frames and calls with 64: refused too, as the editor's line says (one rule).
  CHECK(block(&ring, 1, 48000.0, 8192, false) == kDirectBlockTooLarge);
  CHECK(allZero());
  CHECK(directReason(sourceOf(directStudio(), StudioTable(directStudio()), "es8.in1", kPresent),
                     rackbridge::bridge::CaptureDeviceState::Running, 4, 48000.0, 48000.0, std::max(8192, 64), false) ==
        DirectReason::BlockTooLarge);
}

TEST_CASE("M7: direct capture: a first read the writer laps holds nothing: literal 0 V, not the trim's offset")
{
  using rackbridge::bridge::CaptureReader;
  using rackbridge::bridge::CaptureRing;
  CaptureRing ring(1024);
  ring.open(4, 48000.0, 16);
  const uint64_t f0 = ring.begin(512);
  for (uint32_t i = 0; i < 512; ++i)
    for (uint32_t c = 0; c < 4; ++c) ring.put(f0 + i, c, 0.25f);
  ring.end(512);
  ring.begin(1024);   // the writer announces a cycle over everything, the frames the fresh reader is about to copy
  CaptureReader reader;
  std::vector<double> scratch(rackbridge::bridge::kMaxReadBlock);
  std::array<double, 64> l{};
  l.fill(9.0);
  double* outs[1] = {l.data()};
  BlockFacts f;
  double last = 7.0;
  CHECK(directBlock(reader, &ring, 0, 10.0, 0.5, 48000.0, 64, false, scratch.data(), outs, 1, 64, f, last) == kDirectPriming);
  CHECK(reader.counters.laps.load() == 1);
  CHECK(std::all_of(l.begin(), l.end(), [](double v) { return v == 0.0; }));   // not (10 x 0 + 0.5) / 10
  CHECK(last == 0.0);
  CHECK(f.frames == 64);   // 0 V metered (gate F #8), never the offset
  CHECK(f.sumVolts == 0.0);
  ring.end(1024);
}

TEST_CASE("M7: direct capture: a torn selection read replays what was last emitted, 0 after a refusal, 0 when offline")
{
  using rackbridge::bridge::CaptureReader;
  using rackbridge::bridge::CaptureRing;
  CaptureRing ring;
  ring.open(4, 48000.0, 128);
  const uint64_t f0 = ring.begin(2048);
  for (uint32_t i = 0; i < 2048; ++i)
    for (uint32_t c = 0; c < 4; ++c) ring.put(f0 + i, c, 0.25f);
  ring.end(2048);
  CaptureReader reader;
  std::vector<double> scratch(rackbridge::bridge::kMaxReadBlock);
  std::array<double, 64> l{};
  double* outs[1] = {l.data()};
  BlockFacts f;
  double last = 0.0;
  REQUIRE(directBlock(reader, &ring, 0, 10.0, 0.5, 48000.0, 64, false, scratch.data(), outs, 1, 64, f, last) == 0);
  CHECK(last == doctest::Approx(0.3));
  CHECK(tornBlock(reader, false, outs, 1, 64, last, f) == kDirectTorn);   // the voltage it was playing, held
  CHECK(l[10] == doctest::Approx(0.3));
  const uint32_t joins = reader.counters.joins.load();
  CHECK(tornBlock(reader, true, outs, 1, 64, last, f) == (kDirectTorn | kDirectOffline));   // a bounce: literal 0
  CHECK(l[10] == 0.0);
  CHECK(last == 0.0);
  // The next real-time block rejoins at the target (not the pre-bounce position).
  REQUIRE(directBlock(reader, &ring, 0, 10.0, 0.5, 48000.0, 64, false, scratch.data(), outs, 1, 64, f, last) == 0);
  CHECK(reader.counters.joins.load() == joins + 1);
  CHECK(double(reader.fill()) == double(rackbridge::bridge::driftParams(64, 128).target));
  // Played again, then Lost: the refusal emitted 0, so a torn read right after it replays 0, not the earlier 0.3.
  REQUIRE(directBlock(reader, &ring, 0, 10.0, 0.5, 48000.0, 64, false, scratch.data(), outs, 1, 64, f, last) == 0);
  ring.setLost();
  CHECK(directBlock(reader, &ring, 0, 10.0, 0.5, 48000.0, 64, false, scratch.data(), outs, 1, 64, f, last) == kDirectNotRunning);
  CHECK(tornBlock(reader, false, outs, 1, 64, last, f) == kDirectTorn);
  CHECK(std::all_of(l.begin(), l.end(), [](double v) { return v == 0.0; }));
}

TEST_CASE("M7: every zero-output block publishes meter facts; a torn read meters what it holds (gate F #8)")
{
  // Codex's sequence: 5 V plays, then the capture is refused (lost device, revoked permission, the stall bound): the
  // block's facts must say 0 V, so the editor's volts (sum / frames) never stays at 5 V under a "0 V" reason line.
  using rackbridge::bridge::CaptureReader;
  using rackbridge::bridge::CaptureRing;
  CaptureRing ring;
  ring.open(4, 48000.0, 128);
  const uint64_t f0 = ring.begin(2048);
  for (uint32_t i = 0; i < 2048; ++i)
    for (uint32_t c = 0; c < 4; ++c) ring.put(f0 + i, c, 0.5f);
  ring.end(2048);
  CaptureReader reader;
  std::vector<double> scratch(rackbridge::bridge::kMaxReadBlock);
  std::array<double, 64> l{};
  double* outs[1] = {l.data()};
  double last = 0.0;
  BlockFacts f;
  REQUIRE(directBlock(reader, &ring, 0, 10.0, 0.0, 48000.0, 64, false, scratch.data(), outs, 1, 64, f, last) == 0);
  CHECK(f.sumVolts / f.frames == doctest::Approx(5.0));
  // A torn selection read holds the last value: metered as that value.
  f = BlockFacts{};
  CHECK(tornBlock(reader, false, outs, 1, 64, last, f) == kDirectTorn);
  CHECK(f.frames == 64);
  CHECK(f.sumVolts / f.frames == doctest::Approx(5.0));
  CHECK(f.peakVolts == doctest::Approx(5.0));
  // Lost: refused, literal 0 V, metered 0 V.
  ring.setLost();
  f = BlockFacts{};
  CHECK(directBlock(reader, &ring, 0, 10.0, 0.0, 48000.0, 64, false, scratch.data(), outs, 1, 64, f, last) == kDirectNotRunning);
  CHECK(f.frames == 64);
  CHECK(f.sumVolts == 0.0);
  CHECK(f.peakVolts == 0.0);
  // A torn read after the refusal holds 0 (what was last emitted), metered 0; offline likewise.
  f = BlockFacts{};
  tornBlock(reader, false, outs, 1, 64, last, f);
  CHECK(f.frames == 64);
  CHECK(f.sumVolts == 0.0);
  f = BlockFacts{};
  tornBlock(reader, true, outs, 1, 64, last, f);
  CHECK(f.frames == 64);
  CHECK(f.sumVolts == 0.0);
  // A refused source (source 2: unresolved, not mapped, AC-coupled): zeroOutputs meters 0 V too.
  f = BlockFacts{};
  last = 0.3;
  l.fill(9.0);
  zeroOutputs(outs, 1, 64, last, f);
  CHECK(std::all_of(l.begin(), l.end(), [](double v) { return v == 0.0; }));
  CHECK(last == 0.0);
  CHECK(f.frames == 64);
  CHECK(f.sumVolts == 0.0);
}

TEST_CASE("M7: direct capture: the held reference through direct, host and back, while another instance keeps the device")
{
  struct FakeRing {};
  std::map<std::string, int> refs;
  FakeRing es8Ring;
  const auto acquire = [&](const std::string& uid) { ++refs[uid]; return &es8Ring; };
  const auto release = [&](const std::string& uid) { if (!uid.empty()) --refs[uid]; };
  Studio s = directStudio();
  const StudioTable t(s);
  const SourceChoice direct = sourceOf(s, t, "es8.in1", kPresent), host = sourceOf(s, t, "es6.in1", kPresent);
  DirectHeld<FakeRing> other, mine;   // two instances
  release(reconcileDirect(other, direct, true, true, acquire).retire);
  CHECK(refs["ES8-UID"] == 1);
  release(reconcileDirect(mine, direct, true, true, acquire).retire);
  CHECK(refs["ES8-UID"] == 2);
  CHECK(mine.ring == &es8Ring);
  // To a host-audio port: the held state is cleared before the old reference is released.
  DirectStep step = reconcileDirect(mine, host, true, true, acquire);
  CHECK(step.retire == "ES8-UID");
  CHECK(mine.uid.empty());
  CHECK(mine.ring == nullptr);   // nothing will republish the ring after its release
  release(step.retire);
  CHECK(refs["ES8-UID"] == 1);   // the other instance still holds it
  // More host polls: nothing more is released.
  for (int i = 0; i < 5; ++i) release(reconcileDirect(mine, host, true, true, acquire).retire);
  CHECK(refs["ES8-UID"] == 1);
  // Back to the same direct device: acquired again, a live ring held.
  step = reconcileDirect(mine, direct, true, true, acquire);
  CHECK(step.retire.empty());
  CHECK(mine.uid == "ES8-UID");
  CHECK(mine.ring == &es8Ring);
  CHECK(refs["ES8-UID"] == 2);
  // Off main nothing changes but `pending`.
  step = reconcileDirect(mine, host, false, true, acquire);
  CHECK(step.pending);
  CHECK(step.retire.empty());
  CHECK(mine.uid == "ES8-UID");
  CHECK(refs["ES8-UID"] == 2);
}
// ---- Task 19a fixes: the hub's HAL calls happen only after a real-time block asked (19a-R1) ----
namespace {
using rackbridge::bridge::CaptureHal;
using rackbridge::bridge::CaptureHub;
using rackbridge::bridge::CapturePermission;
using rackbridge::bridge::CaptureDeviceFacts;
using rackbridge::bridge::CaptureEvent;
// A fake HAL (no CoreAudio object is ever touched): one device "ES8-UID" with 12 inputs; every entry point counted.
// cycle() delivers one 256-frame cycle through the proc while one is started (the hub's watchdog sees a live device).
struct CountingHal final : CaptureHal {
  std::mutex m;
  AudioDeviceIOProc proc{nullptr};
  void* context{nullptr};
  bool running{false};
  CapturePermission perm{CapturePermission::Authorized};
  std::atomic<int> permissions{0}, requests{0}, factReads{0}, procs{0}, starts{0}, destroys{0}, subscribes{0};
  int calls() const { return permissions + requests + factReads + procs + starts + destroys + subscribes; }
  void setPermission(CapturePermission p) { std::lock_guard<std::mutex> g(m); perm = p; }
  CapturePermission permission() override { ++permissions; std::lock_guard<std::mutex> g(m); return perm; }
  void requestPermission() override { ++requests; }
  CaptureDeviceFacts facts(const std::string& uid) override {
    ++factReads;
    CaptureDeviceFacts f;
    if (uid != "ES8-UID") return f;
    f.found = true;
    f.device = 42;
    f.streamChannels = {12};
    f.streamIds = {100};
    f.float32 = true;
    f.rate = 48000.0;
    f.bufferFrames = 256;
    return f;
  }
  std::string createProc(const CaptureDeviceFacts&, AudioDeviceIOProc p, void* ctx, AudioDeviceIOProcID& id) override {
    ++procs;
    proc = p;
    context = ctx;
    id = reinterpret_cast<AudioDeviceIOProcID>(0x1);
    return {};
  }
  std::string start(AudioObjectID, AudioDeviceIOProcID) override { ++starts; running = true; return {}; }
  void destroyProc(AudioObjectID, AudioDeviceIOProcID) override { ++destroys; running = false; }
  void cycle() {
    if (!running) return;
    std::vector<float> data(256 * 12, 0.25f);
    AudioBufferList list{};
    list.mNumberBuffers = 1;
    list.mBuffers[0].mNumberChannels = 12;
    list.mBuffers[0].mDataByteSize = UInt32(data.size() * sizeof(float));
    list.mBuffers[0].mData = data.data();
    AudioTimeStamp ts{};
    AudioBufferList out{};
    proc(42, &ts, &list, &ts, &out, &ts, context);
  }
  void* subscribe(const CaptureDeviceFacts&, std::function<void(CaptureEvent)>) override { ++subscribes; return this; }
  void unsubscribe(void*) override {}
};
}  // namespace

TEST_CASE("M7: direct capture: construction, state loads, idle ticks and a render without idle open nothing (19a-R1)")
{
  using std::chrono::milliseconds;
  auto* hal = new CountingHal;
  CaptureHub hub{std::unique_ptr<CaptureHal>(hal)};
  const Studio s = directStudio();
  const StudioTable t(s);
  StudioConfig cfg;
  cfg.studio = s;
  // es8.in1, the default port (effectivePort(nullopt, 0)): direct on topology A, as every new instance's.
  const SourceChoice c = sourceOf(s, t, effectivePort(std::nullopt, 0), kPresent);
  REQUIRE(processingSource(c) == 1);
  // Not asked for: nothing to acquire; a held reference goes back.
  CHECK(planDirect(c, "", true, false).want.empty());
  CHECK_FALSE(planDirect(c, "", true, false).acquire);
  CHECK(planDirect(c, "ES8-UID", true, false).release);
  DirectHeld<rackbridge::bridge::CaptureRing> held;
  DirectDemand demand;
  int releases = 0;
  // The plug-in's writer path (PublishLocked under mStateMutex, on main): the transition, then the publication.
  const auto publish = [&] {
    const DirectStep step = reconcileDirect(held, c, true, demand.demanded(),
                                            [&](const std::string& uid) { return hub.acquire(uid, c.deviceName); });
    if (!step.retire.empty()) {
      hub.release(step.retire);
      ++releases;
    }
    return directPublication(cfg, t, kPresent, "es8.in1", c, held.uid, held.ring);
  };
  // OnIdle: render's request taken (a change republishes), the config poll's republication, the hub's service.
  auto now = std::chrono::steady_clock::now();
  const auto idle = [&](milliseconds dt) {
    now += dt;
    if (demand.service(now))
      publish();
    publish();
    hal->cycle();   // the device delivers between ticks while a capture runs (the hub's watchdog sees it alive)
    hub.service(now);
  };
  // The constructor (LoadConfig(true)), then a host's state load (UnserializeState) and a scan's or a set load's idle
  // ticks for ten seconds: no microphone authorization read, no device facts, no proc.
  Publication pub = publish();
  pub = publish();
  for (int i = 0; i < 20; ++i)
    idle(milliseconds(500));
  CHECK(hal->calls() == 0);
  CHECK(held.uid.empty());
  CHECK(hub.status("ES8-UID").refs == 0);
  CHECK(pub.current.source == 1);       // still a direct port: a real-time block plays 0 V and asks
  CHECK(pub.current.ring == nullptr);
  // The editor meanwhile: not "opening" (nothing is), but when it opens.
  const DirectReason waiting = directReason(c, rackbridge::bridge::CaptureDeviceState::Closed, 0, 0.0, 48000.0, 256, false, true);
  CHECK(waiting == DirectReason::Waiting);
  CHECK(directReasonText(waiting, c, "", 0, 0, 0) == "0 V: ES-8 opens when Live plays this track");
  CHECK(directReason(c, rackbridge::bridge::CaptureDeviceState::Closed, 0, 0.0, 48000.0, 256, false, false) ==
        DirectReason::Opening);
  // auval and an offline bounce: blocks without an idle tick, or offline blocks, still open nothing.
  for (int i = 0; i < 100; ++i) {
    demand.request(pub.current.source, true);   // offline
    publish();                                  // a SetState between blocks
  }
  demand.request(pub.current.source, false);    // real time, but no OnIdle runs (auval pumps no idle timer)
  publish();
  CHECK(hal->calls() == 0);
  CHECK(demand.demanded() == false);
  // A host-audio port's real-time blocks ask for nothing.
  DirectDemand hostOnly;
  hostOnly.request(0, false);
  CHECK_FALSE(hostOnly.service(now));
  // The first real-time block's request, then main's next tick: the device opens (here: authorization read, facts, a
  // proc started), and the next publication carries its ring.
  idle(milliseconds(20));   // takes the request made above
  CHECK(demand.demanded());
  CHECK(held.uid == "ES8-UID");
  CHECK(hal->permissions > 0);
  CHECK(hal->starts == 1);
  pub = publish();
  CHECK(pub.current.ring == held.ring);
  CHECK(pub.current.ring != nullptr);
  // Blocks keep asking: kept. No real-time block for kDirectUnused: given back (the publication goes without it first).
  for (int i = 0; i < 10; ++i) {
    demand.request(1, false);
    idle(milliseconds(500));
  }
  CHECK(held.uid == "ES8-UID");
  CHECK(releases == 0);
  idle(milliseconds(4000));
  CHECK(held.uid == "ES8-UID");
  idle(milliseconds(1500));   // 5.5 s since the last request
  CHECK(held.uid.empty());
  CHECK(releases == 1);
  CHECK(hal->destroys == 1);
  CHECK(hub.status("ES8-UID").refs == 0);
  pub = publish();
  CHECK(pub.current.ring == nullptr);
  // Playing again: asked, opened again at the next tick.
  demand.request(1, false);
  idle(milliseconds(20));
  CHECK(held.uid == "ES8-UID");
  CHECK(hal->starts == 2);
  hub.release(held.uid);
}
TEST_CASE("M7: direct capture: while Live's microphone access is being asked for, literal 0 V, never the trim's offset (19a-R2)")
{
  using std::chrono::milliseconds;
  auto* hal = new CountingHal;
  hal->setPermission(CapturePermission::NotDetermined);
  CaptureHub hub{std::unique_ptr<CaptureHal>(hal)};
  const Studio s = directStudio();
  const StudioTable t(s);
  const SourceChoice c = sourceOf(s, t, "es8.in1", kPresent);
  DirectHeld<rackbridge::bridge::CaptureRing> held;
  // A real-time block asked; main acquires: the hub asks macOS once and starts no capture.
  reconcileDirect(held, c, true, true, [&](const std::string& uid) { return hub.acquire(uid, c.deviceName); });
  REQUIRE(held.ring != nullptr);
  CHECK(hub.status("ES8-UID").state == rackbridge::bridge::CaptureDeviceState::Asking);
  CHECK(hal->requests == 1);
  CHECK(hal->procs == 0);
  CHECK(hal->starts == 0);
  // Render meanwhile: the held ring is published, never Running: every output literal 0.0 (not (10 x 0 + 0.5) / 10).
  rackbridge::bridge::CaptureReader reader;
  std::vector<double> scratch(rackbridge::bridge::kMaxReadBlock);
  std::array<double, 128> l{};
  double* outs[1] = {l.data()};
  BlockFacts f;
  double last = 7.0;
  for (int i = 0; i < 50; ++i) {
    l.fill(9.0);
    // Refused (a ring never opened reads no stream; one gated by the hub reads not Running): no sample reaches the trim.
    CHECK(directBlock(reader, held.ring, 0, 10.0, 0.5, 48000.0, 128, false, scratch.data(), outs, 1, 128, f, last) != 0);
    CHECK(std::all_of(l.begin(), l.end(), [](double v) { return v == 0.0; }));
  }
  CHECK(last == 0.0);
  CHECK(f.frames == 50 * 128);   // metered as 0 V (gate F #8)
  CHECK(f.sumVolts == 0.0);
  CHECK(f.peakVolts == 0.0);
  const rackbridge::bridge::CaptureDeviceStatus st = hub.status("ES8-UID");
  CHECK(directReasonText(directReason(c, st.state, st.channels, st.rate, 48000.0, 128, false), c, st.error, 0, 0, 0) ==
        "0 V: asking for microphone access for Live (answer macOS's prompt)");
  // Allowed: the capture starts at the hub's next check, and only then.
  hal->setPermission(CapturePermission::Authorized);
  hub.service(std::chrono::steady_clock::now() + milliseconds(1500));
  CHECK(hub.status("ES8-UID").state == rackbridge::bridge::CaptureDeviceState::Running);
  CHECK(hal->starts == 1);
  CHECK(held.ring->state() == rackbridge::bridge::RingState::Running);
  hub.release(held.uid);
}

// ---- M7 Task 19a (design §9.3): the capture ring and the drift controller ----
namespace {
using rackbridge::bridge::CaptureReader;
using rackbridge::bridge::CaptureRing;
using rackbridge::bridge::driftParams;
using ReadResult = CaptureReader::Result;

// A capture device on its own clock, writing `buffer` frames per cycle. Channel c of ring frame f holds
// (f mod 2^20) + c * 2^21 (exact in float), so a reader can tell every frame and every channel apart. Its clock runs
// `ppm` parts per million fast (+) or slow (-) against the host's; `jitter` delays each delivery by a pseudo-random
// 0..jitter host frames (the capture thread's scheduling). A stalled device's cycles are lost, not delivered later.
struct DriftDevice {
  CaptureRing& ring;
  uint32_t buffer;
  double ppm;
  uint32_t jitter{0};
  uint64_t due{0};     // cycles the device's clock has produced (delivered or lost)
  uint32_t seed{12345};
  bool stalled{false};
  static float value(uint64_t frame, uint32_t c) { return float(frame % (1u << 20)) + float(c) * float(1u << 21); }
  uint32_t rnd() { seed = seed * 1664525u + 1013904223u; return seed >> 8; }
  void writeCycle() {
    const uint64_t f0 = ring.begin(buffer);
    for (uint32_t i = 0; i < buffer; ++i)
      for (uint32_t c = 0; c < 4; ++c) ring.put(f0 + i, c, value(f0 + i, c));
    ring.end(buffer);
  }
  // Every cycle the device's clock has completed by host frame `t`.
  void runTo(double t) {
    const double deviceFrames = t * (1.0 + ppm * 1e-6) - double(jitter ? rnd() % jitter : 0);
    while (double((due + 1) * buffer) <= deviceFrames) {
      if (!stalled) writeCycle();
      ++due;
    }
  }
};

// One reader at `block` frames per host block; every block checked for continuity: each frame is the one after the
// previous, two after it (a skip) or the same (a repeat); anything else is a jump.
struct DriftRun {
  uint64_t blocks{0}, frames{0}, skipsSeen{0}, repeatsSeen{0}, jumps{0};
  double minFill{1e18}, maxFill{0};
  bool havePrev{false};
  float prev{0};
  void check(const float* out, uint32_t n, uint32_t channel) {
    for (uint32_t i = 0; i < n; ++i) {
      const float v = out[i] - float(channel) * float(1u << 21);
      if (havePrev) {
        const float d = std::fmod(v - prev + float(1u << 20), float(1u << 20));
        if (d == 2.f) ++skipsSeen;
        else if (d == 0.f) ++repeatsSeen;
        else if (d != 1.f) ++jumps;
      }
      prev = v;
      havePrev = true;
    }
  }
};
void playDrift(DriftDevice& dev, CaptureReader& reader, uint32_t block, uint64_t nBlocks, DriftRun& run, uint32_t channel = 1)
{
  std::array<float, rackbridge::bridge::kMaxReadBlock> out{};
  for (uint64_t k = 0; k < nBlocks; ++k) {
    dev.runTo(double(run.blocks + 1) * block);
    const ReadResult r = reader.read(dev.ring, channel, block, block, out.data());
    ++run.blocks;
    if (r != ReadResult::Played && r != ReadResult::Resync) { run.havePrev = false; continue; }
    if (run.blocks > 200) {   // past the smoothing's settling
      run.minFill = std::min(run.minFill, double(reader.fill()));
      run.maxFill = std::max(run.maxFill, double(reader.fill()));
    }
    run.check(out.data(), block, channel);
    run.frames += block;
  }
}
}  // namespace

TEST_CASE("M7: direct capture: the drift controller keeps the fill bounded at +-200 and +-1000 ppm")
{
  struct Case { double ppm; uint32_t block, buffer, jitter; };
  for (const Case c : {Case{200, 256, 128, 32}, Case{-200, 256, 128, 32}, Case{1000, 256, 128, 32}, Case{-1000, 256, 128, 32},
                       Case{200, 64, 256, 64}, Case{-200, 64, 256, 64}, Case{1000, 512, 512, 128}, Case{-1000, 512, 512, 128},
                       Case{-1000, 128, 128, 0}}) {
    CAPTURE(c.ppm);
    CAPTURE(c.block);
    CAPTURE(c.buffer);
    CaptureRing ring;
    ring.open(4, 48000.0, c.buffer);
    DriftDevice dev{ring, c.buffer, c.ppm, c.jitter};
    CaptureReader reader;
    DriftRun run;
    playDrift(dev, reader, c.block, 60 * 48000 / c.block, run);   // one minute
    const auto p = driftParams(c.block, c.buffer);
    // Continuous: every step +1, or a counted skip (+2) or repeat (0); no underrun, no resync, one join.
    CHECK(run.jumps == 0);
    CHECK(run.skipsSeen == reader.counters.skips.load());
    CHECK(run.repeatsSeen == reader.counters.repeats.load());
    CHECK(reader.counters.underruns.load() == 0);
    CHECK(reader.counters.overruns.load() == 0);
    CHECK(reader.counters.laps.load() == 0);
    CHECK(reader.counters.joins.load() == 1);
    // Bounded: the raw fill stays within the band, one device buffer and the jitter of the target, and above a block.
    CHECK(run.minFill >= double(p.target) - p.band - c.buffer - c.jitter - 2);
    CHECK(run.maxFill <= double(p.target) + p.band + c.buffer + c.jitter + 2);
    CHECK(run.minFill >= c.block);
    // The net correction is the drift, within what the fill can absorb, and it goes one way only.
    const double drift = c.ppm * 1e-6 * double(run.frames);
    const double net = double(reader.counters.skips.load()) - double(reader.counters.repeats.load());
    CHECK(std::fabs(net - drift) <= 2.0 * p.band + c.buffer + c.jitter + 2);
    // Corrections the wrong way only while the join's phase (up to half a device buffer) settles.
    CHECK((c.ppm > 0 ? reader.counters.repeats.load() : reader.counters.skips.load()) <= c.buffer / 2 + p.band);
    MESSAGE("ppm " << c.ppm << " H " << c.block << " D " << c.buffer << ": skips " << reader.counters.skips.load() << " repeats "
                   << reader.counters.repeats.load() << " (drift " << drift << ") fill " << run.minFill << ".." << run.maxFill
                   << " target " << p.target << " band " << p.band);
  }
}

TEST_CASE("M7: direct capture: the ring holds the 4096/4096 worst case: the writer never reaches frames a reader copies")
{
  // 19a-R4: at H = D = 4096 the fill at a block start reaches target + band + D (+ jitter), and a copy coinciding with
  // the proc's next cycle reads as a lap unless fill + D fits the ring. The structural rule, then ten minutes at +-200
  // ppm with a quarter-buffer of delivery jitter.
  const auto worst = driftParams(4096, 4096);
  CHECK(2 * (worst.target + worst.band + rackbridge::bridge::kMaxCaptureCycle) <= rackbridge::bridge::kCaptureFrames);
  for (const double ppm : {200.0, -200.0}) {
    CAPTURE(ppm);
    CaptureRing ring;
    ring.open(4, 48000.0, 4096);
    DriftDevice dev{ring, 4096, ppm, 1024};
    CaptureReader reader;
    DriftRun run;
    playDrift(dev, reader, 4096, 10 * 60 * 48000 / 4096, run);
    CHECK(run.jumps == 0);
    CHECK(reader.counters.underruns.load() == 0);
    CHECK(reader.counters.overruns.load() == 0);
    CHECK(reader.counters.laps.load() == 0);
    CHECK(reader.counters.joins.load() == 1);
    CHECK(run.maxFill + 4096.0 <= double(ring.frames()));   // the proc's next cycle never overwrites a frame being read
    MESSAGE("4096/4096 at " << ppm << " ppm: fill " << run.minFill << ".." << run.maxFill << " of " << ring.frames());
  }
}

TEST_CASE("M7: direct capture: delivery jitter up to a device buffer makes no back-and-forth corrections")
{
  // 19a-R5: the fill a reader samples moves in steps of one device buffer and the delivery jitter spreads it further;
  // smoothed over 8M frames that spread reached the band and the controller corrected both ways (+50 ppm at 256/256
  // with 64 frames of jitter: 8200 skips and 5160 repeats for a drift of 2880). Smoothed over 64M frames, corrections
  // go the drift's way only, apart from the join's settling.
  struct Case { double ppm; uint32_t block, buffer, jitter; };
  for (const Case c : {Case{50, 256, 256, 64}, Case{-50, 256, 256, 64}, Case{200, 32, 32, 24}, Case{-200, 64, 64, 32},
                       Case{200, 32, 32, 8}, Case{200, 512, 512, 512}}) {
    CAPTURE(c.ppm);
    CAPTURE(c.block);
    CAPTURE(c.jitter);
    CaptureRing ring;
    ring.open(4, 48000.0, c.buffer);
    DriftDevice dev{ring, c.buffer, c.ppm, c.jitter};
    CaptureReader reader;
    DriftRun run;
    playDrift(dev, reader, c.block, 5 * 60 * 48000 / c.block, run);   // five minutes
    const auto p = driftParams(c.block, c.buffer);
    CHECK(run.jumps == 0);
    CHECK(reader.counters.underruns.load() == 0);
    CHECK(reader.counters.overruns.load() == 0);
    const uint32_t wrongWay = c.ppm > 0 ? reader.counters.repeats.load() : reader.counters.skips.load();
    CHECK(wrongWay <= c.buffer / 2 + p.band);
    const double drift = std::fabs(c.ppm * 1e-6 * double(run.frames));
    CHECK(double(reader.counters.skips.load() + reader.counters.repeats.load()) <= drift + c.buffer + 2.0 * p.band + c.jitter);
    MESSAGE("ppm " << c.ppm << " H " << c.block << " D " << c.buffer << " jitter " << c.jitter << ": skips "
                   << reader.counters.skips.load() << " repeats " << reader.counters.repeats.load() << " (drift " << drift << ")");
  }
}

TEST_CASE("M7: direct capture: at most one correction per block; past that the reader resyncs, counted")
{
  // 3000 ppm at 2048-frame blocks needs six corrections per block: the controller makes one, the fill climbs past
  // 2 x target and the reader jumps back to the target (an overrun), never silently.
  CaptureRing ring;
  ring.open(4, 48000.0, 512);
  DriftDevice dev{ring, 512, 3000.0};
  CaptureReader reader;
  DriftRun run;
  playDrift(dev, reader, 2048, 60 * 48000 / 2048, run);
  CHECK(reader.counters.skips.load() <= run.blocks);
  CHECK(reader.counters.repeats.load() == 0);
  CHECK(reader.counters.overruns.load() >= 1);
  CHECK(run.jumps == reader.counters.overruns.load());
}

TEST_CASE("M7: direct capture: an underrun holds the last value, primes to the target and loses no frame")
{
  CaptureRing ring;
  ring.open(4, 48000.0, 128);
  DriftDevice dev{ring, 128, 0.0};
  CaptureReader reader;
  DriftRun run;
  playDrift(dev, reader, 256, 100, run, 0);
  REQUIRE(run.jumps == 0);
  dev.stalled = true;   // the device stops delivering (a USB hiccup): its cycles are lost
  std::array<float, 256> out{};
  ReadResult r = ReadResult::Played;
  for (int k = 0; k < 10 && r != ReadResult::Underrun; ++k) {
    dev.runTo(double(++run.blocks) * 256);
    r = reader.read(ring, 0, 256, 256, out.data());
    if (r == ReadResult::Played) run.check(out.data(), 256, 0);
  }
  REQUIRE(r == ReadResult::Underrun);
  CHECK(reader.counters.underruns.load() == 1);
  const float held = out[255];
  run.check(out.data(), 256, 0);   // what there was played on; the rest holds the last value (repeats, not jumps)
  CHECK(run.jumps == 0);
  dev.stalled = false;
  // Priming: the last value holds until the fill is back at the target; then the frame after the held one plays.
  for (int k = 0; k < 20; ++k) {
    dev.runTo(double(++run.blocks) * 256);
    r = reader.read(ring, 0, 256, 256, out.data());
    if (r != ReadResult::Priming) break;
    CHECK(out[0] == held);
    CHECK(out[255] == held);
  }
  REQUIRE(r == ReadResult::Played);
  CHECK(out[0] == held + 1.f);   // no frame skipped, none replayed
  CHECK(reader.counters.joins.load() == 1);
  CHECK(reader.counters.overruns.load() == 0);
}

TEST_CASE("M7: direct capture: a device that stops delivering holds at most 250 ms, then plays literal 0 V; it resumes cleanly")
{
  // 19a-R3: the proc stops being called (hog mode taken, a USB stream that stops, HAL I/O stopped) while the ring stays
  // Running. The last value holds for an underrun's usual length only: past the hold bound (250 ms of the stream's rate,
  // at least 2 x target) every output is literal 0 (never the trim's offset), with kDirectStalled; when the device
  // delivers again the reader primes to the target and plays the frame after the last one it played.
  CaptureRing ring;
  ring.open(4, 48000.0, 128);
  DriftDevice dev{ring, 128, 0.0};
  CaptureReader reader;
  std::vector<double> scratch(rackbridge::bridge::kMaxReadBlock);
  std::array<double, 256> l{}, r{};
  double* outs[2] = {l.data(), r.data()};
  BlockFacts f;
  double last = 0.0;
  const double gain = 10.0, offset = 0.5;   // out = frame value + 0.05: a literal 0 is never a trimmed sample
  uint64_t blocks = 0;
  const auto block = [&] {
    dev.runTo(double(++blocks) * 256);
    l.fill(9.0);
    r.fill(9.0);
    return directBlock(reader, &ring, 0, gain, offset, 48000.0, 256, false, scratch.data(), outs, 2, 256, f, last);
  };
  for (int k = 0; k < 10 && block() == kDirectPriming; ++k) {   // a new stream: 0 V until it holds the target
  }
  for (int k = 0; k < 100; ++k)
    REQUIRE(block() == 0);
  double played = l[255];   // the last frame played (the value an underrun holds)
  dev.stalled = true;
  const uint64_t bound = std::max<uint64_t>(48000 / 4, 2 * driftParams(256, 128).target);   // 12000 frames
  uint64_t heldFrames = 0;   // frames showing `played` since it was played (itself included)
  uint32_t bits = 0;
  while ((bits = block()) == 0) {   // what there was, then the last value held (an underrun, then priming)
    if (l[255] != played) {
      played = l[255];
      heldFrames = 0;
    }
    heldFrames += uint64_t(std::count(l.begin(), l.end(), played));
    REQUIRE(heldFrames <= bound + 1);
  }
  CHECK(bits == kDirectStalled);
  CHECK(heldFrames + 256 > bound);   // it held for the bound, not less
  CHECK(std::all_of(l.begin(), l.end(), [](double v) { return v == 0.0; }));
  CHECK(std::all_of(r.begin(), r.end(), [](double v) { return v == 0.0; }));
  CHECK(last == 0.0);
  CHECK(reader.counters.stalls.load() == 1);
  // Two more seconds of nothing: still literal 0 V, one stall counted.
  for (int k = 0; k < 375; ++k) {
    CHECK(block() == kDirectStalled);
    CHECK(l[0] == 0.0);
  }
  CHECK(reader.counters.stalls.load() == 1);
  // The device delivers again: 0 V while the fill climbs back to the target, then the frame after the last played one.
  dev.stalled = false;
  int k = 0;
  while ((bits = block()) == kDirectStalled && k++ < 50) {
    CHECK(l[0] == 0.0);
  }
  REQUIRE(bits == 0);
  CHECK(l[0] == doctest::Approx(played + 1.0));   // the next frame's value (+1, through the trim): none skipped or replayed
  CHECK(reader.counters.joins.load() == 1);       // the same stream, never rejoined at a stale position
  CHECK(reader.counters.overruns.load() == 0);
  for (int j = 0; j < 50; ++j)
    CHECK(block() == 0);
}

TEST_CASE("M7: direct capture: another channel of the same ring never plays the previous channel's held sample (gate F #2)")
{
  // Codex's sequence: channel 1 plays, its stream stops delivering until the reader is in underrun priming (holding
  // channel 1's last sample), then the recall selects channel 2 of the same ring and stream. The held sample is channel
  // 1's: it must not come out through channel 2's trim. DriftDevice's channel 2 values are >= 2^21, channel 1's < 2^20.
  CaptureRing ring;
  ring.open(4, 48000.0, 128);
  DriftDevice dev{ring, 128, 0.0};
  CaptureReader reader;
  std::vector<double> scratch(rackbridge::bridge::kMaxReadBlock);
  std::array<double, 256> l{};
  double* outs[1] = {l.data()};
  BlockFacts f;
  double last = 0.0;
  uint64_t blocks = 0;
  const auto block = [&](int channel) {
    dev.runTo(double(++blocks) * 256);
    l.fill(9.0);
    return directBlock(reader, &ring, channel, 10.0, 0.0, 48000.0, 256, false, scratch.data(), outs, 1, 256, f, last);
  };
  for (int k = 0; k < 10 && block(0) == kDirectPriming; ++k) {
  }
  for (int k = 0; k < 20; ++k)
    REQUIRE(block(0) == 0);
  dev.stalled = true;
  const uint32_t underruns = reader.counters.underruns.load();
  for (int k = 0; k < 10 && reader.counters.underruns.load() == underruns; ++k)
    REQUIRE(block(0) == 0);
  REQUIRE(reader.counters.underruns.load() == underruns + 1);   // priming now, holding channel 1's last sample
  const double ch2 = double(1u << 21);   // the smallest channel-2 value (through gain 10, / 10)
  for (int k = 0; k < 4; ++k) {   // channel 2 while channel 1's stream is still stalled: literal 0 or channel 2's own
    const uint32_t bits = block(1);
    CHECK((bits == 0 || bits == kDirectPriming));
    CHECK(std::all_of(l.begin(), l.end(), [&](double v) { return v == 0.0 || v >= ch2; }));
  }
  dev.stalled = false;
  for (int k = 0; k < 20; ++k) {
    block(1);
    CHECK(std::all_of(l.begin(), l.end(), [&](double v) { return v == 0.0 || v >= ch2; }));
  }
  CHECK(block(1) == 0);
  CHECK(l[0] >= ch2);
}

TEST_CASE("M7: direct capture: a reader that stalls is overrun and resyncs; one the writer laps mid-copy too")
{
  CaptureRing ring(1024);
  ring.open(4, 48000.0, 16);
  DriftDevice dev{ring, 16, 0.0};
  CaptureReader reader;
  DriftRun run;
  playDrift(dev, reader, 16, 20, run, 0);
  const uint32_t target = driftParams(16, 16).target;
  // The host stops calling for 100 blocks (the track was not processed): the fill passes 2 x target, the reader jumps.
  dev.runTo(120.0 * 16);
  std::array<float, 16> out{};
  CHECK(reader.read(ring, 0, 16, 16, out.data()) == ReadResult::Resync);
  CHECK(reader.counters.overruns.load() == 1);
  CHECK(double(reader.fill()) == double(target));
  CHECK(out[0] == float(ring.written() - target));   // played from the target on
  // The writer announces a cycle that overwrites the frames the reader is copying (a lap): this block holds, the
  // reader rejoins at the target.
  ring.begin(1024);
  CHECK(reader.read(ring, 0, 16, 16, out.data()) == ReadResult::Resync);
  CHECK(reader.counters.laps.load() == 1);
  CHECK(out[0] == out[15]);   // held, not the torn copy
  ring.end(1024);
}

TEST_CASE("M7: direct capture: a reader joining late starts at the target; two readers keep their own positions")
{
  CaptureRing ring;
  ring.open(4, 48000.0, 128);
  DriftDevice dev{ring, 128, 150.0, 32};
  CaptureReader first, late;
  DriftRun a, b;
  std::array<float, 256> outA{};
  std::array<float, 64> outB{};
  // 64-frame steps of host time: the first instance reads 256 every fourth step, the late one 64 every step once it is
  // there (another track on another ES-8 input, its own block size).
  for (uint64_t step = 1; step <= 4 * 2000 + 4 * 8000; ++step) {
    dev.runTo(double(step) * 64);
    if (step % 4 == 0) {
      const ReadResult r = first.read(ring, 1, 256, 256, outA.data());
      if (ring.written() < 2 * driftParams(256, 128).target) continue;   // the stream's first frames: priming
      CHECK(r == ReadResult::Played);
      a.check(outA.data(), 256, 1);
    }
    if (step == 4 * 2000) {   // 10.7 s in: the late reader plays at once, at its target
      CHECK(late.read(ring, 2, 64, 64, outB.data()) == ReadResult::Played);
      CHECK(double(late.fill()) == double(driftParams(64, 128).target));
      CHECK(outB[0] - float(2u << 21) == float((ring.written() - driftParams(64, 128).target) % (1u << 20)));
      b.check(outB.data(), 64, 2);
    } else if (step > 4 * 2000) {
      CHECK(late.read(ring, 2, 64, 64, outB.data()) == ReadResult::Played);
      b.check(outB.data(), 64, 2);
    }
  }
  CHECK(a.jumps == 0);
  CHECK(b.jumps == 0);
  CHECK(first.counters.joins.load() == 1);
  CHECK(late.counters.joins.load() == 1);
  CHECK(first.counters.underruns.load() + late.counters.underruns.load() == 0);
  CHECK(first.counters.overruns.load() + late.counters.overruns.load() == 0);
  CHECK(first.counters.repeats.load() <= 128 / 2 + driftParams(256, 128).band);   // only the joins' phase settling
  CHECK(late.counters.repeats.load() <= 128 / 2 + driftParams(64, 128).band);
  CHECK(first.position() != late.position());   // each its own target behind the same writer
}

TEST_CASE("M7: direct capture: a reopened ring (a new epoch) makes every reader rejoin; a fresh one primes")
{
  CaptureRing ring;
  CaptureReader reader;
  std::array<float, 256> out{};
  ring.open(4, 48000.0, 128);
  CHECK(reader.read(ring, 0, 256, 256, out.data()) == ReadResult::Priming);   // nothing written yet: 0 held
  CHECK(out[0] == 0.f);
  DriftDevice dev{ring, 128, 0.0};
  dev.runTo(4096);
  CHECK(reader.read(ring, 0, 256, 256, out.data()) == ReadResult::Played);
  ring.setLost();
  ring.open(4, 48000.0, 128);   // the hub reopened it after a loss: what came before is another stream
  CHECK(reader.read(ring, 0, 256, 256, out.data()) == ReadResult::Priming);
  dev.runTo(8192);
  CHECK(reader.read(ring, 0, 256, 256, out.data()) == ReadResult::Played);
  CHECK(reader.counters.joins.load() == 2);
  // A channel past the ring's kept channels reads silence (the plug-in refuses it first, with its own text).
  CHECK(reader.read(ring, 9, 256, 256, out.data()) == ReadResult::Discarded);
  CHECK(out[0] == 0.f);
}

TEST_CASE("M7: direct capture: a writer thread and two reader threads: no torn block (TSan build too)")
{
  CaptureRing ring(4096);
  ring.open(4, 48000.0, 128);
  std::atomic<bool> stop{false};
  std::thread writer([&] {
    DriftDevice dev{ring, 128, 0.0};
    while (!stop.load()) {
      dev.writeCycle();
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  });
  auto reader = [&](uint32_t channel, uint32_t block, uint64_t& torn, uint64_t& played) {
    CaptureReader r;
    std::array<float, 256> out{};
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < until) {
      if (r.read(ring, channel, block, block, out.data()) == ReadResult::Played) {
        ++played;
        for (uint32_t i = 0; i + 1 < block; ++i) {
          const float d = out[i + 1] - out[i];
          if (!(d == 1.f || (i + 2 == block && d == 0.f) || out[i + 1] < out[i] - float(1u << 19))) ++torn;
        }
        if (std::fmod(out[0], float(1u << 21)) != out[0] - float(channel) * float(1u << 21)) ++torn;
      }
      std::this_thread::sleep_for(std::chrono::microseconds(block == 64 ? 100 : 400));
    }
  };
  uint64_t torn1 = 0, torn2 = 0, played1 = 0, played2 = 0;
  std::thread r1([&] { reader(1, 64, torn1, played1); });
  std::thread r2([&] { reader(3, 256, torn2, played2); });
  r1.join();
  r2.join();
  stop.store(true);
  writer.join();
  CHECK(torn1 == 0);
  CHECK(torn2 == 0);
  CHECK(played1 > 0);
  CHECK(played2 > 0);
}

namespace {
// Interposes on a CaptureRing's accessors: runs `hook` when accessor call number `fireAt` is made (before it loads), so
// a reopen can land between any two loads of one read.
struct RacingRing {
  CaptureRing& r;
  int fireAt;
  std::function<void()> hook;
  mutable int calls{0};
  void tick() const { if (++calls == fireAt && hook) hook(); }
  uint32_t generation() const { tick(); return r.generation(); }
  bool stable(uint32_t g) const { tick(); return r.stable(g); }
  uint64_t incarnation() const { tick(); return r.incarnation(); }
  uint32_t bufferFrames() const { tick(); return r.bufferFrames(); }
  uint32_t channels() const { tick(); return r.channels(); }
  uint64_t written() const { tick(); return r.written(); }
  uint64_t writing() const { tick(); return r.writing(); }
  uint64_t epochStart() const { tick(); return r.epochStart(); }
  uint32_t frames() const { tick(); return r.frames(); }
  double rate() const { tick(); return r.rate(); }
  rackbridge::bridge::RingState state() const { tick(); return r.state(); }
  float at(uint64_t f, uint32_t c) const { tick(); return r.at(f, c); }
};
// A new stream after a reopen: every sample negative, so a block that mixes it with the old stream (all >= 0) shows.
void writeNegative(CaptureRing& ring, uint32_t frames) {
  const uint64_t f0 = ring.begin(frames);
  for (uint32_t i = 0; i < frames; ++i)
    for (uint32_t c = 0; c < 4; ++c) ring.put(f0 + i, c, -1.f - float(i));
  ring.end(frames);
}
}  // namespace

TEST_CASE("M7: direct capture: a reopen between any two loads of a read never plays a mixed or stale block")
{
  int callsInARead = 0;
  {
    CaptureRing ring;
    ring.open(4, 48000.0, 128);
    DriftDevice dev{ring, 128, 0.0};
    CaptureReader reader;
    dev.runTo(4096);
    std::array<float, 64> out{};
    reader.read(ring, 1, 64, 64, out.data());
    RacingRing count{ring, -1, nullptr};
    reader.read(count, 1, 64, 64, out.data());
    callsInARead = count.calls;
  }
  REQUIRE(callsInARead > 64);
  for (int fireAt = 1; fireAt <= callsInARead; ++fireAt) {
    CAPTURE(fireAt);
    CaptureRing ring;
    ring.open(4, 48000.0, 128);
    DriftDevice dev{ring, 128, 0.0};
    CaptureReader reader;
    dev.runTo(4096);
    std::array<float, 64> out{};
    REQUIRE(reader.read(ring, 1, 64, 64, out.data()) == ReadResult::Played);
    // The hub reopens the ring (a loss, then the device back) and the new stream already holds plenty.
    RacingRing racing{ring, fireAt, [&] { ring.setLost(); ring.open(4, 48000.0, 128); writeNegative(ring, 2048); }};
    const ReadResult r = reader.read(racing, 1, 64, 64, out.data());
    REQUIRE(racing.calls >= fireAt);   // the hook ran inside this read
    if (r == ReadResult::Discarded) {
      for (float v : out) CHECK(v == 0.f);   // silence, not the trim's offset of a stale sample
    } else {
      // The reopen came before the read's first load (all new samples) or after its last guarded one (all old): one
      // stream either way, never both.
      CHECK(r == ReadResult::Played);
      const bool allOld = std::all_of(out.begin(), out.end(), [](float v) { return v >= 0.f; });
      const bool allNew = std::all_of(out.begin(), out.end(), [](float v) { return v < 0.f; });
      CHECK((allOld || allNew));
    }
    // The next block is the new stream only (or the target's priming, 0), never the old one.
    const ReadResult next = reader.read(ring, 1, 64, 64, out.data());
    CHECK((next == ReadResult::Played || next == ReadResult::Priming));
    for (float v : out) CHECK(v <= 0.f);
  }
}

TEST_CASE("M7: direct capture: a new ring at a freed ring's address is a new stream (direct, host, direct)")
{
  alignas(CaptureRing) unsigned char storage[sizeof(CaptureRing)];
  for (const bool hostBlockBetween : {true, false}) {
    CAPTURE(hostBlockBetween);
    CaptureReader reader;
    std::array<float, 16> out{};
    auto* a = new (storage) CaptureRing(1024);
    a->open(4, 48000.0, 16);
    DriftDevice devA{*a, 16, 0.0};
    devA.runTo(900);
    REQUIRE(reader.read(*a, 0, 16, 16, out.data()) == ReadResult::Played);
    if (hostBlockBetween) reader.rejoin();   // the instance moved to a host-audio port; its direct reference released
    a->~CaptureRing();
    auto* b = new (storage) CaptureRing(1024);   // a later direct selection: the same address, generation 2 again
    REQUIRE(static_cast<void*>(a) == static_cast<void*>(b));
    b->open(4, 48000.0, 16);
    writeNegative(*b, 16);   // less than the target: the reader must wait, not read its old position
    CHECK(reader.read(*b, 0, 16, 16, out.data()) == ReadResult::Priming);
    for (float v : out) CHECK(v == 0.f);
    writeNegative(*b, 64);
    CHECK(reader.read(*b, 0, 16, 16, out.data()) == ReadResult::Played);
    for (float v : out) CHECK(v < 0.f);
    b->~CaptureRing();
  }
}

namespace {
// Gates through the drift controller: channel 0 highs of 2 samples (period 7), channel 1 lows of 2 samples (period 7),
// channel 2 one-sample pulses (period 9). Writes `buffer` frames per cycle like DriftDevice.
float gateValue(uint64_t f, uint32_t c) {
  if (c == 0) return (f % 7) < 2 ? 1.f : 0.f;
  if (c == 1) return (f % 7) < 2 ? 0.f : 1.f;
  return (f % 9) == 0 ? 1.f : 0.f;
}
struct Phases { std::vector<uint32_t> high, low; uint32_t rising{0}; };
Phases phases(const std::vector<float>& v) {
  Phases p;
  uint32_t run = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    ++run;
    if (i + 1 == v.size() || v[i + 1] != v[i]) {
      if (i + 1 < v.size() && run > 0 && i + 1 > run) (v[i] > 0.5f ? p.high : p.low).push_back(run);   // whole phases only
      if (i + 1 < v.size() && v[i + 1] > 0.5f) ++p.rising;
      run = 0;
    }
  }
  return p;
}
}  // namespace

TEST_CASE("M7: direct capture: gates of at least 2 samples survive every skip and repeat; a 1-sample pulse may not")
{
  for (const double ppm : {3000.0, -3000.0}) {
    CAPTURE(ppm);
    CaptureRing ring;
    ring.open(4, 48000.0, 64);
    struct GateWriter {
      CaptureRing& ring;
      double ppm;
      uint64_t due{0};
      void runTo(double t) {
        while (double((due + 1) * 64) <= t * (1.0 + ppm * 1e-6)) {
          const uint64_t f0 = ring.begin(64);
          for (uint32_t i = 0; i < 64; ++i)
            for (uint32_t c = 0; c < 4; ++c) ring.put(f0 + i, c, gateValue(f0 + i, c));
          ring.end(64);
          ++due;
        }
      }
    } dev{ring, ppm};
    // One reader per channel (three tracks on three ES-8 inputs): each corrects on its own schedule.
    std::array<CaptureReader, 3> readers;
    std::array<std::vector<float>, 3> played;
    std::array<uint64_t, 3> first{}, last{};
    std::array<float, 64> out{};
    for (uint64_t k = 1; k <= 10 * 48000 / 64; ++k) {   // ten seconds at 64-frame blocks: corrections at every phase
      dev.runTo(double(k) * 64);
      for (uint32_t c = 0; c < 3; ++c) {
        const bool joined = readers[c].counters.joins.load() > 0;   // position() means something only once joined
        const uint64_t before = readers[c].position();
        if (readers[c].read(ring, c, 64, 64, out.data()) != ReadResult::Played || !joined) continue;
        if (played[c].empty()) first[c] = before;
        played[c].insert(played[c].end(), out.begin(), out.end());
        last[c] = readers[c].position();
      }
    }
    std::array<uint32_t, 3> sourceRising{};
    for (uint32_t c = 0; c < 3; ++c) {
      CHECK(readers[c].counters.skips.load() + readers[c].counters.repeats.load() > 300);
      CHECK(readers[c].counters.underruns.load() == 0);
      CHECK(readers[c].counters.overruns.load() == 0);
      for (uint64_t f = first[c] + 1; f < last[c]; ++f)
        sourceRising[c] += (gateValue(f, c) > 0.5f && gateValue(f - 1, c) < 0.5f) ? 1u : 0u;
    }
    const Phases g0 = phases(played[0]), g1 = phases(played[1]), g2 = phases(played[2]);
    for (uint32_t h : g0.high) CHECK((h >= 1 && h <= 3));   // a 2-sample high: 1 after a skip, 3 after a repeat, never gone
    for (uint32_t l : g0.low) CHECK((l >= 4 && l <= 6));    // a merged pair of highs would show a low of 10 or more
    for (uint32_t l : g1.low) CHECK((l >= 1 && l <= 3));    // the same for 2-sample lows
    for (uint32_t h : g1.high) CHECK((h >= 4 && h <= 6));
    CHECK(std::abs(int(g0.rising) - int(sourceRising[0])) <= 1);   // no edge lost or added
    CHECK(std::abs(int(g1.rising) - int(sourceRising[1])) <= 1);
    if (ppm < 0) {
      CHECK(std::abs(int(g2.rising) - int(sourceRising[2])) <= 1);   // repeats never drop a pulse
    } else {
      CHECK(int(g2.rising) >= int(sourceRising[2]) - int(readers[2].counters.skips.load()) - 1);   // a skip can drop one
      CHECK(int(g2.rising) < int(sourceRising[2]));   // and over ten seconds some were dropped: the limit is real
    }
  }
}

TEST_CASE("M7: direct capture: a reopen to another rate between any two steps of a direct block is literal 0 V or the old stream")
{
  // directBlock admits the block against the stream its one read used: a reopen at 96 kHz landing anywhere (before the
  // read, between its loads, after its copy) never plays the new stream at 48 kHz and never plays the trim's offset.
  const double gain = 1e-7, offset = 0.5;   // old samples (>= 2^21) read > 0.07 out; the offset alone 0.05
  const auto run = [&](int fireAt, int& calls, std::array<double, 2048>& out, uint32_t& bits) {
    CaptureRing ring;
    ring.open(4, 48000.0, 128);
    DriftDevice dev{ring, 128, 0.0};
    dev.runTo(16384);
    CaptureReader reader;
    std::vector<double> scratch(rackbridge::bridge::kMaxReadBlock);
    rackbridge::input::BlockFacts f;
    double last = 0.0;
    double* outs[1] = {out.data()};
    REQUIRE(rackbridge::input::directBlock(reader, &ring, 1, gain, offset, 48000.0, 2048, false, scratch.data(), outs, 1, 2048, f,
                                           last) == 0);
    dev.runTo(16384 + 2048);
    RacingRing racing{ring, fireAt, [&] { ring.setLost(); ring.open(4, 96000.0, 128); writeNegative(ring, 4096); }};
    out.fill(9.0);
    bits = rackbridge::input::directBlock(reader, &racing, 1, gain, offset, 48000.0, 2048, false, scratch.data(), outs, 1, 2048, f,
                                          last);
    calls = racing.calls;
  };
  int calls = 0;
  uint32_t bits = 0;
  std::array<double, 2048> out{};
  run(-1, calls, out, bits);   // count the accessor calls of one direct block
  REQUIRE(bits == 0);
  REQUIRE(calls > 2048);
  for (int fireAt = 1; fireAt <= calls; fireAt += (fireAt < 40 || fireAt > calls - 40) ? 1 : 97) {
    CAPTURE(fireAt);
    int n = 0;
    run(fireAt, n, out, bits);
    if (bits != 0)
      CHECK(std::all_of(out.begin(), out.end(), [](double v) { return v == 0.0; }));
    else
      CHECK(std::all_of(out.begin(), out.end(), [](double v) { return v > 0.06; }));   // all of the old 48 kHz stream
  }
}

TEST_CASE("M7: direct capture: one controller decision per host block: 4096-frame blocks at 0 ppm make no correction")
{
  CaptureRing ring;
  ring.open(4, 48000.0, 128);
  DriftDevice dev{ring, 128, 0.0, 32};
  CaptureReader reader;
  DriftRun run;
  playDrift(dev, reader, 4096, 1000, run);   // 85 s of Live at its largest supported buffer
  const auto p = driftParams(4096, 128);
  CHECK(reader.counters.skips.load() == 0);
  CHECK(reader.counters.repeats.load() == 0);
  CHECK(reader.counters.underruns.load() == 0);
  CHECK(reader.counters.overruns.load() + reader.counters.laps.load() == 0);
  CHECK(run.jumps == 0);
  CHECK(run.minFill >= double(p.target) - p.band - 128 - 32 - 2);
  CHECK(run.maxFill <= double(p.target) + p.band + 128 + 32 + 2);
  // And at +-200 ppm the corrections are the drift, one per block at most.
  for (const double ppm : {200.0, -200.0}) {
    CaptureRing r2;
    r2.open(4, 48000.0, 128);
    DriftDevice d2{r2, 128, ppm, 32};
    CaptureReader rd;
    DriftRun run2;
    playDrift(d2, rd, 4096, 1000, run2);
    const double drift = ppm * 1e-6 * double(run2.frames);
    const double net = double(rd.counters.skips.load()) - double(rd.counters.repeats.load());
    CHECK(run2.jumps == 0);
    CHECK(rd.counters.skips.load() + rd.counters.repeats.load() <= run2.blocks);
    CHECK(std::fabs(net - drift) <= 2.0 * p.band + 128 + 32 + 2);
  }
}

TEST_CASE("M7: direct capture: the render pins never let main free a ring a block still reads (ASan, TSan)")
{
  struct Box { std::atomic<uint64_t> value{0}; };
  std::atomic<Box*> published{new Box};
  RenderPins pins;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> reads{0};
  auto render = [&] {
    while (!stop.load(std::memory_order_relaxed)) {
      pins.enter();
      Box* b = published.load(std::memory_order_acquire);
      for (int k = 0; k < 64; ++k) (void)b->value.load(std::memory_order_relaxed);   // a block's worth of reads
      b->value.fetch_add(1, std::memory_order_relaxed);   // a freed box: ASan's heap-use-after-free
      pins.leave();
      reads.fetch_add(1, std::memory_order_relaxed);
    }
  };
  std::thread r1(render), r2(render);
  std::vector<Box*> pending;
  for (int i = 0; i < 20000; ++i) {
    Box* old = published.exchange(new Box, std::memory_order_acq_rel);   // main publishes a selection without `old`
    pending.push_back(old);
    if (pins.drained(std::chrono::milliseconds(100))) {
      for (Box* p : pending) delete p;   // main releases the references
      pending.clear();
    }
  }
  stop.store(true);
  r1.join();
  r2.join();
  for (Box* p : pending) delete p;
  delete published.load();
  CHECK(reads.load() > 0);
}

TEST_CASE("M7: direct capture: an AC-coupled input never reaches the hub (Decision 56)")
{
  Studio s = directStudio();
  StudioModule es3;   // the fixture's ES-6 needs a clock on its device (studioError): an ES-3 on the Clarett's outs 11-18
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev2";
  es3.outs = {11, 12, 13, 14, 15, 16, 17, 18};
  s.modules.push_back(es3);
  for (StudioModule& m : s.modules)
    if (m.id == "es6") m.host = "es3";   // Phase H (config v4): an ES-6 records the module whose header it is on
  s.devices.push_back({"dev3", "MOTU-UID", "UltraLite-mk5"});
  StudioModule g;
  g.id = "generic";
  g.type = ModuleType::Generic;
  g.label = "MOTU";
  g.device = "dev3";
  g.ins = {1, 2};
  g.inVolts = 5.0;
  g.inDc = false;
  s.modules.push_back(g);
  REQUIRE(studioError(s) == "");
  struct FakeRing {};
  FakeRing ring;
  int acquired = 0;
  const auto acquire = [&](const std::string&) { ++acquired; return &ring; };
  const auto release = [](const std::string&) {};   // the hub's release: nothing to count here
  const SourceChoice c = sourceOf(s, StudioTable(s), "generic.in1", kPresent);
  CHECK(c.known);
  CHECK(c.acCoupled);
  CHECK(c.source == InputSource::Direct);   // a foreign device: the rule names it ...
  const DirectPlan p = planDirect(c, "", true, true);
  CHECK(p.want.empty());                    // ... and nothing is wanted, acquired or retried
  CHECK_FALSE(p.acquire);
  CHECK_FALSE(p.pending);
  CHECK(processingSource(c) == 2);
  DirectHeld<FakeRing> held;
  for (int i = 0; i < 3; ++i)               // the config poll, OnIdle and a recall
  {
    const DirectStep step = reconcileDirect(held, c, true, true, acquire);
    CHECK(step.retire.empty());
    CHECK_FALSE(step.pending);
  }
  CHECK(acquired == 0);
  CHECK(held.uid.empty());
  CHECK(held.ring == nullptr);
  CHECK(directReason(c, rackbridge::bridge::CaptureDeviceState::Running, 12, 48000.0, 48000.0, 256, false) ==
        DirectReason::AcCoupled);
  CHECK(directReasonText(DirectReason::AcCoupled, c, "", 0, 0, 0) == "0 V: MOTU in 1: AC-coupled: cannot carry CV");
  // From a held direct ES-8 port to the AC-coupled one: the reference is retired, none taken.
  release(reconcileDirect(held, sourceOf(s, StudioTable(s), "es8.in1", kPresent), true, true, acquire).retire);
  CHECK(acquired == 1);
  const DirectStep away = reconcileDirect(held, c, true, true, acquire);
  CHECK(away.retire == "ES8-UID");
  CHECK(acquired == 1);
  CHECK(held.ring == nullptr);
  // The same input with inDc true: an ordinary direct port, acquired, its snapshot direct.
  s.modules.back().inDc = true;
  const SourceChoice dc = sourceOf(s, StudioTable(s), "generic.in1", kPresent);
  CHECK_FALSE(dc.acCoupled);
  CHECK(processingSource(dc) == 1);
  CHECK(reconcileDirect(held, dc, true, true, acquire).retire.empty());
  CHECK(acquired == 2);
  CHECK(held.uid == "MOTU-UID");
  // On Live's device (host audio) an AC-coupled port still publishes silence.
  s.modules.back().inDc = false;
  s.liveDevice = {"MOTU-UID", "UltraLite-mk5", 1};
  CHECK(processingSource(sourceOf(s, StudioTable(s), "generic.in1", kPresent)) == 2);
}

TEST_CASE("M7: direct capture: a recalled chunk naming an AC-coupled input on a foreign device keeps it and publishes source 2")
{
  StudioConfig c = studioConfig();   // Live on the Clarett; the MOTU (generic, 5 V) on its own device
  c.studio.modules[2].inDc = false;  // its inputs AC-coupled
  const std::vector<NamedDevice> present{{"ES8-UID", "ES-8"}, {"MOTU-UID", "UltraLite-mk5"}, {"CL-UID", "Clarett 8Pre"}};
  std::vector<uint8_t> chunk = chunkHeader(std::string("generic.in1"));
  const double params[1] = {0.0};
  const uint8_t* pb = reinterpret_cast<const uint8_t*>(params);
  chunk.insert(chunk.end(), pb, pb + sizeof params);
  ChunkState st;
  std::string error;
  REQUIRE(parseChunk(chunk.data(), chunk.size(), 0, st, error));
  REQUIRE(st.inputPort == std::optional<std::string>("generic.in1"));
  const std::string port = effectivePort(st.inputPort, 0);
  rackbridge::bridge::CaptureRing ring(1024);
  int acquired = 0;
  const auto acquire = [&](const std::string&) { ++acquired; return &ring; };
  DirectHeld<rackbridge::bridge::CaptureRing> held;
  StudioTable t(c.studio);
  SourceChoice sc = sourceOf(c.studio, t, port, present);
  CHECK(reconcileDirect(held, sc, true, true, acquire).retire.empty());
  Publication p = directPublication(c, t, present, port, sc, held.uid, held.ring);
  CHECK(p.current.source == 2);
  CHECK(p.current.ring == nullptr);
  CHECK(acquired == 0);
  CHECK(chunkHeader(st.inputPort) == chunkHeader(std::string("generic.in1")));   // the name survives a save
  CHECK(directReasonText(directReason(sc, rackbridge::bridge::CaptureDeviceState::Closed, 0, 0.0, 48000.0, 256, false), sc, "", 0, 0,
                         0) == "0 V: MOTU in 1: AC-coupled: cannot carry CV");
  // The es8 snapshots: es8.in1..4 are on the ES-8 (direct, not held: no ring yet, "opening").
  CHECK(p.es8[0].source == 1);
  CHECK(p.es8[0].captureChannel == 0);
  CHECK(p.es8[0].ring == nullptr);
  // The same input DC-coupled: an ordinary direct port at its own 5 V, the held ring in its snapshot.
  c.studio.modules[2].inDc = true;
  t = StudioTable(c.studio);
  sc = sourceOf(c.studio, t, port, present);
  CHECK(reconcileDirect(held, sc, true, true, acquire).retire.empty());
  CHECK(acquired == 1);
  p = directPublication(c, t, present, port, sc, held.uid, held.ring);
  CHECK(p.current.source == 1);
  CHECK(p.current.gain == 5.f);
  CHECK(p.current.captureChannel == 0);
  CHECK(p.current.ring == &ring);
  CHECK(p.es8[0].ring == nullptr);   // another device's ports never carry this ring
  // A host-audio port (Live's device) carries no ring and source 0.
  c.studio.liveDevice = {"MOTU-UID", "UltraLite-mk5", 1};
  t = StudioTable(c.studio);
  sc = sourceOf(c.studio, t, port, present);
  p = directPublication(c, t, present, port, sc, held.uid, held.ring);
  CHECK(p.current.source == 0);
  CHECK(p.current.ring == nullptr);
}
