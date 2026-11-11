// M4 routes through the Renderer: golden timelines driven by synthetic ES-8 input buffers (design §3, §5, §10).
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "rackbridge/es5.h"
#include "rackbridge/renderer.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <vector>
using namespace rackbridge;

namespace {
constexpr int kChans = 8;      // ES-8 out N on device channel N - 1
constexpr int kFrames = 256;
constexpr double kRate = 48000.0;
constexpr int kFade = 480;     // 10 ms at 48 kHz

HardwareMap map(bool es5 = false) {
  HardwareMap m;
  for (int i = 0; i < 8; ++i) m.es8OutChannel[size_t(i)] = i;
  m.es5Enabled = es5;
  return m;
}
PortId out(int n) { return PortId{V01Port::Es8Out, uint8_t(n)}; }
Route route(uint16_t id, RouteDest d, uint8_t index, uint8_t source = 1, float amount = 1.f, float offset = 0.f) {
  Route r;
  r.id = id;
  r.dest = d;
  r.index = index;
  r.source = source;
  r.amount = amount;
  r.offset = offset;
  return r;
}
Command lease(uint32_t id, uint16_t mask, uint32_t revision) {
  Command c;
  c.type = CommandType::SetLease;
  c.instanceId = id;
  c.ports = maskPorts(mask);
  c.revision = revision;
  return c;
}
// A voice's pitch as the producer sends it: the level from the table or Linear, the note in ppq.
Command pitch(uint32_t id, int port, double note, const std::array<float, kTableNotes>* table, uint32_t revision = 0) {
  Command c;
  c.type = CommandType::SetCv;
  c.instanceId = id;
  c.revision = revision;
  c.port = out(port);
  c.ppq = note;
  c.flags = kSetCvPitch;
  c.value = table ? tableAt(*table, note) : linearPitch(note);
  if (table) c.flags = uint8_t(c.flags | kSetCvRaw);
  return c;
}
Command cv(uint32_t id, int port, float value, uint8_t flags = 0, uint32_t revision = 0) {
  Command c;
  c.type = CommandType::SetCv;
  c.instanceId = id;
  c.revision = revision;
  c.port = out(port);
  c.value = value;
  c.flags = flags;
  return c;
}
std::array<float, kTableNotes> doubledTable() {   // 2 V per octave from note 60 at 0 V: far from Linear on purpose
  std::array<float, kTableNotes> t{};
  for (int n = 0; n < kTableNotes; ++n) t[size_t(n)] = float((n - 60) * 0.2 / 12.0);
  return t;
}

// A renderer, its output buffers and four ES-8 inputs, each a function of the absolute frame (volts), rendered in
// kFrames cycles. `valid` and `held` are the cycle's input masks. Every output channel is recorded.
struct Timeline {
  std::unique_ptr<Renderer> r{std::make_unique<Renderer>()};
  std::array<std::function<double(int64_t)>, 4> in{};
  uint8_t valid{0x0f}, held{0}, heldOutputs{0};
  int64_t sample{0};
  std::vector<std::vector<float>> rec = std::vector<std::vector<float>>(kChans);
  explicit Timeline(bool es5 = false) {
    r->setSampleRate(kRate);
    r->setHardwareMap(map(es5));
    for (auto& f : in) f = [](int64_t) { return 0.0; };
  }
  void cycles(int n) {
    std::vector<std::vector<float>> buf(kChans, std::vector<float>(kFrames, 0.f));
    std::vector<float*> ptrs;
    for (auto& b : buf) ptrs.push_back(b.data());
    std::array<std::vector<float>, 4> volts;
    for (int c = 0; c < n; ++c) {
      RouteInputs ri;
      for (int i = 0; i < 4; ++i) {
        volts[size_t(i)].resize(kFrames);
        for (int f = 0; f < kFrames; ++f) volts[size_t(i)][size_t(f)] = float(in[size_t(i)](sample + f));
        ri.volts[size_t(i)] = volts[size_t(i)].data();
      }
      ri.valid = valid;
      ri.held = held;
      ri.heldOutputs = maskPorts(heldOutputs);
      r->render(sample, kFrames, ptrs.data(), kChans, ri);
      for (int ch = 0; ch < kChans; ++ch) rec[size_t(ch)].insert(rec[size_t(ch)].end(), buf[size_t(ch)].begin(), buf[size_t(ch)].end());
      sample += kFrames;
    }
  }
  float at(int port, int64_t frame) const { return rec[size_t(port - 1)][size_t(frame)]; }
  float last(int port) const { return rec[size_t(port - 1)].back(); }
};
}  // namespace

TEST_CASE("routes timeline: a Mixer sums two inputs through its output trim, fading in over 10 ms") {
  Timeline t;
  HardwareMap m = map();
  m.es8OutScale[2] = 1.02f;
  m.es8OutOffset[2] = -0.004f;
  t.r->setHardwareMap(m);
  t.in[0] = [](int64_t) { return 2.0; };
  t.in[1] = [](int64_t) { return -4.0; };
  RouteBank b;
  mixWith(b, 0b100);   // ES-8 out 3
  b.routes[0] = route(1, RouteDest::Mixer, 3, 1);
  b.routes[1] = route(2, RouteDest::Mixer, 3, 2, 0.5f, 1.f);   // -4 V x 0.5 + 1 V
  b.count = 2;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(5, &b);
  t.cycles(4);
  const float full = float(1.0 * 0.1) * 1.02f - 0.004f;   // 2 - 2 + 1 = 1 V
  // A new route and a new binding: both gains rise over the same 10 ms, so the sum rises as their product.
  CHECK(t.at(3, 0) == doctest::Approx(float(0.1 / (480.0 * 480.0)) * 1.02f - 0.004f));
  CHECK(t.at(3, kFade / 2 - 1) == doctest::Approx(float(0.1 * 0.25) * 1.02f - 0.004f));
  CHECK(t.at(3, kFade - 1) == doctest::Approx(full));
  CHECK(t.last(3) == doctest::Approx(full));
  CHECK(t.last(4) == 0.f);                // nothing else is driven
  CHECK(t.r->outputClips() == maskPorts(0));
  CHECK(t.r->routeClips(5) == 0);
}

