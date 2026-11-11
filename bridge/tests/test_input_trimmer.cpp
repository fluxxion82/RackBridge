// The input trim run (design §7) against a fake loopback: the reference level the sink commanded `delay` seconds
// earlier reaches the input as (V - offset) / gain plus noise, in 512-frame cycles of raw statistics. The fake clock
// only moves when the trimmer sleeps.
#include "doctest/doctest.h"
#include "calibrator_fakes.h"
#include "rackbridge/bridge/calibration_worker.h"
#include "rackbridge/bridge/input_trimmer.h"
#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <string>
using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace calfakes;

namespace {
class FakeLoopback final : public InputStatsSource {
public:
  static constexpr int kCycle = 512;
  FakeLoopback(FakeClock& clock, FakeSink& sink) : clock_(clock), sink_(sink) {}
  double sampleRate() const override { return rate; }
  double latencySeconds() const override { return latency; }
  size_t pop(InputCycleStats* out, size_t max) override {
    render();
    if (burst > 0 && records_.size() - next_ < size_t(burst)) return 0;   // records arrive in bursts
    size_t n = 0;
    while (n < max && next_ < records_.size()) out[n++] = records_[next_++];
    return n;
  }
  uint32_t overruns() const override { return overruns_; }
  bool lost() const override {
    return (lostAfter >= 0.0 && clock_.now() >= lostAfter) || (lostAfterRecords >= 0 && next_ >= size_t(lostAfterRecords));
  }

  double rate{48000.0};
  double latency{0.004};         // what the source reports
  double delay{0.03};            // what the loop does
  double gain{10.07};            // volts per unit sample
  double offset{0.023};          // volts
  double noiseVolts{0.0003};     // uniform, peak
  double bendFrom{1e9}, bendTo{1e9}, bendVolts{0.0};   // a nonlinearity: + bendVolts while V is in [from, to]
  bool patched{true};            // false: the input reads noise only
  double lostAfter{-1.0};
  int lostAfterRecords{-1};      // lost once this many records were popped (a restart inside a burst)
  int burst{0};                  // > 0: pop() returns nothing until this many records are waiting
  double undeliveredFrom{-1.0}, undeliveredTo{-1.0};
  double stallAfter{-1.0};
  double dropAt{-1.0};           // one cycle starting at or after this time is dropped (an overrun)
  double driftVoltsPerSecond{0.0};

private:
  void render() {
    const double now = clock_.now();
    while (double(cycles_ + 1) * kCycle / rate <= now) {
      const double t0 = double(cycles_) * kCycle / rate;
      ++cycles_;
      if (stallAfter >= 0.0 && t0 >= stallAfter) return;
      if (dropAt >= 0.0 && t0 >= dropAt) { dropAt = -1.0; ++overruns_; continue; }
      InputCycleStats r;
      r.raw.frames = kCycle;
      r.delivered = !(t0 >= undeliveredFrom && t0 < undeliveredTo);
      if (r.delivered) {
        for (int i = 0; i < kCycle; ++i) {
          const double t = t0 + double(i) / rate;
          double v = 0.0;
          for (const auto& l : sink_.levels) if (l.first + delay <= t) v = l.second;
          if (v >= bendFrom && v <= bendTo) v += bendVolts;
          v += driftVoltsPerSecond * t;
          double x = patched ? (v - offset) / gain : 0.0;
          x += noiseVolts / gain * rng_.uniform();
          const float s = float(std::max(-1.0, std::min(1.0, x)));
          r.raw.sum += s;
          r.raw.min = i == 0 ? s : std::min(r.raw.min, s);
          r.raw.max = i == 0 ? s : std::max(r.raw.max, s);
          r.raw.clipped += std::fabs(s) >= float(kTrimClipFraction) ? 1 : 0;
        }
      }
      records_.push_back(r);
    }
  }
  FakeClock& clock_;
  FakeSink& sink_;
  std::vector<InputCycleStats> records_;
  size_t next_{0};
  uint64_t cycles_{0};
  uint32_t overruns_{0};
  synth::Rng rng_{777};
};

struct Rig {
  FakeClock clock;
  FakeSink sink{clock};
  FakeLoopback loop{clock, sink};
  InputTrimmer trim{sink, loop, clock, 1};
  void run() {
    std::string err;
    REQUIRE(trim.start(err));
    for (int i = 0; i < 20 && trim.tick(); ++i) {}
  }
};
}  // namespace

