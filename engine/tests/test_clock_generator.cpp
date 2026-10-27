#include "doctest/doctest.h"
#include "rackbridge/clock_generator.h"
#include <algorithm>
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
// forward sweep; never call at() again for an earlier sample. `clockHigh` and `resetHigh` carry the
// levels in from a previous sweep so a fall on the first sample is seen.
Edges collect(ClockGenerator& g, int64_t from, int64_t to, bool clockHigh = false, bool resetHigh = false) {
  Edges e; bool c = clockHigh, r = resetHigh;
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
  CHECK(e.clockFall == std::vector<int64_t>{11999, 35999});   // (24000 - 1) / 2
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

TEST_CASE("owed ticks are all emitted after a sub-threshold forward correction") {
  auto g = running();
  const auto before = collect(g, 0, 2500);                         // ticks 0, 1, 2 fired
  CHECK(before.clockRise == std::vector<int64_t>{0, 1000, 2000});
  // Live places tick 5 exactly at sample 2500; the extrapolation expected tick 2.5. The 2.5-tick
  // discrepancy (0.104 beat) is below kJumpBeats: no reset, but ticks 3, 4 and 5 are owed.
  g.onTransport(TransportState{5.0 / 24.0, 120.0, true, 2500, kSr});
  const auto e = collect(g, 2500, 24000);
  constexpr int64_t w = 240;                                       // effective width: 5 ms, below half a tick
  REQUIRE(e.clockRise.size() >= 3);
  CHECK(e.clockRise[0] == 2500);
  CHECK(e.clockRise[1] == 2500 + 2 * w);
  CHECK(e.clockRise[2] == 2500 + 4 * w);
  CHECK(before.clockRise.size() + e.clockRise.size() == 27);       // ticks 0..26: tick 26 is at 23500
  CHECK(e.resetRise.empty());
}

TEST_CASE("a start anchored in the past fires its first tick late") {
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn24, 240});
  g.onTransport(TransportState{0.0, 120.0, true, 0, kSr});        // Live's block played at sample 0
  const auto e = collect(g, 512, 2001);                             // the first render is at 512
  CHECK(e.clockRise == std::vector<int64_t>{512, 1000, 2000});
  CHECK(e.resetRise == std::vector<int64_t>{512});
}

TEST_CASE("the other clock rates tick on their boundaries") {
  auto a = running(ClockRate::Ppqn48);
  CHECK(collect(a, 0, 1501).clockRise == std::vector<int64_t>{0, 500, 1000, 1500});
  auto b = running(ClockRate::Eighth);
  CHECK(collect(b, 0, 24001).clockRise == std::vector<int64_t>{0, 12000, 24000});
  auto c = running(ClockRate::ThirtySecond);
  CHECK(collect(c, 0, 6001).clockRise == std::vector<int64_t>{0, 3000, 6000});
}

TEST_CASE("the cap holds at speed") {
  // 300 BPM, 48 PPQN, 44.1 kHz: a tick is 183.75 frames, so a 220-frame pulse is capped at 91.
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn48, 220});
  g.onTransport(TransportState{0.0, 300.0, true, 0, 44100.0});
  const auto e = collect(g, 0, 736);
  CHECK(e.clockRise == std::vector<int64_t>{0, 184, 368, 552, 735});
  REQUIRE_FALSE(e.clockFall.empty());
  CHECK(e.clockFall[0] == 91);
}

TEST_CASE("no drift over a long run") {
  // 10 minutes at 137 BPM, 44.1 kHz, 48 PPQN, re-anchored every 512 frames from the exact beat.
  // A tick is 60 * 44100 / (137 * 48) = 55125 / 137 frames; tick n is due at ceil(n * 55125 / 137).
  constexpr int64_t kN = 10 * 60 * 44100;
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn48, 240});
  std::vector<int64_t> rises;
  int resets = 0;
  bool c = false, r = false;
  for (int64_t a = 0; a < kN; a += 512) {
    g.onTransport(TransportState{double(a) * 137.0 / (60.0 * 44100.0), 137.0, true, a, 44100.0});
    for (int64_t s = a; s < a + 512 && s < kN; ++s) {
      const ClockOutputs o = g.at(s);
      if (o.clock && !c) rises.push_back(s);
      if (o.reset && !r) ++resets;
      c = o.clock; r = o.reset;
    }
  }
  std::vector<int64_t> expected;
  for (int64_t n = 0;; ++n) {
    const int64_t due = (n * 55125 + 136) / 137;
    if (due >= kN) break;
    expected.push_back(due);
  }
  CHECK(rises.size() == expected.size());
  int64_t firstMismatch = -1;
  for (size_t i = 0; i < std::min(rises.size(), expected.size()); ++i)
    if (rises[i] != expected[i]) { firstMismatch = int64_t(i); break; }
  INFO("first mismatching tick: " << firstMismatch);
  CHECK(firstMismatch == -1);
  CHECK(resets == 1);
}

