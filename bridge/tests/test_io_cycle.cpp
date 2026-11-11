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

// ---- M4: the duplex input side ----

namespace {
// The Clarett 8Pre's input scope (M3 errata): one interleaved float32 stream of 20 channels; ES-8 in 1..4 = 13..16.
InputPlan clarettPlan() {
  return planInputs({20}, {true}, {{12, 13, 14, 15}});
}
// Every input sample: channel c, frame f -> a value that names both.
float inMark(UInt32 ch, UInt32 f) { return float(ch) * 0.01f + float(f) * 0.0001f; }
HalBuffers clarettInput(UInt32 frames) {
  HalBuffers in({{20, frames}});
  for (UInt32 f = 0; f < frames; ++f)
    for (UInt32 c = 0; c < 20; ++c) in.set(0, f, c, inMark(c, f));
  return in;
}
}  // namespace

TEST_CASE("io cycle (M4): planInputs locates ES-8 in 1..4 and refuses what the device cannot carry") {
  const InputPlan p = clarettPlan();
  REQUIRE(p.on);
  CHECK(p.error.empty());
  CHECK(p.totalStreams == 1);
  CHECK(p.totalChannels == 20);
  CHECK(p.mapped == 0x0f);
  CHECK(p.streamMask == 1);
  REQUIRE(p.loc[0]);
  CHECK(p.loc[0]->stream == 0);
  CHECK(p.loc[0]->offset == 12);
  CHECK(p.loc[3]->offset == 15);
  // Two streams (8 + 12): channel 13 is the second stream's fifth; an unmapped input is skipped.
  const InputPlan two = planInputs({8, 12}, {true, true}, {{12, -1, 0, 19}});
  REQUIRE(two.on);
  CHECK(two.mapped == 0b1101);
  CHECK(two.streamMask == 0b11);
  CHECK(two.loc[0]->stream == 1);
  CHECK(two.loc[0]->offset == 4);
  CHECK_FALSE(two.loc[1]);
  CHECK(planInputs({8}, {true}, {{12, -1, -1, -1}}).error == "ES-8 in 1: device input 13 does not exist");
  CHECK(planInputs({8, 12}, {true, false}, {{12, -1, -1, -1}}).error == "ES-8 in 1: input format is not float32");
  CHECK(planInputs({20}, {true}, {{-1, -1, -1, -1}}).error == "no ES-8 input is mapped");
  CHECK(planInputs({}, {}, {{12, 13, 14, 15}}).error == "the device has no input streams");
  CHECK_FALSE(planInputs({8}, {true}, {{12, -1, -1, -1}}).on);
  CHECK(planInputs({8}, {true}, {{12, -1, -1, -1}}).mapped == 0);
  // A channel on the 65th stream: the usage mask cannot carry it.
  const std::vector<uint32_t> mono(65, 1);
  const std::vector<bool> floats(65, true);
  const InputPlan past = planInputs(mono, floats, {{64, -1, -1, -1}});
  CHECK_FALSE(past.on);
  CHECK(past.error == "ES-8 in 1: input stream 65 is past the 64th");
  const InputPlan last = planInputs(mono, floats, {{63, -1, -1, -1}});   // the 64th is still fine
  REQUIRE(last.on);
  CHECK(last.streamMask == (uint64_t(1) << 63));
}