TEST_CASE("routes timeline: an input lost for a cycle fades its routes out over 10 ms, then back in") {
  Timeline t;
  t.in[0] = [](int64_t) { return 5.0; };
  RouteBank b;
  mixWith(b, 0b1);
  b.routes[0] = route(1, RouteDest::Mixer, 1);
  b.count = 1;
  t.r->setRoutes(5, &b);
  t.cycles(2);                                     // 512 frames: faded in
  CHECK(t.last(1) == doctest::Approx(0.5));
  t.valid = 0;                                     // lost: the target holds, the gain falls
  t.cycles(2);
  CHECK(t.at(1, 512) == doctest::Approx(0.5 * (1.0 - 1.0 / 480.0)));
  CHECK(t.at(1, 512 + kFade / 2 - 1) == doctest::Approx(0.25));
  CHECK(t.at(1, 512 + kFade - 1) == 0.f);
  CHECK(t.last(1) == 0.f);
  t.valid = 0x0f;
  t.cycles(2);
  CHECK(t.at(1, 1024 + kFade / 2 - 1) == doctest::Approx(0.25));
  CHECK(t.last(1) == doctest::Approx(0.5));
}

TEST_CASE("routes timeline: calibrated semitones go through the voice's table, raw volts after it") {
  Timeline t;
  const std::array<float, kTableNotes> table = doubledTable();
  t.in[0] = [](int64_t) { return 1.0; };            // +1 V: 12 semitones calibrated
  t.in[1] = [](int64_t) { return 0.5; };            // +0.5 V raw
  RouteBank b;
  b.voices = 1;
  b.voice[0].out = 0;                                // ES-8 out 1
  b.voice[0].useTable = true;
  b.voice[0].table = table;
  b.routes[0] = route(1, RouteDest::VoicePitch, 1, 1);
  b.count = 1;
  t.r->setRoutes(5, &b);
  t.r->applyNow(pitch(5, 1, 60.0, &table));
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 72.0)));   // +2 V on this oscillator, not +1 V
  b.routes[1] = route(2, RouteDest::VoicePitch, 1, 2);
  b.routes[1].mode = PitchMode::Raw;
  b.count = 2;
  t.r->setRoutes(5, &b);                             // route 1 keeps its state; route 2 fades in
  HardwareMap m = map();
  m.es8OutScale[0] = 0.98f;
  m.es8OutOffset[0] = 0.02f;                         // a table output ignores the offset
  t.r->setHardwareMap(m);
  t.cycles(2);
  CHECK(t.at(1, 512) == doctest::Approx(tableAt(table, 72.0) + 0.98f * float(0.05 / 480.0)));
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 72.0) + 0.98f * 0.05f));
  // A new note moves the base; the routes stay.
  t.r->applyNow(pitch(5, 1, 64.0, &table));
  t.cycles(1);
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 76.0) + 0.98f * 0.05f));
}

TEST_CASE("routes timeline: on Linear a bound voice with nothing routed is the M2 level bit for bit, then routed") {
  Timeline t;
  HardwareMap m = map();
  m.es8OutScale[1] = 1.013f;
  m.es8OutOffset[1] = -0.0071f;
  t.r->setHardwareMap(m);
  Timeline ref;   // the same commands with no bank
  ref.r->setHardwareMap(m);
  RouteBank b;
  b.voices = 1;
  b.voice[0].out = 1;                                // ES-8 out 2
  b.routes[0] = route(1, RouteDest::VoicePitch, 1, 1);
  b.routes[0].on = false;
  b.count = 1;
  t.in[0] = [](int64_t) { return 3.3; };
  t.r->setRoutes(5, &b);
  const double note = 63.37;
  t.r->applyNow(pitch(5, 2, note, nullptr));
  ref.r->applyNow(pitch(5, 2, note, nullptr));
  t.cycles(1);
  ref.cycles(1);
  CHECK(t.rec[1] == ref.rec[1]);
  CHECK(t.last(2) == linearPitch(note) * 1.013f - 0.0071f);
  b.routes[0].on = true;
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.last(2) == doctest::Approx(linearPitch(note + 3.3 * 12.0) * 1.013f - 0.0071f));
  // Fine: 1 V is 100 cents.
  b.routes[1] = route(2, RouteDest::VoiceFine, 1, 2);
  b.count = 2;
  t.in[1] = [](int64_t) { return 0.5; };
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.last(2) == doctest::Approx(linearPitch(note + 3.3 * 12.0 + 0.5) * 1.013f - 0.0071f));
}

TEST_CASE("routes timeline: with nothing reaching it a bound output is the M3 value bit for bit, saturated notes included") {
  // Codex round 1 #6: an empty bank, and a bank whose only route faded out, write what no bank writes, for notes beyond
  // Linear's range (192 and -72 clamp to +-1 FS before the trim) through a non-identity trim, and a CV slot's level.
  HardwareMap m = map();
  for (int i = 1; i <= 3; ++i) {
    m.es8OutScale[size_t(i)] = 0.9f;
    m.es8OutOffset[size_t(i)] = 0.013f;
  }
  Timeline t, ref;   // ref: the same commands, no bank
  t.r->setHardwareMap(m);
  ref.r->setHardwareMap(m);
  RouteBank b;
  b.voices = 2;
  b.voice[0].out = 1;                                // ES-8 out 2
  b.voice[1].out = 2;                                // ES-8 out 3
  b.cv[0].out = 3;                                   // ES-8 out 4
  b.cv[0].range = CvRangeMode::Pm5;
  b.count = 0;                                       // empty: every output bound, nothing routed
  t.in[0] = [](int64_t) { return 1.0; };
  t.r->setRoutes(5, &b);
  for (Timeline* x : {&t, &ref}) {
    x->r->applyNow(pitch(5, 2, 192.0, nullptr));
    x->r->applyNow(pitch(5, 3, -72.0, nullptr));
    x->r->applyNow(cv(5, 4, 0.37f));
  }
  t.cycles(1);
  ref.cycles(1);
  for (int ch = 1; ch <= 3; ++ch) CHECK(t.rec[size_t(ch)] == ref.rec[size_t(ch)]);
  CHECK(t.last(2) == 0.9f + 0.013f);                 // not 0.99 + 0.013: the clamp comes before the trim, as in M3
  // A route on each, then switched off: once faded out, the M3 values again, bit for bit.
  b.routes[0] = route(1, RouteDest::VoicePitch, 1);
  b.routes[1] = route(2, RouteDest::VoicePitch, 2, 1, 1.f, 0.f);
  b.routes[1].mode = PitchMode::Raw;
  b.routes[2] = route(3, RouteDest::CvLevel, 1);
  b.count = 3;
  t.r->setRoutes(5, &b);
  t.cycles(2);
  ref.cycles(2);
  CHECK(t.last(3) != ref.last(3));                   // routed: -1 FS + 1 V raw moves the low note up
  CHECK(t.last(4) != ref.last(4));
  for (int i = 0; i < 3; ++i) b.routes[size_t(i)].on = false;
  t.r->setRoutes(5, &b);
  t.cycles(3);                                       // the 480-frame fade ends inside the second cycle
  ref.cycles(3);
  for (int ch = 1; ch <= 3; ++ch)
    CHECK(std::equal(t.rec[size_t(ch)].end() - kFrames, t.rec[size_t(ch)].end(), ref.rec[size_t(ch)].end() - kFrames));
}