TEST_CASE("input trimmer: a clean loopback fits gain and offset, passes both checks, in seven settled steps") {
  auto rig = std::make_unique<Rig>();
  CHECK_FALSE(rig->trim.tick());   // before start(): nothing
  CHECK(rig->sink.levels.empty());
  rig->run();
  const TrimProgress p = rig->trim.progress();
  REQUIRE(p.phase == TrimPhase::Result);
  CHECK(p.step == 7);
  const std::optional<TrimOutcome> o = rig->trim.outcome();
  REQUIRE(o);
  CHECK(o->input == 1);
  CHECK(o->fit.gain == doctest::Approx(10.07).epsilon(1e-4));
  CHECK(std::fabs(o->fit.offset - 0.023) < 0.0001);
  CHECK(std::fabs(o->checkMv[0]) < 0.2);
  CHECK(std::fabs(o->checkMv[1]) < 0.2);
  CHECK(o->points[0].volts == -4.0);
  CHECK(o->points[4].volts == 4.0);
  REQUIRE(rig->sink.levels.size() == 7);
  const double order[7] = {-4, -2, 0, 2, 4, -3, 3};
  for (int i = 0; i < 7; ++i) CHECK(rig->sink.levels[size_t(i)].second == order[i]);
  // Each step settles at least max(150 ms, 3 x (12 + 4) ms) and takes two 100 ms windows: about 0.35 s, 2.5 s in all.
  for (int i = 1; i < 7; ++i) CHECK(rig->sink.levels[size_t(i)].first - rig->sink.levels[size_t(i - 1)].first >= 0.35);
  CHECK(rig->clock.now() < 4.0);
  CHECK_FALSE(rig->trim.tick());   // over: no further level
  CHECK(rig->sink.levels.size() == 7);
  std::string err;
  CHECK_FALSE(rig->trim.start(err));
  CHECK(err == "already started");
}

TEST_CASE("input trimmer: the settle follows the reported latencies") {
  auto rig = std::make_unique<Rig>();
  rig->sink.latency = 0.06;
  rig->loop.latency = 0.04;   // 3 x 100 ms: 300 ms before the first window
  rig->loop.delay = 0.09;
  rig->run();
  REQUIRE(rig->trim.progress().phase == TrimPhase::Result);
  CHECK(rig->sink.levels[1].first - rig->sink.levels[0].first >= 0.5);
}

