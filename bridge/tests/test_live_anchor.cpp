// M7 phase D (design §8.3): the Live anchor's publication.
#include "doctest/doctest.h"
#include "rackbridge/bridge/live_anchor.h"
#include "rackbridge/bridge/timing_publication.h"
#include <atomic>
#include <thread>

using namespace rackbridge;
using namespace rackbridge::bridge;

namespace {
LiveCycle cycleN(uint32_t gen, int64_t k) {
  LiveCycle c;
  c.generation = gen;
  c.startNanos = 1'000'000 + uint64_t(k) * 5'333'333;
  c.outputSample = 1000 + k * 256;
  c.outputHostNanos = c.startNanos + 10'666'666;
  c.frames = 256;
  c.rate = 48000.0;
  c.rateScalar = 1.0 + double(k % 3) * 1e-5;
  return c;
}
}  // namespace

TEST_CASE("live anchor: a write is read whole; invalidate keeps the record with generation 0") {
  LiveAnchorLock lock;
  LiveCycle out;
  REQUIRE(lock.tryRead(out));
  CHECK(out.generation == 0);
  lock.write(cycleN(3, 7));
  REQUIRE(lock.tryRead(out));
  CHECK(out.generation == 3);
  CHECK(out.outputSample == 1000 + 7 * 256);
  CHECK(out.startNanos == cycleN(3, 7).startNanos);
  CHECK(out.outputHostNanos == cycleN(3, 7).outputHostNanos);
  CHECK(out.frames == 256);
  CHECK(out.rate == 48000.0);
  CHECK(out.rateScalar == cycleN(3, 7).rateScalar);
  lock.invalidate();
  REQUIRE(lock.tryRead(out));
  CHECK(out.generation == 0);
  CHECK(out.outputSample == 1000 + 7 * 256);
}