TEST_CASE("routes timeline: a held output's routes fade out over 10 ms; a raw level after that lands exactly") {
  // Codex round 1 #10: the io core holds a calibrating voice's pitch output (IoCore::setOutputHeld) and acknowledges
  // after the fade; the calibrating bank and the raw calibration level may then arrive in one cycle.
  Timeline t;
  const std::array<float, kTableNotes> table = doubledTable();
  RouteBank b;
  b.voices = 1;
  b.voice[0].out = 0;
  b.voice[0].useTable = true;
  b.voice[0].table = table;
  b.routes[0] = route(1, RouteDest::VoicePitch, 0, 1);
  b.count = 1;
  t.in[0] = [](int64_t) { return 1.0; };
  t.r->setRoutes(5, &b);
  t.r->applyNow(pitch(5, 1, 60.0, &table));
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 72.0)));
  t.heldOutputs = 0b1;
  t.cycles(1);
  CHECK(t.at(1, 512 + kFade / 2 - 1) == doctest::Approx(tableAt(table, 66.0)));   // half-way out
  t.cycles(1);
  CHECK(t.last(1) == tableAt(table, 60.0));          // faded out: the producer's level, exactly
  b.voice[0].calibrating = true;                     // the calibrating bank and the level in the same cycle
  t.r->setRoutes(5, &b);
  t.r->applyNow(cv(5, 1, 0.3125f, kSetCvRaw | kSetCvCalibration));
  t.cycles(1);
  CHECK(t.at(1, 1024) == 0.3125f);                   // from the cycle's first frame: no route left to hand over
  CHECK(t.last(1) == 0.3125f);
  b.voice[0].calibrating = false;                    // the end: the hold lifts, the note returns, the route fades in
  t.r->setRoutes(5, &b);
  t.heldOutputs = 0;
  t.r->applyNow(pitch(5, 1, 60.0, &table));
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 72.0)));
}

TEST_CASE("routes timeline: all voices broadcast; a per-voice route adds on its voice; quantize holds semitones") {
  Timeline t;
  RouteBank b;
  b.voices = 2;
  b.voice[0].out = 0;
  b.voice[1].out = 1;
  b.voice[2].out = 2;                                // voice 3 has a port but Voices is 2: "all" does not reach it
  b.routes[0] = route(1, RouteDest::VoicePitch, 0, 1);   // all voices
  b.routes[0].quantize = true;
  b.routes[1] = route(2, RouteDest::VoicePitch, 2, 2, 1.f, 7.f);   // voice 2 only: +7 st offset, input 2 at 0 V
  b.count = 2;
  REQUIRE(normaliseBank(b) == 0);
  // Input 1 creeps up from 0 to 1/12 V (a semitone) over the timeline: quantized, it steps once, past 0.65.
  t.in[0] = [](int64_t s) { return double(s) / 2048.0 / 12.0; };
  t.r->setRoutes(5, &b);
  t.r->applyNow(pitch(5, 1, 60.0, nullptr));
  t.r->applyNow(pitch(5, 2, 48.0, nullptr));
  t.r->applyNow(pitch(5, 3, 72.0, nullptr));
  t.cycles(8);                                       // 2048 frames
  CHECK(t.at(1, 1000) == doctest::Approx(linearPitch(60.0)));     // 0.49 st: held at 0, faded in
  CHECK(t.at(1, 1300) == doctest::Approx(linearPitch(60.0)));     // 0.63 st: still 0 (hysteresis)
  CHECK(t.at(1, 1400) == doctest::Approx(linearPitch(61.0)));     // 0.68 st: 1
  CHECK(t.last(1) == doctest::Approx(linearPitch(61.0)));
  CHECK(t.last(2) == doctest::Approx(linearPitch(48.0 + 1.0 + 7.0)));   // both routes on voice 2
  CHECK(t.last(3) == doctest::Approx(linearPitch(72.0)));         // voice 3: nothing
}

TEST_CASE("routes timeline: a CV slot adds percent of its range, clamps to it, and lights the clip") {
  Timeline t;
  RouteBank b;
  b.cv[2].out = 4;                                   // slot 3 on ES-8 out 5
  b.cv[2].range = CvRangeMode::Zero5;
  b.routes[0] = route(1, RouteDest::CvLevel, 3, 1);
  b.routes[1] = route(2, RouteDest::CvLevel, 3, 2);
  b.count = 2;
  t.in[0] = [](int64_t) { return 1.0; };             // 10 % of 5 V = 0.5 V
  t.r->setRoutes(5, &b);
  Command level = cv(5, 5, 0.2f);                    // the slot at 2 V
  t.r->applyNow(level);
  t.cycles(2);
  CHECK(t.last(5) == doctest::Approx(0.25));
  CHECK(t.r->outputClips() == maskPorts(0));
  t.in[1] = [](int64_t) { return 6.0; };             // + 3 V: past 5 V
  t.cycles(2);
  CHECK(t.last(5) == doctest::Approx(0.5));
  CHECK(t.r->outputClips() == maskPorts(0b1'0000));
  CHECK(t.r->routeClips(5) == 0b11);                 // both routes reach the clipped output
  t.in[1] = [](int64_t) { return 0.0; };
  t.cycles(1);
  CHECK(t.r->outputClips() == maskPorts(0));                    // per render
  CHECK(t.r->routeClips(5) == 0);
}

TEST_CASE("routes timeline: a calibrating voice's routes are held at zero; its calibration level passes untouched") {
  Timeline t;
  const std::array<float, kTableNotes> table = doubledTable();
  RouteBank b;
  b.voices = 1;
  b.voice[0].out = 0;
  b.voice[0].useTable = true;
  b.voice[0].table = table;
  b.routes[0] = route(1, RouteDest::VoicePitch, 0, 1);
  b.count = 1;
  t.in[0] = [](int64_t) { return 1.0; };
  t.r->setRoutes(5, &b);
  t.r->applyNow(pitch(5, 1, 60.0, &table));
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 72.0)));
  b.voice[0].calibrating = true;                     // the mute's settings carry it
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.at(1, 512 + kFade / 2 - 1) == doctest::Approx(tableAt(table, 66.0)));
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 60.0)));
  t.r->applyNow(cv(5, 1, 0.3125f, kSetCvRaw | kSetCvCalibration));   // the calibrator's level
  t.cycles(1);
  CHECK(t.last(1) == 0.3125f);                       // exactly: no route, no trim
  b.voice[0].calibrating = false;                    // the end: the producer states the note again
  t.r->setRoutes(5, &b);
  t.cycles(1);
  CHECK(t.last(1) == 0.3125f);                       // still the calibration level until the note
  t.r->applyNow(pitch(5, 1, 60.0, &table));
  t.cycles(2);
  CHECK(t.at(1, 1536) == doctest::Approx(tableAt(table, 60.0 + 12.0 / 480.0)));   // fades in from the note's first frame
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 72.0)));
}