TEST_CASE("io cycle (M4): a duplex cycle copies ES-8 in 1..4 out of the input list; non-finite samples read 0, counted") {
  Client c(4, 64);
  c.st.plan = clarettPlan();
  HalBuffers out({{4, 16}});
  HalBuffers in = clarettInput(16);
  in.set(0, 3, 13, std::numeric_limits<float>::quiet_NaN());
  in.set(0, 9, 15, std::numeric_limits<float>::infinity());
  const AudioTimeStamp now = nowTs(), outT = outTs(1000.0), inT = inTs(400.0);
  const IoCycleResult r = c.runDuplex(&now, in.abl, &inT, &outT, out.abl);
  CHECK(r.rendered);
  CHECK_FALSE(r.bad);
  CHECK(c.lastInput.on);
  CHECK(c.lastInput.mapped == 0x0f);
  CHECK(c.lastInput.valid == 0x0f);
  CHECK(c.lastInput.nonFinite == 2);
  CHECK(c.lastInput.nonFiniteInputs == 0b1010);   // M5: in 2 and in 4 had one each
  CHECK(r.input.valid == 0x0f);
  REQUIRE(c.lastInput.chans[0] == c.inPtrs[0]);
  for (UInt32 f = 0; f < 16; ++f) {
    CHECK(c.inScratch[0][f] == inMark(12, f));
    CHECK(c.inScratch[3][f] == (f == 9 ? 0.f : inMark(15, f)));
  }
  CHECK(c.inScratch[1][3] == 0.f);
  CHECK(c.inScratch[1][4] == inMark(13, 4));
  CHECK(c.inScratch[0][16] == kUntouched);   // nothing past the cycle's frames
  CHECK(out.at(0, 0, 0) == marker(0, 0));    // the output renders as before
}

TEST_CASE("io cycle (M4): each input shape resolveTap knows is read: per-channel buffers, the enabled stream alone") {
  Client c(2, 32);
  c.st.plan = planInputs({8, 12}, {true, true}, {{12, 13, -1, -1}});   // the second stream's channels 5 and 6
  HalBuffers out({{2, 8}});
  const AudioTimeStamp now = nowTs(), outT = outTs(10.0), inT = inTs(0.0);
  std::vector<BufSpec> perChannel(20, BufSpec{1, 8});
  HalBuffers mono(perChannel);
  for (UInt32 f = 0; f < 8; ++f) { mono.set(12, f, 0, 0.5f); mono.set(13, f, 0, -0.25f); }
  c.runDuplex(&now, mono.abl, &inT, &outT, out.abl);
  CHECK(c.lastInput.valid == 0b11);
  CHECK(c.inScratch[0][7] == 0.5f);
  CHECK(c.inScratch[1][0] == -0.25f);
  HalBuffers alone({{12, 8}});   // only the enabled stream
  for (UInt32 f = 0; f < 8; ++f) alone.set(0, f, 4, 0.125f);
  c.runDuplex(&now, alone.abl, &inT, &outT, out.abl);
  CHECK(c.lastInput.valid == 0b11);
  CHECK(c.inScratch[0][2] == 0.125f);
  HalBuffers both({{8, 8, true}, {12, 8}});   // the HAL's list with the disabled stream's buffer empty
  for (UInt32 f = 0; f < 8; ++f) both.set(1, f, 5, 0.75f);
  c.runDuplex(&now, both.abl, &inT, &outT, out.abl);
  CHECK(c.lastInput.valid == 0b11);
  CHECK(c.inScratch[1][5] == 0.75f);
}

TEST_CASE("io cycle (M4): a cycle whose input fails validation renders its output with every input lost") {
  struct Case { const char* what; bool nullList; bool nullTime; AudioTimeStamp inT; std::vector<BufSpec> specs; };
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const Case cases[] = {
      {"no input list", true, false, inTs(0.0), {{20, 16}}},
      {"no input timestamp", false, true, inTs(0.0), {{20, 16}}},
      {"input sample time not valid", false, false, inTs(0.0, kAudioTimeStampHostTimeValid), {{20, 16}}},
      {"input sample time NaN", false, false, inTs(nan), {{20, 16}}},
      {"fewer input frames than output frames", false, false, inTs(0.0), {{20, 15}}},
      {"more input frames", false, false, inTs(0.0), {{20, 17}}},
      {"a byte size that is not whole frames", false, false, inTs(0.0), {{20, 16, false, 2}}},
      {"null input data", false, false, inTs(0.0), {{20, 16, true}}},
      {"a stream of another width (not the plan's)", false, false, inTs(0.0), {{18, 16}}},
      {"no buffers", false, false, inTs(0.0), {}},
  };
  for (const Case& k : cases) {
    CAPTURE(k.what);
    Client c(4, 64);
    c.st.plan = clarettPlan();
    HalBuffers out({{4, 16}});
    HalBuffers in(k.specs);
    const AudioTimeStamp now = nowTs(), outT = outTs(1000.0);
    const IoCycleResult r = c.runDuplex(&now, k.nullList ? nullptr : in.abl, k.nullTime ? nullptr : &k.inT, &outT, out.abl);
    CHECK(r.rendered);
    CHECK_FALSE(r.bad);                      // the input never makes the output's cycle bad
    CHECK(c.lastInput.on);
    CHECK(c.lastInput.mapped == 0x0f);
    CHECK(c.lastInput.valid == 0);
    CHECK(c.lastInput.chans[0] == nullptr);
    CHECK(out.at(0, 15, 3) == marker(3, 15));
  }
}

