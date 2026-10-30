#pragma once
// The calibrator's worker (design §7, thread *worker*): a private serial dispatch queue that runs
// Calibrator::tick() until it returns false. The state machine itself is synchronous (the tests call tick()
// directly); this wrapper only gives it a thread. Plain C++ over libdispatch's function API (dispatch_async_f), no
// blocks.
// Threads: run(), stop(), running() and the destructor on main. `done` runs on the worker queue once the loop
// returned (Result, Aborted or cancelled): it must not wait on main (dispatch_async to main, never dispatch_sync),
// because stop() may be waiting on main for the loop at that moment.
#include <atomic>
#include <functional>

namespace rackbridge::bridge {

class Calibrator;

class CalibrationWorker {
public:
  CalibrationWorker();    // creates the queue "com.rackbridge.calibrator"
  ~CalibrationWorker();   // stop(), then releases the queue
  CalibrationWorker(const CalibrationWorker&) = delete;
  CalibrationWorker& operator=(const CalibrationWorker&) = delete;

  // Loops calibrator.tick() on the queue, then calls done (if set). False (nothing queued) while a run is going.
  // The calibrator must outlive the run: stop() before destroying it.
  bool run(Calibrator& calibrator, std::function<void()> done);
  // calibrator.cancel(), then waits until the loop has returned and `done` has run. The LevelSink contract (set()
  // returns promptly once cancelled) bounds the wait even while main is blocked here. Idempotent.
  void stop();
  bool running() const { return running_.load(std::memory_order_acquire); }

private:
  static void loop(void* self);
  static void nothing(void*) {}
  void* queue_;   // dispatch_queue_t
  std::atomic<bool> running_{false};
  Calibrator* current_{nullptr};
  std::function<void()> done_;
};

}  // namespace rackbridge::bridge
