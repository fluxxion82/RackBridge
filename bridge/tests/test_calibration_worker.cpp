// The worker queue around the calibrator: a real serial queue, the fakes of test_calibrator.cpp. The fake clock
// only moves on the worker, so a run takes the CPU time of its windows, not the minute it simulates.
#include "doctest/doctest.h"
#include "calibrator_fakes.h"
#include "rackbridge/bridge/calibration_worker.h"
#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <memory>
#include <string>
using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace calfakes;

namespace {
struct Rig {
  FakeClock clock;
  FakeSink sink{clock};
  FakeSource source{clock, sink, oscmodel::Model{}};
  Calibrator cal{sink, source, clock};
};
}  // namespace

TEST_CASE("calibration worker: a run on the queue reaches its result and calls done once") {
  auto rig = std::make_unique<Rig>();
  CalibrationRequest r;
  r.lo = -1.0;
  r.hi = 2.0;
  std::string err;
  REQUIRE(rig->cal.start(r, err));   // taken after the first listen window
  // The worker's first wait for samples blocks here until the test has tried a second run: the first one is still
  // going then, whatever the scheduler does.
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  rig->clock.at(0.001, [released] { released.wait(); });
  CalibrationWorker worker;
  std::promise<void> finished;
  int calls = 0;
  REQUIRE(worker.run(rig->cal, [&] { ++calls; finished.set_value(); }));
  CHECK_FALSE(worker.run(rig->cal, nullptr));   // one run at a time
  release.set_value();
  REQUIRE(finished.get_future().wait_for(std::chrono::seconds(60)) == std::future_status::ready);
  worker.stop();   // already over: returns at once
  CHECK_FALSE(worker.running());
  CHECK(calls == 1);
  CHECK(rig->cal.progress().phase == CalPhase::Result);
}

TEST_CASE("calibration worker: stop cancels a run in progress and waits for it") {
  auto rig = std::make_unique<Rig>();
  CalibrationWorker worker;
  std::atomic<int> calls{0};
  REQUIRE(worker.run(rig->cal, [&] { calls.fetch_add(1); }));   // listening until stopped
  while (rig->cal.progress().phase == CalPhase::Idle) std::this_thread::yield();
  worker.stop();
  CHECK_FALSE(worker.running());
  CHECK(calls.load() == 1);
  CHECK(rig->cal.progress().phase == CalPhase::Aborted);
  CHECK(rig->cal.progress().abort == AbortReason::Cancelled);
  CHECK(rig->sink.levels.empty());
}

TEST_CASE("calibration worker: stop returns while the sink waits on main, as soon as the sink sees the cancel") {
  // Phase C's sink blocks the worker until main has pushed the level; main may be the thread inside stop(). The
  // LevelSink contract (set() returns false promptly once cancelled) is what bounds stop() then.
  struct BlockingSink final : LevelSink {
    std::atomic<bool> entered{false};
    std::atomic<int> pushed{0};
    bool set(double, const std::atomic<bool>& cancelled) override {
      entered.store(true);
      while (!cancelled.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));   // main never pushes
      return false;
    }
    double latencySeconds() const override { return 0.01; }
  };
  FakeClock clock;
  FakeSink levels{clock};   // what the source plays: never moved, so 0 V
  FakeSource source{clock, levels, oscmodel::Model{}};
  BlockingSink sink;
  Calibrator cal{sink, source, clock};
  CalibrationRequest r;
  r.lo = -1.0;
  r.hi = 2.0;
  std::string err;
  REQUIRE(cal.start(r, err));
  CalibrationWorker worker;
  std::atomic<int> calls{0};
  REQUIRE(worker.run(cal, [&] { calls.fetch_add(1); }));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (!sink.entered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  REQUIRE(sink.entered.load());   // the worker is inside set(), waiting
  worker.stop();
  CHECK_FALSE(worker.running());
  CHECK(calls.load() == 1);
  CHECK(cal.progress().phase == CalPhase::Aborted);
  CHECK(cal.progress().abort == AbortReason::Cancelled);
  CHECK(levels.levels.empty());
}
