#include "doctest/doctest.h"
#include "rackbridge/clock_generator.h"
#include <cmath>
#include <vector>
using namespace rackbridge;

namespace {
constexpr double kSr = 48000.0;
// 120 BPM, 24 PPQN, 48 kHz: a beat is 24000 frames, a tick is 1000 frames.

struct Edges {
  std::vector<int64_t> clockRise, clockFall, resetRise, resetFall;
  std::vector<bool> run;
  bool clockEnd{false}, resetEnd{false};   // levels at the last sample of the sweep
};

// `at()` must be called with non-decreasing samples, so every assertion reads edges from one
// forward sweep; never call at() again for an earlier sample. `clockHigh` carries the clock level
// in from a previous sweep so a fall on the first sample is seen.
Edges collect(ClockGenerator& g, int64_t from, int64_t to, bool clockHigh = false) {
  Edges e; bool c = clockHigh, r = false;
  for (int64_t s = from; s < to; ++s) {
    const ClockOutputs o = g.at(s);
    if (o.clock && !c) e.clockRise.push_back(s);
    if (!o.clock && c) e.clockFall.push_back(s);
    if (o.reset && !r) e.resetRise.push_back(s);
    if (!o.reset && r) e.resetFall.push_back(s);
    c = o.clock; r = o.reset; e.run.push_back(o.run);
  }
  e.clockEnd = c; e.resetEnd = r;
  return e;
}

ClockGenerator running(ClockRate rate = ClockRate::Ppqn24) {
  ClockGenerator g;
  g.setConfig(ClockConfig{rate, 240});
  g.onTransport(TransportState{0.0, 120.0, true, 0, kSr});
  return g;
}
}  // namespace

TEST_CASE("clock pulses every tick, 5 ms wide, run high, one reset at start") {
  auto g = running();
  const auto e = collect(g, 0, 5500);
  CHECK(e.clockRise == std::vector<int64_t>{0, 1000, 2000, 3000, 4000, 5000});
  CHECK(e.clockFall == std::vector<int64_t>{240, 1240, 2240, 3240, 4240, 5240});
  CHECK(e.resetRise == std::vector<int64_t>{0});
  CHECK(e.resetFall == std::vector<int64_t>{240});
  CHECK(e.run[0]); CHECK(e.run.back());
}

TEST_CASE("a mid-tick start fires first on the next tick boundary") {
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn24, 240});
  g.onTransport(TransportState{0.3, 120.0, true, 0, kSr});   // 0.3 beat = tick 7.2
  const auto e = collect(g, 0, 2000);
  CHECK(e.clockRise == std::vector<int64_t>{800, 1800});     // tick 8 is 0.0333 beat = 800 frames away
  CHECK(e.resetRise == std::vector<int64_t>{0});
}

TEST_CASE("nothing happens before the first transport update") {
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn24, 240});
  const auto o = g.at(0);
  CHECK_FALSE(o.clock); CHECK_FALSE(o.run); CHECK_FALSE(o.reset);
}

TEST_CASE("stop drops run, clock and reset at once; restart resets again") {
  auto g = running();
  collect(g, 0, 100);                                          // inside the first clock and reset pulses
  g.onTransport(TransportState{0.004, 120.0, false, 100, kSr});
  const auto stopped = collect(g, 100, 3000);
  CHECK(stopped.clockRise.empty());
  CHECK_FALSE(stopped.run[0]);
  CHECK_FALSE(stopped.clockEnd); CHECK_FALSE(stopped.resetEnd);
  CHECK(stopped.resetRise.empty());
  g.onTransport(TransportState{0.0, 120.0, true, 3000, kSr});
  const auto again = collect(g, 3000, 4500);
  CHECK(again.clockRise == std::vector<int64_t>{3000, 4000});
  CHECK(again.resetRise == std::vector<int64_t>{3000});
}

TEST_CASE("stop and start inside one frame still restarts cleanly") {
  auto g = running();
  collect(g, 0, 3000);
  g.onTransport(TransportState{0.125, 120.0, false, 3000, kSr});
  g.onTransport(TransportState{0.0, 120.0, true, 3000, kSr});
  const auto e = collect(g, 3000, 4500);
  CHECK(e.clockRise == std::vector<int64_t>{3000, 4000});
  CHECK(e.resetRise == std::vector<int64_t>{3000});
  CHECK(e.run[0]);
}

TEST_CASE("a tempo change re-spaces the ticks from the update on") {
  auto g = running();
  collect(g, 0, 24000);
  g.onTransport(TransportState{1.0, 60.0, true, 24000, kSr});   // tick now 2000 frames
  const auto e = collect(g, 24000, 30001);
  CHECK(e.clockRise == std::vector<int64_t>{24000, 26000, 28000, 30000});
  CHECK(e.resetRise.empty());
}