TEST_CASE("io cycle (M4): with the plan off the input list is ignored; the old entry point reads no input") {
  Client c(4, 64);   // plan off: M3's output-only client
  HalBuffers out({{4, 16}});
  HalBuffers in = clarettInput(16);
  const AudioTimeStamp now = nowTs(), outT = outTs(1000.0), inT = inTs(0.0);
  c.runDuplex(&now, in.abl, &inT, &outT, out.abl);
  CHECK_FALSE(c.lastInput.on);
  CHECK(c.lastInput.mapped == 0);
  CHECK(c.lastInput.valid == 0);
  CHECK(c.inScratch[0][0] == kUntouched);
  c.st.plan = clarettPlan();
  c.run(&now, &outT, out.abl);               // no input list at all: every input lost
  CHECK(c.lastInput.on);
  CHECK(c.lastInput.valid == 0);
  // A clamped cycle (more frames than the scratch) still compares the input with the HAL's count, and copies what fits.
  Client small(4, 8);
  small.st.plan = clarettPlan();
  small.runDuplex(&now, in.abl, &inT, &outT, out.abl);
  CHECK(small.lastInput.valid == 0x0f);
  CHECK(small.inScratch[0][7] == inMark(12, 7));
}

TEST_CASE("io cycle (M4): one buffer for a plan with two streams on is ambiguous: no input is read from it") {
  // Batch B (Codex B gate): two stereo streams, ES-8 in 1 on device input 1 (stream 1), in 2 on input 3 (stream 2).
  Client c(2, 32);
  c.st.plan = planInputs({2, 2}, {true, true}, {{0, 2, -1, -1}});
  REQUIRE(c.st.plan.on);
  REQUIRE(c.st.plan.streamMask == 0b11);
  HalBuffers out({{2, 8}});
  const AudioTimeStamp now = nowTs(), outT = outTs(10.0), inT = inTs(0.0);
  HalBuffers one({{2, 8}});   // which stream is this? Read as "alone", in 2 would read stream 1's channel 1
  for (UInt32 f = 0; f < 8; ++f) { one.set(0, f, 0, 0.5f); one.set(0, f, 1, -0.5f); }
  const IoCycleResult r = c.runDuplex(&now, one.abl, &inT, &outT, out.abl);
  CHECK(r.rendered);
  CHECK(c.lastInput.mapped == 0b11);
  CHECK(c.lastInput.valid == 0);                          // both lost this cycle: their routes fade
  HalBuffers both({{2, 8}, {2, 8}});                      // the HAL's own shape: one buffer per stream
  for (UInt32 f = 0; f < 8; ++f) { both.set(0, f, 0, 0.5f); both.set(1, f, 0, -0.25f); }
  c.runDuplex(&now, both.abl, &inT, &outT, out.abl);
  CHECK(c.lastInput.valid == 0b11);
  CHECK(c.inScratch[0][3] == 0.5f);
  CHECK(c.inScratch[1][3] == -0.25f);
}

