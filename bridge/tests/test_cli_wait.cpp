// StopWait (stop_wait.h), the interruptible wait behind every bridge_cli producer wait: a long wait ends as soon as
// stop() is called, so the join that follows never waits out a period. Device-free; runs under TSan.
#include "doctest/doctest.h"
#include "rackbridge/bridge/stop_wait.h"
#include <atomic>
#include <chrono>
#include <thread>

using namespace rackbridge::bridge;
using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

TEST_CASE("stop wait: a waiter asked to wait 30 s returns within 100 ms of stop()") {
  StopWait w;
  std::atomic<bool> started{false};
  std::atomic<bool> result{true};
  std::atomic<int64_t> returnedAt{0};
  std::thread waiter([&] {
    started.store(true, std::memory_order_release);
    result.store(w.waitFor(30s));
    returnedAt.store(SteadyClock::now().time_since_epoch().count(), std::memory_order_release);
  });
  while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
  std::this_thread::sleep_for(20ms);   // let it block (if it has not yet, the wait sees the flag at once: same result)
  const auto stoppedAt = SteadyClock::now();
  w.stop();
  waiter.join();
  const auto latency = SteadyClock::duration(returnedAt.load(std::memory_order_acquire)) - stoppedAt.time_since_epoch();
  CHECK_FALSE(result.load());   // stopped, not timed out
  CHECK(latency < 100ms);
  CHECK(w.stopped());
}

TEST_CASE("stop wait: a deadline that passes returns true; every wait after stop() returns false at once") {
  StopWait w;
  const auto t0 = SteadyClock::now();
  CHECK(w.waitFor(5ms));
  CHECK(SteadyClock::now() - t0 >= 5ms);
  CHECK(w.waitUntil(SteadyClock::now() - 1s));   // already past
  CHECK_FALSE(w.stopped());
  w.stop();
  const auto t1 = SteadyClock::now();
  CHECK_FALSE(w.waitFor(30s));
  CHECK_FALSE(w.waitUntil(SteadyClock::now() + 30s));
  CHECK(SteadyClock::now() - t1 < 100ms);
  w.stop();   // idempotent
  CHECK(w.stopped());
}

TEST_CASE("stop wait: stop() wakes several waiters at once") {
  StopWait w;
  std::atomic<int> woke{0};
  std::thread a([&] { if (!w.waitFor(30s)) woke.fetch_add(1); });
  std::thread b([&] { if (!w.waitUntil(SteadyClock::now() + 30s)) woke.fetch_add(1); });
  std::this_thread::sleep_for(20ms);
  const auto t0 = SteadyClock::now();
  w.stop();
  a.join();
  b.join();
  CHECK(woke.load() == 2);
  CHECK(SteadyClock::now() - t0 < 100ms);
}
