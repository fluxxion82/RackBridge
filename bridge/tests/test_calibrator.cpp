// The calibration run end to end with fakes (design §9): a fake clock that moves only when the calibrator waits, a
// sink that records every level, and a source that renders the simulated oscillator for the commanded voltage after
// a programmable delay.
#include "doctest/doctest.h"
#include "calibrator_fakes.h"
#include "rackbridge/bridge/calibrator.h"
#include <cmath>
#include <memory>
#include <string>
using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace calfakes;

namespace {

struct Rig {
  FakeClock clock;
  FakeSink sink{clock};
  FakeSource source;
  Calibrator cal{sink, source, clock};
  explicit Rig(const oscmodel::Model& m = {}) : source(clock, sink, m) {}
  // Listens for `listenTicks` windows, starts the sweep and ticks it to the end; returns the final phase.
  CalPhase run(const CalibrationRequest& r, int listenTicks = 2) {
    for (int i = 0; i < listenTicks; ++i)
      if (!cal.tick()) return cal.progress().phase;
    std::string err;
    REQUIRE(cal.start(r, err));
    for (int guard = 0; guard < 2000 && cal.tick(); ++guard) {}
    return cal.progress().phase;
  }
};

CalibrationRequest range(double lo, double hi, double a4 = kDefaultA4) {
  CalibrationRequest r;
  r.lo = lo;
  r.hi = hi;
  r.a4 = a4;
  return r;
}

// Every present note against the model at the last reference's time (the pitch the builder corrects to).
double worstNoteCents(const oscmodel::Model& m, const CalibrationOutcome& o) {
  const double tRef = o.startedAt + o.result.drift.back().first;
  double worst = 0.0;
  for (int n = 0; n < kTableNotes; ++n) {
    if (!o.result.table.present[size_t(n)]) continue;
    const double volts = double(o.result.table.cv[size_t(n)]) / kFsPerVolt;
    worst = std::max(worst, std::fabs(1200.0 * std::log2(m.hz(volts, tRef) / noteHz(n, o.request.a4))));
  }
  return worst;
}

size_t countLevels(const FakeSink& s, double volts) {
  size_t n = 0;
  for (const auto& l : s.levels) n += std::fabs(l.second - volts) < 1e-6 ? 1 : 0;
  return n;
}

}  // namespace

TEST_CASE("calibrator: names and request rules") {
  CHECK(std::string(calPhaseName(CalPhase::Fine)) == "fine");
  CHECK(std::string(abortReasonName(AbortReason::NotTracking)) == "notTracking");
  CHECK(std::string(abortReasonName(AbortReason::DriftReference)) == "driftReference");
  CHECK(std::string(listenStateName(ListenState::Clipping)) == "clipping");
  CHECK(warningNames(kWarnDrift | kWarnOverruns) == std::vector<std::string>{"drift", "overruns"});
  std::string err;
  CalibrationRequest r = range(-12.0, 12.0);
  REQUIRE(normaliseRequest(r, err));
  CHECK(r.lo == -9.0);
  CHECK(r.hi == 9.0);
  r = range(-4.0, 7.5, 414.0);
  CHECK_FALSE(normaliseRequest(r, err));
  CHECK(err.find("A4") != std::string::npos);
  r = range(-4.0, 7.5, 466.5);
  CHECK_FALSE(normaliseRequest(r, err));
  r = range(2.0, 3.5);   // 1.5 V: two scout steps only
  CHECK_FALSE(normaliseRequest(r, err));
  CHECK(err == "the range must span at least 2 V");
  r = range(2.0, 4.0);   // three scout steps: 2, 3 and 4 V
  CHECK(normaliseRequest(r, err));
  r = range(NAN, 2.0);
  CHECK_FALSE(normaliseRequest(r, err));
  r = range(7.5, 12.0);   // clamped to 7.5..9 V: 1.5 V
  CHECK_FALSE(normaliseRequest(r, err));
}