TEST_CASE("a rate change while a pulse is in flight falls at the new cap") {
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Quarter, 20000});            // capped at 12000: half a beat
  g.onTransport(TransportState{0.0, 120.0, true, 0, kSr});
  collect(g, 0, 100);                                               // the beat-0 pulse is high
  g.setConfig(ClockConfig{ClockRate::Ppqn48, 20000});             // a tick is 500 frames: cap 249
  const auto e = collect(g, 100, 501, /*clockHigh=*/true);
  CHECK(e.clockFall == std::vector<int64_t>{249});
  CHECK(e.clockRise == std::vector<int64_t>{500});
}

TEST_CASE("a jump that cuts a pulse and lands on a tick keeps the edges apart") {
  auto g = running();
  collect(g, 0, 48100);                                             // the tick at 48000 is 100 frames into its pulse
  // A loop back to beat 0, anchored at 48000 but applied one buffer late, at 48100: tick 0 is owed.
  g.onTransport(TransportState{0.0, 120.0, true, 48000, kSr});
  const auto e = collect(g, 48100, 49001, /*clockHigh=*/true);
  CHECK(e.clockFall == std::vector<int64_t>{48100, 48580});        // the cut pulse falls, then tick 0's
  CHECK(e.clockRise == std::vector<int64_t>{48340, 49000});        // tick 0 late after a full gap, tick 1 on time
  CHECK(e.resetRise == std::vector<int64_t>{48100});
}

TEST_CASE("non-finite transport values are ignored") {
  const double nan = std::nan("");
  const double inf = HUGE_VAL;
  SUBCASE("a stopped generator stays stopped") {
    ClockGenerator g;
    g.setConfig(ClockConfig{ClockRate::Ppqn24, 240});
    g.onTransport(TransportState{0.0, nan, true, 0, kSr});
    g.onTransport(TransportState{0.0, 120.0, true, 0, inf});
    g.onTransport(TransportState{nan, 120.0, true, 0, kSr});
    const auto e = collect(g, 0, 2001);
    CHECK(e.clockRise.empty());
    CHECK(e.resetRise.empty());
    CHECK_FALSE(e.run[0]); CHECK_FALSE(e.run.back());
  }
  SUBCASE("a running generator keeps its timeline") {
    auto g = running();
    g.onTransport(TransportState{0.5, nan, true, 100, kSr});
    g.onTransport(TransportState{0.5, 120.0, true, 100, inf});
    g.onTransport(TransportState{nan, 120.0, true, 100, kSr});
    const auto e = collect(g, 0, 2001);
    CHECK(e.clockRise == std::vector<int64_t>{0, 1000, 2000});
    CHECK(e.resetRise == std::vector<int64_t>{0});
  }
}

TEST_CASE("a finite but absurd ppq is ignored") {
  auto g = running();
  g.onTransport(TransportState{1e300, 120.0, true, 100, kSr});
  const auto e = collect(g, 0, 2001);
  CHECK(e.clockRise == std::vector<int64_t>{0, 1000, 2000});
  CHECK(e.resetRise == std::vector<int64_t>{0});
}

TEST_CASE("a start that owes more than the cap fires one pulse and a reset, not a queued burst") {
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn24, 240});
  g.onTransport(TransportState{0.0, 120.0, true, 0, kSr});        // anchored at sample 0
  const auto e = collect(g, 40500, 42001);                          // first render at 40500: ticks 0..40 owed
  CHECK(e.clockRise == std::vector<int64_t>{40500, 41000, 42000});  // tick 40 late, then on time
  CHECK(e.clockFall == std::vector<int64_t>{40740, 41240});
  CHECK(e.resetRise == std::vector<int64_t>{40500});
}