TEST_CASE("small jitter in an update never repeats a tick") {
  auto g = running();
  collect(g, 0, 2500);
  // Live reports beat 0.1 at sample 2500 (ideal 0.10417): 0.3 tick behind the extrapolation.
  g.onTransport(TransportState{0.1, 120.0, true, 2500, kSr});
  const auto e = collect(g, 2500, 4200);
  CHECK(e.clockRise.size() == 2);          // ticks 3 and 4 only, tick 2 not re-fired
  CHECK(e.clockRise[0] > 2500);
  CHECK(e.resetRise.empty());
}

TEST_CASE("a loop jump re-anchors and fires a reset") {
  auto g = running();
  collect(g, 0, 48000);                                           // two beats
  g.onTransport(TransportState{0.0, 120.0, true, 48000, kSr});    // loop back to the start
  const auto e = collect(g, 48000, 50001);
  CHECK(e.clockRise == std::vector<int64_t>{48000, 49000, 50000});
  CHECK(e.resetRise == std::vector<int64_t>{48000});
}

TEST_CASE("a jump during a clock pulse drops that pulse and starts the reset") {
  auto g = running();
  collect(g, 0, 48100);                                           // the tick at 48000 is 100 frames into its pulse
  g.onTransport(TransportState{2.3, 120.0, true, 48100, kSr});   // seek to beat 2.3: next tick is 56 = beat 2.3333
  const auto e = collect(g, 48100, 49000, /*clockHigh=*/true);
  CHECK(e.clockFall == std::vector<int64_t>{48100});
  CHECK(e.clockRise == std::vector<int64_t>{48900});
  CHECK(e.resetRise == std::vector<int64_t>{48100});
}

TEST_CASE("a quarter-beat seek at quarter-note rate still resets; a tenth of a beat does not") {
  auto g = running(ClockRate::Quarter);
  collect(g, 0, 72000);                                           // beats 0, 1, 2 ticked
  g.onTransport(TransportState{2.75, 120.0, true, 72000, kSr});   // expected 3.0: a real seek
  const auto e = collect(g, 72000, 78001);
  CHECK(e.resetRise == std::vector<int64_t>{72000});
  CHECK(e.clockRise == std::vector<int64_t>{78000});              // beat 3 is now a quarter beat away
  g.onTransport(TransportState{3.1, 120.0, true, 78000, kSr});    // expected 3.0: within kJumpBeats, no reset
  const auto f = collect(g, 78000, 80000);
  CHECK(f.resetRise.empty());
}

TEST_CASE("a jump landing one ULP above a tick still fires that tick") {
  auto g = running();
  collect(g, 0, 48000);
  g.onTransport(TransportState{std::nextafter(1.0, 2.0), 120.0, true, 48000, kSr});   // tick 24 + epsilon
  const auto e = collect(g, 48000, 48001);
  CHECK(e.clockRise == std::vector<int64_t>{48000});
}

TEST_CASE("quarter-note rate and pulse width capped at half a tick") {
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Quarter, 20000});   // wider than half a beat
  g.onTransport(TransportState{0.0, 120.0, true, 0, kSr});
  const auto e = collect(g, 0, 48001);
  CHECK(e.clockRise == std::vector<int64_t>{0, 24000, 48000});
  CHECK(e.clockFall == std::vector<int64_t>{12000, 36000});
}

TEST_CASE("a rate change mid-run re-expresses the tick counter, both directions") {
  auto g = running();                                            // 24 PPQN: a tick every 1000 frames
  collect(g, 0, 2500);                                           // ticks 0, 1, 2 fired
  g.setConfig(ClockConfig{ClockRate::Sixteenth, 240});           // 4 PPQN: a tick every 6000 frames
  const auto down = collect(g, 2500, 12001);
  CHECK(down.clockRise == std::vector<int64_t>{6000, 12000});

  auto h = running(ClockRate::Sixteenth);
  collect(h, 0, 2500);                                           // tick 0 fired
  h.setConfig(ClockConfig{ClockRate::Ppqn24, 240});
  const auto up = collect(h, 2500, 5001);
  CHECK(up.clockRise == std::vector<int64_t>{3000, 4000, 5000});
}

TEST_CASE("a transport update with a zero tempo or sample rate is ignored") {
  auto g = running();
  g.onTransport(TransportState{0.5, 0.0, true, 100, kSr});
  g.onTransport(TransportState{0.5, 120.0, true, 100, 0.0});
  const auto e = collect(g, 0, 2001);
  CHECK(e.clockRise == std::vector<int64_t>{0, 1000, 2000});
}
