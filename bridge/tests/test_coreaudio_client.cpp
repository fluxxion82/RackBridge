#include "doctest/doctest.h"
#include "rackbridge/bridge/coreaudio_client.h"
using namespace rackbridge::bridge;

TEST_CASE("device enumeration lists at least one output device with channel names") {
  const auto devs = listOutputDevices();
  REQUIRE_FALSE(devs.empty());
  for (const auto& d : devs) {
    CHECK(d.id != kAudioObjectUnknown);
    CHECK_FALSE(d.name.empty());
    CHECK(d.outputChannels > 0);
    CHECK(d.channelNames.size() == d.outputChannels);
    for (const auto& n : d.channelNames) CHECK_FALSE(n.empty());
  }
}

TEST_CASE("finding by substring is case-insensitive and reports absence") {
  const auto devs = listOutputDevices();
  REQUIRE_FALSE(devs.empty());
  const std::string prefix = devs.front().name.substr(0, 3);
  std::string upper = prefix, lower = prefix;
  for (auto& ch : upper) ch = char(std::toupper(static_cast<unsigned char>(ch)));
  for (auto& ch : lower) ch = char(std::tolower(static_cast<unsigned char>(ch)));
  CHECK(findDevice(devs, prefix).has_value());
  CHECK(findDevice(devs, upper).has_value());
  CHECK(findDevice(devs, lower).has_value());
  CHECK_FALSE(findDevice(devs, "no such device zzz").has_value());
  CHECK_FALSE(findDevice({}, "anything").has_value());
}

TEST_CASE("a client that was never started reports Stopped, no valid timing, and stop() is harmless") {
  CoreAudioClient c;
  CHECK(c.state() == ClientState::Stopped);
  CHECK_FALSE(c.deviceSampleNow().has_value());
  TimingSnapshot s;
  REQUIRE(c.tryTiming(s));
  CHECK_FALSE(s.valid);
  c.stop();
  c.stop();
  CHECK(c.state() == ClientState::Stopped);
  CHECK(c.generation() == 2);   // every stop() invalidates: a restart always starts a new generation
  CHECK(c.cycles() == 0);
  CHECK(c.badCycles() == 0);
  CHECK(c.overloads() == 0);
  CHECK(c.lastError().empty());
}

TEST_CASE("start on a device that does not exist fails cleanly and leaves nothing behind") {
  CoreAudioClient c;
  std::string error;
  const AudioDeviceID bogus = 0x7ffffff0;
  CHECK_FALSE(c.start(bogus, [](const CycleInfo&, float* const*, int) {}, error));
  CHECK_FALSE(error.empty());
  CHECK(c.state() == ClientState::Error);
  CHECK(c.lastError() == error);
  CHECK_FALSE(c.deviceSampleNow().has_value());
  CHECK(c.cycles() == 0);
  const uint32_t g = c.generation();
  c.stop();
  CHECK(c.state() == ClientState::Stopped);
  CHECK(c.generation() == g + 1);
}

TEST_CASE("start without a render callback is refused before touching the device") {
  CoreAudioClient c;
  std::string error;
  CHECK_FALSE(c.start(kAudioObjectUnknown, RenderFn{}, error));
  CHECK_FALSE(error.empty());
  CHECK(c.state() == ClientState::Error);
}

TEST_CASE("destroying a client in any non-running state is safe") {
  { CoreAudioClient c; }
  { CoreAudioClient c; c.stop(); }
  { CoreAudioClient c; std::string e; c.start(0x7ffffff0, [](const CycleInfo&, float* const*, int) {}, e); }
}
