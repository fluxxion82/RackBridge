// M7 phase D (design §8.3): FrameLock, liveSampleToHost, hostToDeviceSample.
#include "doctest/doctest.h"
#include "rackbridge/live_timeline.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using namespace rackbridge;

namespace {

// Live's device: cycle k starts at start(k) (plus an optional late wakeup), plays samples s0 + k*B on, its first frame
// leaves the HAL ioLatency after its start. Host time per frame follows the rate and the rate scalar (drift).
struct LiveSim {
  double rate{48000.0};
  double scalar{1.0};
  uint32_t B{256};
  uint64_t t0{1'000'000'000};
  int64_t s0{5000};
  uint32_t generation{7};
  double npf() const { return 1e9 * scalar / rate; }
  uint64_t start(int64_t k) const { return t0 + uint64_t(std::llround(double(k) * double(B) * npf())); }
  LiveCycle cycle(int64_t k, uint64_t wakeupDelay = 0) const {
    LiveCycle c;
    c.generation = generation;
    c.startNanos = start(k) + wakeupDelay;
    c.outputSample = s0 + k * int64_t(B);
    c.outputHostNanos = start(k) + uint64_t(std::llround(2.0 * double(B) * npf()));
    c.frames = B;
    c.rate = rate;
    c.rateScalar = scalar;
    return c;
  }
};

struct Run {
  LiveSim live;
  FrameLock lock;
  LiveCycle published{};
  bool any{false};
  std::vector<FrameLock::Result> results;
  // One Live cycle: the tap publishes record k before or after Live's blocks; the blocks start 0.2 ms after the
  // cycle's start (plus the wakeup delay) and 50 us apart. Returns the cycle's results.
  std::vector<FrameLock::Result> cycle(int64_t k, std::vector<int> blocks, bool tapFirst, uint64_t wakeup = 0) {
    std::vector<FrameLock::Result> out;
    const LiveCycle c = live.cycle(k, wakeup);
    if (tapFirst) { published = c; any = true; }
    uint64_t h = c.startNanos + 200'000;
    for (int f : blocks) {
      out.push_back(lock.onBlock(h, f, any ? &published : nullptr));
      h += 50'000;
    }
    if (!tapFirst) { published = c; any = true; }
    results.insert(results.end(), out.begin(), out.end());
    return out;
  }
};

}  // namespace

TEST_CASE("frame lock: a clean start locks on the first confirmed cycle and maps every block") {
  for (bool tapFirst : {true, false}) {
    CAPTURE(tapFirst);
    Run r;
    // Before any record: unlocked.
    auto c0 = r.cycle(0, {256}, tapFirst);
    CHECK_FALSE(c0[0].locked);
    auto c1 = r.cycle(1, {256}, tapFirst);
    // Tap first: record 1 confirms cycle 0 in cycle 1. Tap after: cycle 1's block sees only record 0.
    CHECK(c1[0].locked == tapFirst);
    auto c2 = r.cycle(2, {256}, tapFirst);
    REQUIRE(c2[0].locked);
    CHECK(c2[0].liveSample == 5000 + 2 * 256);
    CHECK(r.lock.locks() == 1);
    for (int64_t k = 3; k < 50; ++k) {
      auto c = r.cycle(k, {256}, tapFirst);
      REQUIRE(c[0].locked);
      CHECK(c[0].liveSample == 5000 + k * 256);
    }
    CHECK(r.lock.locks() == 1);
  }
}

TEST_CASE("frame lock: loop splits and small host blocks are just more frames of R") {
  Run r;
  r.cycle(0, {256}, true);
  r.cycle(1, {100, 156}, true);
  auto c = r.cycle(2, {50, 50, 156}, true);
  REQUIRE(c[0].locked);
  CHECK(c[0].liveSample == 5000 + 512);
  CHECK(c[1].liveSample == 5000 + 512 + 50);
  CHECK(c[2].liveSample == 5000 + 512 + 100);
  auto d = r.cycle(3, {128, 128}, true);
  CHECK(d[1].liveSample == 5000 + 768 + 128);
  CHECK(r.lock.locks() == 1);
}

TEST_CASE("frame lock: blocks anywhere in a cycle and late IO wakeups keep the lock") {
  Run r;
  for (int64_t k = 0; k < 40; ++k) {
    // A wakeup up to 0.8 of a cycle late (starts stay monotonic: each cycle starts after the last one's blocks).
    const uint64_t late = uint64_t((k * 7919) % 8) * 530'000;   // 0 .. 3.7 ms of a 5.3 ms cycle
    auto c = r.cycle(k, {64, 192}, k % 2 == 0, late);
    if (k >= 2) {
      REQUIRE(c[0].locked);
      CHECK(c[0].liveSample == 5000 + k * 256);
      CHECK(c[1].liveSample == 5000 + k * 256 + 64);
    }
  }
  CHECK(r.lock.locks() == 1);
}

TEST_CASE("frame lock: a cycle Live did not call us in is a dropout: unlocked, then re-locked on the new offset") {
  Run r;
  for (int64_t k = 0; k < 5; ++k) r.cycle(k, {256}, true);
  REQUIRE(r.lock.locked());
  r.cycle(5, {}, true);                  // Live skipped us: R did not move, and no block read record 5
  auto c6 = r.cycle(6, {256}, true);     // the window from record 4 to record 6 spans 512 samples, its blocks 256 frames
  CHECK_FALSE(c6[0].locked);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::Dropout);
  auto c7 = r.cycle(7, {256}, true);     // window 6 re-locks, on an offset 256 larger
  REQUIRE(c7[0].locked);
  CHECK(c7[0].liveSample == 5000 + 7 * 256);
  CHECK(r.lock.locks() == 2);
  CHECK(r.lock.losses() == 1);           // review round 2: the loss stays counted after the relock
}