TEST_CASE("forward corrections at the width cap never silently lose ticks") {
  // The cap leaves a pulse and its gap one frame short of a tick, so owed ticks drain, slowly: a
  // correction adds to the debt until it is paid or would pass the cap (then it is a jump).
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn24, 20000});              // capped at 499 frames: just under half a tick
  g.onTransport(TransportState{0.0, 120.0, true, 0, kSr});
  int64_t s = 0;
  size_t rises = 0; int resets = 0; bool c = false, r = false;
  auto sweep = [&](int64_t to) {
    for (; s < to; ++s) {
      const ClockOutputs o = g.at(s);
      if (o.clock && !c) ++rises;
      if (o.reset && !r) ++resets;
      c = o.clock; r = o.reset;
    }
  };
  double ppq = 0.0;
  int64_t lastAnchor = 0;
  auto correct = [&](int n, double ahead) {
    for (int k = 0; k < n; ++k) {
      sweep(s + 2000);
      ppq += 2000.0 / 24000.0 + ahead;                               // Live is `ahead` beats ahead of the extrapolation
      g.onTransport(TransportState{ppq, 120.0, true, s, kSr});
      lastAnchor = s;
    }
  };
  SUBCASE("a debt within the cap is paid in full: every tick fires, one reset at the start") {
    correct(3, 0.05);                                                // 1.2 ticks each: about 3.6 owed
    g.setConfig(ClockConfig{ClockRate::Ppqn24, 10});               // narrow pulses: any debt left drains at once
    sweep(s + 5500);
    const double lastBeat = ppq + double(s - 1 - lastAnchor) / 24000.0;
    const size_t crossed = size_t(std::floor(lastBeat * 24.0 + 1e-9)) + 1;   // ticks 0..n
    CHECK(rises == crossed);
    CHECK(resets == 1);
  }
  SUBCASE("a debt past the cap is a jump with a reset, not a silent loss") {
    correct(10, 0.1);                                                // 2.4 ticks each: well over 16 owed
    CHECK(resets > 1);
  }
}

TEST_CASE("a debt of a few ticks at the width cap drains within a bounded number of ticks") {
  // 125 BPM, 48 PPQN, 48 kHz: a tick is 480 frames, 5 ms is 240, the cap 239. Pulse + gap is 478 frames, so
  // owed pulses catch up 2 frames per tick: a debt of 3 is paid after at most 3 * 239 ticks.
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn48, 240});
  g.onTransport(TransportState{0.0, 125.0, true, 0, kSr});
  collect(g, 0, 2400);                                               // ticks up to 4 fired; tick 5 is due at 2400
  g.onTransport(TransportState{2400.0 / 23040.0 + 3.0 / 48.0, 125.0, true, 2400, kSr});   // 3 ticks ahead, below kJumpBeats
  const int64_t end = 2400 + 900 * 480;
  const auto e = collect(g, 2400, end, /*clockHigh=*/false, /*resetHigh=*/false);
  CHECK(e.resetRise.empty());                                        // never an overflow reset
  const double lastBeat = 2400.0 / 23040.0 + 3.0 / 48.0 + double(end - 1 - 2400) / 23040.0;
  const size_t crossed = size_t(std::floor(lastBeat * 48.0 + 1e-9)) - 4;     // ticks 5..n are new after sample 2399
  CHECK(e.clockRise.size() == crossed);
  REQUIRE(e.clockRise.size() > 3);
  const size_t n = e.clockRise.size();
  CHECK(e.clockRise[n - 1] % 480 == 0);                              // back on the tick grid: nothing owed any more
  CHECK(e.clockRise[n - 1] - e.clockRise[n - 2] == 480);
  CHECK(e.clockRise[n - 2] - e.clockRise[n - 3] == 480);
}

TEST_CASE("two jumps before the next sample still cut the pulse in flight") {
  auto g = running();
  collect(g, 0, 48100);                                              // the tick at 48000 is 100 frames into its pulse
  g.onTransport(TransportState{0.0, 120.0, true, 48100, kSr});      // jump 1: loop to beat 0
  g.onTransport(TransportState{3.0, 120.0, true, 48100, kSr});      // jump 2: seek to beat 3 (tick 72), same sample
  const auto e = collect(g, 48100, 49101, /*clockHigh=*/true);
  CHECK(e.clockFall == std::vector<int64_t>{48100, 48580});
  CHECK(e.clockRise == std::vector<int64_t>{48340, 49100});          // tick 72 a full width after the cut
  CHECK(e.resetRise == std::vector<int64_t>{48100});
}