TEST_CASE("calibrator: listening reports the tone; a full run inverts the oscillator within 0.5 cent") {
  const oscmodel::Model model;   // 100 Hz at 0 V, 1.003 oct/V, knee above 5 kHz, 2 cents per minute
  auto rig = std::make_unique<Rig>(model);
  CHECK(rig->cal.progress().phase == CalPhase::Idle);
  REQUIRE(rig->cal.tick());
  REQUIRE(rig->cal.tick());
  CalibrationProgress p = rig->cal.progress();
  CHECK(p.phase == CalPhase::Listen);
  CHECK(p.listen == ListenState::Steady);
  CHECK(p.hz == doctest::Approx(100.0).epsilon(0.01));   // the voice idles at 0 V
  CHECK(p.level > 0.1);
  CHECK(rig->sink.levels.empty());                       // listening never moves the pitch

  std::string err;
  REQUIRE(rig->cal.start(range(-3.0, 6.5), err));
  CHECK_FALSE(rig->cal.start(range(-3.0, 6.5), err));    // one start per run
  for (int guard = 0; guard < 2000 && rig->cal.tick(); ++guard) {}
  p = rig->cal.progress();
  REQUIRE(p.phase == CalPhase::Result);
  const auto o = rig->cal.outcome();
  REQUIRE(o);
  CHECK(o->scoutLo == -3.0);
  CHECK(o->scoutHi == 6.5);
  CHECK(o->warnings == 0);
  CHECK(o->result.absent.empty());
  CHECK(o->result.accepted.size() == 115);               // 9.5 V in 1/12 V steps
  CHECK(p.of == 115);
  CHECK(p.points.size() == 115);
  CHECK(o->result.table.count() >= 100);
  CHECK(worstNoteCents(model, *o) < 0.5);
  const double span = o->result.drift.back().first - o->result.drift.front().first;
  CHECK(o->result.driftCents == doctest::Approx(2.0 * span / 60.0).epsilon(0.15));
  CHECK(o->result.drift.size() == 6);                    // start, after steps 24, 48, 72, 96, end
  // The levels: 10 scout steps (-3..6) and 6.5, then the references at 0 V and the fine steps in order.
  REQUIRE(rig->sink.levels.size() >= 11 + 115 + 6);
  CHECK(rig->sink.levels[0].second == -3.0);
  CHECK(rig->sink.levels[10].second == 6.5);
  CHECK(rig->sink.levels[11].second == 0.0);
  CHECK(rig->sink.levels[12].second == -3.0);
  CHECK(rig->sink.levels[13].second == doctest::Approx(-3.0 + 1.0 / 12.0));
  CHECK_FALSE(rig->cal.tick());
  CHECK_FALSE(rig->cal.start(range(-3.0, 6.5), err));   // over
}

TEST_CASE("calibrator: the settle covers the reported latencies") {
  const oscmodel::Model model;
  auto rig = std::make_unique<Rig>(model);
  rig->sink.latency = 0.09;
  rig->source.latency = 0.05;
  rig->source.delay = 0.14;   // 3 x 0.14 = 0.42 s of settle
  REQUIRE(rig->run(range(-1.0, 2.0)) == CalPhase::Result);
  CHECK(worstNoteCents(model, *rig->cal.outcome()) < 0.5);
  CHECK(rig->cal.outcome()->result.absent.empty());
}

TEST_CASE("calibrator: an octave jump on one step is measured twice, then left absent with its reason") {
  oscmodel::Model model;
  model.jumpFrom = 1.45;         // the fine step at +1.5 V sounds an octave down; no scout step lands there
  model.jumpTo = 1.52;
  auto rig = std::make_unique<Rig>(model);
  REQUIRE(rig->run(range(-1.0, 3.0)) == CalPhase::Result);
  const auto o = rig->cal.outcome();
  REQUIRE(o);
  CHECK(countLevels(rig->sink, 1.5) == 2);
  REQUIRE(!o->result.absent.empty());
  for (const AbsentNote& a : o->result.absent) {
    CHECK(a.reason == AbsentReason::OctaveJump);
    CHECK(a.volts == doctest::Approx(1.5));
  }
  CHECK(worstNoteCents(model, *o) < 0.5);
}

TEST_CASE("calibrator: silence aborts the scout with noSignal, noise with unsteady, a flat oscillator with notTracking") {
  {
    auto rig = std::make_unique<Rig>();
    rig->source.amplitude = 0.0;
    rig->cal.tick();
    CHECK(rig->cal.progress().listen == ListenState::Silent);
    CHECK(rig->run(range(-1.0, 3.0), 1) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::NoSignal);
    CHECK(rig->sink.levels.size() == 5);   // the scout's five steps, nothing more
    CHECK_FALSE(rig->cal.outcome());
  }
  {
    auto rig = std::make_unique<Rig>();
    rig->source.amplitude = 0.0;
    rig->source.noiseRms = 0.05;
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::Unsteady);
  }
  {
    oscmodel::Model flat;
    flat.octavesPerVolt = 0.0;   // the pitch output is not patched to the oscillator
    auto rig = std::make_unique<Rig>(flat);
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::NotTracking);
  }
}

