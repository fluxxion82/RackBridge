#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "input_effect_core.h"

#include <array>
#include <cmath>
#include <optional>
#include <vector>
#include <atomic>
#include <mutex>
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

// Fields of one publication carry its serial twice more (channel and gain), so a mixed read shows.
InputProcessing stamped(uint32_t serial, int salt)
{
  InputProcessing p;
  p.valid = true;
  p.channel = int16_t((serial + uint32_t(salt)) % 30000);
  p.gain = float(serial % 100000) + float(salt) / 8.f;
  p.offset = -float(salt);
  p.es8Index = int8_t(salt == 0 ? 0 : salt - 1);   // the current port is an es8 input: automation applies
  return p;
}
bool onePublication(const InputProcessing& cur, const std::array<InputProcessing, 4>& es8)
{
  const auto ok = [](const InputProcessing& p, uint32_t serial, int salt) {
    const InputProcessing want = stamped(serial, salt);
    return p.selectionSerial == serial && p.channel == want.channel && p.gain == want.gain && p.offset == want.offset &&
           p.es8Index == want.es8Index;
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