TEST_CASE("io cycle (M4): inputs are validated one by one: a bad stream loses only the inputs on it") {
  Client c(2, 32);
  c.st.plan = planInputs({8, 12}, {true, true}, {{0, 12, 1, -1}});   // in 1 and 3 on stream 1, in 2 on stream 2
  REQUIRE(c.st.plan.mapped == 0b111);
  HalBuffers out({{2, 8}});
  const AudioTimeStamp now = nowTs(), outT = outTs(10.0), inT = inTs(0.0);
  HalBuffers in({{8, 8}, {12, 7}});                       // stream 2 one frame short
  for (UInt32 f = 0; f < 8; ++f) { in.set(0, f, 0, 0.1f); in.set(0, f, 1, 0.2f); }
  const IoCycleResult r = c.runDuplex(&now, in.abl, &inT, &outT, out.abl);
  CHECK(r.rendered);
  CHECK_FALSE(r.bad);
  CHECK(c.lastInput.mapped == 0b111);
  CHECK(c.lastInput.valid == 0b101);
  CHECK(c.lastInput.chans[1] == nullptr);
  CHECK(c.inScratch[0][7] == 0.1f);
  CHECK(c.inScratch[2][0] == 0.2f);
  HalBuffers nullFirst({{8, 8, true}, {12, 8}});          // now stream 1's data is missing
  for (UInt32 f = 0; f < 8; ++f) nullFirst.set(1, f, 4, -0.3f);   // device input 13: stream 2, offset 4
  c.runDuplex(&now, nullFirst.abl, &inT, &outT, out.abl);
  CHECK(c.lastInput.valid == 0b010);
  CHECK(c.inScratch[1][4] == -0.3f);
}

TEST_CASE("io cycle (M7): up to kMaxDeviceInputs inputs: an ES-9's 14 jacks on its first 14 channels, a short list unmapped past it") {
  CHECK(InputBlock::kInputs == 24);
  InputChannels ch;
  for (int i = 0; i < 14; ++i) ch[size_t(i)] = i;
  const InputPlan p = planInputs({16}, {true}, ch);
  REQUIRE(p.on);
  CHECK(p.mapped == 0x3fffu);
  REQUIRE(p.loc[13]);
  CHECK(p.loc[13]->offset == 13);
  CHECK_FALSE(p.loc[14]);
  const InputChannels shortList{{12, 13}};
  CHECK(shortList[1] == 13);
  CHECK(shortList[2] == -1);
  CHECK(shortList[23] == -1);
  InputChannels last;
  last[23] = 3;   // input 24 alone
  const InputPlan q = planInputs({8}, {true}, last);
  REQUIRE(q.on);
  CHECK(q.mapped == (1u << 23));
}

TEST_CASE("phase D fixes (T15-1): one input the device cannot carry is left out; the others stay on") {
  // Task 15's review: with 24 inputs one mis-set jack (an ES-6 or interface channel past the device) turned every input
  // off. Now that input alone is skipped, its reason kept; the plan is refused only when no input can be mapped.
  const InputPlan p = planInputs({8}, {true}, {{0, 99}});
  REQUIRE(p.on);
  CHECK(p.mapped == 0b1);
  CHECK(p.loc[0]);
  CHECK_FALSE(p.loc[1]);
  CHECK(p.error.empty());
  CHECK(p.skipped == "ES-8 in 2: device input 100 does not exist");
  const InputPlan f = planInputs({8, 12}, {true, false}, {{0, 12, 1}});   // the second stream is not float32
  REQUIRE(f.on);
  CHECK(f.mapped == 0b101);
  CHECK(f.skipped == "ES-8 in 2: input format is not float32");
  const InputPlan none = planInputs({8}, {true}, {{99, 98}});   // nothing mappable: refused with the first reason
  CHECK_FALSE(none.on);
  CHECK(none.mapped == 0);
  CHECK(none.error == "ES-8 in 1: device input 100 does not exist");
}
