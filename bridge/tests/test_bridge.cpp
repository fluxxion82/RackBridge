// The bridge singleton without hardware: RACKBRIDGE_NO_DEVICE=1 is set before the first Bridge::shared() in this
// binary (every test here goes through noDeviceBridge(); no other test file touches the singleton), and its
// config and lock live in a fresh temporary directory (mkdtemp, unique per run), so these tests never open a
// device and never touch the user's config.
//
// Every case of the suite below shares that one leaked singleton, so they depend on each other's leftovers: each
// case detaches what it attaches and restores the config it changes, and the order in the file is the order
// doctest runs them (the first case is the one that sees the bridge fresh).
#include "doctest/doctest.h"
#include "rackbridge/bridge/bridge.h"
#include <dlfcn.h>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <vector>
using namespace rackbridge;
using namespace rackbridge::bridge;

static Bridge& noDeviceBridge() {
  static const std::filesystem::path dir = [] {
    std::string tmpl = (std::filesystem::temp_directory_path() / "rackbridge-test-bridge.XXXXXX").string();
    REQUIRE(mkdtemp(tmpl.data()) != nullptr);
    return std::filesystem::path(tmpl);
  }();
  // Removed at process exit; the leaked Bridge singleton may still hold the lock file open, which is fine on POSIX.
  static const struct DirCleanup {
    std::filesystem::path p;
    ~DirCleanup() { std::error_code ec; std::filesystem::remove_all(p, ec); }
  } cleanup{dir};
  setenv("RACKBRIDGE_NO_DEVICE", "1", 1);
  setenv("RACKBRIDGE_CONFIG_DIR", dir.c_str(), 1);
  setenv("RACKBRIDGE_LOCK_DIR", dir.c_str(), 1);
  return Bridge::shared();
}

TEST_SUITE_BEGIN("bridge singleton (shared state, order-dependent)");

TEST_CASE("RACKBRIDGE_NO_DEVICE: attach, requestHardware and detach work and no hardware is opened") {
  Bridge& b = noDeviceBridge();
  CHECK(b.devices().empty());   // not even enumerated
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  CHECK(b.status().instances >= 1);
  b.requestHardware(id);
  const BridgeStatus s = b.status();
  CHECK(s.state == ClientState::Error);
  CHECK(s.error == "device disabled by RACKBRIDGE_NO_DEVICE");
  CHECK(s.generation == 0);
  CHECK(s.bufferFrames == 0);
  CHECK(b.epoch().generation == 0);
  CHECK(b.epoch().bufferFrames == 0);
  CHECK_FALSE(b.writeHead().has_value());
  CHECK_FALSE(b.deviceSampleNow().has_value());
  b.detach(id);
  CHECK(b.status().state == ClientState::Error);   // still says why there is no hardware
  b.restart();                                       // stop + start on the configured device: still refused
  CHECK(b.status().error == "device disabled by RACKBRIDGE_NO_DEVICE");
}

TEST_CASE("id 0 is inert everywhere") {
  Bridge& b = noDeviceBridge();
  const int before = b.status().instances;
  b.requestHardware(0);
  b.setSuspended(0, true);
  b.detach(0);
  CHECK(b.status().instances == before);
}

TEST_CASE("ids are unique and never reused across attach and detach") {
  Bridge& b = noDeviceBridge();
  std::set<uint32_t> seen;
  for (int i = 0; i < 100; ++i) {
    const uint32_t id = b.attach();
    REQUIRE(id != 0);
    CHECK(seen.insert(id).second);
    b.detach(id);
    b.detach(id);   // a second detach of the same id is ignored
  }
  // Interleaved: two live at once.
  const uint32_t a = b.attach(), c = b.attach();
  CHECK(a != c);
  CHECK((a & 15u) != (c & 15u));   // different slots
  CHECK(seen.count(a) == 0);
  CHECK(seen.count(c) == 0);
  b.detach(a);
  const uint32_t d = b.attach();   // reuses a's slot, never a's id
  CHECK((d & 15u) == (a & 15u));
  CHECK(d != a);
  b.detach(c);
  b.detach(d);
}

