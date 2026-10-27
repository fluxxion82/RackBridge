#include "doctest/doctest.h"
#include "io_cycle_fixture.h"
#include <CoreAudio/HostTime.h>
#include <cmath>
#include <limits>
using namespace rackbridge::bridge;
using namespace iofix;

namespace {
TimingSnapshot read(const Client& c) { TimingSnapshot s; REQUIRE(c.seq.tryRead(s)); return s; }
}  // namespace

TEST_CASE("io cycle: a valid cycle publishes, renders and interleaves in buffer order") {
  Client c(4, 64);
  HalBuffers hal({{2, 16}, {2, 16}});
  const AudioTimeStamp now = nowTs(), out = outTs(1000.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl, 7, 99);
  CHECK(r.published);
  CHECK(r.rendered);
  CHECK_FALSE(r.bad);
  CHECK(r.cycle.timestampValid);
  CHECK(r.cycle.outputSample == 1000);
  CHECK(r.cycle.frames == 16);
  CHECK(r.cycle.entryNanos == 99);
  CHECK(r.cycle.outputHostNanos == AudioConvertHostTimeToNanos(out.mHostTime));
  CHECK(r.cycle.cycleStartNanos == AudioConvertHostTimeToNanos(now.mHostTime));
  const TimingSnapshot s = read(c);
  CHECK(s.valid);
  CHECK(s.generation == 7);
  CHECK(s.sampleTime == 1000);
  CHECK(s.frames == 16);        // published in the same write as sampleTime
  CHECK(s.hostNanos == r.cycle.outputHostNanos);
  CHECK(s.sampleRate == 48000.0);
  CHECK(s.rateScalar == 1.0);   // the flag is absent: 1.0
  CHECK(s.maxFrames == 4096);   // the device maximum the client read at start, in every snapshot
  CHECK(c.renders == 1);
  for (UInt32 f = 0; f < 16; ++f) {
    CHECK(hal.at(0, f, 0) == marker(0, int(f)));
    CHECK(hal.at(0, f, 1) == marker(1, int(f)));
    CHECK(hal.at(1, f, 0) == marker(2, int(f)));
    CHECK(hal.at(1, f, 1) == marker(3, int(f)));
  }
  CHECK(c.st.lastSample == 1000);
  CHECK(c.st.lastFrames == 16);
}

TEST_CASE("io cycle: a valid rate scalar is published; rounding is half away from zero") {
  Client c(2, 64);
  HalBuffers hal({{2, 8}});
  const AudioTimeStamp now = nowTs();
  AudioTimeStamp out = outTs(2.5, kOutFlags | kAudioTimeStampRateScalarValid, 1.0001);
  CHECK(c.run(&now, &out, hal.abl).published);
  CHECK(read(c).rateScalar == 1.0001);
  CHECK(read(c).sampleTime == 3);
  out = outTs(-2.5);
  CHECK(c.run(&now, &out, hal.abl).cycle.outputSample == -3);
  out = outTs(3.9e18);   // just inside the bound
  CHECK(c.run(&now, &out, hal.abl).published);
}

TEST_CASE("io cycle: invalid timestamps publish nothing, count bad and synthesise the sample from the last cycle") {
  const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
  struct Case { const char* what; AudioTimeStamp now; AudioTimeStamp out; bool nullNow; bool nullOut; };
  const Case cases[] = {
      {"no sample time flag", nowTs(), outTs(5000.0, kAudioTimeStampHostTimeValid), false, false},
      {"no host time flag", nowTs(), outTs(5000.0, kAudioTimeStampSampleTimeValid), false, false},
      {"inNow without host time", nowTs(0), outTs(5000.0), false, false},
      {"null inNow", nowTs(), outTs(5000.0), true, false},
      {"null inOutputTime", nowTs(), outTs(5000.0), false, true},
      {"NaN sample time", nowTs(), outTs(nan), false, false},
      {"+inf sample time", nowTs(), outTs(inf), false, false},
      {"-inf sample time", nowTs(), outTs(-inf), false, false},
      {"sample time 4e18", nowTs(), outTs(4.0e18), false, false},
      {"sample time -5e18", nowTs(), outTs(-5.0e18), false, false},
      {"rate scalar 0", nowTs(), outTs(5000.0, kOutFlags | kAudioTimeStampRateScalarValid, 0.0), false, false},
      {"rate scalar negative", nowTs(), outTs(5000.0, kOutFlags | kAudioTimeStampRateScalarValid, -1.0), false, false},
      {"rate scalar NaN", nowTs(), outTs(5000.0, kOutFlags | kAudioTimeStampRateScalarValid, nan), false, false},
  };
  for (const Case& k : cases) {
    CAPTURE(k.what);
    Client c(2, 64);
    HalBuffers hal({{2, 32}});
    const AudioTimeStamp good = outTs(1000.0), now = nowTs();
    REQUIRE(c.run(&now, &good, hal.abl, 4).published);   // last = 1000, 32 frames
    const IoCycleResult r = c.run(k.nullNow ? nullptr : &k.now, k.nullOut ? nullptr : &k.out, hal.abl, 4);
    CHECK_FALSE(r.published);
    CHECK(r.bad);
    CHECK_FALSE(r.cycle.timestampValid);
    CHECK(r.cycle.outputSample == 1032);
    CHECK(r.cycle.outputHostNanos == 0);
    CHECK(r.cycle.cycleStartNanos == 0);
    CHECK(r.rendered);   // the buffer is still rendered, from the synthesised sample
    CHECK(c.lastCycle.outputSample == 1032);
    const TimingSnapshot s = read(c);   // the previous snapshot stands
    CHECK(s.valid);
    CHECK(s.sampleTime == 1000);
    CHECK(s.frames == 32);
    CHECK(c.st.lastSample == 1032);
  }
}