TEST_CASE("calibrator: a tracking floor trims the fine range to where the oscillator follows") {
  oscmodel::Model model;
  model.floorHz = 40.0;   // flat below about -1.3 V
  auto rig = std::make_unique<Rig>(model);
  REQUIRE(rig->run(range(-3.0, 2.0)) == CalPhase::Result);
  const auto o = rig->cal.outcome();
  REQUIRE(o);
  CHECK(o->scoutLo == -1.0);
  CHECK(o->scoutHi == 2.0);
  CHECK(o->result.trackedLo == -1.0);
  CHECK(countLevels(rig->sink, -2.0) == 1);   // scouted, never swept
  CHECK(worstNoteCents(model, *o) < 0.5);
}

TEST_CASE("calibrator: drift is compensated and warned over 10 cents; over 50 cents it aborts") {
  {
    oscmodel::Model model;
    model.driftCentsPerMinute = 30.0;
    auto rig = std::make_unique<Rig>(model);
    REQUIRE(rig->run(range(-2.0, 3.0)) == CalPhase::Result);
    const auto o = rig->cal.outcome();
    REQUIRE(o);
    CHECK(std::fabs(o->result.driftCents) > 10.0);
    CHECK((o->warnings & kWarnDrift) != 0);
    CHECK(worstNoteCents(model, *o) < 0.5);
  }
  {
    oscmodel::Model model;
    model.driftCentsPerMinute = 120.0;
    auto rig = std::make_unique<Rig>(model);
    CHECK(rig->run(range(-1.0, 6.5)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::Drifting);
    CHECK(std::fabs(rig->cal.progress().driftCents) > 50.0);
  }
}

TEST_CASE("calibrator: cancel stops the sink calls at once, between ticks and inside a step") {
  {
    auto rig = std::make_unique<Rig>();
    std::string err;
    rig->cal.tick();
    REQUIRE(rig->cal.start(range(-1.0, 3.0), err));
    while (rig->cal.tick() && rig->cal.progress().phase != CalPhase::Fine) {}
    for (int i = 0; i < 5; ++i) REQUIRE(rig->cal.tick());
    const size_t levels = rig->sink.levels.size();
    rig->cal.cancel();
    CHECK_FALSE(rig->cal.tick());
    CHECK(rig->cal.progress().phase == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::Cancelled);
    CHECK_FALSE(rig->cal.tick());
    CHECK(rig->sink.levels.size() == levels);
  }
  {
    auto rig = std::make_unique<Rig>();
    size_t atCancel = 0;
    rig->clock.at(4.0, [&] { atCancel = rig->sink.levels.size(); rig->cal.cancel(); });   // inside a window
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::Cancelled);
    CHECK(atCancel > 0);
    CHECK(rig->sink.levels.size() == atCancel);
  }
  {
    auto rig = std::make_unique<Rig>();
    rig->cal.cancel();   // before anything: no listen, no level
    CHECK_FALSE(rig->cal.tick());
    CHECK(rig->sink.levels.empty());
  }
}

TEST_CASE("calibrator: an overrun discards its window and is warned; more than 10 abort the run") {
  {
    const oscmodel::Model model;
    auto rig = std::make_unique<Rig>(model);
    rig->source.dropAt = {3.0, 6.0, 9.0};
    REQUIRE(rig->run(range(-1.0, 3.0)) == CalPhase::Result);
    CHECK(rig->cal.progress().overruns == 3);
    CHECK((rig->cal.outcome()->warnings & kWarnOverruns) != 0);
    CHECK(worstNoteCents(model, *rig->cal.outcome()) < 0.5);
  }
  {
    auto rig = std::make_unique<Rig>();
    for (int i = 0; i < 11; ++i) rig->source.dropAt.push_back(3.0 + 0.02 * i);
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::Overruns);
    CHECK(rig->cal.progress().overruns > 10);   // the count that aborted, not the last step's
  }
}