TEST_CASE("sixteen instances at most; the seventeenth gets 0 and a reason") {
  Bridge& b = noDeviceBridge();
  std::vector<uint32_t> ids;
  for (int i = 0; i < Bridge::kMaxInstances; ++i) {
    const uint32_t id = b.attach();
    REQUIRE(id != 0);
    ids.push_back(id);
  }
  CHECK(b.attach() == 0);
  CHECK(b.status().error == "no free instance slot (16 at most)");
  CHECK(b.status().instances == Bridge::kMaxInstances);
  for (uint32_t id : ids) b.detach(id);
  CHECK(b.status().instances == 0);
  const uint32_t id = b.attach();
  CHECK(id != 0);
  CHECK(b.status().error != "no free instance slot (16 at most)");   // a successful attach clears that reason
  b.detach(id);
}

TEST_CASE("detaching while stopped drops what the instance queued") {
  Bridge& b = noDeviceBridge();
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  Command c;
  c.type = CommandType::SetGate;
  REQUIRE(b.renderRing(id).push(c));
  REQUIRE(b.controlRing(id).push(c));
  b.detach(id);
  const uint32_t next = b.attach();
  REQUIRE((next & 15u) == (id & 15u));
  CHECK(b.renderRing(next).empty());
  CHECK(b.controlRing(next).empty());
  b.detach(next);
}

TEST_CASE("status is a copy, and detach releases the instance's claims") {
  Bridge& b = noDeviceBridge();
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  const PortId gate4{PortKind::Es5Gate, 4};
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.claim(gate4, Claim{id, "test", "clock", "clock"}); }) == ClaimResult::Ok);
  BridgeStatus s = b.status();
  s.instances = 99;
  s.error = "scribbled";
  CHECK(b.status().instances != 99);
  CHECK(b.status().error != "scribbled");
  b.detach(id);
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.owner(gate4); }).has_value());
}

TEST_CASE("reservations follow es5Enabled and evictions are reported") {
  Bridge& b = noDeviceBridge();
  const PortId out7{PortKind::Es8Out, 7}, gate1{PortKind::Es5Gate, 1};
  StudioConfig cfg = b.config();
  REQUIRE(cfg.es5Enabled);
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(out7); }) == std::optional<std::string>("ES-5 data"));
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(gate1); }).has_value());

  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  REQUIRE(b.withRegistry([&](PortRegistry& r) { return r.claim(gate1, Claim{id, "Clock 1", "clock", "clock"}); }) == ClaimResult::Ok);
  const uint32_t evictedBefore = b.status().evicted;

  cfg.es5Enabled = false;
  b.setConfig(cfg);
  BridgeStatus s = b.status();
  CHECK(s.evicted == evictedBefore + 1);
  REQUIRE(s.lastEviction.has_value());
  CHECK(s.lastEviction->port == gate1);
  CHECK(s.lastEviction->instanceId == id);
  CHECK(s.lastEviction->label == "Clock 1");
  CHECK(s.lastEviction->reason == "ES-5 disabled");
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(gate1); }) == std::optional<std::string>("ES-5 disabled"));
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(out7); }).has_value());
  CHECK_FALSE(b.config().es5Enabled);
  CHECK(ConfigStore(ConfigStore::defaultDir()).load().es5Enabled == false);   // saved

  cfg.es5Enabled = true;
  b.setConfig(cfg);
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(gate1); }).has_value());
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(out7); }) == std::optional<std::string>("ES-5 data"));
  CHECK(b.status().evicted == evictedBefore + 1);   // nothing was claimed on out 7
  b.detach(id);
}