TEST_CASE("frame lock: a device overload (sample time skips ahead) does not add up: unlocked until re-locked") {
  Run r;
  for (int64_t k = 0; k < 5; ++k) r.cycle(k, {256}, true);
  REQUIRE(r.lock.locked());
  r.live.s0 += 256;                      // from cycle 5 on the device plays one buffer later than its cycles say
  auto c5 = r.cycle(5, {256}, true);     // window 4 spans 512 samples, its blocks 256 frames
  CHECK_FALSE(c5[0].locked);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::Dropout);
  auto c6 = r.cycle(6, {256}, true);
  REQUIRE(c6[0].locked);
  CHECK(c6[0].liveSample == 5256 + 6 * 256);
}

TEST_CASE("frame lock: a rewind, a new generation and a buffer change start over") {
  Run r;
  for (int64_t k = 0; k < 4; ++k) r.cycle(k, {256}, true);
  REQUIRE(r.lock.locked());
  r.live.s0 = 100;   // the device's timeline restarted lower
  auto c4 = r.cycle(4, {256}, true);
  CHECK_FALSE(c4[0].locked);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::Rewind);
  auto c5 = r.cycle(5, {256}, true);
  REQUIRE(c5[0].locked);
  CHECK(c5[0].liveSample == 100 + 5 * 256);

  r.live.generation = 8;
  auto c6 = r.cycle(6, {256}, true);
  CHECK_FALSE(c6[0].locked);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::NewTimeline);
  CHECK(r.cycle(7, {256}, true)[0].locked);

  // Live's buffer goes to 128 at cycle 8 (the cycles' starts follow the new size from a fresh origin).
  r.live.t0 = r.live.start(8);
  r.live.s0 = 100 + 8 * 256;
  r.live.B = 128;
  auto b0 = r.cycle(0, {128}, true);
  CHECK_FALSE(b0[0].locked);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::NewTimeline);
  auto b1 = r.cycle(1, {128}, true);
  REQUIRE(b1[0].locked);
  CHECK(b1[0].liveSample == 100 + 8 * 256 + 128);
}