TEST_CASE("live anchor (v9): the tap publishes the filtered timeline, nothing before it is ready, and restarts per generation") {
  // Live's device at 48 kHz, 256-frame cycles of 5'333'333 ns (one host nanosecond per 3 cycles short of exact: a
  // 62.5 ppb slope), output 4 ms after the cycle's start; cycles 300-331 are a late anchor period (+2 ms).
  LiveAnchorLock lock;
  TapPublisher pub(lock);
  auto cycle = [](int64_t k) {
    CycleInfo c;
    c.outputSample = 1000 + k * 256;
    c.cycleStartNanos = 7'000'000'000 + uint64_t(k) * 5'333'333;
    c.outputHostNanos = c.cycleStartNanos + 4'000'000;
    c.entryNanos = c.cycleStartNanos + 50'000;
    c.frames = 256;
    c.sampleRate = 48000.0;
    c.rateScalar = 1.0;
    return c;
  };
  LiveCycle got;
  int64_t worst = 0;
  for (int64_t k = 0; k < 500; ++k) {
    CycleInfo c = cycle(k);
    if (k >= 300 && k < 332) {
      c.outputHostNanos += 2'000'000;
      c.rateScalar = 1.00056;   // the HAL's scalar jumps with a late anchor
    }
    const bool published = pub.publish(c, 1);
    CHECK(published == (k >= 187));   // ready after 1 s: 188 cycles of 256 frames
    REQUIRE(lock.tryRead(got));
    if (k < 187) {
      CHECK(got.generation == 0);    // the anchor stays invalid until then
      continue;
    }
    CHECK(got.generation == 1);
    CHECK(got.startNanos == c.cycleStartNanos);   // raw: FrameLock's windows
    CHECK(got.outputSample == c.outputSample);
    const int64_t err = int64_t(got.outputHostNanos - cycle(k).outputHostNanos);   // against the smooth line
    if ((err < 0 ? -err : err) > worst) worst = err < 0 ? -err : err;
  }
  CHECK(worst < 50'000);   // the raw stamps were 2 ms off for 32 cycles
  CHECK(got.rateScalar > 0.99999);
  CHECK(got.rateScalar < 1.00001);
  CHECK(pub.outliers() == 32);
  CHECK(pub.reanchors() == 0);

  CycleInfo synthetic = cycle(500);
  synthetic.timestampValid = false;   // synthesised stamps: nothing published, the record stays
  CHECK_FALSE(pub.publish(synthetic, 1));
  REQUIRE(lock.tryRead(got));
  CHECK(got.outputSample == cycle(499).outputSample);

  // The next tap start (generation 2; TimingTap::start invalidated the lock): the filter starts over.
  lock.invalidate();
  for (int64_t k = 0; k < 200; ++k) CHECK(pub.publish(cycle(1000 + k), 2) == (k >= 187));
  REQUIRE(lock.tryRead(got));
  CHECK(got.generation == 2);
  CHECK(pub.outliers() == 32);   // cumulative over the tap's life
}

TEST_CASE("live anchor (v9.1): a tap started inside a late anchor period of up to 32768 frames publishes only the line") {
  // Codex round 1 on v9: the stamps 2 ms late from the tap's first cycle on, the HAL scalar with the jump, for one anchor
  // period of 8192, 16384 or 32768 frames (743 ms at 44.1 kHz). Nothing is published before ready, and every published
  // record, the first included, is within 60 us of the line. Codex on 7c036f0 #2: the fast-down at the step back
  // restarts the start-up, and ready waits for it: 1 s of cycles after the fast-down (before: 1 s after the start).
  for (const uint32_t rate : {44100u, 48000u}) {
    for (const int64_t periodFrames : {8192, 16384, 32768}) {
      CAPTURE(rate);
      CAPTURE(periodFrames);
      LiveAnchorLock lock;
      TapPublisher pub(lock);
      const uint64_t cycleNanos = 256'000'000'000ull / rate;   // integer nanoseconds per 256-frame cycle
      const int64_t late = periodFrames / 256;
      const int64_t readyAt = (int64_t(rate) + 255) / 256 - 1;   // the cycle at which 1 s of cycles is complete
      int64_t firstPublished = -1, worst = 0;
      for (int64_t k = 0; k < late + 2 * readyAt; ++k) {
        CycleInfo c;
        c.outputSample = 5000 + k * 256;
        c.cycleStartNanos = 9'000'000'000 + uint64_t(k) * cycleNanos;
        c.outputHostNanos = c.cycleStartNanos + 3'000'000;
        const uint64_t line = c.outputHostNanos;
        c.frames = 256;
        c.sampleRate = double(rate);
        c.rateScalar = 1.0;
        if (k < late) {
          c.outputHostNanos += 2'000'000 + uint64_t(k) * cycleNanos * 2 / 3600;   // late, ramping with the HAL's scalar
          c.rateScalar = 1.000556;
        }
        if (!pub.publish(c, 1)) continue;
        if (firstPublished < 0) firstPublished = k;
        LiveCycle got;
        REQUIRE(lock.tryRead(got));
        const int64_t err = int64_t(got.outputHostNanos - line);
        if ((err < 0 ? -err : err) > worst) worst = err < 0 ? -err : err;
      }
      CHECK(firstPublished == late + readyAt);
      CHECK(worst < 60'000);
      CHECK(pub.reanchors() == 1);   // the fast-down at the step back
    }
  }
}

TEST_CASE("live anchor (v9.1): FrameLock and stampAtHost on a tap started inside a late anchor period stamp on the line") {
  // The tap's records feed an instance's FrameLock (one 256-frame Live block per cycle, rendered 100 us into it, after
  // the tap's publication) and every locked block's command is stamped with stampAtHost (Δ 0): the due host time of the
  // block's first frame. Nothing locks before the tap's filter is ready; every stamp is within 60 us of the line.
  for (const uint32_t rate : {44100u, 48000u}) {
    for (const int64_t periodFrames : {8192, 16384, 32768}) {
      CAPTURE(rate);
      CAPTURE(periodFrames);
      LiveAnchorLock lock;
      TapPublisher pub(lock);
      FrameLock frameLock;
      const uint64_t cycleNanos = 256'000'000'000ull / rate;
      const int64_t late = periodFrames / 256;
      const int64_t readyAt = (int64_t(rate) + 255) / 256 - 1;
      int64_t firstLocked = -1, worst = 0;
      for (int64_t k = 0; k < 2 * readyAt; ++k) {
        CycleInfo c;
        c.outputSample = 5000 + k * 256;
        c.cycleStartNanos = 9'000'000'000 + uint64_t(k) * cycleNanos;
        c.outputHostNanos = c.cycleStartNanos + 3'000'000;
        const uint64_t line = c.outputHostNanos;
        c.frames = 256;
        c.sampleRate = double(rate);
        if (k < late) c.outputHostNanos += 2'000'000 + uint64_t(k) * cycleNanos * 2 / 3600;
        pub.publish(c, 1);
        LiveCycle rec;
        const bool read = lock.tryRead(rec);
        const FrameLock::Result r = frameLock.onBlock(c.cycleStartNanos + 100'000, 256, read ? &rec : nullptr);
        if (!r.locked) continue;
        if (firstLocked < 0) firstLocked = k;
        Command cmd;
        cmd.type = CommandType::SetCv;
        cmd.hostNanos = 1;   // timed: stamped for the foreign engine
        stampAtHost(cmd, r.cycle, r.liveSample, 0);
        CHECK(r.liveSample == c.outputSample);
        const int64_t err = int64_t(cmd.hostNanos - line);
        if ((err < 0 ? -err : err) > worst) worst = err < 0 ? -err : err;
      }
      CHECK(firstLocked > readyAt);
      CHECK(worst < 60'000);
      CHECK(frameLock.losses() == 0);
    }
  }
}

TEST_CASE("live anchor (v9.2): the tap publishes only once the engine's own timeline is ready too") {
  // Bridge wires the tap to IoCore::timelineReadyFlag(): a foreign engine's DueHost stamps never meet a device filter
  // still in its first second (Decision 31 starts the tap before the engine).
  LiveAnchorLock lock;
  TapPublisher pub(lock);
  std::atomic<bool> engineReady{false};
  pub.holdUntil(&engineReady);
  auto cycle = [](int64_t k) {
    CycleInfo c;
    c.outputSample = 1000 + k * 256;
    c.cycleStartNanos = 7'000'000'000 + uint64_t(k) * 5'333'333;
    c.outputHostNanos = c.cycleStartNanos + 4'000'000;
    c.frames = 256;
    c.sampleRate = 48000.0;
    return c;
  };
  for (int64_t k = 0; k < 300; ++k) CHECK_FALSE(pub.publish(cycle(k), 1));   // the tap's filter is ready from 187 on
  LiveCycle got;
  REQUIRE(lock.tryRead(got));
  CHECK(got.generation == 0);
  engineReady.store(true);
  CHECK(pub.publish(cycle(300), 1));
  REQUIRE(lock.tryRead(got));
  CHECK(got.generation == 1);
  engineReady.store(false);   // the engine restarted (prepare): nothing more until it is ready again
  CHECK_FALSE(pub.publish(cycle(301), 1));
}

TEST_CASE("live anchor: a reader racing the writer never sees a torn record") {
  LiveAnchorLock lock;
  std::atomic<bool> done{false}, readerUp{false};
  std::atomic<int> reads{0};
  // Review round 2: the writer starts only once the reader runs, and keeps writing until the reader validated at least
  // 100 records (a scheduler that ran the writer to its end first made `reads == 0` legal).
  std::thread writer([&] {
    while (!readerUp.load()) std::this_thread::yield();
    for (int64_t k = 0; k < 200000 || reads.load() < 100; ++k) lock.write(cycleN(uint32_t(1 + k % 5), k));
    done.store(true);
  });
  int torn = 0;
  readerUp.store(true);
  while (!done.load()) {
    LiveCycle c;
    if (!lock.tryRead(c) || c.generation == 0) continue;
    reads.fetch_add(1);
    const int64_t k = (c.outputSample - 1000) / 256;   // every field is a function of k
    const LiveCycle e = cycleN(uint32_t(1 + k % 5), k);
    if (c.generation != e.generation || c.startNanos != e.startNanos || c.outputHostNanos != e.outputHostNanos ||
        c.rateScalar != e.rateScalar)
      ++torn;
  }
  writer.join();
  CHECK(torn == 0);
  CHECK(reads.load() >= 100);
}

TEST_CASE("review round 3: a timing snapshot is accepted only from a completed publication") {
  TimingPublication p;
  DeviceTiming t0;
  t0.bufferFrames = 128;
  p.set(t0);
  DeviceTiming got;
  uint64_t seq = 0;
  REQUIRE(p.snapshot(got, seq));
  CHECK(got.bufferFrames == 128);
  p.begin();                                   // a listener paused right after its increment, before it stored anything
  DeviceTiming during;
  uint64_t seq2 = 0;
  CHECK_FALSE(p.snapshot(during, seq2));       // never accepted while the update runs
  CHECK_FALSE(p.unchanged(seq));               // and the earlier snapshot is known to be overtaken
  DeviceTiming t1 = t0;
  t1.bufferFrames = 512;
  p.store(t1);
  REQUIRE(p.snapshot(got, seq2));
  CHECK(got.bufferFrames == 512);
  CHECK(p.unchanged(seq2));
  p.begin();
  p.abort();                                   // a failed re-read: even again, the old timing stands, but it moved
  CHECK_FALSE(p.unchanged(seq2));
  REQUIRE(p.snapshot(got, seq2));
  CHECK(got.bufferFrames == 512);
}

TEST_CASE("review round 4: a change before the listeners are installed is published by the start's re-read") {
  // The client's sequence: step 4 reads 128 frames and sets it; the device moves to 256 before step 8 installs the
  // listeners (no notification ever comes); step 8's re-read publishes 256 as a completed publication.
  TimingPublication p;
  DeviceTiming first;
  first.bufferFrames = 128;
  first.outputLatency = 40;
  p.set(first);
  DeviceTiming early;
  uint64_t earlySeq = 0;
  REQUIRE(p.snapshot(early, earlySeq));        // what a reader would have accepted before the re-read
  uint32_t deviceBuffer = 256, deviceLatency = 72;   // the change between the first read and the installation
  DeviceTiming fresh;
  REQUIRE(p.refreshAfterSubscribing([&](DeviceTiming& t) { t.bufferFrames = deviceBuffer; t.outputLatency = deviceLatency; return true; }, fresh));
  CHECK_FALSE(p.unchanged(earlySeq));          // the earlier snapshot is known stale
  DeviceTiming now;
  uint64_t seq = 0;
  REQUIRE(p.snapshot(now, seq));
  CHECK(now.bufferFrames == 256);              // publication, admission and epoch read this, as do latency queries
  CHECK(now.outputLatency == 72);
  CHECK(p.latest().bufferFrames == 256);
  CHECK_FALSE(p.refreshAfterSubscribing([](DeviceTiming&) { return false; }, fresh));   // a failed read: the old stands
  REQUIRE(p.snapshot(now, seq));
  CHECK(now.bufferFrames == 256);
}

TEST_CASE("phase D fixes (Codex gate D1 #1): a tap cycle without timestamps inside a late period keeps the published line") {
  // Live's device at 48 kHz / 256 frames, ready after 1 s; cycles 300-331 a +2 ms late anchor period, cycle 310's stamps
  // synthesised. The samples stay continuous, so cycle 311 is clamped like the late cycles before it: every record stays
  // within 50 us of the line (before the fix it re-anchored onto the late stamp: 2 ms).
  LiveAnchorLock lock;
  TapPublisher pub(lock);
  auto cycle = [](int64_t k) {
    CycleInfo c;
    c.outputSample = 1000 + k * 256;
    c.cycleStartNanos = 7'000'000'000 + uint64_t(k) * 5'333'333;
    c.outputHostNanos = c.cycleStartNanos + 4'000'000;
    c.entryNanos = c.cycleStartNanos + 50'000;
    c.frames = 256;
    c.sampleRate = 48000.0;
    return c;
  };
  int64_t worst = 0;
  for (int64_t k = 0; k < 500; ++k) {
    CycleInfo c = cycle(k);
    if (k >= 300 && k < 332) c.outputHostNanos += 2'000'000;
    if (k == 310) c.timestampValid = false;
    const bool published = pub.publish(c, 1);
    if (k < 200) continue;
    CHECK(published == (k != 310));
    LiveCycle got;
    REQUIRE(lock.tryRead(got));
    const int64_t err = int64_t(got.outputHostNanos - cycle(k == 310 ? 309 : k).outputHostNanos);
    if ((err < 0 ? -err : err) > worst) worst = err < 0 ? -err : err;
  }
  CHECK(worst < 50'000);
  CHECK(pub.reanchors() == 0);
  CHECK(pub.gaps() == 1);
  CHECK(pub.breaks() == 0);
}