TEST_CASE("calibrator: a lost or stalled input and a refused level abort the run") {
  {
    auto rig = std::make_unique<Rig>();
    rig->source.lostAfter = 3.0;
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::InputLost);
  }
  {
    auto rig = std::make_unique<Rig>();
    rig->source.stallAfter = 3.0;
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::InputLost);
    CHECK(rig->clock.now() < 4.5);   // noticed within the 1 s stall bound
  }
  {
    auto rig = std::make_unique<Rig>();
    rig->sink.failAfter = 3;
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::SinkFailed);
    CHECK(rig->sink.levels.size() == 3);
  }
}

TEST_CASE("calibrator: listening ends when the capture stops or changes rate") {
  {
    // InputCapture's stop stores rate 0 before its state: a listen must not spin on empty windows.
    auto rig = std::make_unique<Rig>();
    REQUIRE(rig->cal.tick());
    REQUIRE(rig->cal.tick());
    rig->source.rate = 0.0;
    CHECK_FALSE(rig->cal.tick());
    CHECK(rig->cal.progress().phase == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::InputLost);
    CHECK(rig->sink.levels.empty());
  }
  {
    auto rig = std::make_unique<Rig>();
    REQUIRE(rig->cal.tick());
    rig->source.rate = 44100.0;   // the stream's filter and windows were set up for 48 kHz
    CHECK_FALSE(rig->cal.tick());
    CHECK(rig->cal.progress().abort == AbortReason::InputLost);
  }
  {
    // A rate change during the sweep ends the run at the next step.
    auto rig = std::make_unique<Rig>();
    rig->clock.at(3.0, [&] { rig->source.rate = 44100.0; });
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::InputLost);
  }
}

TEST_CASE("calibrator: a bending oscillator that tracks is calibrated; the first reference is predicted from the scout steps near it") {
  // The top octaves shrink hard (7.6 semitones flat at +5 V): every scout neighbour pair tracks (0.72..1.0 oct/V),
  // but the region's average slope puts 0 V about 345 cents from the scout's own 0 V reading. The first reference is
  // predicted from the steady scout steps nearest it, on one (0 V is a step) or between two (it is not).
  oscmodel::Model model;
  model.hz0 = 400.0;
  model.kneeHz = 800.0;
  model.kneeK = 0.04;
  model.driftCentsPerMinute = 0.0;
  for (const double lo : {-4.0, -3.5}) {
    CAPTURE(lo);
    auto rig = std::make_unique<Rig>(model);
    REQUIRE(rig->run(range(lo, 5.0)) == CalPhase::Result);
    const auto o = rig->cal.outcome();
    REQUIRE(o);
    CHECK(o->scoutLo == lo);
    CHECK(o->scoutHi == 5.0);
    CHECK(worstNoteCents(model, *o) < 0.5);
  }
}

TEST_CASE("calibrator: samples dropped while a push waits on main neither abort the run nor warn") {
  // The ring holds 5.5 s at 48 kHz: a push held 6 s overflows it with samples from before the push, which the settle
  // skips anyway. None of them is in a scored window.
  const oscmodel::Model model;
  auto rig = std::make_unique<Rig>(model);
  rig->sink.stallAt = 2;
  rig->sink.stallSeconds = 6.0;
  REQUIRE(rig->run(range(-1.0, 3.0)) == CalPhase::Result);
  CHECK(rig->source.overruns() > 10);
  CHECK(rig->cal.progress().overruns == 0);
  CHECK((rig->cal.outcome()->warnings & kWarnOverruns) == 0);
  CHECK(worstNoteCents(model, *rig->cal.outcome()) < 0.5);
}

TEST_CASE("calibrator: a second calibrator on a source the first one read starts where the first stopped") {
  auto rig = std::make_unique<Rig>();
  for (int i = 0; i < 8; ++i) REQUIRE(rig->cal.tick());   // 2 s of listening: the source is 96000 samples on
  rig->cal.cancel();
  CHECK(rig->source.read() >= 96000);
  Calibrator second(rig->sink, rig->source, rig->clock);
  CalibrationRequest r;
  r.lo = -1.0;
  r.hi = 1.0;
  std::string err;
  REQUIRE(second.start(r, err));
  const double before = rig->clock.now();
  for (int guard = 0; guard < 500 && second.tick(); ++guard) {}
  CHECK(second.progress().phase == CalPhase::Result);
  CHECK(rig->clock.now() - before < 20.0);   // not delayed by the samples the first one had read
}


