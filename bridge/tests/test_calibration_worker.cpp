// The worker queue around the calibrator: a real serial queue, the fakes of test_calibrator.cpp. The fake clock
// only moves on the worker, so a run takes the CPU time of its windows, not the minute it simulates.
#include "doctest/doctest.h"
#include "calibrator_fakes.h"
#include "rackbridge/bridge/calibration_worker.h"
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