TEST_CASE("hardware map validation rejects aliases, missing channels and an unmapped ES-5 output") {
  StudioConfig c;
  CHECK(hardwareMapError(c.hardwareMap(), 18).empty());
  CHECK_FALSE(hardwareMapError(c.hardwareMap(), 10).empty());        // default 11..18 on a 10-output device
  c.es8OutDeviceChannels = {{1, 2, 3, 4, 5, 6, 7, 1}};
  CHECK(hardwareMapError(c.hardwareMap(), 18).find("twice") != std::string::npos);
  HardwareMap m;                                                      // nothing mapped
  m.es5Enabled = false;
  CHECK(hardwareMapError(m, 2).empty());
  m.es8OutChannel[0] = 0;
  CHECK(hardwareMapError(m, 2).empty());
  m.es5Enabled = true;                                                // ES-5 data needs ES-8 out 7
  CHECK_FALSE(hardwareMapError(m, 2).empty());
  m.es8OutChannel[6] = 1;
  CHECK(hardwareMapError(m, 2).empty());
  m.es8OutChannel[6] = -5;
  CHECK_FALSE(hardwareMapError(m, 2).empty());
}

TEST_CASE("clock ports must be distinct where flagged; PortId{} is es8.out1, not 'no port'") {
  Command c;
  c.type = CommandType::ClockPorts;
  c.flags = 7;
  c.port = PortId{PortKind::Es5Gate, 1};
  c.port2 = PortId{PortKind::Es5Gate, 2};
  c.port3 = PortId{PortKind::Es5Gate, 3};
  CHECK(clockPortsValid(c));
  c.port2 = c.port;
  CHECK_FALSE(clockPortsValid(c));
  c.flags = 5;                       // run not used: its value does not matter
  CHECK(clockPortsValid(c));
  c.port3 = c.port;
  CHECK_FALSE(clockPortsValid(c));
  Command d;
  d.type = CommandType::ClockPorts;
  d.flags = 3;                       // clock = PortId{} = es8.out1, run = es8.out1 too: an alias
  CHECK_FALSE(clockPortsValid(d));
  d.port2 = PortId{PortKind::Es8Out, 2};
  CHECK(clockPortsValid(d));
  d.port2 = PortId{PortKind::Es8Out, 9};   // not a port
  CHECK_FALSE(clockPortsValid(d));
  d.flags = 0;                       // a release carries no ports
  CHECK(clockPortsValid(d));
  d.flags = 8;                       // unknown bits
  CHECK_FALSE(clockPortsValid(d));
}

TEST_CASE("a failed config save keeps the new settings for the session") {
  Bridge& b = noDeviceBridge();
  const StudioConfig before = b.config();
  const auto dir = ConfigStore::defaultDir();
  const auto file = dir / "config.json";
  std::filesystem::remove(file);
  std::filesystem::create_directories(file / "blocker");   // config.json is a non-empty directory: the rename fails
  StudioConfig c = before;
  c.trimMs = 7.5;
  b.setConfig(c);
  CHECK(b.config().trimMs == 7.5);
  for (const auto& e : std::filesystem::directory_iterator(dir))   // no temporary left behind
    CHECK(e.path().filename().string().rfind("config.json.", 0) != 0);
  std::filesystem::remove_all(file);
  b.setConfig(before);   // restore, and this time it is saved
  CHECK(b.config().trimMs == before.trimMs);
  CHECK(ConfigStore(dir).load().trimMs == before.trimMs);
}

TEST_CASE("the status carries no warning when nothing was stopped") {
  CHECK(noDeviceBridge().status().warning.empty());
}

TEST_CASE("without a device nothing rewinds, and serviceRestart() does nothing") {
  Bridge& b = noDeviceBridge();
  const BridgeStatus s = b.status();
  CHECK_FALSE(s.restartRequested);
  CHECK(s.rewinds == 0);
  const uint32_t gen = b.generation();
  CHECK_FALSE(b.serviceRestart());   // no request: no stop, no start
  CHECK(b.generation() == gen);
  CHECK_FALSE(b.status().restartRequested);
}

