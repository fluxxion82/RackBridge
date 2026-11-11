// M7 Task 12a (Decision 60 residual risk (1), Task 9d's follow-up): FrameLock on physically valid callback schedules
// around Live's device's late anchor periods, overruns and overloads, with the record's start (`inNow`) the IO thread's
// actual wake as the Clarett reports it (one case with the scheduled start, as documentation); the stale rule's time
// floor; the conversions at a realistic absolute host time and at the ends of their range. The window rule (Decision 27)
// is Task 10's: these cases pin it, so a later change of it shows as a deliberate test edit.
#include "doctest/doctest.h"
#include "rackbridge/live_timeline.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace rackbridge;

namespace {

// Cycle k of Live's device is scheduled at s(k) on the smooth line, at t0 = 1.36e15 ns (as Task 9c's fixture); during the
// late period [a, b) the HAL runs D late. The IO thread's actual wake is monotonic: w(k) = max(s(k) + late(k), done(k − 1)),
// done being when the previous callback's last block finished (Live's blocks run within its IOProc call, and the tap's
// IOProc is called in the same cycle on the same thread). The record's start (`inNow`) is the actual wake w(k) (the
// Clarett's reading) or the HAL's scheduled time s(k) + late(k) (`scheduledNow`); the two coincide whenever a callback
// fits its cycle. The tap
// publishes record k at the wake (tapFirst) or after Live's blocks; Live's blocks start x after the wake (xLast for the
// late period's last cycle, b − 1), `blocks` blocks of F / blocks frames, each lasting dur. Two events of the device:
// `breakAt`/`jump`, the sample origin moved by `jump` frames from that cycle on (host time continues); `overAt`/`over`,
// that cycle's callback lasts `over` more (an IOProc overrun), and with `skip` > 0 the HAL then drops `skip` frames (an
// overload: the next cycle is scheduled `skip` frames of host time later and its sample time jumps by as many).
struct WakeSim {
  uint32_t F{64};
  double rate{48000.0};
  int64_t D{2'120'000};
  int64_t x{50'000};
  int64_t xLast{-1};          // < 0: x
  int64_t dur{100'000};
  int blocks{1};
  bool scheduledNow{false};
  bool tapFirst{true};
  uint64_t t0{1'360'000'000'000'000};   // ~15.7 days of mach time
  int64_t a{200};
  int64_t periodFrames{8192};           // one HAL anchor period
  int64_t s0{1000};
  int64_t breakAt{-1}, jump{0};
  int64_t overAt{-1}, over{0}, skip{0};
  int64_t cycles{-1};                   // < 0: b() + 100

  double frameNanos() const { return 1e9 / rate; }
  int64_t b() const { return a + periodFrames / int64_t(F); }
  int64_t pos(int64_t k) const { return k * int64_t(F) + (overAt >= 0 && k > overAt ? skip : 0); }   // device frames before k
  uint64_t s(int64_t k) const { return t0 + uint64_t(std::llround(double(pos(k)) * frameNanos())); }
  int64_t late(int64_t k) const { return k >= a && k < b() ? D : 0; }
  int64_t sample(int64_t k) const { return s0 + pos(k) + (breakAt >= 0 && k >= breakAt ? jump : 0); }
  int64_t blockFrames() const { return int64_t(F) / blocks; }

  struct Outcome {
    std::vector<FrameLock::Unlock> losses;   // the reason of each loss, in order
    int unlockedBlocks{0};                   // blocks after the first lock that were not locked
    int wrongBlocks{0};                      // locked blocks whose S is not their cycle's output sample + the frames before
    int64_t wrongBy{0};                      // the last such block's error, in frames
    int lastWrongCycle{-1};
    int64_t offsetBefore{0}, offsetAfter{0};
    bool lockedAtEnd{false};
    uint64_t lastLateDone{0};                // when the last late cycle's last block finished
    int64_t minStartStep{INT64_MAX};         // the smallest step between consecutive record starts (ns)
  };

  Outcome run() const {
    FrameLock lock;
    LiveCycle published{};
    bool any = false;
    uint64_t done = 0;
    uint64_t prevStart = 0;
    bool lockedOnce = false;
    Outcome o;
    const int64_t n = cycles >= 0 ? cycles : b() + 100;
    for (int64_t k = 0; k < n; ++k) {
      const uint64_t sched = s(k) + uint64_t(late(k));
      const uint64_t wake = std::max(sched, done);
      LiveCycle c;
      c.generation = 3;
      c.startNanos = scheduledNow ? sched : wake;
      c.outputSample = sample(k);
      c.outputHostNanos = sched + uint64_t(std::llround(2.0 * double(F) * frameNanos()));
      c.frames = F;
      c.rate = rate;
      if (k > 0) o.minStartStep = std::min(o.minStartStep, int64_t(c.startNanos) - int64_t(prevStart));
      prevStart = c.startNanos;
      if (tapFirst) { published = c; any = true; }
      uint64_t h = wake + uint64_t(k == b() - 1 && xLast >= 0 ? xLast : x);
      for (int j = 0; j < blocks; ++j) {
        const uint32_t before = lock.losses();
        const FrameLock::Result r = lock.onBlock(h, int(blockFrames()), any ? &published : nullptr);
        if (lock.losses() != before) o.losses.push_back(lock.lastUnlock());
        if (k == a - 1 && j == 0) o.offsetBefore = lock.offset();
        lockedOnce = lockedOnce || r.locked;
        if (lockedOnce) {
          const int64_t want = sample(k) + j * blockFrames();
          if (!r.locked) ++o.unlockedBlocks;
          else if (r.liveSample != want) {
            ++o.wrongBlocks;
            o.wrongBy = r.liveSample - want;
            o.lastWrongCycle = int(k);
          }
        }
        h += uint64_t(dur);
      }
      if (k == overAt) h += uint64_t(over);
      done = h;
      if (k == b() - 1) o.lastLateDone = done;
      if (!tapFirst) { published = c; any = true; }
    }
    o.offsetAfter = lock.offset();
    o.lockedAtEnd = lock.locked();
    return o;
  }
};

using U = FrameLock::Unlock;

}  // namespace

TEST_CASE("frame lock (Task 12a): inNow the actual wake: no loss at a late period's end, D > P included, whatever the render time") {
  // Measured (the Clarett, 2026-11-10): at 64 frames late periods up to D = 1.43 ms (the largest inNow onset step in 15
  // minutes), at 256 frames up to 2.12 ms (Task 9d, 30 minutes). The 2.12 ms rows below 256 frames, and the 32-frame and
  // 96 kHz rows, extrapolate. After a period larger than one buffer the next cycle runs back to back (start step < P).
  struct Buf { uint32_t F; double rate; };
  for (const Buf b : {Buf{32, 48000.0}, Buf{64, 48000.0}, Buf{64, 96000.0}, Buf{128, 48000.0}, Buf{256, 48000.0}}) {
    const int64_t P = int64_t(std::llround(double(b.F) * 1e9 / b.rate));
    for (int64_t D : {int64_t(1'000'000), int64_t(1'432'000), int64_t(2'120'000)}) {
      for (int64_t x : {int64_t(50'000), P / 2, P - 150'000}) {
        for (int blocks : {1, 2}) {
          for (bool tapFirst : {true, false}) {
            CAPTURE(b.F);
            CAPTURE(b.rate);
            CAPTURE(D);
            CAPTURE(x);
            CAPTURE(blocks);
            CAPTURE(tapFirst);
            WakeSim w;
            w.F = b.F;
            w.rate = b.rate;
            w.a = 400;
            w.D = D;
            w.x = x;
            w.dur = 100'000 / blocks;
            w.blocks = blocks;
            w.tapFirst = tapFirst;
            const WakeSim::Outcome o = w.run();
            CHECK(o.losses.empty());
            CHECK(o.unlockedBlocks == 0);
            CHECK(o.wrongBlocks == 0);
            CHECK(o.lockedAtEnd);
            CHECK(o.minStartStep > 0);              // monotonic: never a negative step, never a Rewind
            if (D > P) CHECK(o.minStartStep < P);   // the catch-up: back-to-back cycles after the late one
          }
        }
      }
    }
  }
}

TEST_CASE("frame lock (Task 12a): inNow the actual wake: the measured catch-up after D > P at 64 frames") {
  // innow-48k-b64.log, cycle 157563: the late period's inNow onset step 1432 µs; at its end the next inNow came 93.5 µs
  // after the last late one (entry − now 11.9 µs), sample time continuous. With the spike's trivial IOProc (12 µs from the
  // wake to its end) the model gives the same shape.
  WakeSim w;
  w.F = 64;
  w.D = 1'432'000;
  w.x = 10'000;
  w.dur = 2'000;
  const WakeSim::Outcome o = w.run();
  CHECK(o.losses.empty());
  CHECK(o.wrongBlocks == 0);
  CHECK(o.minStartStep == 12'000);   // the last late callback's end: inNow of the next cycle
}

TEST_CASE("frame lock (Task 12a): an IOProc overrun without a skip loses nothing; a HAL overload is one Dropout") {
  // The overrun runs (the Clarett, 64 frames, 2026-11-10): an IOProc spinning to now + 1.05/1.10/1.15 P made the next inNow
  // the actual wake with the sample time continuous in 581 of 582 overruns, the cycle after short (one skipped 89 frames).
  // At 30 % the HAL overloaded every time: the next cycle came about 2.44 P later and the sample time jumped (a median 92
  // frames skipped at 64, 344 at 256; 172 at 128 is assumed): FrameLock reads a Dropout and relocks on the device's new
  // numbering one window later.
  for (uint32_t F : {64u, 128u, 256u}) {
    const int64_t P = int64_t(std::llround(double(F) * 1e9 / 48000.0));
    for (bool tapFirst : {true, false}) {
      for (int pct : {5, 10, 15}) {
        CAPTURE(F);
        CAPTURE(tapFirst);
        CAPTURE(pct);
        WakeSim w;
        w.F = F;
        w.D = 0;
        w.tapFirst = tapFirst;
        w.x = 50'000;
        w.dur = 100'000;
        w.overAt = 300;
        w.over = P * (100 + pct) / 100 - 150'000;   // the callback ends at the wake + (1 + pct %) P
        const WakeSim::Outcome o = w.run();
        CHECK(o.losses.empty());
        CHECK(o.wrongBlocks == 0);
        CHECK(o.unlockedBlocks == 0);
      }
      CAPTURE(F);
      CAPTURE(tapFirst);
      const int64_t skipped = F == 64 ? 92 : F == 128 ? 172 : 344;
      WakeSim w;
      w.F = F;
      w.D = 0;
      w.tapFirst = tapFirst;
      w.x = 50'000;
      w.dur = 100'000;
      w.overAt = 300;
      w.over = P * 130 / 100 - 150'000;
      w.skip = skipped;
      const WakeSim::Outcome o = w.run();
      CHECK(o.losses == std::vector<U>{U::Dropout});
      // Relocked on the device's numbering after the skip. With the tap's IOProc after Live's, the block of the cycle
      // after the skip is stamped before its record exists: on the old numbering, `skipped` frames early (that block
      // only); the next record shows the Dropout.
      CHECK(o.wrongBlocks == (tapFirst ? 0 : 1));
      if (!tapFirst) {
        CHECK(o.wrongBy == -skipped);
        CHECK(o.lastWrongCycle == 301);
      }
      CHECK(o.unlockedBlocks <= 2);
      CHECK(o.offsetAfter == o.offsetBefore + skipped);
      CHECK(o.lockedAtEnd);
    }
  }
}

TEST_CASE("frame lock (Task 12a): callbacks filling their cycles: a device break relocks exactly; the scheduled start would not") {
  // 64 frames, D = 1 ms over cycles 200–327, two 32-frame blocks filling each cycle (render from 266.667 µs, 533.333 µs
  // each). With inNow the actual wake every window holds exactly its own cycle's two blocks: the period's end costs
  // nothing, and a break (the device's origin 32 frames back at cycle 326) one Dropout and an exact relock. Documentation
  // of the other reading (a driver that reports the scheduled start; not this machine's): the wakes stay late past the
  // period's end, each window then holds the previous cycle's second block and its own first, and after one Dropout the
  // lock confirms an offset 32 frames off, for good.
  for (bool tapFirst : {true, false}) {
    CAPTURE(tapFirst);
    WakeSim w;
    w.F = 64;
    w.D = 1'000'000;
    w.a = 200;
    w.blocks = 2;
    w.x = 266'667;
    w.dur = 533'333;
    w.tapFirst = tapFirst;
    const WakeSim::Outcome plain = w.run();
    CHECK(plain.losses.empty());
    CHECK(plain.wrongBlocks == 0);
    w.breakAt = 326;
    w.jump = -32;
    const WakeSim::Outcome broken = w.run();
    CHECK(broken.losses == std::vector<U>{U::Dropout});
    CHECK(broken.wrongBlocks == (tapFirst ? 0 : 2));   // tap after Live: the break's own cycle, stamped before its record
    if (!tapFirst) {
      CHECK(broken.wrongBy == 32);
      CHECK(broken.lastWrongCycle == 326);
    }
    CHECK(broken.unlockedBlocks <= 4);
    CHECK(broken.lockedAtEnd);
    CHECK(broken.offsetAfter == broken.offsetBefore - 32);
    w.breakAt = -1;
    w.scheduledNow = true;
    const WakeSim::Outcome sched = w.run();
    CHECK(sched.losses == std::vector<U>{U::Dropout});
    CHECK(sched.wrongBy == 32);
    CHECK(sched.lastWrongCycle == int(w.b()) + 99);   // every block from the relock to the end
  }
}

TEST_CASE("frame lock (Task 12a): the stale limit is four cycles plus the late-anchor allowance") {
  // With the tap's IOProc after Live's, the first late cycle's block is judged against the previous record, P + D + x old.
  // Four cycles alone (5.33 ms at 64 frames, 2.67 ms at 32) read that as Stale at small buffers; the floor of
  // kStaleAllowanceNanos (2.5 ms, Task 13 Step 3d's late-anchor allowance) keeps it a late period while D + x ≤ 3 P +
  // 2.5 ms. A publisher that stopped is still Stale 2.5 ms after its fourth cycle.
  CHECK(FrameLock::kStaleAllowanceNanos == 2'500'000);
  for (uint32_t F : {16u, 32u}) {
    for (bool tapFirst : {true, false}) {
      CAPTURE(F);
      CAPTURE(tapFirst);
      WakeSim w;
      w.F = F;
      w.a = 800;
      w.D = 2'120'000;
      w.x = 20'000;
      w.dur = 5'000;
      w.tapFirst = tapFirst;
      CHECK(w.run().losses.empty());
      w.D = 3 * int64_t(std::llround(double(F) * 1e9 / 48000.0)) + 2'500'000;   // beyond the bound by x: Stale (tap after)
      const WakeSim::Outcome o = w.run();
      if (tapFirst) CHECK(o.losses.empty());
      else CHECK(o.losses == std::vector<U>{U::Stale});
    }
  }
  // A stopped publisher, 256 frames (P 5.333 ms): locked up to 4 P + 2.5 ms after the last record's start, then Stale.
  FrameLock lock;
  LiveCycle c;
  c.generation = 1;
  c.frames = 256;
  c.rate = 48000.0;
  const uint64_t t0 = 1'000'000'000;
  const int64_t P = 5'333'333;
  for (int64_t k = 0; k < 4; ++k) {
    c.startNanos = t0 + uint64_t(k * P);
    c.outputSample = 1000 + k * 256;
    c.outputHostNanos = c.startNanos + 2 * uint64_t(P);
    REQUIRE(lock.onBlock(c.startNanos + 200'000, 256, &c).locked == (k >= 1));
  }
  const uint64_t last = c.startNanos;
  CHECK(lock.onBlock(last + uint64_t(4 * P) + 2'400'000, 256, &c).locked);
  CHECK_FALSE(lock.onBlock(last + uint64_t(4 * P) + 2'600'000, 256, &c).locked);
  CHECK(lock.lastUnlock() == U::Stale);
}

TEST_CASE("conversions (Task 12a): exact at a realistic absolute host time (~1.36e15 ns), +-100 ppm, 44.1 and 48 kHz") {
  for (double rate : {44100.0, 48000.0}) {
    for (double scalar : {0.9999, 1.0, 1.0001}) {
      CAPTURE(rate);
      CAPTURE(scalar);
      LiveCycle c;
      c.generation = 1;
      c.startNanos = 1'360'000'000'000'000;
      c.outputSample = 65'000'000'000;   // ~15.7 days of samples
      c.outputHostNanos = c.startNanos + 5'553'000;
      c.frames = 256;
      c.rate = rate;
      c.rateScalar = scalar;
      for (int64_t k : {int64_t(0), int64_t(1), int64_t(255), int64_t(48'000), int64_t(-4096)}) {
        const uint64_t host = liveSampleToHost(c, c.outputSample + k);
        const long double expected = (long double)c.outputHostNanos + (long double)k * 1e9L * (long double)scalar / (long double)rate;
        CHECK(std::fabs((long double)host - expected) <= 0.5L + 1e-6L);   // the nearest nanosecond: nothing lost at 1.36e15
        int64_t back = 0;
        REQUIRE(hostToDeviceSample(c.outputSample, c.outputHostNanos, rate, scalar, host, back));
        CHECK(back == c.outputSample + k);
      }
    }
  }
}

TEST_CASE("conversions (Task 12a): liveSampleToHost at the top of the range: exact past 2^63, saturated at UINT64_MAX and 0") {
  // llround of the sum would be undefined at or above 2^63 (unreachable with mach time since boot, ~292 years): the base
  // stays an integer and only the rounded delta is added.
  LiveCycle c;
  c.generation = 1;
  c.frames = 256;
  c.rate = 48000.0;
  c.rateScalar = 1.0;
  c.outputSample = 1000;
  c.outputHostNanos = (uint64_t(1) << 63) + 12'345;
  CHECK(liveSampleToHost(c, 1000) == c.outputHostNanos);
  CHECK(liveSampleToHost(c, 1048) == c.outputHostNanos + 1'000'000);   // 48 frames: 1 ms
  CHECK(liveSampleToHost(c, 952) == c.outputHostNanos - 1'000'000);
  c.outputHostNanos = UINT64_MAX - 500'000;
  CHECK(liveSampleToHost(c, 1048) == UINT64_MAX);                      // past the top: saturated
  CHECK(liveSampleToHost(c, 1000 + (int64_t(1) << 40)) == UINT64_MAX);
  c.outputHostNanos = 400'000;
  CHECK(liveSampleToHost(c, 952) == 0);                                // below 0: saturated
  CHECK(liveSampleToHost(c, 1000) == 400'000);
}
