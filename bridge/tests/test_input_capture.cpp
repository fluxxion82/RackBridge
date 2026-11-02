// InputCapture's pure parts: channel location, the stream-usage builder for both scopes and its read-back check,
// the buffer-list tap, and CaptureCore (the proc's body) with hand-built buffer lists. No device is opened: the only
// InputCapture here is disabled, as RACKBRIDGE_NO_DEVICE makes it.
#include "doctest/doctest.h"
#include "rackbridge/bridge/input_capture.h"
#include <atomic>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>
using namespace rackbridge::bridge;

namespace {
// An AudioBufferList with one buffer per entry of `channels`, `frames` frames each; buffer b, channel c, frame f
// holds value(b, c, f).
struct List {
  std::vector<std::max_align_t> raw;
  std::vector<std::vector<float>> data;
  AudioBufferList* get() { return reinterpret_cast<AudioBufferList*>(raw.data()); }
  template <typename F>
  List(const std::vector<uint32_t>& channels, size_t frames, F value) {
    const size_t bytes = offsetof(AudioBufferList, mBuffers) + channels.size() * sizeof(AudioBuffer);
    raw.assign((bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t), std::max_align_t{});
    get()->mNumberBuffers = UInt32(channels.size());
    for (size_t b = 0; b < channels.size(); ++b) {
      data.emplace_back(frames * channels[b]);
      for (size_t f = 0; f < frames; ++f)
        for (uint32_t c = 0; c < channels[b]; ++c) data[b][f * channels[b] + c] = value(b, c, f);
      AudioBuffer& ab = get()->mBuffers[b];
      ab.mNumberChannels = channels[b];
      ab.mDataByteSize = UInt32(data[b].size() * sizeof(float));
      ab.mData = data[b].data();
    }
  }
};
const std::vector<uint32_t> kThreeStreams{2, 8, 8};   // a device with three input streams: 18 channels
// The Clarett 8Pre Thunderbolt as CoreAudio lists its inputs (measured 2026-10-29): one interleaved stream of 20
// channels, 1-8 "Input n", 9-10 S/PDIF, 11-12 "Loop 1/2", 13-20 "ADAT 1-8". ES-8 in 1 over ADAT is channel 13.
const std::vector<uint32_t> kClarett{20};
constexpr uint32_t kAdat1 = 13;
}  // namespace

TEST_CASE("input capture: a device channel is located in its stream") {
  auto at = [](uint32_t ch) { return locateInputChannel(kThreeStreams, ch); };
  REQUIRE(at(1));
  CHECK(at(1)->stream == 0);
  CHECK(at(1)->offset == 0);
  REQUIRE(at(3));
  CHECK(at(3)->stream == 1);
  CHECK(at(3)->offset == 0);
  CHECK(at(3)->firstChannel == 2);
  REQUIRE(at(18));
  CHECK(at(18)->stream == 2);
  CHECK(at(18)->offset == 7);
  CHECK(at(18)->streamChannels == 8);
  CHECK(at(18)->firstChannel == 10);
  CHECK_FALSE(at(0));
  CHECK_FALSE(at(19));
  CHECK_FALSE(locateInputChannel({}, 1));
  // One interleaved stream (the Clarett): every channel is in stream 0, at its own offset.
  const auto adat1 = locateInputChannel(kClarett, kAdat1);
  REQUIRE(adat1);
  CHECK(adat1->stream == 0);
  CHECK(adat1->offset == 12);
  CHECK(adat1->streamChannels == 20);
  CHECK(adat1->firstChannel == 0);
  REQUIRE(locateInputChannel(kClarett, 20));
  CHECK(locateInputChannel(kClarett, 20)->offset == 19);
  CHECK_FALSE(locateInputChannel(kClarett, 21));
}