// The constructor pins the image that holds the bridge's code (RTLD_NODELETE, never closed), also with
// RACKBRIDGE_NO_DEVICE. Here the bridge is linked statically, so that image is this test executable, which stays
// mapped anyway: the test proves the pin itself works (dladdr found the image, dlopen accepted RTLD_NODELETE, no
// error) and that the image is resident under the recorded path. In the plug-in the path is the bundle's executable,
// and the same calls keep it mapped if the host ever unloads the bundle.
TEST_CASE("the bridge pins its own image for the life of the process") {
  noDeviceBridge();
  const ImagePin& pin = bridgeImagePin();
  CHECK(pin.error.empty());
  REQUIRE(pin.pinned);
  REQUIRE_FALSE(pin.path.empty());
  Dl_info info{};
  REQUIRE(dladdr(reinterpret_cast<const void*>(&bridgeImagePin), &info) != 0);
  CHECK(std::string(info.dli_fname) == pin.path);   // the image of the bridge's code
  void* h = dlopen(pin.path.c_str(), RTLD_NOW | RTLD_NOLOAD);
  CHECK(h != nullptr);                               // still mapped
  if (h) dlclose(h);                                 // balances this probe's reference only; the pin's is never closed
}

TEST_SUITE_END();

TEST_CASE("the trim a start applies: NaN and inf are 0, anything else is clamped to +-kMaxTrimMs") {
  CHECK(startTrimFrames(0.0, 48000.0) == 0);
  CHECK(startTrimFrames(2.0, 48000.0) == 96);
  CHECK(startTrimFrames(-2.0, 44100.0) == -88);
  CHECK(startTrimFrames(std::numeric_limits<double>::quiet_NaN(), 48000.0) == 0);
  CHECK(startTrimFrames(std::numeric_limits<double>::infinity(), 48000.0) == 0);
  CHECK(startTrimFrames(-std::numeric_limits<double>::infinity(), 48000.0) == 0);
  CHECK(startTrimFrames(1000.0, 48000.0) == 2400);     // 50 ms
  CHECK(startTrimFrames(-1000.0, 48000.0) == -2400);
  CHECK(startTrimFrames(StudioConfig::kMaxTrimMs, 44100.0) == 2205);
}

TEST_CASE("status().registryRevision moves when another instance changes its ports without leaving") {
  Bridge& b = noDeviceBridge();
  const PortId gate2{PortKind::Es5Gate, 2}, gate3{PortKind::Es5Gate, 3};
  const uint32_t a = b.attach();
  const uint32_t w = b.attach();
  REQUIRE(a != 0);
  REQUIRE(w != 0);
  REQUIRE(b.withRegistry([&](PortRegistry& r) { return r.claim(gate2, Claim{a, "A", "clock", "clock"}); }) == ClaimResult::Ok);
  // The waiting instance's claim fails; it records the revision its ApplyPorts left behind.
  const uint64_t seen = b.withRegistry([&](PortRegistry& r) {
    CHECK(r.claim(gate2, Claim{w, "W", "clock", "clock"}) == ClaimResult::Taken);
    return r.revision();
  });
  const BridgeStatus before = b.status();
  CHECK(before.registryRevision == seen);
  // The holder moves to another port and stays attached: instances and evictions do not change, the revision does.
  b.withRegistry([&](PortRegistry& r) {
    r.release(gate2, a);
    return r.claim(gate3, Claim{a, "A", "clock", "clock"});
  });
  const BridgeStatus after = b.status();
  CHECK(after.instances == before.instances);
  CHECK(after.evicted == before.evicted);
  CHECK(after.registryRevision != seen);
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.claim(gate2, Claim{w, "W", "clock", "clock"}); }) == ClaimResult::Ok);
  b.detach(w);
  b.detach(a);
}

