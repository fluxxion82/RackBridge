#include "doctest/doctest.h"
#include "rackbridge/bridge/coreaudio_client.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <thread>
using namespace rackbridge::bridge;

TEST_CASE("device enumeration lists output devices with channel names") {
  const auto devs = listOutputDevices();
  if (devs.empty()) { MESSAGE("skipped: no output devices (headless machine)"); return; }
  for (const auto& d : devs) {
    CHECK(d.id != kAudioObjectUnknown);
    CHECK_FALSE(d.name.empty());
    CHECK(d.outputChannels > 0);
    CHECK(d.channelNames.size() == d.outputChannels);
    for (const auto& n : d.channelNames) CHECK_FALSE(n.empty());
  }
}

TEST_CASE("finding by substring is case-insensitive and reports absence") {
  CHECK_FALSE(findDevice({}, "anything").has_value());
  const auto devs = listOutputDevices();
  if (devs.empty()) { MESSAGE("skipped: no output devices (headless machine)"); return; }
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

TEST_CASE("an exact name beats an earlier substring match") {
  DeviceInfo usb, plain, other;
  usb.id = 11;
  usb.name = "X USB";
  plain.id = 12;
  plain.name = "X";
  other.id = 13;
  other.name = "Y";
  const std::vector<DeviceInfo> devs{usb, plain, other};
  REQUIRE(findDevice(devs, "X").has_value());
  CHECK(findDevice(devs, "X")->id == 12);        // exact, although "X USB" comes first
  CHECK(findDevice(devs, "x")->id == 12);        // exact ignores case too
  CHECK(findDevice(devs, "X USB")->id == 11);
  CHECK(findDevice(devs, "usb")->id == 11);      // no exact match: first substring
  const std::vector<DeviceInfo> reversed{plain, usb};
  CHECK(findDevice(reversed, "X")->id == 12);
  CHECK(findDevice(reversed, "X US")->id == 11);
  CHECK_FALSE(findDevice(devs, "Z").has_value());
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
  c.resetCounters();
  CHECK(c.cycles() == 0);
  CHECK(c.badCycles() == 0);
  CHECK(c.overloads() == 0);
  CHECK(c.lastError().empty());
}

TEST_CASE("a teardown moves invalidations() before it stops anything; generation() only at its end") {
  // M3 (Codex round 4): the plug-in's Save compares invalidations() at its commit point, so a teardown still in
  // progress (the control queue blocked in AudioDeviceStop at a device loss) already refuses a commit that reads it,
  // while generation() still reads as when the panel opened.
  CoreAudioClient c;
  const uint32_t token = c.invalidations();
  const uint32_t gen = c.generation();
  bool refused = false;
  bool generationStill = false;
  c.onTeardownBegin = [&] {                    // the teardown in progress
    refused = c.invalidations() != token;      // the commit point's comparison
    generationStill = c.generation() == gen;   // a generation comparison alone would still pass
  };
  c.stop();
  c.onTeardownBegin = nullptr;                 // the destructor's stop() runs it again, after these locals are gone
  CHECK(refused);
  CHECK(generationStill);
  CHECK(c.invalidations() == token + 1);
  CHECK(c.generation() == gen + 1);
}

TEST_CASE("start on a device that does not exist fails cleanly and leaves nothing behind") {
  CoreAudioClient c;
  std::string error;
  const AudioDeviceID bogus = 0x7ffffff0;
  CHECK_FALSE(c.start(bogus, [](const CycleInfo&, const InputBlock&, float* const*, int) {}, error));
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

TEST_CASE("M4: a failed start asked for inputs leaves them off and says nothing about inputs") {
  CoreAudioClient c;
  std::string error;
  InputRequest in;
  in.on = true;
  in.channels = {{12, 13, 14, 15}};
  CHECK_FALSE(c.start(0x7ffffff0, [](const CycleInfo&, const InputBlock&, float* const*, int) {}, error, in));
  CHECK_FALSE(c.inputsOn());
  CHECK(c.inputError().empty());   // the start failed before step 7: the device's error says why
  CHECK(c.lastError() == error);
}

TEST_CASE("M4: step 7's input decision: output-only unless asked, planned and the usage write taken") {
  // The Clarett's input scope: one float32 stream of 20 channels; ES-8 in 1..4 on 13..16.
  const std::vector<uint32_t> perStream{20};
  const std::vector<bool> isFloat{true};
  InputRequest on;
  on.on = true;
  on.channels = {{12, 13, 14, 15}};
  std::vector<uint64_t> writes;
  auto ok = [&](uint64_t mask) { writes.push_back(mask); return OSStatus(noErr); };
  SUBCASE("not asked: every input stream off, no write, no error") {
    const InputSetup s = setupInputs(InputRequest{}, 1, perStream, isFloat, ok);
    CHECK(s.allOff);
    CHECK_FALSE(s.plan.on);
    CHECK(s.error.empty());
    CHECK(writes.empty());
  }
  SUBCASE("asked and planned: only the planned streams on") {
    const InputSetup s = setupInputs(on, 1, perStream, isFloat, ok);
    CHECK_FALSE(s.allOff);
    REQUIRE(s.plan.on);
    CHECK(s.plan.mapped == 0x0f);
    CHECK(s.error.empty());
    REQUIRE(writes.size() == 1);
    CHECK(writes[0] == 1);
  }
  SUBCASE("no input stream: nothing to switch off; asked, it says why") {
    const InputSetup quiet = setupInputs(InputRequest{}, 0, {}, {}, ok);
    CHECK_FALSE(quiet.allOff);
    CHECK(quiet.error.empty());
    const InputSetup s = setupInputs(on, 0, {}, {}, ok);
    CHECK_FALSE(s.allOff);
    CHECK_FALSE(s.plan.on);
    CHECK(s.error == "the device has no input streams");
    CHECK(writes.empty());
  }
  SUBCASE("a refused plan: output-only, with the plan's reason") {
    const InputSetup s = setupInputs(on, 1, {8}, isFloat, ok);
    CHECK(s.allOff);
    CHECK_FALSE(s.plan.on);
    CHECK(s.error == "ES-8 in 1: device input 13 does not exist");
    CHECK(writes.empty());
  }
  SUBCASE("a stream configuration that disagrees with the stream list") {
    const InputSetup s = setupInputs(on, 2, perStream, {true, true}, ok);
    CHECK(s.allOff);
    CHECK_FALSE(s.plan.on);
    CHECK(s.error == "the input streams do not match the stream configuration");
    CHECK(writes.empty());
  }
  SUBCASE("a usage write the HAL refuses: output-only, with its status") {
    const InputSetup s = setupInputs(on, 1, perStream, isFloat, [&](uint64_t m) { writes.push_back(m); return OSStatus(kAudioHardwareUnspecifiedError); });
    CHECK(s.allOff);
    CHECK_FALSE(s.plan.on);
    CHECK(s.error.rfind("could not switch the input streams on", 0) == 0);
    CHECK(writes.size() == 1);
  }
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
  { CoreAudioClient c; std::string e; c.start(0x7ffffff0, [](const CycleInfo&, const InputBlock&, float* const*, int) {}, e); }
}

namespace {
std::optional<AudioDeviceID> builtInOutput() {
  for (const auto& d : listOutputDevices()) {
    const AudioObjectPropertyAddress a{kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 transport = 0, size = sizeof transport;
    if (AudioObjectGetPropertyData(d.id, &a, 0, nullptr, &size, &transport) == noErr && transport == kAudioDeviceTransportTypeBuiltIn)
      return d.id;
  }
  return std::nullopt;
}
void silent(const CycleInfo& c, const InputBlock&, float* const* chans, int n) {
  for (int ch = 0; ch < n; ++ch) std::fill(chans[ch], chans[ch] + c.frames, 0.f);
}
// Waits until the cycle counter exceeds `before` and a valid snapshot is published; true on success (snapshot in `out`).
bool waitForValidSnapshot(const CoreAudioClient& c, uint64_t before, TimingSnapshot& out, std::chrono::milliseconds limit) {
  const auto until = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < until) {
    if (c.cycles() > before && c.tryTiming(out) && out.valid) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return false;
}
}  // namespace

TEST_CASE("hardware: the client runs on the built-in output (RACKBRIDGE_HW_TESTS=1)") {
  const char* env = std::getenv("RACKBRIDGE_HW_TESTS");
  if (!env || std::string(env) != "1") { MESSAGE("skipped: set RACKBRIDGE_HW_TESTS=1 to run against the built-in output"); return; }
  const auto dev = builtInOutput();
  REQUIRE_MESSAGE(dev.has_value(), "no built-in output device");
  auto c = std::make_unique<CoreAudioClient>();
  std::string error;
  REQUIRE_MESSAGE(c->start(*dev, silent, error), error);
  CHECK(c->state() == ClientState::Running);
  TimingSnapshot s;
  REQUIRE(waitForValidSnapshot(*c, 0, s, std::chrono::milliseconds(1000)));
  CHECK(s.generation == c->generation());

  int64_t prev = 0;
  for (int i = 0; i < 10; ++i) {
    const auto now = c->deviceSampleNow();
    REQUIRE(now.has_value());
    if (i > 0) CHECK(*now >= prev);
    prev = *now;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  const std::string errBefore = c->lastError();
  std::string error2;
  CHECK_FALSE(c->start(*dev, silent, error2));
  CHECK(error2 == "already running");
  CHECK(c->lastError() == errBefore);
  CHECK(c->state() == ClientState::Running);

  const uint32_t g = c->generation();
  c->stop();
  CHECK(c->state() == ClientState::Stopped);
  CHECK(c->generation() == g + 1);
  REQUIRE(c->tryTiming(s));
  CHECK_FALSE(s.valid);
  CHECK(s.generation == c->generation());
  CHECK_FALSE(c->deviceSampleNow().has_value());

  const uint64_t cyclesBefore = c->cycles();   // cumulative across restarts
  REQUIRE_MESSAGE(c->start(*dev, silent, error), error);
  REQUIRE(waitForValidSnapshot(*c, cyclesBefore, s, std::chrono::milliseconds(1000)));
  CHECK(s.generation == c->generation());
  c.reset();   // destroying a running client stops it and cuts its listeners off
  CHECK(c == nullptr);
}