TEST_CASE("input capture: stream usage turns on only the channel's input stream and every output stream off") {
  void* proc = reinterpret_cast<void*>(0x1234);
  CaptureStreamUsage u = inputStreamUsage(proc, 3, 2, 1);
  CHECK(u.input.get()->mIOProc == proc);
  CHECK(u.input.get()->mNumberStreams == 3);
  CHECK(u.input.size == offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + 3 * sizeof(UInt32));
  CHECK(u.input.get()->mStreamIsOn[0] == 0);
  CHECK(u.input.get()->mStreamIsOn[1] == 1);
  CHECK(u.input.get()->mStreamIsOn[2] == 0);
  CHECK(u.output.get()->mIOProc == proc);
  CHECK(u.output.get()->mNumberStreams == 2);
  CHECK(u.output.size == offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + 2 * sizeof(UInt32));
  CHECK(u.output.get()->mStreamIsOn[0] == 0);
  CHECK(u.output.get()->mStreamIsOn[1] == 0);
  CHECK(inputStreamUsage(proc, 1, 0, 0).output.get()->mNumberStreams == 0);   // an input-only device
  CHECK(inputStreamUsage(proc, 2, 1, 5).input.get()->mStreamIsOn[1] == 0);    // out of range: nothing on

  // The read-back check: the same flags pass; a flag the HAL did not take, another count or a short read fail.
  StreamUsage back = streamUsage(proc, 3, 1);
  CHECK(streamUsageMatches(u.input, back.get(), back.size));
  back.get()->mStreamIsOn[1] = 0;
  CHECK_FALSE(streamUsageMatches(u.input, back.get(), back.size));
  StreamUsage two = streamUsage(proc, 2, 1);
  CHECK_FALSE(streamUsageMatches(u.input, two.get(), two.size));
  StreamUsage same = streamUsage(proc, 3, 1);
  CHECK_FALSE(streamUsageMatches(u.input, same.get(), 4));
  CHECK_FALSE(streamUsageMatches(u.input, nullptr, same.size));
}

TEST_CASE("input capture: the duplex usage turns on exactly the masked input streams; none past the 64th") {
  void* proc = reinterpret_cast<void*>(0x5678);
  StreamUsage u = streamUsageMask(proc, 3, 0b101);
  CHECK(u.get()->mIOProc == proc);
  CHECK(u.get()->mNumberStreams == 3);
  CHECK(u.size == offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + 3 * sizeof(UInt32));
  CHECK(u.get()->mStreamIsOn[0] == 1);
  CHECK(u.get()->mStreamIsOn[1] == 0);
  CHECK(u.get()->mStreamIsOn[2] == 1);
  CHECK(streamUsageMask(proc, 2, 0b100).get()->mStreamIsOn[1] == 0);   // a bit past the stream count is ignored
  StreamUsage wide = streamUsageMask(proc, 70, ~uint64_t(0));
  CHECK(wide.get()->mStreamIsOn[63] == 1);
  for (uint32_t k = 64; k < 70; ++k) CHECK(wide.get()->mStreamIsOn[k] == 0);
  CHECK(streamUsageMask(proc, 0, 1).get()->mNumberStreams == 0);
  StreamUsage back = streamUsageMask(proc, 3, 0b101);
  CHECK(streamUsageMatches(u, back.get(), back.size));
}

TEST_CASE("input capture: the tap follows the buffer list's shape") {
  const InputChannelLocation ch12 = *locateInputChannel(kThreeStreams, 12);   // stream 2, offset 1
  const auto zero = [](size_t, uint32_t, size_t) { return 0.f; };
  List perStream(kThreeStreams, 4, zero);
  auto t = resolveTap(*perStream.get(), 3, 18, ch12);
  REQUIRE(t);
  CHECK(t->buffer == 2);
  CHECK(t->offset == 1);
  List perChannel(std::vector<uint32_t>(18, 1), 4, zero);
  t = resolveTap(*perChannel.get(), 3, 18, ch12);
  REQUIRE(t);
  CHECK(t->buffer == 11);
  CHECK(t->offset == 0);
  List enabledOnly({8}, 4, zero);
  t = resolveTap(*enabledOnly.get(), 3, 18, ch12);
  REQUIRE(t);
  CHECK(t->buffer == 0);
  CHECK(t->offset == 1);
  List odd({2, 16}, 4, zero);
  CHECK_FALSE(resolveTap(*odd.get(), 3, 18, ch12));
  List wrongWidth({2, 8, 4}, 4, zero);
  CHECK_FALSE(resolveTap(*wrongWidth.get(), 3, 18, ch12));
  // The Clarett's one interleaved stream: buffer 0 at the channel's offset; in the per-channel layout (twenty mono
  // buffers) the channel's own buffer; a single stream of another width is no tap.
  const InputChannelLocation adat1 = *locateInputChannel(kClarett, kAdat1);
  List interleaved(kClarett, 4, zero);
  t = resolveTap(*interleaved.get(), 1, 20, adat1);
  REQUIRE(t);
  CHECK(t->buffer == 0);
  CHECK(t->offset == 12);
  List mono(std::vector<uint32_t>(20, 1), 4, zero);
  t = resolveTap(*mono.get(), 1, 20, adat1);
  REQUIRE(t);
  CHECK(t->buffer == 12);
  CHECK(t->offset == 0);
  List narrow({8}, 4, zero);
  CHECK_FALSE(resolveTap(*narrow.get(), 1, 20, adat1));
}

