#include "doctest/doctest.h"
#include "test_scale.h"
#include "rackbridge/bridge/timing.h"
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>
#include <time.h>
using namespace rackbridge::bridge;

TEST_CASE("sample time extrapolates from the latest snapshot using host nanoseconds") {
  TimingSnapshot s; s.valid = true; s.sampleTime = 100000; s.hostNanos = 5'000'000'000ull; s.sampleRate = 48000; s.rateScalar = 1.0;
  CHECK(sampleAtHostNanos(s, 5'000'000'000ull) == 100000);
  CHECK(sampleAtHostNanos(s, 5'010'000'000ull) == 100480);     // +10 ms = 480 frames
  CHECK(sampleAtHostNanos(s, 4'990'000'000ull) == 99520);      // before the snapshot is fine too
}

TEST_CASE("rate scalar slows or speeds the mapping") {
  TimingSnapshot s; s.valid = true; s.sampleTime = 0; s.hostNanos = 0; s.sampleRate = 48000; s.rateScalar = 2.0;   // host ticks per frame doubled
  CHECK(sampleAtHostNanos(s, 1'000'000'000ull) == 24000);
}

TEST_CASE("a fresh seqlock is invalid with sane defaults; write, read, invalidate") {
  TimingSeqLock lock;
  TimingSnapshot r;
  REQUIRE(lock.tryRead(r));
  CHECK_FALSE(r.valid); CHECK(r.generation == 0); CHECK(r.sampleRate == 48000.0); CHECK(r.rateScalar == 1.0);
  CHECK(r.frames == 0); CHECK(r.maxFrames == 0);
  TimingSnapshot w; w.valid = true; w.generation = 1; w.sampleTime = 7; w.frames = 512; w.hostNanos = 9; w.sampleRate = 44100; w.rateScalar = 1.0;
  w.maxFrames = 4096;
  lock.write(w);
  REQUIRE(lock.tryRead(r));
  CHECK(r.valid); CHECK(r.generation == 1); CHECK(r.sampleTime == 7); CHECK(r.frames == 512); CHECK(r.hostNanos == 9); CHECK(r.sampleRate == 44100.0);
  CHECK(r.maxFrames == 4096);
  lock.invalidate(5);
  REQUIRE(lock.tryRead(r));
  CHECK_FALSE(r.valid); CHECK(r.generation == 5);   // the caller's generation, not an internal counter
  CHECK(r.sampleTime == 7); CHECK(r.frames == 512); CHECK(r.hostNanos == 9); CHECK(r.sampleRate == 44100.0);   // the rest is kept
  CHECK(r.maxFrames == 4096);
}

// Joins the writer on every path out of the test, including a failing REQUIRE (doctest unwinds with an exception),
// like the engine's Producer guard: a joinable std::thread destroyed unjoined would std::terminate.
struct WriterGuard {
  std::atomic<bool>& stop;
  std::thread& t;
  ~WriterGuard() { stop.store(true); if (t.joinable()) t.join(); }
};

TEST_CASE("a reader never sees a torn snapshot under a concurrent writer") {
  TimingSeqLock lock;
  std::atomic<bool> stop{false};
  std::atomic<bool> started{false};
  std::thread writer([&] {
    TimingSnapshot w;
    for (int64_t i = 1; !stop.load(); ++i) {
      w.valid = (i % 3) != 0; w.sampleTime = i; w.hostNanos = uint64_t(i) * 1000; w.generation = uint32_t(i); w.frames = uint32_t(i * 7);
      w.maxFrames = uint32_t(i * 3);
      w.sampleRate = (i % 2) ? 44100.0 : 48000.0; w.rateScalar = 1.0 + double(i % 7) / 100.0;
      lock.write(w);
      if (i == 1) started.store(true, std::memory_order_release);   // the first write is out: count from here
    }
  });
  WriterGuard guard{stop, writer};
  while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
  // Correctness, not scheduling: every snapshot a read returns is one whole write. How many reads overlap a write
  // depends on the scheduler, so the count is only required to be positive (the writer has written by now, so
  // the first successful read already sees a write).
  int good = 0, torn = 0;
  for (int n = 0; n < rbtest::scaled(200000, 4); ++n) {
    TimingSnapshot r;
    if (!lock.tryRead(r, 1024)) continue;
    const int64_t i = r.sampleTime;
    const bool whole = i > 0 && r.valid == ((i % 3) != 0) && r.hostNanos == uint64_t(i) * 1000 && r.generation == uint32_t(i) &&
                       r.frames == uint32_t(i * 7) && r.maxFrames == uint32_t(i * 3) && r.sampleRate == ((i % 2) ? 44100.0 : 48000.0) &&
                       r.rateScalar == 1.0 + double(i % 7) / 100.0;
    if (whole) ++good; else ++torn;
  }
  CHECK(torn == 0);
  CHECK(good > 0);
}

TEST_CASE("trim converts milliseconds to device frames, either sign") {
  CHECK(trimFrames(0.0, 48000.0) == 0);
  CHECK(trimFrames(1.0, 48000.0) == 48);
  CHECK(trimFrames(-1.0, 44100.0) == -44);
  CHECK(trimFrames(0.01, 48000.0) == 0);    // rounds to the nearest frame
}

TEST_CASE("trim rounds half away from zero and scales with the sample rate") {
  CHECK(trimFrames(0.5, 1000.0) == 1);
  CHECK(trimFrames(-0.5, 1000.0) == -1);
  CHECK(trimFrames(50.0, 48000.0) == 2400);
  CHECK(trimFrames(-50.0, 48000.0) == -2400);
}

TEST_CASE("sampleAtHostNanos handles fractional frames") {
  TimingSnapshot s; s.valid = true; s.sampleTime = 1000; s.hostNanos = 1'000'000'000ull; s.sampleRate = 48000; s.rateScalar = 1.0;
  CHECK(sampleAtHostNanos(s, s.hostNanos + 1) == 1000);   // 1 ns is 0.000048 frames
  s.rateScalar = 1.0001;
  CHECK(sampleAtHostNanos(s, s.hostNanos + 1'000'000'000ull) == 1000 + std::llround(48000.0 / 1.0001));
}

TEST_CASE("sampleAtHostNanos guards a bad rate scalar or sample rate") {
  TimingSnapshot s; s.valid = true; s.sampleTime = 500; s.hostNanos = 0; s.sampleRate = 48000; s.rateScalar = 1.0;
  const uint64_t oneSec = 1'000'000'000ull;
  for (double bad : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
    s.rateScalar = bad;
    CHECK(sampleAtHostNanos(s, oneSec) == 500 + 48000);   // treated as 1.0
  }
  s.rateScalar = 1.0;
  for (double bad : {0.0, -48000.0, std::numeric_limits<double>::quiet_NaN()}) {
    s.sampleRate = bad;
    CHECK(sampleAtHostNanos(s, oneSec) == 500);           // no extrapolation
  }
}

TEST_CASE("hostNanosNow is monotonic and in nanoseconds") {
  uint64_t prev = hostNanosNow();
  for (int i = 0; i < 1000; ++i) { const uint64_t t = hostNanosNow(); REQUIRE(t >= prev); prev = t; }
  const uint64_t a = hostNanosNow(), ref = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), b = hostNanosNow();
  CHECK(ref + 5'000'000ull >= a);
  CHECK(ref <= b + 5'000'000ull);
}

TEST_CASE("tryRead with zero spins fails and leaves the output untouched") {
  TimingSeqLock lock;
  TimingSnapshot r; r.valid = true; r.generation = 42; r.sampleTime = 77; r.sampleRate = 96000;
  CHECK_FALSE(lock.tryRead(r, 0));
  CHECK(r.valid); CHECK(r.generation == 42); CHECK(r.sampleTime == 77); CHECK(r.sampleRate == 96000.0);
}