TEST_CASE("io cycle: garbage in the rate scalar is ignored when its flag is absent") {
  Client c(2, 64);
  HalBuffers hal({{2, 8}});
  const AudioTimeStamp now = nowTs(), out = outTs(100.0, kOutFlags, std::numeric_limits<double>::quiet_NaN());
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK(r.published);
  CHECK_FALSE(r.bad);
  CHECK(read(c).rateScalar == 1.0);
}

TEST_CASE("io cycle: an odd byte size floors the frame count and counts bad") {
  Client c(2, 64);
  HalBuffers hal({{2, 10, false, 6}});   // 10 frames of 8 bytes plus 6 stray bytes
  const AudioTimeStamp now = nowTs(), out = outTs(0.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK(r.bad);
  CHECK(r.rendered);
  CHECK(r.cycle.frames == 10);
  CHECK(hal.at(0, 9, 1) == marker(1, 9));
  CHECK(hal.data[0][20] == kUntouched);   // nothing past the last whole frame
}

TEST_CASE("io cycle: more frames than the scratch holds are clamped, counted bad, and only the clamp is written") {
  Client c(2, 8);
  HalBuffers hal({{2, 12}});
  const AudioTimeStamp now = nowTs(), out = outTs(0.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK(r.bad);
  CHECK(r.cycle.frames == 8);
  CHECK(c.lastCycle.frames == 8);
  CHECK(hal.at(0, 7, 0) == marker(0, 7));
  CHECK(hal.at(0, 8, 0) == kUntouched);
  CHECK(c.st.lastFrames == 12);   // the HAL's count: what the device advances by
}

TEST_CASE("io cycle: frames come from the first buffer with channels; a zero-channel buffer 0 is skipped") {
  Client c(3, 64);
  HalBuffers hal({{0, 0}, {1, 16}, {2, 16}});
  const AudioTimeStamp now = nowTs(), out = outTs(0.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK_FALSE(r.bad);
  CHECK(r.cycle.frames == 16);
  CHECK(hal.at(1, 15, 0) == marker(0, 15));   // the base did not move for the empty buffer
  CHECK(hal.at(2, 15, 0) == marker(1, 15));
  CHECK(hal.at(2, 15, 1) == marker(2, 15));
}

TEST_CASE("io cycle: a buffer with null data is skipped but advances the channel base") {
  Client c(5, 64);
  HalBuffers hal({{2, 16}, {2, 16, true}, {1, 16}});
  const AudioTimeStamp now = nowTs(), out = outTs(0.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK_FALSE(r.bad);
  CHECK(hal.at(0, 3, 1) == marker(1, 3));
  CHECK(hal.at(2, 3, 0) == marker(4, 3));   // channels 2 and 3 belonged to the null buffer
}

TEST_CASE("io cycle: more device channels than scratch stops the walk and counts bad") {
  Client c(3, 64);
  HalBuffers hal({{2, 16}, {2, 16}, {1, 16}});
  const AudioTimeStamp now = nowTs(), out = outTs(0.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK(r.bad);
  CHECK(r.rendered);
  CHECK(hal.at(0, 0, 1) == marker(1, 0));
  CHECK(hal.at(1, 0, 0) == kUntouched);   // would need scratch channels 2 and 3
  CHECK(hal.at(2, 0, 0) == kUntouched);   // the walk stopped
}

TEST_CASE("io cycle: a null or empty buffer list still publishes valid timestamps, then counts bad without rendering") {
  for (int variant = 0; variant < 3; ++variant) {
    CAPTURE(variant);
    Client c(2, 64);
    HalBuffers empty({});
    HalBuffers noChannels({{0, 0}});
    AudioBufferList* abl = variant == 0 ? nullptr : variant == 1 ? empty.abl : noChannels.abl;
    const AudioTimeStamp now = nowTs(), out = outTs(4096.0);
    const IoCycleResult r = c.run(&now, &out, abl, 9);
    CHECK(r.published);
    CHECK(r.bad);
    CHECK_FALSE(r.rendered);
    CHECK(c.renders == 0);
    CHECK(r.cycle.frames == 0);
    CHECK(read(c).sampleTime == 4096);
    CHECK(read(c).frames == 0);   // no buffer with channels: a write head without a step
    CHECK(read(c).generation == 9);
    CHECK(c.st.lastSample == 4096);
    CHECK(c.st.lastFrames == 0);
  }
}

TEST_CASE("io cycle: an empty render callback is not called") {
  Client c(2, 64);
  c.render = nullptr;
  HalBuffers hal({{2, 8}});
  const AudioTimeStamp now = nowTs(), out = outTs(0.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK(r.bad);
  CHECK_FALSE(r.rendered);
  CHECK(hal.at(0, 0, 0) == kUntouched);
}

TEST_CASE("io cycle: the published frame count is the HAL's, not the clamped one, and follows a buffer-size change") {
  Client c(2, 64);
  const AudioTimeStamp now = nowTs();
  HalBuffers small({{2, 16}});
  AudioTimeStamp out = outTs(1000.0);
  REQUIRE(c.run(&now, &out, small.abl).published);
  CHECK(read(c).frames == 16);
  HalBuffers big({{2, 100}});   // beyond the 64-frame scratch: rendered clamped, published as the HAL gave it
  out = outTs(1016.0);
  const IoCycleResult r = c.run(&now, &out, big.abl);
  CHECK(r.published);
  CHECK(r.bad);
  CHECK(r.cycle.frames == 64);
  const TimingSnapshot s = read(c);
  CHECK(s.sampleTime == 1016);
  CHECK(s.frames == 100);
  CHECK(s.maxFrames == 4096);   // constant for a start: a buffer-size change never touches it
}

TEST_CASE("io cycle: an invalid cycle after a clamped cycle synthesises from the HAL's frame count") {
  Client c(2, 8);
  HalBuffers big({{2, 12}});
  const AudioTimeStamp now = nowTs(), good = outTs(1000.0), bad = outTs(0.0, kAudioTimeStampHostTimeValid);
  REQUIRE(c.run(&now, &good, big.abl).published);
  const IoCycleResult r = c.run(&now, &bad, big.abl);
  CHECK_FALSE(r.cycle.timestampValid);
  CHECK(r.cycle.outputSample == 1012);   // not 1008
}

TEST_CASE("io cycle: an invalid cycle after a zero-frame cycle continues from the same sample") {
  Client c(2, 8);
  HalBuffers empty({{2, 0}});
  HalBuffers ok({{2, 4}});
  const AudioTimeStamp now = nowTs(), good = outTs(1000.0), bad = outTs(0.0, kAudioTimeStampHostTimeValid);
  REQUIRE(c.run(&now, &good, ok.abl).published);
  const AudioTimeStamp z = outTs(1004.0);
  REQUIRE(c.run(&now, &z, empty.abl).published);
  const IoCycleResult r = c.run(&now, &bad, ok.abl);
  CHECK(r.cycle.outputSample == 1004);
  CHECK(r.rendered);
}

TEST_CASE("io cycle: a later buffer shorter than frames is filled only for its own length") {
  Client c(4, 64);
  HalBuffers hal({{2, 16}, {2, 8}});
  const AudioTimeStamp now = nowTs(), out = outTs(0.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK(r.rendered);
  CHECK(r.cycle.frames == 16);
  CHECK(hal.at(0, 15, 1) == marker(1, 15));
  CHECK(hal.at(1, 7, 0) == marker(2, 7));
  CHECK(hal.at(1, 7, 1) == marker(3, 7));
  CHECK(hal.at(1, 8, 0) == kUntouched);   // the buffer's one padding float: nothing written past its size
}

TEST_CASE("io cycle: a first buffer with channels but zero bytes is zero frames: bad, published, not rendered") {
  Client c(2, 64);
  HalBuffers hal({{2, 0}});
  const AudioTimeStamp now = nowTs(), out = outTs(500.0);
  const IoCycleResult r = c.run(&now, &out, hal.abl);
  CHECK(r.published);
  CHECK(r.bad);
  CHECK_FALSE(r.rendered);
  CHECK(r.cycle.frames == 0);
  CHECK(c.renders == 0);
  CHECK(read(c).frames == 0);
  CHECK(read(c).sampleTime == 500);
}
