#include "doctest/doctest.h"
#include "rackbridge/cycle_anchor.h"
using namespace rackbridge;

namespace {
constexpr uint64_t kCycle = 10'666'667;   // nanoseconds per cycle: 512 frames at 48 kHz
// Cycle k starts at k * kCycle, plays sample 1000 + 512 k, and our IOProc enters 2 ms after the start.
void cycles(CycleAnchor& a, int from, int to) {
  for (int k = from; k < to; ++k)
    a.onCycle(CycleStamp{uint64_t(k) * kCycle, uint64_t(k) * kCycle + 2'000'000, 1000 + 512 * int64_t(k), 512});
}
}  // namespace

TEST_CASE("without a cycle nothing can be anchored") {
  CycleAnchor a;
  CHECK_FALSE(a.sampleFor(5'000'000).has_value());
}

TEST_CASE("a block rendered inside a cycle plays at that cycle's output sample, whoever ran first") {
  CycleAnchor a;
  cycles(a, 0, 3);
  CHECK(a.sampleFor(2 * kCycle + 500'000) == 2024);      // cycle 2, Live rendered before our IOProc (0.5 ms in)
  CHECK(a.sampleFor(2 * kCycle + 5'000'000) == 2024);    // cycle 2, Live rendered after our IOProc (5 ms in)
  CHECK(a.sampleFor(2 * kCycle + 10'600'000) == 2024);   // the very end of the newest cycle
  CHECK(a.sampleFor(1 * kCycle + 9'000'000) == 1512);    // late in cycle 1
  CHECK(a.sampleFor(1 * kCycle) == 1512);                // exactly at a cycle start belongs to that cycle
}

TEST_CASE("call order is reported per block") {
  CycleAnchor a;
  cycles(a, 0, 2);
  CHECK(a.hostRenderedBeforeUs(1 * kCycle + 500'000));
  CHECK_FALSE(a.hostRenderedBeforeUs(1 * kCycle + 5'000'000));
}

TEST_CASE("a block older than the remembered cycles is rejected, one at the oldest start is not") {
  CycleAnchor a;
  cycles(a, 0, 20);                                        // cycles 12..19 remembered
  CHECK_FALSE(a.sampleFor(12 * kCycle - 1).has_value());
  CHECK(a.sampleFor(12 * kCycle) == 1000 + 512 * 12);
}

TEST_CASE("reset forgets every cycle") {
  CycleAnchor a;
  cycles(a, 0, 2);
  a.reset();
  CHECK_FALSE(a.sampleFor(kCycle).has_value());
}
