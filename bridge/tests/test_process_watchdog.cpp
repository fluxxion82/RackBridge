// ProcessWatchdog (process_watchdog.h): a host that stops calling process() without telling the plug-in (R19).
#include "doctest/doctest.h"
#include "rackbridge/bridge/process_watchdog.h"
#include <atomic>
#include <chrono>

using rackbridge::bridge::ProcessWatchdog;
using namespace std::chrono_literals;

namespace {
constexpr ProcessWatchdog::Clock::time_point t0{};
ProcessWatchdog::Clock::time_point at(std::chrono::milliseconds ms) { return t0 + ms; }
}  // namespace

TEST_CASE("process watchdog: the timeout is 0.25 s or four host blocks, unbounded above") {
  CHECK(ProcessWatchdog::timeout(512, 48000.0) == 250ms);
  CHECK(ProcessWatchdog::timeout(2048, 44100.0) == 250ms);   // four blocks: 186 ms
  const auto t8192 = std::chrono::duration_cast<std::chrono::milliseconds>(ProcessWatchdog::timeout(8192, 44100.0));
  CHECK(t8192 == 743ms);
  const auto t65536 = std::chrono::duration_cast<std::chrono::milliseconds>(ProcessWatchdog::timeout(65536, 44100.0));
  CHECK(t65536 == 5944ms);   // no cap: a 1.49 s block is a healthy interval
  CHECK(ProcessWatchdog::timeout(0, 48000.0) == 250ms);       // block size unknown
  CHECK(ProcessWatchdog::timeout(512, 0.0) == 250ms);         // rate unknown
}

TEST_CASE("process watchdog: blocks every tick or every few ticks never fire") {
  ProcessWatchdog w;
  uint64_t blocks = 0;
  for (int tick = 0; tick < 500; ++tick) {   // 10 s of 20 ms ticks; a 1024-frame block at 44.1 kHz is 23 ms
    if (tick % 2 == 0) ++blocks;
    CHECK_FALSE(w.observe(blocks, at(20ms * tick), 250ms));
  }
  CHECK_FALSE(w.stalled());
  CHECK(w.stalls() == 0);
}

TEST_CASE("process watchdog: the calls stop: one fire at the timeout, none after; they resume: the stall ends") {
  ProcessWatchdog w;
  CHECK_FALSE(w.observe(100, at(0ms), 250ms));
  CHECK_FALSE(w.observe(101, at(20ms), 250ms));       // the last block
  CHECK_FALSE(w.observe(101, at(260ms), 250ms));      // 240 ms since it moved
  CHECK(w.observe(101, at(280ms), 250ms));            // 260 ms: fire
  CHECK(w.stalled());
  CHECK(w.idleFor(at(280ms)) == 260ms);
  CHECK_FALSE(w.observe(101, at(300ms), 250ms));      // once per stall
  CHECK_FALSE(w.observe(101, at(5000ms), 250ms));
  CHECK(w.stalls() == 1);
  CHECK_FALSE(w.observe(102, at(5020ms), 250ms));     // the host calls again
  CHECK_FALSE(w.stalled());
  CHECK(w.idleFor(at(5020ms)) == 0ms);
  CHECK_FALSE(w.observe(102, at(5260ms), 250ms));
  CHECK(w.observe(102, at(5280ms), 250ms));           // and stops again: a second stall
  CHECK(w.stalls() == 2);
}

TEST_CASE("process watchdog: an instance the host never calls fires a timeout after the first tick") {
  ProcessWatchdog w;
  CHECK(w.idleFor(at(0ms)) == 0ms);                   // nothing observed yet
  CHECK_FALSE(w.observe(0, at(1000ms), 250ms));       // the first tick starts the wait
  CHECK_FALSE(w.observe(0, at(1240ms), 250ms));
  CHECK(w.observe(0, at(1260ms), 250ms));
}

TEST_CASE("process watchdog: a stalled main thread never causes a fire; it can only delay one") {
  ProcessWatchdog w;
  CHECK_FALSE(w.observe(5, at(0ms), 250ms));
  CHECK_FALSE(w.observe(900, at(3000ms), 250ms));     // 3 s without a tick; the host kept calling
  CHECK_FALSE(w.observe(901, at(3020ms), 250ms));
  // The host stopped during a main stall, after one more block: the wait counts from the tick that saw it move.
  CHECK_FALSE(w.observe(902, at(6000ms), 250ms));
  CHECK_FALSE(w.observe(902, at(6240ms), 250ms));
  CHECK(w.observe(902, at(6260ms), 250ms));
}