TEST_CASE("input trimmer: refusals name the step that failed") {
  SUBCASE("gain upstream clips the first step") {
    auto rig = std::make_unique<Rig>();
    rig->loop.gain = 3.9;
    rig->run();
    CHECK(rig->trim.progress().refusal == TrimRefusal::Clipping);
    CHECK(rig->trim.progress().refusedAtVolts == -4.0);
    CHECK_FALSE(rig->trim.outcome());
  }
  SUBCASE("noise beyond the ripple is unstable") {
    auto rig = std::make_unique<Rig>();
    rig->loop.noiseVolts = 0.03;
    rig->run();
    CHECK(rig->trim.progress().refusal == TrimRefusal::Unstable);
    CHECK(rig->trim.progress().refusedAtVolts == -4.0);
  }
  SUBCASE("a drifting input never settles") {
    auto rig = std::make_unique<Rig>();
    rig->loop.driftVoltsPerSecond = 0.02;   // 2 mV per 100 ms window
    rig->run();
    CHECK(rig->trim.progress().refusal == TrimRefusal::Unstable);
  }
  SUBCASE("nothing patched: no signal after the five fit steps") {
    auto rig = std::make_unique<Rig>();
    rig->loop.patched = false;
    rig->run();
    CHECK(rig->trim.progress().refusal == TrimRefusal::NoSignal);
    CHECK(rig->trim.progress().refusedAtVolts == 4.0);
    CHECK(rig->sink.levels.size() == 5);
  }
  SUBCASE("a bend near +3 V fails that check by more than 5 mV") {
    auto rig = std::make_unique<Rig>();
    rig->loop.bendFrom = 2.5;
    rig->loop.bendTo = 3.5;
    rig->loop.bendVolts = 0.008;
    rig->run();
    const TrimProgress p = rig->trim.progress();
    CHECK(p.refusal == TrimRefusal::CheckFailed);
    CHECK(p.refusedAtVolts == 3.0);
    CHECK(p.residualMv == doctest::Approx(8.0).epsilon(0.05));
    CHECK(std::string(trimRefusalName(p.refusal)) == "checkFailed");
  }
  SUBCASE("cycles that do not deliver the input end the run") {
    auto rig = std::make_unique<Rig>();
    rig->loop.undeliveredFrom = 1.0;
    rig->loop.undeliveredTo = 1.05;
    rig->run();
    CHECK(rig->trim.progress().refusal == TrimRefusal::InputLost);
  }
  SUBCASE("a lost source and a stalled one end the run") {
    auto rig = std::make_unique<Rig>();
    rig->loop.lostAfter = 0.8;
    rig->run();
    CHECK(rig->trim.progress().refusal == TrimRefusal::InputLost);
    auto stalled = std::make_unique<Rig>();
    stalled->loop.stallAfter = 0.8;
    stalled->run();
    CHECK(stalled->trim.progress().refusal == TrimRefusal::InputLost);
    CHECK(stalled->clock.now() < 3.0);   // within the stall timeout, not the whole run
  }
  SUBCASE("a refused level, and a cancel, end it without another level") {
    auto rig = std::make_unique<Rig>();
    rig->sink.failAfter = 2;
    rig->run();
    CHECK(rig->trim.progress().refusal == TrimRefusal::SinkFailed);
    CHECK(rig->trim.progress().refusedAtVolts == 0.0);
    auto c = std::make_unique<Rig>();
    std::string err;
    REQUIRE(c->trim.start(err));
    c->clock.at(0.5, [&] { c->trim.cancel(); });
    while (c->trim.tick()) {}
    CHECK(c->trim.progress().refusal == TrimRefusal::Cancelled);
    const size_t levels = c->sink.levels.size();
    CHECK_FALSE(c->trim.tick());
    CHECK(c->sink.levels.size() == levels);
  }
  SUBCASE("an input outside 1..4 is refused at start") {
    FakeClock clock;
    FakeSink sink{clock};
    FakeLoopback loop{clock, sink};
    InputTrimmer t{sink, loop, clock, 5};
    std::string err;
    CHECK_FALSE(t.start(err));
    CHECK(err == "input must be 1..4");
  }
}

TEST_CASE("input trimmer: a dropped cycle takes the window again; the run still fits") {
  auto rig = std::make_unique<Rig>();
  rig->loop.dropAt = 0.3;
  rig->run();
  REQUIRE(rig->trim.progress().phase == TrimPhase::Result);
  CHECK(rig->trim.outcome()->fit.gain == doctest::Approx(10.07).epsilon(1e-4));
}

TEST_CASE("input trimmer: the calibration worker runs it to its result") {
  auto rig = std::make_unique<Rig>();
  std::string err;
  REQUIRE(rig->trim.start(err));
  CalibrationWorker worker;
  std::promise<void> finished;
  REQUIRE(worker.run(rig->trim, [&] { finished.set_value(); }));
  REQUIRE(finished.get_future().wait_for(std::chrono::seconds(60)) == std::future_status::ready);
  worker.stop();
  CHECK(rig->trim.progress().phase == TrimPhase::Result);
  CHECK(std::string(trimPhaseName(rig->trim.progress().phase)) == "result");
}

