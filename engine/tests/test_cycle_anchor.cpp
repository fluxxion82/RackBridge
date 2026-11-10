#include "doctest/doctest.h"
#include "rackbridge/cycle_anchor.h"
#include <cmath>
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

TEST_CASE("a backwards sample timeline clears the history") {
  CycleAnchor a;
  cycles(a, 0, 4);
  a.onCycle({4 * kCycle, 4 * kCycle + 2'000'000, 0, 512});   // the device restarted its sample timeline
  CHECK_FALSE(a.sampleFor(3 * kCycle + 5'000'000).has_value());
  CHECK(a.sampleFor(4 * kCycle) == 0);
}

TEST_CASE("a partly filled history answers from its oldest cycle") {
  CycleAnchor a;
  cycles(a, 5, 7);
  CHECK_FALSE(a.sampleFor(5 * kCycle - 1).has_value());
  CHECK(a.sampleFor(5 * kCycle) == 3560);
  CHECK_FALSE(a.hostRenderedBeforeUs(5 * kCycle - 1));
}

TEST_CASE("the first overwrite drops exactly the oldest cycle") {
  CycleAnchor a;
  cycles(a, 0, 8);
  CHECK(a.sampleFor(0) == 1000);
  cycles(a, 8, 9);
  CHECK_FALSE(a.sampleFor(kCycle - 1).has_value());
  CHECK(a.sampleFor(kCycle) == 1512);
  CHECK(a.sampleFor(8 * kCycle) == 5096);
}

TEST_CASE("lookups are right across the ring's wrap seam") {
  CycleAnchor a;
  cycles(a, 0, 20);
  CHECK(a.sampleFor(16 * kCycle) == 9192);
  CHECK(a.sampleFor(16 * kCycle - 1) == 8680);
  CHECK(a.sampleFor(19 * kCycle + 1) == 10728);
}

TEST_CASE("call order: before our entry yes, at or after it no, nothing to compare no") {
  CycleAnchor a;
  CHECK_FALSE(a.hostRenderedBeforeUs(5));
  cycles(a, 0, 3);
  CHECK(a.hostRenderedBeforeUs(kCycle + 1'999'999));
  CHECK_FALSE(a.hostRenderedBeforeUs(kCycle + 2'000'000));
  CHECK_FALSE(a.hostRenderedBeforeUs(kCycle + 5'000'000));
}

TEST_CASE("call order is false for a block beyond the history") {
  CycleAnchor a;
  cycles(a, 0, 20);
  CHECK_FALSE(a.hostRenderedBeforeUs(12 * kCycle - 1));
}

TEST_CASE("after a reset the anchor is reusable and forgets the old cycles") {
  CycleAnchor a;
  cycles(a, 0, 8);
  a.reset();
  cycles(a, 100, 101);
  CHECK_FALSE(a.sampleFor(5 * kCycle).has_value());
  CHECK(a.sampleFor(100 * kCycle) == 52200);
  CHECK_FALSE(a.hostRenderedBeforeUs(5 * kCycle + 1));
}

TEST_CASE("M7: sampleAtHost converts a due host time with the newest cycle's own clock") {
  CycleAnchor a;
  CHECK_FALSE(a.sampleAtHost(1'000'000).has_value());   // no cycle yet
  // 44.1 kHz, +100 ppm: sample 2000 plays at host 50 ms.
  a.onCycle(CycleStamp{40'000'000, 41'000'000, 2000, 256, 50'000'000, 44100.0, 1.0001});
  const double npf = 1e9 * 1.0001 / 44100.0;
  CHECK(a.sampleAtHost(50'000'000) == 2000);
  CHECK(a.sampleAtHost(50'000'000 + uint64_t(std::llround(441 * npf))) == 2441);
  CHECK(a.sampleAtHost(50'000'000 - uint64_t(std::llround(100 * npf))) == 1900);   // before the cycle: still converted (late)
  a.onCycle(CycleStamp{40'000'000, 41'000'000, 2256, 256, 0, 44100.0, 1.0});       // a cycle without its output host time
  CHECK_FALSE(a.sampleAtHost(50'000'000).has_value());
  a.reset();
  a.onCycle(CycleStamp{40'000'000, 41'000'000, 2000, 256, 50'000'000, 0.0, 1.0});  // no rate
  CHECK_FALSE(a.sampleAtHost(50'000'000).has_value());
}