TEST_CASE("calibrator: the narrowest range, 2 V, has three scout steps and calibrates") {
  const oscmodel::Model model;
  auto rig = std::make_unique<Rig>(model);
  REQUIRE(rig->run(range(-1.0, 1.0)) == CalPhase::Result);
  CHECK(rig->sink.levels[0].second == -1.0);
  CHECK(rig->sink.levels[2].second == 1.0);
  CHECK(rig->cal.outcome()->scoutLo == -1.0);
  CHECK(rig->cal.outcome()->scoutHi == 1.0);
  CHECK(worstNoteCents(model, *rig->cal.outcome()) < 0.5);
}

TEST_CASE("calibrator: runs at 44.1 and 96 kHz; any rate outside 44.1 to 96 kHz aborts before a level") {
  for (const double rate : {44100.0, 96000.0}) {
    CAPTURE(rate);
    const oscmodel::Model model;
    auto rig = std::make_unique<Rig>(model);
    rig->source.rate = rate;
    REQUIRE(rig->run(range(-1.0, 2.0)) == CalPhase::Result);
    CHECK(rig->cal.outcome()->result.absent.empty());
    CHECK(worstNoteCents(model, *rig->cal.outcome()) < 0.5);
  }
  for (const double rate : {32000.0, 192000.0}) {
    CAPTURE(rate);
    auto rig = std::make_unique<Rig>();
    rig->source.rate = rate;
    CHECK_FALSE(rig->cal.tick());
    CHECK(rig->cal.progress().phase == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::UnsupportedRate);
    CHECK(std::string(abortReasonName(AbortReason::UnsupportedRate)) == "unsupportedRate");
    CHECK(rig->sink.levels.empty());
  }
}

TEST_CASE("calibrator: listening reads clipping only for a measured tone") {
  {
    auto rig = std::make_unique<Rig>();
    rig->source.amplitude = 0.98;
    REQUIRE(rig->cal.tick());
    CHECK(rig->cal.progress().listen == ListenState::Clipping);
    CHECK(rig->cal.progress().hz == doctest::Approx(100.0).epsilon(0.01));
  }
  {
    auto rig = std::make_unique<Rig>();
    rig->source.amplitude = 0.0;
    rig->source.noiseRms = 0.6;   // loud noise: clipped, and no tone
    REQUIRE(rig->cal.tick());
    CHECK(rig->cal.progress().peak > 0.95);
    CHECK(rig->cal.progress().listen == ListenState::Unsteady);
  }
}

TEST_CASE("calibrator: what the ring holds from before the capture's origin is never heard") {
  auto rig = std::make_unique<Rig>();
  rig->source.staleUntil = 0.6;   // another input's 1 kHz tone, still unread when this calibrator starts
  REQUIRE(rig->cal.tick());
  CHECK(rig->cal.progress().hz == doctest::Approx(100.0).epsilon(0.01));
  CHECK(rig->source.read() >= rig->source.origin());
}

TEST_CASE("calibrator: an unstable scout step is measured once more after the pass") {
  // The 0 V scout step's windows fall in a glide (40 cents a second): no two agree. Its retry, after the 3 V step,
  // is steady, so the tracking region keeps -1 V; without the retry it would start at 1 V.
  const oscmodel::Model model;
  auto rig = std::make_unique<Rig>(model);
  rig->source.glideFrom = 1.5;
  rig->source.glideTo = 2.1;
  REQUIRE(rig->run(range(-1.0, 3.0)) == CalPhase::Result);
  const auto& l = rig->sink.levels;
  REQUIRE(l.size() > 7);
  CHECK(l[1].second == 0.0);   // the scout's 0 V step
  CHECK(l[4].second == 3.0);   // the pass's last step
  CHECK(l[5].second == 0.0);   // the retry
  CHECK(l[6].second == 0.0);   // the first reference
  CHECK(l[7].second == -1.0);  // the fine pass from the region's start
  CHECK(rig->cal.outcome()->scoutLo == -1.0);
  CHECK(worstNoteCents(model, *rig->cal.outcome()) < 0.5);
}

