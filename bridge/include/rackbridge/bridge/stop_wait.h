#pragma once
// An interruptible wait for non-real-time worker threads (bridge_cli's producer): every wait goes through one
// StopWait, and stop() wakes every waiter at once and makes every later wait return immediately. A worker that
// sleeps a long period (a 0.1 Hz square sleeps 5 s per half period) therefore never delays the join that follows
// stop(). Header-only, so device-free tests can prove the cancellation.
//
// Threads: wait*() from any number of worker threads; stop() and stopped() from any thread except a signal
// handler (stop() locks a mutex and notifies: not async-signal-safe; a handler sets an atomic flag and the
// thread that polls it calls stop()). Never on the io thread.
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace rackbridge::bridge {

class StopWait {
public:
  // Waits until `deadline` or stop(), whichever comes first. true: the deadline passed (keep going); false: stopped.
  template <typename Clock, typename Duration>
  bool waitUntil(const std::chrono::time_point<Clock, Duration>& deadline) {
    std::unique_lock<std::mutex> lock(mutex_);
    return !cv_.wait_until(lock, deadline, [this] { return stopped_; });
  }
  template <typename Rep, typename Period>
  bool waitFor(const std::chrono::duration<Rep, Period>& d) {
    return waitUntil(std::chrono::steady_clock::now() + d);
  }
  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopped_ = true;
    }
    cv_.notify_all();
  }
  bool stopped() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stopped_;
  }

private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  bool stopped_{false};
};

}  // namespace rackbridge::bridge