TEST_CASE("frame lock: a stale record (the tap stopped publishing) unlocks after four cycles and 2.5 ms") {
  Run r;
  for (int64_t k = 0; k < 4; ++k) r.cycle(k, {256}, true);
  REQUIRE(r.lock.locked());
  // No more records: blocks keep coming in real time.
  const LiveCycle last = r.published;
  bool unlockedAt8 = false;
  for (int64_t k = 4; k < 12; ++k) {
    const uint64_t h = r.live.start(k) + 200'000;
    const FrameLock::Result res = r.lock.onBlock(h, 256, &last);
    if (k <= 7) CHECK(res.locked);   // within four cycles (21.3 ms) plus 2.5 ms of the last record's start
    if (k == 8) unlockedAt8 = !res.locked;
  }
  CHECK(unlockedAt8);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::Stale);
  // A failed read (nullptr) learns nothing new: still judged stale.
  CHECK_FALSE(r.lock.onBlock(r.live.start(12), 256, nullptr).locked);
}

TEST_CASE("frame lock: a publisher that stopped (generation 0) unlocks at once") {
  Run r;
  for (int64_t k = 0; k < 4; ++k) r.cycle(k, {256}, true);
  REQUIRE(r.lock.locked());
  LiveCycle none{};
  CHECK_FALSE(r.lock.onBlock(r.live.start(4) + 1000, 256, &none).locked);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::NoRecord);
}