TEST_CASE("calibrator: the references bound the drift to the end; one that fails (driftReference) or jumps aborts the run") {
  {
    // Silent from 21.6 s: the last fine step is done, the final reference (about 21.8 s) hears nothing twice: the
    // drift after the reference before it is unbounded (design §13, driftReference).
    auto rig = std::make_unique<Rig>();
    rig->source.silentAfter = 21.6;
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::DriftReference);
    CHECK_FALSE(rig->cal.outcome());
  }
  {
    // Half an octave up from 2.9 s, after the scout (its last step is pushed at about 2.6 s): the first reference
    // (about 2.9 s) lands 600 cents from the scout's prediction twice. No baseline: the run aborts.
    auto rig = std::make_unique<Rig>();
    rig->source.shiftAfter = 2.9;
    rig->source.shiftCents = 600.0;
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::DriftReference);
    CHECK(rig->sink.levels.size() == 7);   // the scout's five steps and the first reference twice, nothing more
    CHECK_FALSE(rig->cal.outcome());
  }
  {
    // An octave up from 5 s on: the fine steps fail the octave check, and the reference after step 24 is 1200 cents
    // from the first: never skipped as "not the reference", it aborts as drift.
    auto rig = std::make_unique<Rig>();
    rig->source.shiftAfter = 5.0;
    rig->source.shiftCents = 1200.0;
    CHECK(rig->run(range(-1.0, 3.0)) == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::Drifting);
    CHECK(std::fabs(rig->cal.progress().driftCents) > 1000.0);
  }
}

TEST_CASE("calibrator: an input lost or changed in rate after the final reference publishes no result") {
  // Phase B Codex review: finish() follows the final reference without reading a window; the input it was measured
  // on must still be there, or the run is not trusted. The same run once to the end gives the tick count.
  int ticks = 0;
  {
    auto rig = std::make_unique<Rig>();
    for (int i = 0; i < 2; ++i) REQUIRE(rig->cal.tick());
    std::string err;
    REQUIRE(rig->cal.start(range(-1.0, 3.0), err));
    for (; ticks < 2000 && rig->cal.tick(); ++ticks) {}
    REQUIRE(rig->cal.progress().phase == CalPhase::Result);   // the last tick (finish) returned false
  }
  for (int variant = 0; variant < 2; ++variant) {
    CAPTURE(variant);
    auto rig = std::make_unique<Rig>();
    for (int i = 0; i < 2; ++i) REQUIRE(rig->cal.tick());
    std::string err;
    REQUIRE(rig->cal.start(range(-1.0, 3.0), err));
    for (int i = 0; i < ticks; ++i) REQUIRE(rig->cal.tick());   // up to and with the final reference
    REQUIRE(rig->cal.progress().phase == CalPhase::Fine);
    if (variant == 0) rig->source.lostAfter = rig->clock.now();
    else rig->source.rate = 44100.0;
    CHECK_FALSE(rig->cal.tick());   // finish()
    CHECK(rig->cal.progress().phase == CalPhase::Aborted);
    CHECK(rig->cal.progress().abort == AbortReason::InputLost);
    CHECK_FALSE(rig->cal.outcome());
  }
}

TEST_CASE("calibrator (M7 Task 17a): the sweep range stays within 90 % of the port's volts at full scale") {
  std::string err;
  CalibrationRequest r = range(-4.0, 7.5);   // a 10 V port: as before
  CHECK(r.portVolts == 10.0);
  REQUIRE(normaliseRequest(r, err));
  CHECK(r.lo == -4.0);
  CHECK(r.hi == 7.5);
  r = range(-12.0, 12.0);
  REQUIRE(normaliseRequest(r, err));
  CHECK(r.lo == -9.0);
  CHECK(r.hi == 9.0);
  r = range(-4.0, 7.5);
  r.portVolts = 5.0;   // a 5 V generic output: hi 7.5 clamps to 4.5
  REQUIRE(normaliseRequest(r, err));
  CHECK(r.lo == -4.0);
  CHECK(r.hi == doctest::Approx(4.5));
  r = range(-4.0, 7.5);
  r.portVolts = 1.0;   // +-0.9 V: less than the 2 V a sweep needs
  CHECK_FALSE(normaliseRequest(r, err));
  CHECK(err == "this output's range is too small to calibrate");
  for (const double v : {std::nan(""), 0.5, 0.0, -10.0}) {
    r = range(-4.0, 7.5);
    r.portVolts = v;
    CHECK_FALSE(normaliseRequest(r, err));
    CHECK(err == "the output's volts at full scale are not known");
  }
}