TEST_CASE("routes timeline: a bank adds only where its revision's lease holds the output") {
  Timeline t;
  t.in[0] = [](int64_t) { return 2.0; };
  RouteBank b;
  b.revision = 3;
  mixWith(b, 0b11);                             // outs 1 and 2
  b.routes[0] = route(1, RouteDest::Mixer, 1);
  b.routes[1] = route(2, RouteDest::Mixer, 2);
  b.count = 2;
  t.r->applyNow(lease(5, 0b01, 3));                  // instance 5 holds out 1 under grant 3
  t.r->applyNow(lease(6, 0b10, 9));                  // out 2 is instance 6's
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(0.2));
  CHECK(t.last(2) == 0.f);
  // A new grant that keeps out 1 (rev3 I2): the bank of grant 3 fades out over 10 ms, never drops in one sample, then
  // adds nothing until republished.
  t.r->applyNow(lease(5, 0b01, 4));
  t.cycles(2);
  CHECK(t.at(1, 512) == doctest::Approx(0.2 * (1.0 - 1.0 / 480.0)));
  CHECK(t.at(1, 512 + kFade / 2 - 1) == doctest::Approx(0.1));
  CHECK(t.at(1, 512 + kFade - 1) == 0.f);
  CHECK(t.last(1) == 0.f);
  b.revision = 4;
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.at(1, 1024 + kFade / 2 - 1) == doctest::Approx(0.1));   // the republished bank fades in (its state was kept)
  CHECK(t.last(1) == doctest::Approx(0.2));
  // A grant without out 1: the port leaves, its routes with it at once (its level is cleared as well).
  t.r->applyNow(lease(5, 0, 5));
  t.cycles(1);
  CHECK(t.at(1, 1536) == 0.f);
  CHECK(t.last(1) == 0.f);
  // Two unleased banks on one output: neither drives it.
  Timeline u;
  u.in[0] = [](int64_t) { return 1.0; };
  RouteBank a, c;
  mixWith(a, 0b1000); mixWith(c, 0b1000);
  a.routes[0] = c.routes[0] = route(1, RouteDest::Mixer, 4);
  a.count = c.count = 1;
  u.r->setRoutes(7, &a);
  u.r->setRoutes(8, &c);
  u.cycles(2);
  CHECK(u.last(4) == 0.f);
  u.r->setRoutes(8, nullptr);
  u.cycles(2);
  CHECK(u.last(4) == doctest::Approx(0.1));
}

TEST_CASE("routes timeline: suspension, a route switched off and a trim run's held input fade out and back in") {
  Timeline t;
  t.in[0] = [](int64_t) { return 1.0; };
  t.in[1] = [](int64_t) { return 2.0; };
  RouteBank b;
  mixWith(b, 0b1);
  b.routes[0] = route(1, RouteDest::Mixer, 1, 1);
  b.routes[1] = route(2, RouteDest::Mixer, 1, 2);
  b.count = 2;
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(0.3));
  t.held = 0b10;                                     // trimming input 2: only its route goes
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(0.1));
  t.held = 0;
  t.r->holdRoutes(5, true);                          // an export
  t.cycles(2);
  CHECK(t.last(1) == 0.f);
  t.r->holdRoutes(5, false);
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(0.3));
  b.routes[1].on = false;
  t.r->setRoutes(5, &b);
  t.cycles(1);
  CHECK(t.at(1, 2048 + kFade / 2 - 1) == doctest::Approx(0.2));   // half-way out: 1 V + 2 V x 0.5
  t.cycles(1);
  CHECK(t.last(1) == doctest::Approx(0.1));
}

TEST_CASE("routes timeline: a route keeps its state across banks by its key; a change of destination or resetState restarts it") {
  Timeline t;
  t.in[0] = [](int64_t s) { return s < 1024 ? 0.0 : 10.0; };
  RouteBank b;
  mixWith(b, 0b11);
  b.routes[0] = route(1, RouteDest::Mixer, 1);
  b.routes[0].slewMs = 1000.f;                       // 10 V in a second: 480 frames per 0.1 V
  b.count = 1;
  t.r->setRoutes(5, &b);
  t.cycles(5);                                       // the step at 1024, slewing
  CHECK(t.last(1) == doctest::Approx(0.01 * 256.0 / 480.0).epsilon(0.01));
  b.routes[0].amount = 1.f;                          // the same route republished (an unrelated edit)
  t.r->setRoutes(5, &b);
  t.cycles(1);
  CHECK(t.last(1) == doctest::Approx(0.01 * 512.0 / 480.0).epsilon(0.01));   // the slew went on, no fade
  b.routes[0].index = 2;                             // another output: a new route
  t.r->setRoutes(5, &b);
  t.cycles(1);
  CHECK(t.last(1) == 0.f);
  CHECK(t.last(2) == doctest::Approx(1.0 * 256.0 / 480.0).epsilon(0.01));   // starts at its input, fades in
  b.resetState = true;
  t.r->setRoutes(5, &b);
  t.cycles(1);
  CHECK(t.at(2, 1792) == doctest::Approx(1.0 / 480.0).epsilon(0.01));   // a recall: faded in again from zero
}

TEST_CASE("routes timeline: an amount or offset edit ramps over 10 ms instead of stepping (M6, fable round 1 #2)") {
  // A knob dragged at 30 Hz republishes the route with a new amount each time; the route keeps its key, so its state
  // carries, and the amount in force moves to the new one over kRouteFadeMs: no step on a pitch CV.
  Timeline t;
  t.in[0] = [](int64_t) { return 5.0; };
  RouteBank b;
  mixWith(b, 0b1);
  b.routes[0] = route(1, RouteDest::Mixer, 1);   // 5 V x 1: out 1 at 0.5 (full scale 10 V)
  b.count = 1;
  REQUIRE(normaliseBank(b) == 0);
  t.r->setRoutes(5, &b);
  t.cycles(4);
  REQUIRE(t.last(1) == doctest::Approx(0.5));
  b.routes[0].amount = 0.5f;                       // the edit: 2.5 V
  t.r->setRoutes(5, &b);
  t.cycles(3);
  const int64_t e = 4 * kFrames;
  double worst = 0.0;
  for (int64_t f = e; f < e + kFade + 8; ++f) worst = std::max(worst, std::fabs(double(t.at(1, f)) - double(t.at(1, f - 1))));
  CHECK(worst < 0.25 / kFade * 1.01);              // no sample moves more than one ramp step
  CHECK(t.at(1, e + kFade / 2 - 1) == doctest::Approx(0.375).epsilon(0.01));   // half-way
  CHECK(t.at(1, e + kFade) == doctest::Approx(0.25));
  b.routes[0].offset = 2.f;                        // an offset edit ramps the same way: 2.5 V + 2 V
  t.r->setRoutes(5, &b);
  t.cycles(3);
  const int64_t o = 7 * kFrames;
  CHECK(t.at(1, o) < 0.26f);
  CHECK(t.at(1, o + kFade / 2 - 1) == doctest::Approx(0.35).epsilon(0.01));
  CHECK(t.last(1) == doctest::Approx(0.45));
}

