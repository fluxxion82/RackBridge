// M7 phase D (design §8.4): jack latencies, the common delay, Δ, the budget, the residuals.
#include "doctest/doctest.h"
#include "rackbridge/alignment.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <string>
#include <vector>

using namespace rackbridge;

namespace {
DeviceLatency clarett() {   // Live's device: 48 kHz, 256 frames, latency 24 + streams (1-10: 8, 11-18 ADAT: 40)
  DeviceLatency d;
  d.rate = 48000.0;
  d.bufferFrames = 256;
  d.safetyOffset = 16;
  d.deviceLatency = 24;
  d.streams = {StreamLatency{1, 10, 8}, StreamLatency{11, 8, 40}, StreamLatency{19, 2, 8}};
  return d;
}
DeviceLatency es8(uint32_t buffer = 128, double rate = 48000.0) {   // the ES-8 on USB: one stream of 16
  DeviceLatency d;
  d.rate = rate;
  d.bufferFrames = buffer;
  d.safetyOffset = 32;
  d.deviceLatency = 40;
  d.streams = {StreamLatency{1, 16, 0}};
  return d;
}
}  // namespace

TEST_CASE("alignment: the jack latency is the device's plus the carrying stream's, never the safety offset") {
  const DeviceLatency c = clarett();
  CHECK(streamLatencyFrames(c, 1) == 8);
  CHECK(streamLatencyFrames(c, 12) == 40);
  CHECK(streamLatencyFrames(c, 99) == 8);   // no stream carries it: the first stream's
  CHECK(jackLatencyNanos(c, 1) == 666'667);        // 32 frames at 48 kHz
  CHECK(jackLatencyNanos(c, 11) == 1'333'333);     // 64 frames
  DeviceLatency none;
  none.rate = 0.0;
  CHECK(jackLatencyNanos(none, 1) == 0);
  CHECK(streamLatencyFrames(DeviceLatency{}, 1) == 0);
}

TEST_CASE("alignment: the common delay puts the earliest command beyond the horizon, one buffer of margin") {
  const DeviceLatency live = clarett();
  // ES-8, 128 frames: horizon (3 x 128 + 32) / 48 kHz = 8.667 ms; jackDev 40 frames = 0.833 ms; jackLive 0.667 ms.
  CHECK(horizonNanos(es8()) == 8'666'667);
  const int64_t d = commonDelayNanos(live, 1, {ForeignEngine{es8(), 1}});
  CHECK(d == 8'666'667 - 666'667 + 833'333);
  // The largest over two foreign engines (phase E); never negative; 0 without one.
  CHECK(commonDelayNanos(live, 1, {ForeignEngine{es8(), 1}, ForeignEngine{es8(512), 1}}) == horizonNanos(es8(512)) - 666'667 + 833'333);
  DeviceLatency slowLive = live;
  slowLive.deviceLatency = 4800;   // 100 ms of Live latency: no extra delay needed
  CHECK(commonDelayNanos(slowLive, 1, {ForeignEngine{es8(), 1}}) == 0);
  CHECK(commonDelayNanos(live, 1, {}) == 0);
}

TEST_CASE("alignment: Δ = jackLive − jackDev + commonDelay + the device trim (clamped, NaN as 0)") {
  CHECK(alignmentDelta(666'667, 833'333, 8'833'333, 0.4, 20.0) == 666'667 - 833'333 + 8'833'333 + 400'000);
  CHECK(alignmentDelta(0, 0, 1'000'000, -0.25, 20.0) == 750'000);
  CHECK(alignmentDelta(0, 0, 0, 99.0, 20.0) == 20'000'000);
  CHECK(alignmentDelta(0, 0, 0, std::nan(""), 20.0) == 0);
  // The alignment holds by construction: Live's jack time + commonDelay + trim = the device's.
  const DeviceLatency live = clarett(), dev = es8();
  const int64_t delay = commonDelayNanos(live, 1, {ForeignEngine{dev, 1}});
  const int64_t delta = alignmentDelta(jackLatencyNanos(live, 1), jackLatencyNanos(dev, 1), delay, 0.0, 20.0);
  const int64_t liveJack = 1'000'000'000 + jackLatencyNanos(live, 1);   // Live sample S plays at host 1 s
  const int64_t devJack = 1'000'000'000 + delta + jackLatencyNanos(dev, 1);
  CHECK(devJack - liveJack == delay);
  CHECK(delta >= horizonNanos(dev));   // and the earliest command is beyond the horizon
}

TEST_CASE("alignment: the budget in Live blocks, loop splits included; the refusal bound") {
  const DeviceLatency live = clarett();
  // ES-8 128 @ 48 k, delay 8.833 ms, Live's output lead (2 x 256 + 16) / 48 k = 11 ms (phase D fixes, T13-1):
  // (2.667 + 8.833 + 11.0) / 5.333 = 4.22 -> 5, x2 = 10.
  CHECK(liveBlocksHeld(es8(), live, 8'833'333) == 10);
  // An exact multiple is not one more block: 256 frames + 0 delay + Live's lead of 512 frames (no safety offset) over
  // 256-frame blocks = 3 -> 6.
  DeviceLatency live0 = live;
  live0.safetyOffset = 0;
  CHECK(liveBlocksHeld(es8(256), live0, 0) == 6);
  // Rate scalars count: +100 ppm on the device makes 256 frames a hair longer than Live's 256: 3 blocks -> 4, x2 = 8.
  DeviceLatency drift = es8(256);
  drift.rateScalar = 1.0001;
  CHECK(liveBlocksHeld(drift, live0, 0) == 8);
  // ES-8 4096 frames under Live's 256: (85.3 + 3 x 85.3 ms) / 5.333 = 64 -> 128 > 32: refused by the bridge.
  const int64_t big = commonDelayNanos(live, 1, {ForeignEngine{es8(4096), 1}});
  CHECK(liveBlocksHeld(es8(4096), live, big) > kMaxLiveBlocksHeld);
  // ES-8 512 under Live's 512 is well inside the bound.
  DeviceLatency live128 = clarett();
  live128.bufferFrames = 512;
  CHECK(liveBlocksHeld(es8(512), live128, commonDelayNanos(live128, 1, {ForeignEngine{es8(512), 1}})) <= kMaxLiveBlocksHeld);
  DeviceLatency broken = live;
  broken.bufferFrames = 0;
  CHECK(liveBlocksHeld(es8(), broken, 0) == INT_MAX);
}

TEST_CASE("alignment: residuals name the modules on a stream of another latency, beyond 0.1 ms") {
  DeviceLatency d = es8();
  d.streams = {StreamLatency{1, 8, 0}, StreamLatency{9, 8, 19}};   // the ES-3 on ADAT: 19 frames later (0.4 ms)
  const std::vector<std::string> r = latencyResiduals(d, "ES-8", 1, {ResidualProbe{"ES-3", {9}}, ResidualProbe{"ES-5", {7}}});
  REQUIRE(r.size() == 1);
  CHECK(r[0] == "ES-3: +0.4 ms against ES-8");
  d.streams[1].latencyFrames = 4;   // 0.083 ms: not shown
  CHECK(latencyResiduals(d, "ES-8", 1, {ResidualProbe{"ES-3", {9}}}).empty());
  d.streams[1].latencyFrames = 0;
  d.streams[0].latencyFrames = 24;   // the reference is the later one: negative
  CHECK(latencyResiduals(d, "ES-8", 1, {ResidualProbe{"ES-3", {9}}}) == std::vector<std::string>{"ES-3: -0.5 ms against ES-8"});
}

TEST_CASE("alignment (review round 1): the stop waits out the slowest written stream") {
  DeviceLatency d = es8();
  d.streams = {StreamLatency{1, 8, 0}, StreamLatency{9, 8, 96}};   // an ES-5 on the second stream, 2 ms later
  CHECK(flushLatencyFrames(d, {1, 2, 3}) == 40);
  CHECK(flushLatencyFrames(d, {1, 13}) == 40 + 96);
  CHECK(flushLatencyFrames(d, {}) == 40);   // nothing written: the first stream's
}

TEST_CASE("alignment (review round 1): a module spanning streams of different latencies names each one") {
  DeviceLatency d = es8();
  d.streams = {StreamLatency{1, 8, 0}, StreamLatency{9, 8, 19}};
  const std::vector<std::string> r =
      latencyResiduals(d, "ES-8", 1, {ResidualProbe{"ES-8", {1, 2, 3, 4, 5, 6, 9, 10}}, ResidualProbe{"ES-3", {11, 12}}});
  CHECK(r == std::vector<std::string>{"ES-8 (ch 9): +0.4 ms against ES-8", "ES-3: +0.4 ms against ES-8"});
}

TEST_CASE("alignment (review round 1): Gate D's trim procedure converges in one measurement, whatever the trim in force") {
  // The device sounds commonDelay + trim + u after Live, u the converter latency the HAL does not report.
  const double commonDelay = 8.83, kMax = 50.0;
  for (double u : {0.30, -0.25, 1.7}) {
    CAPTURE(u);
    const auto measure = [&](double trim) { return commonDelay + trim + u; };
    double trim = 0.0;
    trim = deviceTrimAfterMeasurement(trim, measure(trim), commonDelay, kMax);
    CHECK(trim == doctest::Approx(-u));
    CHECK(measure(trim) == doctest::Approx(commonDelay));   // |offset - commonDelay| = 0 after one step
    trim = deviceTrimAfterMeasurement(0.4, measure(0.4), commonDelay, kMax);   // a trim already set
    CHECK(trim == doctest::Approx(-u));
  }
  CHECK(deviceTrimAfterMeasurement(0.0, 9.13, 8.83, kMax) == doctest::Approx(-0.30));   // measured later: the trim goes negative
  CHECK(deviceTrimAfterMeasurement(0.0, 200.0, 8.83, kMax) == -kMax);
  CHECK(deviceTrimAfterMeasurement(0.2, std::nan(""), 8.83, kMax) == 0.2);
}

TEST_CASE("alignment (review round 2): the budget counts every delay a due time carries, not commonDelay alone") {
  // commonDelay 8 ms; Live's jack 20 ms later than the device's; a +50 ms device trim; trimMs 50 ms.
  CHECK(commandLeadNanos(8'000'000, 21'000'000, 1'000'000, 50.0, 50.0, 50.0) == 8'000'000 + 20'000'000 + 100'000'000);
  CHECK(commandLeadNanos(8'000'000, 1'000'000, 21'000'000, -3.0, -1.0, 50.0) == 8'000'000);   // nothing negative shortens it
  CHECK(commandLeadNanos(8'000'000, 0, 0, 80.0, std::nan(""), 50.0) == 58'000'000);            // clamped; NaN as 0
  DeviceLatency live = clarett();
  // 64-frame ES-8 buffers at 48 kHz: commonDelay alone admits it (8 blocks) ...
  const int64_t cd = commonDelayNanos(live, 1, {ForeignEngine{es8(64), 1}});
  CHECK(liveBlocksHeld(es8(64), live, cd) <= kMaxLiveBlocksHeld);
  // ... but with both trims at +50 ms the commands wait ~100 ms more: 38 cycles of Live, refused.
  CHECK(liveBlocksHeld(es8(64), live, commandLeadNanos(cd, 0, 0, 50.0, 50.0, 50.0)) > kMaxLiveBlocksHeld);
  // A large Live jack latency alone (100 ms more than the device's) is refused as well.
  CHECK(liveBlocksHeld(es8(64), live, commandLeadNanos(cd, 101'000'000, 1'000'000, 0.0, 0.0, 50.0)) > kMaxLiveBlocksHeld);
}

TEST_CASE("alignment (v9.5): the late-anchor allowance keeps 2.5 ms of margin below 120 frames at 48 kHz, nothing above") {
  // Decision 60, Task 9d's outcome 2: in a late anchor period of Live's device a block's real host time runs up to D late
  // against the filtered line, and the derivation's margin is one device buffer; below kLateAnchorAllowanceNanos the
  // difference is added to that engine's term.
  CHECK(kLateAnchorAllowanceNanos == 2'500'000);
  CHECK(lateAnchorAllowanceNanos(es8(32)) == 1'833'333);                // 2.5 ms − 32 frames (0.667 ms)
  CHECK(lateAnchorAllowanceNanos(es8(64)) == 1'166'667);                // 2.5 ms − 1.333 ms
  CHECK(lateAnchorAllowanceNanos(es8(96)) == 500'000);
  CHECK(lateAnchorAllowanceNanos(es8(120)) == 0);                       // exactly 2.5 ms
  CHECK(lateAnchorAllowanceNanos(es8(128)) == 0);
  CHECK(lateAnchorAllowanceNanos(es8(256)) == 0);
  CHECK(lateAnchorAllowanceNanos(es8(32, 44100.0)) == 1'774'376);       // 2.5 ms − 0.726 ms
  CHECK(lateAnchorAllowanceNanos(es8(64, 44100.0)) == 1'048'753);
  CHECK(lateAnchorAllowanceNanos(es8(96, 44100.0)) == 323'129);
  CHECK(lateAnchorAllowanceNanos(es8(128, 44100.0)) == 0);              // 2.902 ms
  DeviceLatency none = es8(64);
  none.rate = 0.0;
  CHECK(lateAnchorAllowanceNanos(none) == 0);                           // an unusable rate: nothing (the bridge refuses it)
  const DeviceLatency live = clarett();
  // commonDelay = horizon + allowance − jackLive + jackDev. 64 frames: 4.667 + 1.167 − 0.667 + 0.833 = 6.000 ms (4.833 before).
  CHECK(commonDelayNanos(live, 1, {ForeignEngine{es8(64), 1}}) == 6'000'000);
  // 32 frames: 2.667 + 1.833 − 0.667 + 0.833 = 4.667 ms (2.833 before).
  CHECK(commonDelayNanos(live, 1, {ForeignEngine{es8(32), 1}}) == 4'666'666);
  // 128 frames and up: unchanged.
  CHECK(commonDelayNanos(live, 1, {ForeignEngine{es8(), 1}}) == 8'666'667 - 666'667 + 833'333);
  CHECK(commonDelayNanos(live, 1, {ForeignEngine{es8(256), 1}}) == horizonNanos(es8(256)) - 666'667 + 833'333);
  // Per engine, inside the max: the larger term wins (phase E's shape).
  CHECK(commonDelayNanos(live, 1, {ForeignEngine{es8(64), 1}, ForeignEngine{es8(512), 1}}) == horizonNanos(es8(512)) - 666'667 + 833'333);
  // No foreign engine (a same-device engine never reaches this list): 0. A late Live jack still absorbs it: 0.
  CHECK(commonDelayNanos(live, 1, {}) == 0);
  DeviceLatency slowLive = live;
  slowLive.deviceLatency = 4800;
  CHECK(commonDelayNanos(slowLive, 1, {ForeignEngine{es8(32), 1}}) == 0);
  // The guarantee: with Δ as built, the earliest command lands at least max(one buffer, 2.5 ms) after the drain's
  // horizon (2 B + S) / F, at every buffer and both rates (1 ns of rounding).
  for (double rate : {44100.0, 48000.0}) {
    for (uint32_t frames : {16u, 32u, 64u, 96u, 110u, 111u, 120u, 128u, 256u, 1024u}) {
      CAPTURE(rate);
      CAPTURE(frames);
      const DeviceLatency dev = es8(frames, rate);
      const int64_t jackLive = jackLatencyNanos(live, 1), jackDev = jackLatencyNanos(dev, 1);
      const int64_t delta = alignmentDelta(jackLive, jackDev, commonDelayNanos(live, 1, {ForeignEngine{dev, 1}}), 0.0, 20.0);
      const int64_t drain = int64_t(std::llround((2.0 * frames + dev.safetyOffset) * 1e9 / rate));
      const int64_t buffer = int64_t(std::llround(frames * 1e9 / rate));
      CHECK(delta - drain >= std::max(buffer, kLateAnchorAllowanceNanos) - 1);
      CHECK(delta - drain <= std::max(buffer, kLateAnchorAllowanceNanos) + 1);
    }
  }
}

TEST_CASE("alignment (v9.5): the allowance is part of commonDelay, so the budget and its refusal count it") {
  DeviceLatency live64 = clarett();
  live64.bufferFrames = 64;   // Live at 64 frames (1.333 ms blocks), the ES-8 at 64
  const int64_t cd = commonDelayNanos(live64, 1, {ForeignEngine{es8(64), 1}});
  REQUIRE(cd == 6'000'000);
  // With Live's output lead (2 x 64 + 16) / 48 k = 3 ms (phase D fixes, T13-1): (1.333 + 6.000 + 3.0) / 1.333 = 7.75 -> 8,
  // x2 = 16 (without the allowance: (1.333 + 4.833 + 3.0) / 1.333 = 6.9 -> 7, x2 = 14).
  CHECK(liveBlocksHeld(es8(64), live64, cd) == 16);
  // trimMs 11.0 ms: lead 17.0 ms, (1.333 + 17.0 + 3.0) / 1.333 = 16.0 -> 16 blocks, x2 = 32: admitted, at the bound.
  CHECK(liveBlocksHeld(es8(64), live64, commandLeadNanos(cd, 0, 0, 0.0, 11.0, 50.0)) == kMaxLiveBlocksHeld);
  // trimMs 12.0 ms: lead 18.0 ms, 16.75 -> 17, x2 = 34: refused (without the allowance: 15.9 -> 16, 32 blocks); the
  // bridge names the trims, since the untrimmed lead still fits.
  CHECK(liveBlocksHeld(es8(64), live64, commandLeadNanos(cd, 0, 0, 0.0, 12.0, 50.0)) > kMaxLiveBlocksHeld);
  CHECK(liveBlocksHeld(es8(64), live64, commandLeadNanos(cd - lateAnchorAllowanceNanos(es8(64)), 0, 0, 0.0, 12.0, 50.0)) == kMaxLiveBlocksHeld);
  CHECK(liveBlocksHeld(es8(64), live64, commandLeadNanos(cd, 0, 0, 0.0, 0.0, 50.0)) <= kMaxLiveBlocksHeld);
}

TEST_CASE("alignment (v9.7): the margin is net of trims: a negative device trim eats it") {
  // The slack max(B / F, 2.5 ms) is what is left after a late anchor of D up to 2.5 ms with no trim; a negative device
  // trim (the global trim likewise, in the io core) moves every due time earlier by as much.
  const DeviceLatency live = clarett();
  const DeviceLatency dev = es8(64);
  const int64_t jackLive = jackLatencyNanos(live, 1), jackDev = jackLatencyNanos(dev, 1);
  const int64_t cd = commonDelayNanos(live, 1, {ForeignEngine{dev, 1}});
  const int64_t drain = int64_t(std::llround((2.0 * 64 + dev.safetyOffset) * 1e9 / 48000.0));
  const auto margin = [&](double trimMs) { return alignmentDelta(jackLive, jackDev, cd, trimMs, 20.0) - drain - 2'120'000; };
  CHECK(margin(0.0) >= 380'000 - 1);
  CHECK(margin(0.0) <= 380'000 + 1);
  CHECK(margin(-0.5) >= -120'000 - 1);   // 64 frames, D 2.12 ms, -0.5 ms: 120 us late
  CHECK(margin(-0.5) <= -120'000 + 1);
  CHECK(margin(0.5) >= 880'000 - 1);     // a positive trim only adds
  CHECK(margin(0.5) <= 880'000 + 1);
}

TEST_CASE("phase D fixes (T13-1): the budget counts Live's own output lead, (2 B_L + S_L) / F_L") {
  // A command is pushed when Live renders its block (h) and is due at liveSampleToHost(S + k) + its lead: Live's output
  // lead (up to two Live buffers plus Live's safety offset: the cycle's output time, plus the block's offset) is held too.
  const DeviceLatency live = clarett();   // 256 frames, safety offset 16: lead 528 frames = 11 ms
  // ES-8 128, lead 8.833 ms: (2.667 + 8.833 + 11.0) / 5.333 = 4.22 -> 5, x2 = 10 (6 without Live's lead).
  CHECK(liveBlocksHeld(es8(), live, 8'833'333) == 10);
  // 256 frames, nothing else: (5.333 + 11.0) / 5.333 = 3.06 -> 4, x2 = 8.
  CHECK(liveBlocksHeld(es8(256), live, 0) == 8);
  // Live 256 (here safety offset 0), destination 64, trimMs 50: a device trim of 17.3 ms is the largest admitted, 17.4
  // and Task 13's review figure 28.8 ms are refused (the review's own case is in test_block_assembler.cpp).
  DeviceLatency live0 = live;
  live0.safetyOffset = 0;
  const int64_t cd = commonDelayNanos(live0, 1, {ForeignEngine{es8(64), 1}});
  CHECK(liveBlocksHeld(es8(64), live0, commandLeadNanos(cd, 0, 0, 28.8, 50.0, 50.0)) > kMaxLiveBlocksHeld);
  CHECK(liveBlocksHeld(es8(64), live0, commandLeadNanos(cd, 0, 0, 17.3, 50.0, 50.0)) == kMaxLiveBlocksHeld);
  CHECK(liveBlocksHeld(es8(64), live0, commandLeadNanos(cd, 0, 0, 17.4, 50.0, 50.0)) > kMaxLiveBlocksHeld);
  // The owner's rig (Live 64 or 256 on the Clarett, the ES-8 at 64-256) stays admitted.
  DeviceLatency live64 = live;
  live64.bufferFrames = 64;
  for (uint32_t b : {64u, 128u}) CHECK(liveBlocksHeld(es8(b), live64, commonDelayNanos(live64, 1, {ForeignEngine{es8(b), 1}})) <= kMaxLiveBlocksHeld);
  for (uint32_t b : {64u, 128u, 256u}) CHECK(liveBlocksHeld(es8(b), live, commonDelayNanos(live, 1, {ForeignEngine{es8(b), 1}})) <= kMaxLiveBlocksHeld);
}