TEST_CASE("a stop and a start in one frame while the clock is high cut the pulse") {
  auto g = running();
  collect(g, 0, 48100);
  g.onTransport(TransportState{2.004, 120.0, false, 48100, kSr});
  g.onTransport(TransportState{0.0, 120.0, true, 48100, kSr});
  const auto e = collect(g, 48100, 49101, /*clockHigh=*/true);
  CHECK(e.clockFall == std::vector<int64_t>{48100, 48580});
  CHECK(e.clockRise == std::vector<int64_t>{48340, 49100});          // tick 0 late after a full gap, tick 1 on time
  CHECK(e.resetRise == std::vector<int64_t>{48100});
}

TEST_CASE("a start after at least one width of low output fires on its downbeat") {
  auto g = running();
  collect(g, 0, 100);                                                // inside the tick-0 pulse
  g.onTransport(TransportState{0.004, 120.0, false, 100, kSr});
  const auto stopped = collect(g, 100, 340, /*clockHigh=*/true, /*resetHigh=*/true);
  CHECK(stopped.clockFall == std::vector<int64_t>{100});
  CHECK(stopped.resetFall == std::vector<int64_t>{100});
  g.onTransport(TransportState{0.0, 120.0, true, 340, kSr});        // low for exactly one width
  const auto e = collect(g, 340, 1341);
  CHECK(e.clockRise == std::vector<int64_t>{340, 1340});
  CHECK(e.resetRise == std::vector<int64_t>{340});
}

TEST_CASE("a discrepancy of exactly a 1/32 note is a jump; slightly less is not") {
  SUBCASE("forward 0.125 beat resets") {
    auto g = running();
    collect(g, 0, 24000);                                            // the extrapolation says beat 1.0 at 24000
    g.onTransport(TransportState{1.125, 120.0, true, 24000, kSr});
    CHECK(collect(g, 24000, 24500).resetRise == std::vector<int64_t>{24000});
  }
  SUBCASE("backward 0.125 beat resets") {
    auto g = running();
    collect(g, 0, 24000);
    g.onTransport(TransportState{0.875, 120.0, true, 24000, kSr});
    CHECK(collect(g, 24000, 24500).resetRise == std::vector<int64_t>{24000});
  }
  SUBCASE("0.124 beat either way does not") {
    auto g = running();
    collect(g, 0, 24000);
    g.onTransport(TransportState{1.124, 120.0, true, 24000, kSr});
    CHECK(collect(g, 24000, 26000).resetRise.empty());
    auto h = running();
    collect(h, 0, 24000);
    h.onTransport(TransportState{0.876, 120.0, true, 24000, kSr});
    CHECK(collect(h, 24000, 26000).resetRise.empty());
  }
}

TEST_CASE("transports outside the operating domain are rejected") {
  auto g = running();
  CHECK_FALSE(g.onTransport(TransportState{0.5, 1e300, true, 100, kSr}));
  CHECK_FALSE(g.onTransport(TransportState{0.5, 2000.5, true, 100, kSr}));
  CHECK_FALSE(g.onTransport(TransportState{0.5, 0.5, true, 100, kSr}));
  CHECK_FALSE(g.onTransport(TransportState{0.5, 120.0, true, 100, 1e-300}));
  CHECK_FALSE(g.onTransport(TransportState{0.5, 120.0, true, 100, 7999.0}));
  CHECK_FALSE(g.onTransport(TransportState{0.5, 120.0, true, 100, 384001.0}));
  CHECK_FALSE(g.onTransport(TransportState{0.5, 120.0, true, int64_t(1) << 60, kSr}));
  CHECK_FALSE(g.onTransport(TransportState{0.5, 120.0, true, -(int64_t(1) << 60), kSr}));
  CHECK_FALSE(g.onTransport(TransportState{0.5, 0.0, true, 100, kSr}));
  CHECK_FALSE(g.onTransport(TransportState{2e12, 120.0, true, 100, kSr}));
  const auto e = collect(g, 0, 2001);
  CHECK(e.clockRise == std::vector<int64_t>{0, 1000, 2000});
  CHECK(e.resetRise == std::vector<int64_t>{0});
  CHECK(g.onTransport(TransportState{1.0 / 12.0, 2000.0, true, 2001, 8000.0}));   // the domain's edges are accepted
  CHECK(g.onTransport(TransportState{0.1, 1.0, true, 2002, 384000.0}));
}