TEST_CASE("frame lock: missed records widen the window; the frames still add up") {
  Run r;
  for (int64_t k = 0; k < 4; ++k) r.cycle(k, {256}, true);
  REQUIRE(r.lock.locked());
  // Cycles 4 and 5: blocks rendered, but the reads saw the record of cycle 3 (the tap's write was in flight).
  const LiveCycle stuck = r.published;
  for (int64_t k = 4; k < 6; ++k) CHECK(r.lock.onBlock(r.live.start(k) + 200'000, 256, &stuck).locked);
  r.published = r.live.cycle(5);   // the reads catch up two cycles at once
  auto c6 = r.cycle(6, {256}, true);
  REQUIRE(c6[0].locked);
  CHECK(c6[0].liveSample == 5000 + 6 * 256);
  CHECK(r.lock.locks() == 1);
}

TEST_CASE("frame lock: a window whose blocks overflowed the history is not judged") {
  Run r;
  r.live.B = 4096;
  for (int64_t k = 0; k < 3; ++k) r.cycle(k, {4096}, true);
  REQUIRE(r.lock.locked());
  std::vector<int> tiny(70, 4096 / 64);   // 70 blocks of 64 frames: 4480 frames, more than the cycle (a broken host)
  auto c3 = r.cycle(3, tiny, true);
  CHECK(c3[0].locked);
  auto c4 = r.cycle(4, {4096}, true);    // window 3 lost blocks to the full history: no verdict, still locked
  CHECK(c4[0].locked);
  // Window 4 adds up, but its first block's R is 384 frames past what the old offset says: a mismatch.
  auto c5 = r.cycle(5, {4096}, true);
  CHECK_FALSE(c5[0].locked);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::Mismatch);
  auto c6 = r.cycle(6, {4096}, true);    // window 5 re-locks on the new offset
  REQUIRE(c6[0].locked);
  CHECK(c6[0].liveSample == 5000 + 6 * 4096);
  CHECK(r.lock.locks() == 2);
}

TEST_CASE("frame lock: reset (an offline render) forgets everything; the next real-time run locks again") {
  Run r;
  for (int64_t k = 0; k < 4; ++k) r.cycle(k, {256}, true);
  REQUIRE(r.lock.locked());
  r.lock.reset();
  CHECK_FALSE(r.lock.locked());
  CHECK_FALSE(r.cycle(10, {256}, true)[0].locked);
  auto c = r.cycle(11, {256}, true);
  REQUIRE(c[0].locked);
  CHECK(c[0].liveSample == 5000 + 11 * 256);
}

TEST_CASE("conversions: liveSampleToHost is exact for one clock, with drift and rate scalars") {
  LiveSim live;
  live.rate = 44100.0;
  live.scalar = 1.0001;   // +100 ppm
  const LiveCycle c = live.cycle(10);
  CHECK(liveSampleToHost(c, c.outputSample) == c.outputHostNanos);
  const double npf = 1e9 * 1.0001 / 44100.0;
  CHECK(liveSampleToHost(c, c.outputSample + 441) == c.outputHostNanos + uint64_t(std::llround(441 * npf)));
  CHECK(liveSampleToHost(c, c.outputSample - 441) == c.outputHostNanos - uint64_t(std::llround(441 * npf)));
  LiveCycle bad = c;
  bad.rateScalar = std::nan("");
  CHECK(liveSampleToHost(bad, c.outputSample + 441) == c.outputHostNanos + uint64_t(std::llround(441 * 1e9 / 44100.0)));
  bad.rate = 0.0;
  CHECK(liveSampleToHost(bad, c.outputSample + 441) == c.outputHostNanos);
  LiveCycle early = c;
  early.outputHostNanos = 1000;
  CHECK(liveSampleToHost(early, c.outputSample - 44100) == 0);   // saturates
}

TEST_CASE("conversions: Live sample to host to device sample, two clocks, -100..+100 ppm, different rates") {
  for (double liveScalar : {0.9999, 1.0, 1.0001}) {
    for (double devScalar : {0.9999, 1.0, 1.0001}) {
      for (double devRate : {44100.0, 48000.0, 96000.0}) {
        CAPTURE(liveScalar); CAPTURE(devScalar); CAPTURE(devRate);
        LiveSim live;
        live.scalar = liveScalar;
        const LiveCycle c = live.cycle(1000);
        // The device's newest cycle: sample 777000 plays at host time c.outputHostNanos + 3 ms.
        const int64_t dSample = 777000;
        const uint64_t dHost = c.outputHostNanos + 3'000'000;
        for (int64_t k : {0, 1, 255, 1000, 48000}) {
          const uint64_t due = liveSampleToHost(c, c.outputSample + k) + 1'300'000;   // + Δ
          int64_t s = 0;
          REQUIRE(hostToDeviceSample(dSample, dHost, devRate, devScalar, due, s));
          const double expect = double(dSample) +
                                std::round((double(k) * 1e9 * liveScalar / 48000.0 + 1'300'000.0 - 3'000'000.0) /
                                           (1e9 * devScalar / devRate));
          CHECK(std::fabs(double(s) - expect) <= 1.0);   // the host time is rounded to a nanosecond on the way
        }
      }
    }
  }
}

TEST_CASE("conversions: hostToDeviceSample is signed, treats bad scalars as 1 and guards overflow") {
  int64_t s = 0;
  REQUIRE(hostToDeviceSample(1000, 2'000'000'000, 48000.0, 1.0, 2'000'000'000 - 1'000'000, s));
  CHECK(s == 1000 - 48);   // 1 ms before: 48 frames earlier
  REQUIRE(hostToDeviceSample(1000, 2'000'000'000, 48000.0, -3.0, 2'000'000'000 + 1'000'000, s));
  CHECK(s == 1000 + 48);
  s = 42;
  CHECK_FALSE(hostToDeviceSample(1000, 0, 0.0, 1.0, 5, s));
  CHECK(s == 42);
  CHECK_FALSE(hostToDeviceSample(int64_t(1) << 53, 0, 48000.0, 1.0, UINT64_MAX, s));
  CHECK(nanosPerFrame(48000.0, 1.0) == doctest::Approx(20833.333333));
  CHECK(nanosPerFrame(48000.0, std::nan("")) == doctest::Approx(20833.333333));
  CHECK(nanosPerFrame(-1.0, 1.0) == 0.0);
}

TEST_CASE("frame lock (review round 1): a record published between a block's host time and its anchor read is no dropout") {
  // Live's blocks of cycle k at k.start + 0.2 ms and + 3 ms (128 frames each). The second block takes its host time, then
  // the tap publishes record k+1 (starting after that host time) before the block reads the anchor: the window record
  // k+1 closes is cycle k's, and it must count this very block.
  for (bool tapFirst : {true, false}) {
    CAPTURE(tapFirst);
    LiveSim live;
    FrameLock lock;
    LiveCycle published{};
    bool any = false;
    const auto publish = [&](const LiveCycle& c) {   // records only move forward
      if (!any || c.outputSample > published.outputSample) published = c;
      any = true;
    };
    for (int64_t k = 0; k < 20; ++k) {
      const LiveCycle c = live.cycle(k);
      if (tapFirst) publish(c);
      const FrameLock::Result a = lock.onBlock(c.startNanos + 200'000, 128, any ? &published : nullptr);
      const uint64_t h = c.startNanos + 3'000'000;
      if (k % 3 == 2) publish(live.cycle(k + 1));   // the next record lands between this block's host time and its read
      const FrameLock::Result b = lock.onBlock(h, 128, any ? &published : nullptr);
      if (!tapFirst) publish(c);
      if (k >= 4) {
        REQUIRE(a.locked);
        REQUIRE(b.locked);
        CHECK(a.liveSample == 5000 + k * 256);
        CHECK(b.liveSample == 5000 + k * 256 + 128);
      }
    }
    CHECK(lock.locks() == 1);
    CHECK(lock.lastUnlock() == FrameLock::Unlock::None);
  }
}

TEST_CASE("frame lock (review round 1): a failed read keeps the lock and hands back the last accepted record") {
  Run r;
  for (int64_t k = 0; k < 4; ++k) r.cycle(k, {256}, true);
  REQUIRE(r.lock.locked());
  const LiveCycle last = r.published;
  const FrameLock::Result res = r.lock.onBlock(last.startNanos + 400'000, 256, nullptr);   // the seqlock read failed
  REQUIRE(res.locked);
  CHECK(res.cycle.generation == last.generation);
  CHECK(res.cycle.outputSample == last.outputSample);
  CHECK(res.cycle.outputHostNanos == last.outputHostNanos);
  CHECK(res.cycle.rate == last.rate);
  // The block's Live sample converts through that record exactly as through a successful read.
  CHECK(liveSampleToHost(res.cycle, res.liveSample) == liveSampleToHost(last, res.liveSample));
  CHECK(liveSampleToHost(res.cycle, res.liveSample) != 0);
  FrameLock::Result unlocked;
  CHECK(unlocked.cycle.generation == 0);   // unlocked results carry no record
}

TEST_CASE("frame lock: unlock reasons have names") {
  CHECK(std::string(frameLockUnlockName(FrameLock::Unlock::Stale)) == "stale");
  CHECK(std::string(frameLockUnlockName(FrameLock::Unlock::Mismatch)) == "mismatch");
}

TEST_CASE("stampAtHost: a timed command becomes DueHost at Live's sample plus Δ; an untimed one is left alone") {
  LiveSim live;
  const LiveCycle c = live.cycle(3);
  Command g;
  g.type = CommandType::SetGate;
  g.hostNanos = 123;      // the block's host time (Cycle base)
  g.cycleOffset = 100;    // frame 100 of the block
  stampAtHost(g, c, c.outputSample + 256, 1'300'000);
  CHECK(g.timeBase == TimeBase::DueHost);
  CHECK(g.cycleOffset == 0);
  CHECK(g.hostNanos == liveSampleToHost(c, c.outputSample + 356) + 1'300'000);
  Command n = g;
  n.hostNanos = 77;
  n.cycleOffset = 0;
  stampAtHost(n, c, c.outputSample, -2'000'000);   // a negative Δ (a negative device trim)
  CHECK(n.hostNanos == c.outputHostNanos - 2'000'000);
  Command early = g;
  early.hostNanos = 5;
  stampAtHost(early, c, c.outputSample, -int64_t(c.outputHostNanos) - 10);
  CHECK(early.hostNanos == 1);   // saturates above 0: 0 would read "untimed"
  Command silence;
  silence.type = CommandType::Silence;
  stampAtHost(silence, c, c.outputSample, 1'000'000);
  CHECK(silence.hostNanos == 0);
  CHECK(silence.timeBase == TimeBase::Cycle);
}

// ---- Task 15a (v8, review F10, Decision 33; Codex items 85, 92, 94): the most blocks a single Live cycle held ----

namespace {

// The two block distributions: two 128-frame blocks per 256-frame cycle (2), or a 64 + 128 + 64 cycle next to a
// single-block cycle (3).
std::vector<int> splitBlocks(bool threeAndOne, int64_t k) {
  if (!threeAndOne) return {128, 128};
  return k % 2 == 0 ? std::vector<int>{64, 128, 64} : std::vector<int>{256};
}

enum class Order { TapBefore, TapAfter, ReadsMissed, RecordBetween };

// One Live cycle in the given order. TapBefore/TapAfter: the tap's record of cycle k before or after the cycle's blocks
// read it. ReadsMissed (tap before): the blocks of every odd cycle read the previous record (the write was in flight),
// so one window spans two cycles. RecordBetween (tap before): in every third cycle the next record lands between the
// last block's host-time read and its anchor read (review round 1's case).
struct SplitRun {
  LiveSim live;
  FrameLock lock;
  LiveCycle published{};
  bool any{false};
  void publish(const LiveCycle& c) {   // records only move forward
    if (!any || c.generation != published.generation || c.outputSample > published.outputSample) published = c;
    any = true;
  }
  void cycle(int64_t k, const std::vector<int>& blocks, Order order) {
    const LiveCycle c = live.cycle(k);
    const LiveCycle before = published;
    const bool hadBefore = any;
    if (order != Order::TapAfter) publish(c);
    uint64_t h = c.startNanos + 200'000;
    for (size_t i = 0; i < blocks.size(); ++i) {
      const bool last = i + 1 == blocks.size();
      if (order == Order::RecordBetween && last && k % 3 == 2) publish(live.cycle(k + 1));
      const LiveCycle* read = any ? &published : nullptr;
      if (order == Order::ReadsMissed && k % 2 == 1) read = hadBefore ? &before : nullptr;
      lock.onBlock(h, blocks[i], read);
      h += 50'000;
    }
    if (order == Order::TapAfter) publish(c);
  }
};

}  // namespace

TEST_CASE("frame lock (Task 15a): the most blocks per Live cycle, per cycle, in every publication order") {
  for (Order order : {Order::TapBefore, Order::TapAfter, Order::ReadsMissed, Order::RecordBetween}) {
    for (bool threeAndOne : {false, true}) {
      CAPTURE(int(order));
      CAPTURE(threeAndOne);
      SplitRun r;
      CHECK(r.lock.maxBlocksPerCycle() == 0);
      for (int64_t k = 0; k < 40; ++k) r.cycle(k, splitBlocks(threeAndOne, k), order);
      CHECK(r.lock.locked());
      CHECK(r.lock.locks() == 1);
      // Counted per cycle, never per window and never averaged: a window spanning a 3 + 1 pair gives 3, a 2 + 2 pair 2.
      CHECK(r.lock.maxBlocksPerCycle() == (threeAndOne ? 3u : 2u));
    }
  }
}

TEST_CASE("frame lock (Task 15a): a new timeline resets the carried cycle; nothing of the old timeline is added") {
  for (Order order : {Order::TapBefore, Order::TapAfter}) {
    CAPTURE(int(order));
    SplitRun r;
    for (int64_t k = 0; k < 10; ++k) r.cycle(k, {128, 128}, order);
    REQUIRE(r.lock.maxBlocksPerCycle() == 2);
    // A new generation whose samples are numbered so that its first confirmed cycles begin at the Live samples of the
    // old timeline's last confirmed ones: a carried count would add the old cycle's two blocks to the new one's.
    r.live.generation = 8;
    r.live.s0 = 5000 - 512;
    for (int64_t k = 10; k < 20; ++k) r.cycle(k, {128, 128}, order);
    CHECK(r.lock.locked());
    CHECK(r.lock.maxBlocksPerCycle() == 2);
  }
}

TEST_CASE("frame lock (Task 15a, Codex item 94): no record, then a restart at the same sample origin, keeps the maximum") {
  SplitRun r;
  for (int64_t k = 0; k < 6; ++k) r.cycle(k, {128, 128}, Order::TapBefore);   // cycle 4 confirmed: Live sample 6024
  REQUIRE(r.lock.locked());
  REQUIRE(r.lock.maxBlocksPerCycle() == 2);
  LiveCycle none{};   // the tap stopped: generation 0
  r.lock.onBlock(r.live.start(6) + 200'000, 128, &none);
  r.lock.onBlock(r.live.start(6) + 250'000, 128, &none);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::NoRecord);
  // A restart with another generation whose cycle 7 begins at Live sample 6024 again.
  r.live.generation = 9;
  r.live.s0 = 6024 - 7 * 256;
  r.any = false;
  for (int64_t k = 7; k < 12; ++k) r.cycle(k, {128, 128}, Order::TapBefore);
  CHECK(r.lock.locked());
  CHECK(r.lock.maxBlocksPerCycle() == 2);
}

TEST_CASE("frame lock (Task 15a): an unjudged (overflowed) window changes nothing; reset keeps the maximum") {
  Run r;
  r.live.B = 4096;
  for (int64_t k = 0; k < 3; ++k) r.cycle(k, {2048, 2048}, true);
  REQUIRE(r.lock.locked());
  REQUIRE(r.lock.maxBlocksPerCycle() == 2);
  std::vector<int> tiny(70, 4096 / 64);   // 70 blocks in one cycle: the history overflows, the window is not judged
  r.cycle(3, tiny, true);
  r.cycle(4, {2048, 2048}, true);
  r.cycle(5, {2048, 2048}, true);
  r.cycle(6, {2048, 2048}, true);
  CHECK(r.lock.maxBlocksPerCycle() == 2);
  r.lock.reset();   // cumulative like locks()
  CHECK(r.lock.maxBlocksPerCycle() == 2);
}

// ---- Task 15c (S12-A, Step 12s's 10:57:00; review fix, Codex round 1 on v9.14): one long stall is one loss ----

namespace {

// Live 64 frames at 48 kHz, the tap publishing after Live's blocks (Step 12s's order): the stale limit is
// 4 x 1.333 ms + 2.5 ms = 7.833 ms after the newest record's start. Each block's losses are tallied by the reason the
// lock reports when its count moves (the bridge's TimelineRecord tallies the same way).
struct StallRun {
  Run r;
  std::array<uint32_t, 7> by{};
  FrameLock::Result block(uint64_t h, const LiveCycle* read) {
    const uint32_t before = r.lock.losses();
    const FrameLock::Result res = r.lock.onBlock(h, 64, read);
    if (r.lock.losses() != before) by[size_t(r.lock.lastUnlock())] += r.lock.losses() - before;
    return res;
  }
  uint32_t sum() const { uint32_t s = 0; for (uint32_t v : by) s += v; return s; }
  StallRun() {
    r.live.B = 64;
    for (int64_t k = 0; k < 10; ++k) r.cycle(k, {64}, false);   // locked; record 9 published after cycle 9's block
  }
};

}  // namespace

TEST_CASE("frame lock (Task 15c, S12-A): a stall inside one Live cycle is one loss, not a loss, a relock and a loss") {
  StallRun s;
  REQUIRE(s.r.lock.locked());
  const uint32_t locks0 = s.r.lock.locks(), losses0 = s.r.lock.losses();
  const LiveSim& L = s.r.live;
  const int64_t K = 10;
  // Block K, 7.0 ms into cycle K: it confirms [8, 9), then is stale against record K-1 (8.33 ms after its start): loss 1.
  CHECK_FALSE(s.block(L.start(K) + 7'000'000, &s.r.published).locked);
  CHECK(s.r.lock.losses() == losses0 + 1);
  CHECK(s.r.lock.lastUnlock() == FrameLock::Unlock::Stale);
  // The tap publishes K late, on the same thread; block K+1 reads it 8.5 ms after K's start: already unlocked and stale
  // against K, so the window [K-1, K) is not confirmed (no relock that holds no block) and nothing more is lost.
  s.r.published = L.cycle(K);
  CHECK_FALSE(s.block(L.start(K) + 8'500'000, &s.r.published).locked);
  CHECK(s.r.lock.losses() == losses0 + 1);
  CHECK(s.r.lock.locks() == locks0);
  // The break: Live's device skipped nine cycles' worth of samples. Cycle K+9's block still reads record K (stale, already
  // unlocked); record K+9 then closes [K, K+9) with two blocks against 576 samples: a dropout while unlocked, no loss.
  CHECK_FALSE(s.block(L.start(K + 9) + 200'000, &s.r.published).locked);
  s.r.published = L.cycle(K + 9);
  CHECK_FALSE(s.block(L.start(K + 10) + 200'000, &s.r.published).locked);
  CHECK(s.r.lock.losses() == losses0 + 1);
  CHECK(s.r.lock.lastUnlock() == FrameLock::Unlock::Stale);   // the first reason of the episode stands until the relock
  // The next cycle relocks.
  s.r.published = L.cycle(K + 10);
  const FrameLock::Result res = s.block(L.start(K + 11) + 200'000, &s.r.published);
  REQUIRE(res.locked);
  CHECK(res.liveSample == L.s0 + (K + 11) * 64);
  CHECK(s.r.lock.locks() == locks0 + 1);     // were +2
  CHECK(s.r.lock.losses() == losses0 + 1);   // were +2
  CHECK(s.by[size_t(FrameLock::Unlock::Stale)] == 1);
  CHECK(s.r.lock.losses() == s.sum());       // losses = the sum of the reasons
}

TEST_CASE("frame lock (Task 15c, S12-A): a block just inside the new record's stale limit relocks on [K-1, K) as before") {
  StallRun s;
  REQUIRE(s.r.lock.locked());
  const uint32_t locks0 = s.r.lock.locks(), losses0 = s.r.lock.losses();
  const LiveSim& L = s.r.live;
  const int64_t K = 10;
  CHECK_FALSE(s.block(L.start(K) + 7'000'000, &s.r.published).locked);   // stale against K-1: loss 1
  s.r.published = L.cycle(K);
  // 7.8 ms after K's start is inside 7.833 ms: the window [K-1, K) is confirmed and the lock taken again at once.
  const FrameLock::Result res = s.block(L.start(K) + 7'800'000, &s.r.published);
  REQUIRE(res.locked);
  CHECK(res.liveSample == L.s0 + (K + 1) * 64);
  CHECK(s.r.lock.locks() == locks0 + 1);
  CHECK(s.r.lock.losses() == losses0 + 1);
  CHECK(s.r.lock.losses() == s.sum());
}

TEST_CASE("frame lock (Task 15c, Codex round 1 on v9.14): while locked, a mismatch read late stays a mismatch") {
  // The history-overflow case's 384-frame offset mismatch at 4096-frame cycles (stale limit 4 x 85.33 + 2.5 = 343.8 ms),
  // its closing record read 344 ms after its start: confirmation runs first while locked, so the loss is the Mismatch it
  // finds (Gate D always fails it), never a Stale (which a corroborated break may excuse); the stale check that follows
  // finds the lock already lost and counts nothing.
  Run r;
  r.live.B = 4096;
  for (int64_t k = 0; k < 3; ++k) r.cycle(k, {4096}, true);
  REQUIRE(r.lock.locked());
  std::vector<int> tiny(70, 4096 / 64);
  r.cycle(3, tiny, true);
  r.cycle(4, {4096}, true);   // window 3 lost blocks to the full history: no verdict, still locked
  REQUIRE(r.lock.locked());
  const uint32_t losses0 = r.lock.losses();
  r.published = r.live.cycle(5);
  CHECK_FALSE(r.lock.onBlock(r.live.start(5) + 344'000'000, 4096, &r.published).locked);
  CHECK(r.lock.lastUnlock() == FrameLock::Unlock::Mismatch);
  CHECK(r.lock.losses() == losses0 + 1);
}