TEST_CASE("input trimmer: a source lost while its records still arrive never yields a result (batch B, rev7)") {
  // The device restarts during the last window: records keep coming (another start's), the window completes.
  auto clean = std::make_unique<Rig>();
  clean->run();
  REQUIRE(clean->trim.progress().phase == TrimPhase::Result);
  const double end = clean->clock.now();
  int results = 0, runs = 0;
  for (double back = 0.0005; back < 0.4; back += 0.004) {
    auto rig = std::make_unique<Rig>();
    rig->loop.lostAfter = end - back;
    rig->run();
    ++runs;
    const TrimProgress p = rig->trim.progress();
    if (p.phase == TrimPhase::Result) ++results;
    else CHECK(p.refusal == TrimRefusal::InputLost);
  }
  CHECK(runs > 50);
  CHECK(results == 0);
  // Lost between two steps: the next level is never sent.
  auto between = std::make_unique<Rig>();
  std::string err;
  REQUIRE(between->trim.start(err));
  REQUIRE(between->trim.tick());                  // step 1 measured
  between->loop.lostAfter = 0.0;
  const size_t levels = between->sink.levels.size();
  CHECK_FALSE(between->trim.tick());
  CHECK(between->sink.levels.size() == levels);
  CHECK(between->trim.progress().refusal == TrimRefusal::InputLost);
  // Lost inside the burst that completes a step's second window: the step's mean is refused at once (no poll in
  // between would notice), at that step's own volts. Records 0..14 settle, 15..24 and 25..34 are the two windows;
  // bursts of 16 deliver 32..47 together, and lost() turns true with them.
  auto burst = std::make_unique<Rig>();
  burst->loop.burst = 16;
  burst->loop.lostAfterRecords = 33;
  burst->run();
  CHECK(burst->trim.progress().refusal == TrimRefusal::InputLost);
  CHECK(burst->trim.progress().refusedAtVolts == -4.0);
  CHECK(burst->sink.levels.size() == 1);
}

TEST_CASE("input trimmer (M7 Task 17a): a 5 V input's run sends half the levels and fits within its own bounds") {
  FakeClock clock;
  FakeSink sink{clock};
  FakeLoopback loop{clock, sink};
  loop.gain = 5.03;   // a generic interface's input at 5 V full scale
  loop.offset = 0.011;
  InputTrimmer trim{sink, loop, clock, 1, 5.0, 10.0};
  std::string err;
  REQUIRE(trim.start(err));
  for (int i = 0; i < 20 && trim.tick(); ++i) {}
  REQUIRE(trim.progress().phase == TrimPhase::Result);
  const std::optional<TrimOutcome> o = trim.outcome();
  REQUIRE(o);
  CHECK(o->fit.gain == doctest::Approx(5.03).epsilon(1e-4));
  CHECK(o->points[0].volts == -2.0);
  CHECK(o->points[4].volts == 2.0);
  REQUIRE(sink.levels.size() == 7);
  const double order[7] = {-2, -1, 0, 1, 2, -1.5, 1.5};
  for (int i = 0; i < 7; ++i) CHECK(sink.levels[size_t(i)].second == order[i]);
  // The same loopback judged as a 10 V input: 5.03 is within 5..20, so it still fits; a 4 V input's 4.02 would not.
  FakeClock c2;
  FakeSink s2{c2};
  FakeLoopback l2{c2, s2};
  l2.gain = 4.02;
  l2.offset = 0.0;   // +-4 V stays below the clip fraction (0.995 of full scale)
  InputTrimmer wide{s2, l2, c2, 1, 10.0, 10.0};
  REQUIRE(wide.start(err));
  for (int i = 0; i < 20 && wide.tick(); ++i) {}
  CHECK(wide.progress().refusal == TrimRefusal::NoSignal);
}