TEST_CASE("routes timeline: ES-8 out 7 carrying the ES-5 word never binds; dropInstance and reset forget the routes") {
  Timeline t(true);
  t.in[0] = [](int64_t) { return 1.0; };
  RouteBank b;
  mixWith(b, 0b0100'0001);                      // outs 1 and 7
  b.routes[0] = route(1, RouteDest::Mixer, 1);
  b.routes[1] = route(2, RouteDest::Mixer, 7);
  b.count = 2;
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(0.1));
  CHECK(t.last(7) == es5::leftWord(0, 0, 0));
  t.r->dropInstance(5);
  t.cycles(1);
  CHECK(t.last(1) == 0.f);
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(0.1));
  t.r->reset();
  t.cycles(1);
  CHECK(t.last(1) == 0.f);
  CHECK(t.r->routeClips(5) == 0);
}

TEST_CASE("routes timeline: a pitch level and a bank that disagree on the table write the M3 value, routed or not") {
  // rev3 I1: the settings and the bank travel on different rings, so while a voice's calibration is switched on or off
  // the level (raw: from the table) and the bank's useTable may disagree for a few cycles.
  const std::array<float, kTableNotes> table = doubledTable();
  HardwareMap m = map();
  m.es8OutScale[0] = 0.98f;
  m.es8OutOffset[0] = 0.01f;
  Timeline t, ref;   // ref: the same commands, no bank
  t.r->setHardwareMap(m);
  ref.r->setHardwareMap(m);
  RouteBank b;
  b.voices = 1;
  b.voice[0].out = 0;                                // the bank still on Linear
  b.routes[0] = route(1, RouteDest::VoicePitch, 1, 1);
  b.count = 1;
  t.in[0] = [](int64_t s) { return s < 512 ? 0.0 : 0.001; };   // 1 mV from frame 512
  t.r->setRoutes(5, &b);
  for (Timeline* x : {&t, &ref}) x->r->applyNow(pitch(5, 1, 69.0, &table));   // a table level
  t.cycles(4);
  ref.cycles(4);
  CHECK(t.rec[0] == ref.rec[0]);                     // no jump to Linear when the 1 mV arrives
  CHECK(t.last(1) == tableAt(table, 69.0));
  b.voice[0].useTable = true;                        // the bank catches up: the route fades in through the table
  b.voice[0].table = table;
  t.r->setRoutes(5, &b);
  t.cycles(2);
  ref.cycles(2);
  CHECK(t.last(1) == doctest::Approx(tableAt(table, 69.0 + 0.012)));
  // The reverse: a Linear level while the bank is on the table: the M3 Linear level with its trim, from its first frame.
  for (Timeline* x : {&t, &ref}) x->r->applyNow(pitch(5, 1, 69.0, nullptr));
  t.cycles(1);
  ref.cycles(1);
  CHECK(std::equal(t.rec[0].end() - kFrames, t.rec[0].end(), ref.rec[0].end() - kFrames));
  CHECK(t.last(1) == linearPitch(69.0) * 0.98f + 0.01f);
}

TEST_CASE("routes timeline: two voices swapping ports in one instance fade in on their new outputs") {
  // Codex M1: the output fade restarts when the binding's kind or slot changes, not only its instance.
  Timeline t;
  RouteBank b;
  b.voices = 2;
  b.voice[0].out = 0;
  b.voice[1].out = 1;
  b.routes[0] = route(1, RouteDest::VoicePitch, 1, 1);   // voice 1 only: +12 st at 1 V
  b.count = 1;
  t.in[0] = [](int64_t) { return 1.0; };
  t.r->setRoutes(5, &b);
  t.r->applyNow(pitch(5, 1, 60.0, nullptr));
  t.r->applyNow(pitch(5, 2, 48.0, nullptr));
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(linearPitch(72.0)));
  CHECK(t.last(2) == doctest::Approx(linearPitch(48.0)));
  b.voice[0].out = 1;                                // swapped
  b.voice[1].out = 0;
  t.r->setRoutes(5, &b);
  t.r->applyNow(pitch(5, 2, 60.0, nullptr));
  t.r->applyNow(pitch(5, 1, 48.0, nullptr));
  t.cycles(2);
  CHECK(t.at(2, 512) == doctest::Approx(linearPitch(60.0 + 12.0 / 480.0)));   // voice 1's route fades in on out 2
  CHECK(t.at(1, 512) == linearPitch(48.0));          // voice 2 on out 1: nothing routed, its M3 level
  CHECK(t.last(2) == doctest::Approx(linearPitch(72.0)));
}