TEST_CASE("process watchdog: 4096-frame blocks at 44.1 kHz (93 ms apart) with 20 ms ticks never fire") {
  ProcessWatchdog w;
  const auto timeout = ProcessWatchdog::timeout(4096, 44100.0);   // 372 ms
  for (int tick = 0; tick < 500; ++tick) {
    const auto now = at(20ms * tick);
    const uint64_t blocks = uint64_t(double(20 * tick) / (4096.0 / 44.1));   // blocks rendered by `now`
    CHECK_FALSE(w.observe(blocks, now, timeout));
  }
}

TEST_CASE("process watchdog: 65536-frame blocks at 44.1 kHz (1.49 s apart) with 20 ms ticks never fire") {
  ProcessWatchdog w;
  const auto timeout = ProcessWatchdog::timeout(65536, 44100.0);
  for (int tick = 0; tick < 1500; ++tick) {   // 30 s
    const uint64_t blocks = uint64_t(double(20 * tick) / (65536.0 / 44.1));
    CHECK_FALSE(w.observe(blocks, at(20ms * tick), timeout));
  }
  CHECK(w.stalls() == 0);
}

TEST_CASE("process watchdog: time spent inside a tick before the observation is never stamped on the count") {
  // A tick starts at 40 ms and spends 500 ms in Bridge::serviceRestart; the host rendered meanwhile. observeAt reads
  // the count, then the clock, so the moved count is stamped 540 ms and the next tick (541 ms) sees no stall.
  ProcessWatchdog w;
  std::atomic<uint64_t> blocks{10};
  auto clock = at(20ms);
  auto now = [&] { return clock; };
  ProcessWatchdog::Clock::time_point used{};
  CHECK_FALSE(w.observeAt(blocks, now, 250ms, used));
  CHECK(used == at(20ms));
  clock = at(540ms);          // the restart returned: the time this tick reads after it
  blocks.store(11);           // the block the host rendered during the restart
  CHECK_FALSE(w.observeAt(blocks, now, 250ms, used));
  CHECK(used == at(540ms));
  clock = at(541ms);
  CHECK_FALSE(w.observeAt(blocks, now, 250ms, used));   // 1 ms since the count moved
  clock = at(789ms);
  CHECK_FALSE(w.observeAt(blocks, now, 250ms, used));
  clock = at(790ms);
  CHECK(w.observeAt(blocks, now, 250ms, used));          // 250 ms after 540: a real stall
  // The stale pattern this replaces: the tick's start time with the moved count fires at the very next tick.
  ProcessWatchdog stale;
  CHECK_FALSE(stale.observe(10, at(20ms), 250ms));
  CHECK_FALSE(stale.observe(11, at(40ms), 250ms));       // stamped with the tick's start, before the 500 ms restart
  CHECK(stale.observe(11, at(541ms), 250ms));            // a false stall
}

TEST_CASE("process watchdog: a count that moves while the clock is read is never paired with the fresh time") {
  // Main reads the count (10), is descheduled for 380 ms before its clock read returns, and the host renders 100
  // blocks meanwhile. Paired with the fresh time, the old count would look idle for 380 ms (a false stall that ends a
  // calibration or trim run); observeAt re-reads the count after the clock and rebases on the moved count instead.
  ProcessWatchdog w;
  std::atomic<uint64_t> blocks{10};
  auto clock = at(20ms);
  bool renderDuringRead = false;
  int clockReads = 0;
  auto now = [&] {
    ++clockReads;
    if (renderDuringRead) {
      renderDuringRead = false;
      blocks.store(110, std::memory_order_relaxed);   // the blocks rendered while main was descheduled
    }
    return clock;
  };
  ProcessWatchdog::Clock::time_point used{};
  CHECK_FALSE(w.observeAt(blocks, now, 250ms, used));   // first sample: 10 at 20 ms
  clock = at(400ms);
  renderDuringRead = true;
  CHECK_FALSE(w.observeAt(blocks, now, 250ms, used));   // count 10 read, then the clock: the count moved meanwhile
  CHECK_FALSE(w.stalled());
  CHECK(w.stalls() == 0);
  CHECK(used == at(400ms));
  CHECK(w.idleFor(at(400ms)) == 0ms);                   // rebased on 110 at 400 ms
  clock = at(649ms);
  CHECK_FALSE(w.observeAt(blocks, now, 250ms, used));
  clock = at(650ms);
  CHECK(w.observeAt(blocks, now, 250ms, used));          // 250 ms after the rebase with no block: a real stall
  CHECK(clockReads >= 4);
}