TEST_CASE("capture core: the chosen channel of one interleaved stream reaches the ring in order; every channel is metered") {
  // The Clarett's layout: one stream of 20 interleaved channels, ES-8 in 1 over ADAT on channel 13.
  auto core = std::make_unique<CaptureCore>();
  CHECK(core->takePeaks().empty());
  core->configure(*locateInputChannel(kClarett, kAdat1), 1, 20);
  List cycle(kClarett, 512, [](size_t, uint32_t c, size_t f) { return float(c) * 0.01f + float(f) * 1e-5f; });
  core->process(cycle.get());
  CHECK(core->written() == 512);
  CHECK(core->overruns() == 0);
  CHECK(core->badCycles() == 0);
  std::vector<float> got(600);
  REQUIRE(core->pop(got.data(), got.size()) == 512);
  CHECK(core->read() == 512);
  CHECK(got[0] == doctest::Approx(0.12f));   // channel 13: offset 12 of every frame
  CHECK(got[511] == doctest::Approx(0.12f + 511e-5f));
  const std::vector<float> peaks = core->takePeaks();
  REQUIRE(peaks.size() == 20);
  for (int c = 0; c < 20; ++c) {   // the one stream is on: all twenty are metered, Loop 1/2 included
    CAPTURE(c);
    CHECK(peaks[size_t(c)] == doctest::Approx(0.01f * float(c) + 511e-5f));
  }
  CHECK(core->takePeaks()[12] == 0.f);   // taken: back to 0 until the next cycle
}

TEST_CASE("capture core: with one buffer per stream, the chosen channel reaches the ring; only its stream is metered") {
  auto core = std::make_unique<CaptureCore>();
  CHECK(core->takePeaks().empty());
  core->configure(*locateInputChannel(kThreeStreams, 12), 3, 18);
  List cycle(kThreeStreams, 512, [](size_t b, uint32_t c, size_t f) { return float(b * 0.1 + c * 0.01) + float(f) * 1e-5f; });
  core->process(cycle.get());
  CHECK(core->written() == 512);
  CHECK(core->overruns() == 0);
  CHECK(core->badCycles() == 0);
  std::vector<float> got(600);
  REQUIRE(core->pop(got.data(), got.size()) == 512);
  CHECK(core->read() == 512);
  CHECK(got[0] == doctest::Approx(0.21f));
  CHECK(got[511] == doctest::Approx(0.21f + 511e-5f));
  const std::vector<float> peaks = core->takePeaks();
  REQUIRE(peaks.size() == 18);
  CHECK(peaks[0] == -1.f);   // stream 0 is off: not metered
  CHECK(peaks[9] == -1.f);
  CHECK(peaks[10] == doctest::Approx(0.2f + 511e-5f));
  CHECK(peaks[17] == doctest::Approx(0.27f + 511e-5f));
  CHECK(core->takePeaks()[10] == 0.f);   // taken: back to 0 until the next cycle
}

