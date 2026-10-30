#pragma once
// The calibrator's worker (design §7, thread *worker*): a private serial dispatch queue that runs
// Calibrator::tick() until it returns false. The state machine itself is synchronous (the tests call tick()
// directly); this wrapper only gives it a thread. Plain C++ over libdispatch's function API (dispatch_async_f), no
// blocks.
// Threads: run() and running() on main; stop() and the destructor on main, or off main where the plug-in retires a
// calibration there (the AUv2's off-main disposal): stop() is an atomic check, the calibrator's cancel and a
// dispatch_sync onto the worker queue, so any thread but the worker queue's own may call it, one at a time. `done`
// runs on the worker queue once the loop returned (Result, Aborted or cancelled), while running() still reads true:
//  - it must not wait on main (dispatch_async to main, never dispatch_sync), because stop() may be waiting on main
//    for the loop at that moment;
//  - it must not call stop(), run() or destroy the worker: stop() would dispatch_sync onto the queue it runs on (a
//    deadlock), and the loop touches the worker after done returns. Hand the outcome to main and act there.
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