TEST_CASE("routes timeline: a clip lights only the routes that add something") {
  // rev3 M2: a route switched off, or whose input never arrived, reaches the clipped output but adds nothing.
  Timeline t;
  RouteBank b;
  b.cv[0].out = 4;                                   // slot 1 on ES-8 out 5, 0..5 V
  b.routes[0] = route(1, RouteDest::CvLevel, 1, 1);
  b.routes[1] = route(2, RouteDest::CvLevel, 1, 2);
  b.routes[1].on = false;
  b.routes[2] = route(3, RouteDest::CvLevel, 1, 3);
  b.count = 3;
  t.in[0] = [](int64_t) { return 6.0; };             // 60 % of the range on a 2 V level: past 5 V
  t.in[1] = [](int64_t) { return 1.0; };
  t.in[2] = [](int64_t) { return 1.0; };
  t.valid = 0b0011;                                  // input 3 lost throughout
  t.r->setRoutes(5, &b);
  t.r->applyNow(cv(5, 5, 0.2f));
  t.cycles(2);
  CHECK(t.last(5) == doctest::Approx(0.5));
  CHECK(t.r->outputClips() == maskPorts(0b1'0000));
  CHECK(t.r->routeClips(5) == 0b001);
}

TEST_CASE("routes timeline: a non-finite input sample counts as 0 V for the routes") {
  // rev3 M3: a NaN never reaches the quantizer's held note, an infinity never the sum.
  Timeline t;
  RouteBank b;
  b.voices = 1;
  b.voice[0].out = 0;
  mixWith(b, 0b10);
  b.routes[0] = route(1, RouteDest::VoicePitch, 1, 1);
  b.routes[0].quantize = true;
  b.routes[1] = route(2, RouteDest::Mixer, 2, 2);
  b.count = 2;
  REQUIRE(normaliseBank(b) == 0);
  t.in[0] = [](int64_t s) { return s < 512 ? std::numeric_limits<double>::quiet_NaN() : 1.0; };
  t.in[1] = [](int64_t s) { return s < 512 ? std::numeric_limits<double>::infinity() : 0.5; };
  t.r->setRoutes(5, &b);
  t.r->applyNow(pitch(5, 1, 60.0, nullptr));
  t.cycles(2);
  CHECK(t.at(1, 300) == linearPitch(60.0));
  CHECK(t.at(2, 300) == 0.f);
  CHECK(t.r->outputClips() == maskPorts(0));
  t.cycles(2);
  CHECK(t.last(1) == doctest::Approx(linearPitch(72.0)));
  CHECK(t.last(2) == doctest::Approx(0.05));
}

TEST_CASE("routes timeline: a stale binding yields to the new grant's commands on its output") {
  // Codex fix C1: a re-grant keeps out 1 but turns it from a Mixer into the run line of the same instance's clock.
  // Its ClockPorts and running transport arrive before the empty bank: the run gate is written (M3) from its first
  // frame, the stale Mixer sum is dropped (the kind changed), and the output is bit for bit the run gate of a bankless
  // renderer.
  Timeline t, ref;
  t.in[0] = [](int64_t) { return 1.0; };
  RouteBank b;
  b.revision = 3;
  mixWith(b, 0b1);
  b.routes[0] = route(1, RouteDest::Mixer, 1);
  b.count = 1;
  for (Timeline* x : {&t, &ref}) x->r->applyNow(lease(5, 0b1, 3));
  t.r->setRoutes(5, &b);
  t.cycles(2);
  ref.cycles(2);
  CHECK(t.last(1) == doctest::Approx(0.1));
  Command ports;
  ports.type = CommandType::ClockPorts;
  ports.instanceId = 5;
  ports.revision = 4;
  ports.flags = 0b010;                               // the run line only
  ports.pulseWidthMs = 5.0;
  ports.port = out(2);
  ports.port2 = out(1);
  ports.port3 = out(3);
  Command run;
  run.type = CommandType::Transport;
  run.instanceId = 5;
  run.tempo = 120;
  run.running = 1;
  run.dueSample = 512;
  for (Timeline* x : {&t, &ref}) {
    x->r->applyNow(lease(5, 0b1, 4));                // keeps out 1
    x->r->applyNow(ports);
    x->r->applyNow(run);
  }
  t.cycles(2);
  ref.cycles(2);
  CHECK(ref.at(1, 512) == 0.5f);
  CHECK(t.at(1, 512) == 0.5f);                       // not 0.1 x 479/480: the gate, not the fading Mixer sum
  CHECK(std::equal(t.rec[0].begin() + 512, t.rec[0].end(), ref.rec[0].begin() + 512));
  CHECK(t.r->outputClips() == maskPorts(0));
  RouteBank empty;
  empty.revision = 4;
  t.r->setRoutes(5, &empty);
  t.cycles(1);
  ref.cycles(1);
  CHECK(std::equal(t.rec[0].begin() + 512, t.rec[0].end(), ref.rec[0].begin() + 512));

  // Without a command of the new grant the stale Mixer fades out, then writes the output's M3 level.
  Timeline u;
  u.in[0] = [](int64_t) { return 1.0; };
  u.r->applyNow(lease(5, 0b1, 3));
  u.r->setRoutes(5, &b);
  u.cycles(2);
  u.r->applyNow(lease(5, 0b1, 4));
  u.cycles(2);
  CHECK(u.at(1, 512) == doctest::Approx(0.1 * (1.0 - 1.0 / 480.0)));
  CHECK(u.at(1, 512 + kFade - 1) == 0.f);
  u.r->applyNow(cv(5, 1, 0.3f, 0, 4));               // the new grant's level on it: written as M3
  u.cycles(1);
  CHECK(u.last(1) == 0.3f);

  // A stale voice pitch whose new grant still sends a note there: the routes fade out on top of the new note.
  Timeline p, pref;
  p.in[0] = [](int64_t) { return 1.0; };
  RouteBank v;
  v.revision = 3;
  v.voices = 1;
  v.voice[0].out = 0;
  v.routes[0] = route(1, RouteDest::VoicePitch, 1, 1);   // +12 st at 1 V
  v.count = 1;
  for (Timeline* x : {&p, &pref}) {
    x->r->applyNow(lease(5, 0b1, 3));
    x->r->applyNow(pitch(5, 1, 60.0, nullptr, 3));
  }
  p.r->setRoutes(5, &v);
  p.cycles(2);
  pref.cycles(2);
  CHECK(p.last(1) == doctest::Approx(linearPitch(72.0)));
  for (Timeline* x : {&p, &pref}) {
    x->r->applyNow(lease(5, 0b1, 4));
    x->r->applyNow(pitch(5, 1, 48.0, nullptr, 4));
  }
  p.cycles(2);
  pref.cycles(2);
  CHECK(p.at(1, 512) == doctest::Approx(linearPitch(48.0 + 12.0 * (1.0 - 1.0 / 480.0))));
  CHECK(p.at(1, 512 + kFade / 2 - 1) == doctest::Approx(linearPitch(54.0)));
  CHECK(std::equal(p.rec[0].begin() + 512 + kFade, p.rec[0].end(), pref.rec[0].begin() + 512 + kFade));   // then M3
}

TEST_CASE("routes timeline: a stale Mixer yields only to a level set after its bank's grant") {
  // Codex fix E1. A stale Mixer binding: its bank (revision B) was built under an older grant of the lease that still
  // holds the output (revision G > B). The output's level carries the revision L of the command that last set it (0 once
  // cleared). The level counts as the new grant's only when L > B: set by a command of a grant after the bank's (G
  // itself, or an earlier re-grant that kept the port while the bank stayed stale); any other level is a leftover.
  //   sequence                                         L vs B, G   stale Mixer writes
  //   level (rev 1), Mixer bank rev 2, re-grant 3      1 < 2       its sum fading to 0 over 10 ms, then 0 (not 0.3)
  //   level then re-grant (level rev 2 = bank rev 2)   2 = 2       the same: a leftover of the bank's own grant
  //   re-grant 3, then a level of grant 3              3 > 2       that level at once, as M3 (the sum is dropped)
  //   two re-grants (3, 4), no level                   1 < 2       one uninterrupted fade to 0, then 0
  //   re-grant 3, level of grant 3, re-grant 4         3 > 2       the level throughout, bit for bit (no jump at 4)
  //   same kind: republished as a Mixer under G        not stale   fades back in from where the fade left it
  //   kind change: republished as another kind        new binding the new kind fades in on top of the level (M3 base)
  //   nothing routed (no bank, an empty bank)          unbound     the M3 value, bit for bit
  Timeline t, ref;   // ref: the same commands, never a bank
  t.in[0] = [](int64_t) { return 1.0; };
  RouteBank b;
  b.revision = 2;
  mixWith(b, 0b1);
  b.routes[0] = route(1, RouteDest::Mixer, 1);   // 1 V: 0.1 of full scale
  b.count = 1;
  for (Timeline* x : {&t, &ref}) {
    x->r->applyNow(lease(5, 0b1, 1));
    x->r->applyNow(cv(5, 1, 0.3f, 0, 1));
    x->r->applyNow(lease(5, 0b1, 2));            // keeps out 1
  }
  t.r->setRoutes(5, &b);
  t.cycles(2);
  ref.cycles(2);
  CHECK(t.last(1) == doctest::Approx(0.1));
  CHECK(ref.last(1) == 0.3f);
  for (Timeline* x : {&t, &ref}) x->r->applyNow(lease(5, 0b1, 3));   // keeps out 1, no command of grant 3
  t.cycles(3);
  ref.cycles(3);
  CHECK(t.at(1, 512) == doctest::Approx(0.1 * (1.0 - 1.0 / 480.0)));   // fades, never jumps to the revision-1 level
  CHECK(t.at(1, 512 + kFade / 2 - 1) == doctest::Approx(0.05));
  CHECK(t.at(1, 512 + kFade - 1) == 0.f);
  CHECK(t.last(1) == 0.f);                                              // and holds 0 until republished
  CHECK(std::equal(ref.rec[0].begin(), ref.rec[0].end(), std::vector<float>(ref.rec[0].size(), 0.3f).begin()));
  // Same kind: republished as a Mixer under grant 3, it fades back in from 0.
  b.revision = 3;
  t.r->setRoutes(5, &b);
  t.cycles(2);
  CHECK(t.at(1, 1280 + kFade / 2 - 1) == doctest::Approx(0.05));
  CHECK(t.last(1) == doctest::Approx(0.1));
  // Nothing routed: an empty bank of grant 3 writes the output's level as a bankless renderer does, bit for bit.
  ref.cycles(2);
  RouteBank empty;
  empty.revision = 3;
  t.r->setRoutes(5, &empty);
  t.cycles(1);
  ref.cycles(1);
  CHECK(std::equal(t.rec[0].end() - kFrames, t.rec[0].end(), ref.rec[0].end() - kFrames));

  // The level was set under the bank's own grant: still a leftover once a re-grant makes the bank stale.
  Timeline u;
  u.in[0] = [](int64_t) { return 1.0; };
  b.revision = 2;
  u.r->applyNow(lease(5, 0b1, 2));
  u.r->applyNow(cv(5, 1, 0.3f, 0, 2));
  u.r->setRoutes(5, &b);
  u.cycles(2);
  CHECK(u.last(1) == doctest::Approx(0.1));
  u.r->applyNow(lease(5, 0b1, 3));
  u.cycles(1);
  // Two re-grants without a level: one fade, uninterrupted by the second, then 0.
  u.r->applyNow(lease(5, 0b1, 4));
  u.cycles(3);
  CHECK(u.at(1, 512) == doctest::Approx(0.1 * (1.0 - 1.0 / 480.0)));
  CHECK(u.at(1, 768) == doctest::Approx(0.1 * (1.0 - 257.0 / 480.0)));
  CHECK(u.at(1, 512 + kFade - 1) == 0.f);
  CHECK(u.last(1) == 0.f);

  // A level of grant 3 is taken at once and stays the output's value through re-grant 4 (no new command).
  Timeline w, wref;
  w.in[0] = [](int64_t) { return 1.0; };
  for (Timeline* x : {&w, &wref}) x->r->applyNow(lease(5, 0b1, 2));
  w.r->setRoutes(5, &b);
  w.cycles(2);
  wref.cycles(2);
  for (Timeline* x : {&w, &wref}) {
    x->r->applyNow(lease(5, 0b1, 3));
    x->r->applyNow(cv(5, 1, 0.3f, 0, 3));
  }
  w.cycles(1);
  wref.cycles(1);
  CHECK(w.at(1, 512) == 0.3f);
  for (Timeline* x : {&w, &wref}) x->r->applyNow(lease(5, 0b1, 4));
  w.cycles(2);
  wref.cycles(2);
  CHECK(std::equal(w.rec[0].begin() + 512, w.rec[0].end(), wref.rec[0].begin() + 512));
  CHECK(w.last(1) == 0.3f);
}

TEST_CASE("routes timeline: a SetRoutes is never queued and changes nothing when applied") {
  Renderer r;
  r.setSampleRate(kRate);
  Command c;
  c.type = CommandType::SetRoutes;
  c.instanceId = 5;
  CHECK_FALSE(r.queueCommand(c));
  CHECK(r.stats().dropped == 1);
  r.applyNow(c);
  CHECK(r.stats().fenced == 0);
}

namespace {
Command gatePorts(uint32_t id, uint16_t mask, uint32_t revision) {   // phase D fixes E: a grant's gate identity
  Command c;
  c.type = CommandType::SetGatePorts;
  c.instanceId = id;
  c.ports = maskPorts(mask);
  c.revision = revision;
  return c;
}
}  // namespace

TEST_CASE("phase D fixes F (Codex fixD5 #1): a cut's gate-low through a stale Mixer or Aux bank is the new grant's: the bank yields at once") {
  // Codex's sequence: a revision-3 bank drives out 1 at 5 V (a Mixer output, or voice 1's Aux); a shrink (revision 4) and
  // a grant making out 1 a voice gate (revision 5) drain before the bank is republished; then the instance is cut (or
  // silenced). The cleanup's low is the ordinary gate-low of grant 5: it records revision 5, so the stale bank yields
  // (before: the level was written without a revision and the sum faded from 4.99 V over 10 ms).
  for (const bool aux : {false, true}) {
    for (const bool cut : {true, false}) {
      CAPTURE(aux);
      CAPTURE(cut);
      Timeline t;
      t.in[0] = [](int64_t) { return 5.0; };
      RouteBank b;
      b.revision = 3;
      if (aux) {
        b.voices = 1;
        b.voice[0].aux = 0;   // out 1
        b.routes[0] = route(1, RouteDest::VoiceAux, 1);
      } else {
        mixWith(b, 0b1);
        b.routes[0] = route(1, RouteDest::Mixer, 1);
      }
      b.count = 1;
      t.r->applyNow(lease(5, 0b1, 3));
      t.r->setRoutes(5, &b);
      t.cycles(4);
      REQUIRE(t.last(1) == doctest::Approx(0.5));
      t.r->applyNow(lease(5, 0, 4));
      t.r->applyNow(gatePorts(5, 0b1, 5));
      t.r->applyNow(lease(5, 0b1, 5));
      if (cut) t.r->cutInstance(5);
      else t.r->silenceInstance(5);
      t.cycles(1);
      CHECK(t.at(1, int64_t(4 * kFrames)) == 0.f);   // the first frame after the cleanup
      CHECK(t.last(1) == 0.f);
      CHECK(t.r->levelOwnerOf(0) == 5u);
    }
  }
}

TEST_CASE("phase D fixes F (Codex fixD5 #2): with overlapping leases the cleanup leaves the earlier holder's port; the low is owed until its shrink") {
  // A (5) holds out 2 under revision 3 at 5 V. B's (6) grant making out 2 its gate drains before A's shrink: the leases
  // overlap and every B gate command on out 2 is fenced. B's cut or Silence does exactly what such a command may: nothing
  // on out 2 (A's 5 V, A the owner). Once A's shrink drains (out 2 cleared to 0), the low B owes under its grant applies:
  // out 2 is B's gate, low.
  for (const bool cut : {true, false}) {
    CAPTURE(cut);
    Timeline t;
    t.r->applyNow(lease(5, 0b10, 3));
    t.r->applyNow(cv(5, 2, 0.5f, 0, 3));
    t.r->applyNow(gatePorts(6, 0b10, 2));
    t.r->applyNow(lease(6, 0b10, 2));         // overlaps A's
    Command g;
    g.type = CommandType::SetGate;
    g.instanceId = 6;
    g.revision = 2;
    g.port = out(2);
    g.value = 0.f;
    t.r->applyNow(g);                          // an ordinary B gate-low: fenced
    t.cycles(1);
    REQUIRE(t.last(2) == 0.5f);
    REQUIRE(t.r->levelOwnerOf(1) == 5u);
    if (cut) t.r->cutInstance(6);
    else t.r->silenceInstance(6);
    t.cycles(1);
    CHECK(t.last(2) == 0.5f);                  // A's level untouched
    CHECK(t.r->levelOwnerOf(1) == 5u);
    t.r->applyNow(lease(5, 0, 4));             // A's shrink drains
    t.cycles(1);
    CHECK(t.last(2) == 0.f);
    CHECK(t.r->levelOwnerOf(1) == 6u);         // the owed low applied: B's gate, low
    t.r->applyNow(lease(6, 0b10, 7));          // a later grant of B: nothing more owed, nothing re-applied
    CHECK(t.r->levelOwnerOf(1) == 6u);
  }
}

TEST_CASE("phase D fixes F (self-review): a retriggered rise does not fire on a port another instance's overlapping lease now holds") {
  // B (6) retriggers its gate on out 2 (low now, high 1 ms later); before the rise, A's (5) grant over out 2 drains while
  // B's lease still holds it: overlapping leases fence both. An ordinary B gate-on would be fenced; so is the rise.
  Timeline t;
  t.r->applyNow(lease(6, 0b10, 1));
  Command g;
  g.type = CommandType::SetGate;
  g.instanceId = 6;
  g.revision = 1;
  g.port = out(2);
  g.value = 1.f;
  t.r->applyNow(g);
  t.cycles(1);
  REQUIRE(t.last(2) == 0.5f);
  g.flags = kSetGateRetrigger;
  g.dueSample = t.sample;
  t.r->applyNow(g);                          // low at once, the rise owed 48 frames on
  t.r->applyNow(lease(5, 0b10, 3));          // A's grant overlaps
  t.cycles(1);
  CHECK(t.last(2) == 0.f);                   // the rise did not fire under the overlap
  CHECK(t.r->levelOwnerOf(1) == 6u);
}

TEST_CASE("phase D fixes G (Codex fixD6): a retirement opens the fence: owed lows settle at once, and a fresh note is never cut by an old debt") {
  // B (6) holds out 2 high; A's (5) grant over out 2 overlaps; B's Silence (or cut) owes the low. Retiring A removes its
  // lease: the low applies then (before: out 2 stayed at 5 V). B's fresh gate-on afterwards sounds, and a later unrelated
  // grant (C, 7) cuts nothing (the debt died with the low, and would die with any accepted gate command of B on out 2).
  for (const bool cut : {false, true}) {
    CAPTURE(cut);
    Timeline t;
    t.r->applyNow(gatePorts(6, 0b10, 1));
    t.r->applyNow(lease(6, 0b10, 1));
    Command on;
    on.type = CommandType::SetGate;
    on.instanceId = 6;
    on.revision = 1;
    on.port = out(2);
    on.value = 1.f;
    t.r->applyNow(on);
    t.r->applyNow(lease(5, 0b10, 3));         // overlaps B's
    if (cut) t.r->cutInstance(6);
    else t.r->silenceInstance(6);
    t.cycles(1);
    REQUIRE(t.last(2) == 0.5f);                // owed: fenced by A's lease
    t.r->dropInstance(5);                      // A retires
    t.cycles(1);
    CHECK(t.last(2) == 0.f);                   // the owed low applied at the retirement
    CHECK(t.r->levelOwnerOf(1) == 6u);
    t.r->applyNow(on);                         // B's fresh note
    t.cycles(1);
    CHECK(t.last(2) == 0.5f);
    t.r->applyNow(lease(7, 0b100, 1));         // an unrelated grant: settles nothing of B's
    t.cycles(1);
    CHECK(t.last(2) == 0.5f);
  }
}

TEST_CASE("phase D fixes G: a restart (reset) ends every debt; an accepted command of the debtor makes its debt obsolete") {
  Timeline t;
  t.r->applyNow(gatePorts(6, 0b10, 1));
  t.r->applyNow(lease(6, 0b10, 1));
  Command on;
  on.type = CommandType::SetGate;
  on.instanceId = 6;
  on.revision = 1;
  on.port = out(2);
  on.value = 1.f;
  t.r->applyNow(on);
  t.r->applyNow(lease(5, 0b10, 3));           // overlap: B's Silence owes the low
  t.r->silenceInstance(6);
  t.r->reset();                                // a restart: leases, levels and debts gone
  t.r->applyNow(gatePorts(6, 0b10, 1));
  t.r->applyNow(lease(6, 0b10, 1));
  t.r->applyNow(on);
  t.r->applyNow(lease(7, 0b100, 1));           // a grant elsewhere: no old debt fires
  t.cycles(1);
  CHECK(t.last(2) == 0.5f);
}