TEST_CASE("capture core: in the per-channel layout every channel of the enabled stream is metered from its own buffer") {
  auto core = std::make_unique<CaptureCore>();
  core->configure(*locateInputChannel(kThreeStreams, 12), 3, 18);   // stream 2: device channels 11-18, buffers 10-17
  List perChannel(std::vector<uint32_t>(18, 1), 256, [](size_t b, uint32_t, size_t f) { return float(b) * 0.01f + float(f) * 1e-5f; });
  core->process(perChannel.get());
  std::vector<float> got(256);
  REQUIRE(core->pop(got.data(), got.size()) == 256);
  CHECK(got[0] == doctest::Approx(0.11f));   // channel 12 is buffer 11
  const std::vector<float> peaks = core->takePeaks();
  REQUIRE(peaks.size() == 18);
  CHECK(peaks[9] == -1.f);                   // stream 1: off, not metered
  for (int c = 10; c < 18; ++c) {
    CAPTURE(c);
    CHECK(peaks[size_t(c)] == doctest::Approx(0.01f * float(c) + 255e-5f));
  }
}

TEST_CASE("capture core: a full ring drops whole cycles and counts them; a list with no usable buffer is a bad cycle") {
  auto core = std::make_unique<CaptureCore>();
  core->configure(*locateInputChannel(kClarett, kAdat1), 1, 20);
  List cycle(kClarett, 512, [](size_t, uint32_t, size_t f) { return float(f); });
  const int fits = int(CaptureCore::kRingSize - 1) / 512;   // 511 whole cycles
  for (int i = 0; i < fits; ++i) core->process(cycle.get());
  CHECK(core->written() == uint64_t(fits) * 512);
  CHECK(core->overruns() == 0);
  core->process(cycle.get());
  CHECK(core->overruns() == 1);
  CHECK(core->written() == uint64_t(fits) * 512);   // nothing of the dropped cycle was pushed
  std::vector<float> sink(4096);
  while (core->pop(sink.data(), sink.size()) > 0) {}
  core->process(cycle.get());
  CHECK(core->written() == uint64_t(fits + 1) * 512);

  List odd({2, 16}, 512, [](size_t, uint32_t, size_t) { return 0.f; });
  core->process(odd.get());
  core->process(nullptr);
  cycle.get()->mBuffers[0].mData = nullptr;
  core->process(cycle.get());
  CHECK(core->badCycles() == 3);
  core->reset();
  core->process(cycle.get());
  CHECK(core->badCycles() == 4);
  CHECK(core->takePeaks().empty());
}

TEST_CASE("capture core: takePeaks on main while a stop off main resets the core (the AUv2's disposal)") {
  // The header lets stop() (so reset()) run off main while main takes the peaks: the meter count is shared state.
  // Under TSan a plain count is a reported race; here every result is empty or one whole layout.
  auto core = std::make_unique<CaptureCore>();
  const InputChannelLocation loc = *locateInputChannel(kClarett, kAdat1);
  std::atomic<bool> done{false};
  std::thread other([&] {
    for (int i = 0; i < 2000; ++i) {
      core->configure(loc, 1, 20);
      core->reset();
    }
    done.store(true);
  });
  size_t taken = 0;
  while (!done.load()) {
    const std::vector<float> peaks = core->takePeaks();
    CHECK((peaks.empty() || peaks.size() == 20));
    ++taken;
  }
  other.join();
  CHECK(taken > 0);
  CHECK(core->takePeaks().empty());
}

TEST_CASE("input capture: disabled (RACKBRIDGE_NO_DEVICE), it lists nothing and starts nothing") {
  auto cap = std::make_unique<InputCapture>(true);
  CHECK(cap->inputs().empty());
  std::string err;
  CHECK_FALSE(cap->start("any", 1, err));
  CHECK(err == "device disabled by RACKBRIDGE_NO_DEVICE");
  CHECK(cap->state() == InputCapture::State::Stopped);
  CHECK(cap->sampleRate() == 0.0);
  CHECK(cap->channel() == 0);
  CHECK(cap->deviceUid().empty());
  CHECK(cap->origin() == 0);
  CHECK(cap->core().takePeaks().empty());
  float x;
  CHECK(cap->core().pop(&x, 1) == 0);
  cap->stop();
  cap->stop();
  CHECK(cap->state() == InputCapture::State::Stopped);
}