TEST_CASE("stop() stops unconditionally") {
  auto g = running();
  collect(g, 0, 100);
  g.stop();
  const auto e = collect(g, 100, 3000, /*clockHigh=*/true, /*resetHigh=*/true);
  CHECK(e.clockFall == std::vector<int64_t>{100});
  CHECK(e.resetFall == std::vector<int64_t>{100});
  CHECK(e.clockRise.empty());
  CHECK_FALSE(e.run[0]);
}

TEST_CASE("a second jump within one width extends the reset instead of cutting it") {
  auto g = running();
  collect(g, 0, 48100);
  g.onTransport(TransportState{0.0, 120.0, true, 48100, kSr});      // jump 1 at 48100: reset rises
  const auto first = collect(g, 48100, 48220);                       // 120 frames in, w/2
  CHECK(first.resetRise == std::vector<int64_t>{48100});
  g.onTransport(TransportState{3.0, 120.0, true, 48220, kSr});      // jump 2 while the reset is high
  const auto e = collect(g, 48220, 48700, /*clockHigh=*/false, /*resetHigh=*/true);
  CHECK(e.resetFall == std::vector<int64_t>{48220});
  CHECK(e.resetRise == std::vector<int64_t>{48220 + 240});
  CHECK(e.resetFall.size() == 1);
}

TEST_CASE("a single reset is a plain width-wide pulse") {
  auto g = running();
  collect(g, 0, 48100);
  g.onTransport(TransportState{0.0, 120.0, true, 48100, kSr});
  const auto e = collect(g, 48100, 48700);
  CHECK(e.resetRise == std::vector<int64_t>{48100});
  CHECK(e.resetFall == std::vector<int64_t>{48340});
}

TEST_CASE("a stop is accepted whatever its numeric fields") {
  const double nan = std::nan("");
  SUBCASE("a running clock stops at the stop sample") {
    auto g = running();
    collect(g, 0, 100);
    CHECK(g.onTransport(TransportState{nan, nan, false, 100, nan}));
    const auto e = collect(g, 100, 3000, /*clockHigh=*/true, /*resetHigh=*/true);
    CHECK(e.clockFall == std::vector<int64_t>{100});
    CHECK(e.resetFall == std::vector<int64_t>{100});
    CHECK(e.clockRise.empty());
    CHECK_FALSE(e.run[0]);
    CHECK(g.onTransport(TransportState{0.0, 120.0, true, 3000, kSr}));   // and starts again
    CHECK(collect(g, 3000, 3001).clockRise == std::vector<int64_t>{3000});
  }
  SUBCASE("a first-ever stop leaves everything low") {
    ClockGenerator g;
    g.setConfig(ClockConfig{ClockRate::Ppqn24, 240});
    CHECK(g.onTransport(TransportState{0.0, 0.0, false, int64_t(1) << 60, kSr}));
    const auto e = collect(g, 0, 2000);
    CHECK(e.clockRise.empty()); CHECK(e.resetRise.empty());
    CHECK_FALSE(e.run[0]); CHECK_FALSE(e.run.back());
  }
  SUBCASE("a running transport keeps the full validation") {
    auto g = running();
    CHECK_FALSE(g.onTransport(TransportState{0.0, nan, true, 100, kSr}));
  }
}

TEST_CASE("a rate change after at() ran only at negative samples keeps the tick counter") {
  ClockGenerator g;
  g.setConfig(ClockConfig{ClockRate::Ppqn24, 50});
  g.onTransport(TransportState{10.0, 120.0, true, -100, kSr});      // beat 10: tick 240 at -100
  const auto before = collect(g, -100, 0);
  CHECK(before.clockRise == std::vector<int64_t>{-100});
  g.setConfig(ClockConfig{ClockRate::Ppqn48, 50});                 // beat is 10.004: tick 480 is passed, not owed
  const auto e = collect(g, 0, 500);
  CHECK(e.resetRise.empty());                                        // no overflow reset
  CHECK(e.clockRise.size() == 1);                                    // tick 481, 500 frames per tick
}

TEST_CASE("an overflow while a pulse is in flight cuts it and restarts after one width") {
  auto g = running();
  collect(g, 0, 1100);                                               // the tick-1 pulse (1000..1240) is high
  // The next render is far ahead: ticks 2..21 are owed, more than the cap.
  const auto e = collect(g, 21100, 21500, /*clockHigh=*/true);
  CHECK(e.clockFall == std::vector<int64_t>{21100});
  CHECK(e.resetRise == std::vector<int64_t>{21100});
  CHECK(e.clockRise == std::vector<int64_t>{21100 + 240});
}