TEST_CASE("one calibration run per process: the hold, its holder in the status, detach gives it back") {
  Bridge& b = noDeviceBridge();
  const uint32_t a = b.attach();
  const uint32_t c = b.attach();
  REQUIRE(a != 0);
  REQUIRE(c != 0);
  CHECK(b.calibrating() == 0);
  CHECK_FALSE(b.status().calibration);
  REQUIRE(b.tryBeginCalibration(a, 2, "Bass"));
  CHECK(b.calibrating() == a);
  const BridgeStatus s = b.status();
  REQUIRE(s.calibration);
  CHECK(s.calibration->instanceId == a);
  CHECK(s.calibration->voice == 2);
  CHECK(s.calibration->label == "Bass");
  CalibrationHold holder;
  CHECK_FALSE(b.tryBeginCalibration(c, 1, "Lead", &holder));
  CHECK(holder.instanceId == a);
  CHECK(holder.label == "Bass");
  CHECK(b.tryBeginCalibration(a, 3, "Bass"));   // the holder may ask again (another voice of the same instance)
  CHECK(b.status().calibration->voice == 3);
  b.endCalibration(c);                           // not the holder: nothing
  CHECK(b.calibrating() == a);
  b.endCalibration(a);
  CHECK(b.calibrating() == 0);
  CHECK(b.tryBeginCalibration(c, 1, "Lead"));
  b.detach(c);                                   // a closed instance's hold goes with it
  CHECK(b.calibrating() == 0);
  CHECK_FALSE(b.tryBeginCalibration(c, 1, "Lead"));   // detached: no hold
  CHECK_FALSE(b.tryBeginCalibration(0, 1, "x"));
  b.detach(a);
}

TEST_CASE("an abort invalidates the instance's queued calibration levels: the count moves, per instance, never for id 0") {
  // M3 (Codex Phase B interleave, item 1): AbortCalibration calls invalidateCalibrationLevels(id) first; a level main
  // stamped (Command::invalidationStamp) before it no longer matches the count the io thread reads at its pop
  // (IoCore's fake-cycle cases cover the discard); a level stamped after it does.
  Bridge& b = noDeviceBridge();
  const uint32_t a = b.attach();
  const uint32_t c = b.attach();
  REQUIRE(a != 0);
  REQUIRE(c != 0);
  const uint32_t before = b.calibrationInvalidations(a);
  const uint32_t otherBefore = b.calibrationInvalidations(c);
  b.invalidateCalibrationLevels(a);
  CHECK(b.calibrationInvalidations(a) == before + 1);   // a level stamped `before` is now stale
  CHECK(b.calibrationInvalidations(c) == otherBefore);   // another instance's levels are untouched
  CHECK(b.suspensions(a) == 0);                          // the suspension stamp is a separate count
  b.invalidateCalibrationLevels(0);                      // a failed attach: inert
  CHECK(b.calibrationInvalidations(0) == 0);
  b.detach(a);
  CHECK(b.calibrationInvalidations(a) == 0);   // a stale id reads 0
  b.detach(c);
}

TEST_CASE("without a device the input capture lists nothing and refuses to start; the output latency is 0") {
  Bridge& b = noDeviceBridge();
  CHECK(b.inputDevices().empty());
  std::string err;
  CHECK_FALSE(b.inputCapture().start("any", 1, err));
  CHECK(err == "device disabled by RACKBRIDGE_NO_DEVICE");
  CHECK(b.inputCapture().state() == InputCapture::State::Stopped);
  CHECK(b.outputLatencySeconds() == 0.0);
  // Idempotent, and serialised by the lifecycle mutex whatever thread calls it: one stop on another thread races
  // one here (the AUv2's off-main disposal against main; TSan checks the pair).
  std::thread other([&] { b.inputCapture().stop(); });
  b.inputCapture().stop();
  other.join();
  CHECK(b.inputCapture().state() == InputCapture::State::Stopped);
}

TEST_CASE("the output client's invalidation token moves with every teardown, a restart's included") {
  // M3: what the plug-in's Save records at the panel's open and compares at its commit point (the ordering inside a
  // teardown is test_coreaudio_client's case).
  Bridge& b = noDeviceBridge();
  const uint32_t atOpen = b.clientInvalidations();
  b.restart();                                      // a stop (the client's teardown) and a refused start
  CHECK(b.clientInvalidations() != atOpen);         // a commit compared after it refuses
}
