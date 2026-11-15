// The bridge singleton without hardware: RACKBRIDGE_NO_DEVICE=1 is set before the first Bridge::shared() in this
// binary (every test here goes through noDeviceBridge(); no other test file touches the singleton), and its
// config and lock live in a fresh temporary directory (mkdtemp, unique per run), so these tests never open a
// device and never touch the user's config.
//
// Every case of the suite below shares that one leaked singleton, so they depend on each other's leftovers: each
// case detaches what it attaches and restores the config it changes, and the order in the file is the order
// doctest runs them (the first case is the one that sees the bridge fresh).
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "rackbridge/bridge/bridge.h"
#include "test_scale.h"
#include "rackbridge/bridge/input_trimmer.h"
#include "rackbridge/studio_apply.h"
#include <dlfcn.h>
#include <sys/stat.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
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
  Bridge& b = Bridge::shared();
  // Phase G: a new config directory starts with an empty setup (firstRunConfig). These tests were written against v0.1's
  // studio (an ES-8 behind the Clarett with an ES-5), which the v2 defaults still migrate to: it is put in place once,
  // and saved, as the first load used to write it.
  static const bool seeded = b.setConfig(StudioConfig{}).empty();
  REQUIRE(seeded);
  return b;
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
  const PortId gate4{V01Port::Es5Gate, 4};
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.claim(gate4, Claim{id, "test", "clock", "clock"}); }) == ClaimResult::Ok);
  BridgeStatus s = b.status();
  s.instances = 99;
  s.error = "scribbled";
  CHECK(b.status().instances != 99);
  CHECK(b.status().error != "scribbled");
  b.detach(id);
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.owner(gate4); }).has_value());
}

TEST_CASE("reservations follow the studio's ES-5 and evictions are reported (M7: the gates of an absent ES-5 do not exist)") {
  Bridge& b = noDeviceBridge();
  const PortId out7{V01Port::Es8Out, 7}, gate1{V01Port::Es5Gate, 1};
  StudioConfig cfg = b.config();
  REQUIRE(cfg.es5Enabled);
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(out7); }) == std::optional<std::string>("ES-5 data"));
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(gate1); }).has_value());
  const uint32_t epoch = b.studioEpoch();

  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  REQUIRE(b.withRegistry([&](PortRegistry& r) { return r.claim(gate1, Claim{id, "Clock 1", "clock", "clock"}); }) == ClaimResult::Ok);
  const PortId out2{V01Port::Es8Out, 2};
  REQUIRE(b.withRegistry([&](PortRegistry& r) { return r.claim(out2, Claim{id, "Clock 1", "clock", "run"}); }) == ClaimResult::Ok);
  const uint32_t evictedBefore = b.status().evicted;

  cfg.es5Enabled = false;   // the migrated studio loses module es5: its gates are no longer ports
  b.setConfig(cfg);
  BridgeStatus s = b.status();
  CHECK(b.studioEpoch() == epoch + 1);
  CHECK(s.evicted == evictedBefore);   // a port that is gone is not an eviction: the instance shows its name unresolved
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.size(); }) == 8);
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.owner(gate1); }).has_value());
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.owner(out2); })->signal == "run");   // re-taken by name
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(out7); }).has_value());
  CHECK_FALSE(b.config().es5Enabled);
  CHECK(ConfigStore(ConfigStore::defaultDir()).load().es5Enabled == false);   // saved

  REQUIRE(b.withRegistry([&](PortRegistry& r) { return r.claim(out7, Claim{id, "Clock 1", "clock", "reset"}); }) == ClaimResult::Ok);
  cfg.es5Enabled = true;
  b.setConfig(cfg);
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.size(); }) == 16);
  CHECK_FALSE(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(gate1); }).has_value());
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.reservedReason(out7); }) == std::optional<std::string>("ES-5 data"));
  s = b.status();
  CHECK(s.evicted == evictedBefore + 1);   // out 7 was held: the ES-5's data took it
  REQUIRE(s.lastEviction.has_value());
  CHECK(s.lastEviction->port == out7);
  CHECK(s.lastEviction->portName == "es8.out7");
  CHECK(s.lastEviction->instanceId == id);
  CHECK(s.lastEviction->label == "Clock 1");
  CHECK(s.lastEviction->reason == "ES-5 data");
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

// ---- review fix batch A ---------------------------------------------------------------------------------------------

TEST_CASE("M7 review fixes: the studio device by UID, else by the name rule (Decision 18; Opus Tasks 7-9 #3)") {
  auto info = [](const char* uid, const char* name) {
    DeviceInfo d;
    d.uid = uid;
    d.name = name;
    return d;
  };
  const std::vector<DeviceInfo> devs{info("CL-UID", "Clarett 8Pre"), info("ES8-UID", "ES-8"), info("AGG-UID", "ES-8 + Clarett")};
  StudioDeviceLookup r = resolveStudioDevice(devs, StudioDevice{"dev1", "ES8-UID", "ES-8"});
  REQUIRE(r.device);
  CHECK(r.device->uid == "ES8-UID");
  r = resolveStudioDevice(devs, StudioDevice{"dev1", "OLD-UID", "ES-8"});   // known and absent: never another "ES-8"
  CHECK_FALSE(r.device);
  CHECK(r.error == "'ES-8' is not connected");
  r = resolveStudioDevice(devs, StudioDevice{"dev1", "", "es-8"});          // exact (case-insensitive) beats the substring
  REQUIRE(r.device);
  CHECK(r.device->uid == "ES8-UID");
  r = resolveStudioDevice(devs, StudioDevice{"dev1", "", "8pre"});          // the substring rule, one match
  REQUIRE(r.device);
  CHECK(r.device->uid == "CL-UID");
  r = resolveStudioDevice(devs, StudioDevice{"dev1", "", "clarett"});       // two matches: not found
  CHECK_FALSE(r.device);
  CHECK(r.error == "device 'clarett' not found");
  r = resolveStudioDevice(devs, StudioDevice{"dev1", "", "MOTU"});
  CHECK(r.error == "device 'MOTU' not found");
}

TEST_CASE("M7 review fixes: an edit that breaks an explicit studio is never saved, and one that mends it clears the refusal (Opus Tasks 7-9 #1, #6)") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  StudioConfig x = saved;
  x.studio = migratedStudio(x.legacyKeys());
  x.studio.modules.resize(1);           // es8 alone
  x.studio.modules[0].outs[6] = 0;      // its out 7 unmapped
  x.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(x.studio) == "");
  b.setConfig(x);
  REQUIRE(b.config().studioRefused == "");
  const std::filesystem::path file = ConfigStore::defaultDir() / "config.json";
  const auto bytes = [&] {
    std::ifstream in(file);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const std::string good = bytes();
  REQUIRE(b.fakeStart(48000.0, 64));   // the fake runs on the valid studio
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  b.requestHardware(id);
  StudioConfig on = b.config();
  {                                     // an ES-5 on es8 pair 4 (Task 18: as a Hardware page draft adds it): it needs out 7
    StudioModule es5;
    es5.id = "es5";
    es5.type = ModuleType::Es5;
    es5.label = "ES-5";
    es5.host = "es8";
    es5.pair = 4;
    on.studio.modules.push_back(es5);
  }
  b.setConfig(on);
  CHECK(b.config().studioRefused == "ES-5: its data output (ES-8 out 7) is not mapped");
  CHECK(bytes() == good);               // never saved
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config.json: studio refused: ES-5: its data output (ES-8 out 7) is not mapped");
  b.fakeStop();
  CHECK(b.fakeStart(48000.0, 64));         // the fake mode is on, but a refused studio does not start, and says so
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config.json: studio refused: ES-5: its data output (ES-8 out 7) is not mapped");
  StudioConfig off = b.config();
  off.studio.modules.erase(std::remove_if(off.studio.modules.begin(), off.studio.modules.end(),
                                          [](const StudioModule& m) { return m.type == ModuleType::Es5; }),
                           off.studio.modules.end());   // and back: the refusal is recomputed, saved and started again
  b.setConfig(off);
  CHECK(b.config().studioRefused == "");
  CHECK(b.generation() != 0);
  CHECK(b.status().error.empty());      // the fake that runs reports no earlier refusal
  b.detach(id);
  b.fakeStop();
  b.setConfig(saved);
}

TEST_CASE("M7 review fixes: a claim whose port became unmapped is an eviction (Decision 15; Codex B1)") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  StudioConfig x = saved;
  StudioModule es3;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev1";
  es3.outs = {1, 2, 3, 4, 5, 6, 7, 8};
  x.studio = migratedStudio(x.legacyKeys());
  x.studio.modules.push_back(es3);
  x.origin = StudioOrigin::Explicit;
  b.setConfig(x);
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  const std::optional<PortId> p = b.ports()->output("es3.out1");
  REQUIRE(p);
  REQUIRE(b.withRegistry([&](PortRegistry& r) { return r.claim(*p, Claim{id, "CV 1", "cv", "cv1"}); }) == ClaimResult::Ok);
  const uint32_t evicted = b.status().evicted;
  x = b.config();
  x.studio.modules.back().outs[0] = 0;   // unmapped: the port stays in the table, unavailable
  b.setConfig(x);
  const BridgeStatus s = b.status();
  CHECK(s.evicted == evicted + 1);
  REQUIRE(s.lastEviction.has_value());
  CHECK(s.lastEviction->portName == "es3.out1");
  CHECK(s.lastEviction->reason == "not mapped");
  b.detach(id);
  b.setConfig(saved);
}

TEST_CASE("M7 review fixes: an input trim given by number is stored by the port the device's input carries (Opus Tasks 7-9 #5)") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  StudioConfig x = saved;
  // Phase H: an interface's own jacks, not an ES-6 (the Clarett's ADAT input is the standalone ES-8's: one assumed).
  StudioModule lines;
  lines.id = "generic";
  lines.type = ModuleType::Generic;
  lines.label = "Lines";
  lines.device = "dev1";
  lines.ins = {1, 2, 3, 4, 5, 6};
  lines.inVolts = 10.0;
  x.studio = migratedStudio(x.legacyKeys());
  x.studio.modules.insert(x.studio.modules.begin(), lines);   // the device's inputs 1-4 are generic.in1..4
  x.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(x.studio) == "");
  b.setConfig(x);
  InputTrim t;
  t.deviceUid = "TRIM-UID";
  t.input = 2;
  t.gain = 10.0;
  t.reference = "es8.out2";
  std::string error;
  REQUIRE(b.saveInputTrim(t, error));
  StudioConfig now = b.config();
  CHECK(findInputTrim(now, "TRIM-UID", std::string("generic.in2")) != nullptr);
  CHECK(findInputTrim(now, "TRIM-UID", std::string("es8.in2")) == nullptr);
  CHECK(b.removeInputTrim("TRIM-UID", 2, error));
  now = b.config();
  CHECK(findInputTrim(now, "TRIM-UID", std::string("generic.in2")) == nullptr);
  b.setConfig(saved);
}

TEST_CASE("M7 review fixes batch B: the input switch never writes a studio studioError refuses (Codex batch B #2)") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  const std::filesystem::path file = ConfigStore::defaultDir() / "config.json";
  const auto bytes = [&] {
    std::ifstream in(file);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  StudioConfig dup = saved;
  dup.es8OutDeviceChannels = {{11, 11, 13, 14, 15, 16, 17, 18}};   // a v0.1 file v0.1 refused at its start
  b.setConfig(dup);
  REQUIRE_FALSE(studioError(b.config().studio).empty());
  const std::string before = bytes();
  std::string error;
  b.setInputsAllowed(!saved.inputsAllowed, error);
  CHECK(error == "could not save config.json");   // held for this session, never written
  CHECK(bytes() == before);
  b.setInputsAllowed(saved.inputsAllowed, error);
  b.setConfig(saved);
}

TEST_CASE("clock ports must be distinct where flagged; an unflagged port's value does not matter") {
  Command c;
  c.type = CommandType::ClockPorts;
  c.flags = 7;
  c.port = PortId{V01Port::Es5Gate, 1};
  c.port2 = PortId{V01Port::Es5Gate, 2};
  c.port3 = PortId{V01Port::Es5Gate, 3};
  CHECK(clockPortsValid(c));
  c.port2 = c.port;
  CHECK_FALSE(clockPortsValid(c));
  c.flags = 5;                       // run not used: its value does not matter
  CHECK(clockPortsValid(c));
  c.port3 = c.port;
  CHECK_FALSE(clockPortsValid(c));
  Command d;
  d.type = CommandType::ClockPorts;
  d.flags = 3;                       // M7: PortId{} is no port at all
  CHECK_FALSE(clockPortsValid(d));
  d.port = d.port2 = PortId{V01Port::Es8Out, 1};   // clock and run on es8.out1: an alias
  CHECK_FALSE(clockPortsValid(d));
  d.port2 = PortId{V01Port::Es8Out, 2};
  CHECK(clockPortsValid(d));
  d.port2 = PortId{V01Port::Es8Out, 9};   // not a port
  CHECK_FALSE(clockPortsValid(d));
  d.flags = 0;                       // a release carries no ports
  CHECK(clockPortsValid(d));
  d.flags = 8;                       // unknown bits
  CHECK_FALSE(clockPortsValid(d));
}

TEST_CASE("a failed config save changes nothing and says so (gate F #4; was: kept for the session)") {
  Bridge& b = noDeviceBridge();
  const StudioConfig before = b.config();
  const auto dir = ConfigStore::defaultDir();
  const auto file = dir / "config.json";
  std::filesystem::remove(file);
  std::filesystem::create_directories(file / "blocker");   // config.json is a non-empty directory: the rename fails
  StudioConfig c = before;
  c.trimMs = 7.5;
  CHECK(b.setConfig(c) == kConfigSaveFailed);
  CHECK(b.config().trimMs == before.trimMs);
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
  const PortId gate2{V01Port::Es5Gate, 2}, gate3{V01Port::Es5Gate, 3};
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

TEST_CASE("M4: the inputs latch without a device: no restart, the status says so, the last detach turns it off") {
  Bridge& b = noDeviceBridge();
  const uint32_t a = b.attach();
  const uint32_t c = b.attach();
  REQUIRE(a != 0);
  REQUIRE(c != 0);
  CHECK_FALSE(b.inputsEnabled());
  CHECK_FALSE(b.setInputsEnabled(true));         // nothing runs: nothing to restart
  CHECK(b.inputsEnabled());
  BridgeStatus s = b.status();
  CHECK(s.inputsEnabled);
  CHECK_FALSE(s.inputsOn);
  CHECK(s.inputError.empty());                    // only a running client without inputs has an input error
  CHECK(s.deviceUid.empty());
  CHECK(b.inputLatencySeconds() == 0.0);
  CHECK_FALSE(b.setInputsEnabled(true));         // already on
  b.detach(a);
  CHECK(b.inputsEnabled());                       // another instance is still attached
  b.detach(c);
  CHECK_FALSE(b.inputsEnabled());                 // the last one took the latch with it
  const uint32_t d = b.attach();
  b.setInputsEnabled(true);
  CHECK_FALSE(b.setInputsEnabled(false));        // the Device page's switch
  CHECK_FALSE(b.inputsEnabled());
  b.detach(d);
}

TEST_CASE("M4: an input trim is stored in config.json per device and input, without a restart; refusals") {
  Bridge& b = noDeviceBridge();
  const StudioConfig before = b.config();
  const uint32_t gen = b.clientInvalidations();
  InputTrim t;
  t.deviceUid = "Clarett-UID";
  t.input = 2;
  t.gain = 10.04;
  t.offset = -0.011;
  t.reference = "es8.out2";
  t.checkMv = {{0.8, -1.1}};
  t.date = "2026-10-30T10:00:00Z";
  std::string error;
  REQUIRE(b.saveInputTrim(t, error));
  CHECK(error.empty());
  CHECK(b.clientInvalidations() == gen);          // no teardown: the device was not restarted
  const StudioConfig now = b.config();   // findInputTrim points into it: keep the copy
  const InputTrim* got = findInputTrim(now, "Clarett-UID", 2);
  REQUIRE(got);
  CHECK(got->gain == 10.04);
  const StudioConfig onDisk = ConfigStore(ConfigStore::defaultDir()).load();
  REQUIRE(findInputTrim(onDisk, "Clarett-UID", 2));
  CHECK(findInputTrim(onDisk, "Clarett-UID", 2)->checkMv[1] == -1.1);
  InputTrim bad = t;
  bad.gain = 40.0;
  CHECK_FALSE(b.saveInputTrim(bad, error));
  CHECK(error == "trim out of bounds");
  const StudioConfig after = b.config();
  CHECK(findInputTrim(after, "Clarett-UID", 2)->gain == 10.04);
  // setConfig carries the trims a caller copied from config(): a Device-page edit keeps them.
  StudioConfig c = b.config();
  c.trimMs = 3.0;
  b.setConfig(c);
  const StudioConfig edited = b.config();
  CHECK(findInputTrim(edited, "Clarett-UID", 2) != nullptr);
  CHECK(b.removeInputTrim("Clarett-UID", 2, error));
  CHECK_FALSE(b.removeInputTrim("Clarett-UID", 2, error));
  CHECK(error == "no trim stored");
  const StudioConfig removed = ConfigStore(ConfigStore::defaultDir()).load();
  CHECK(findInputTrim(removed, "Clarett-UID", 2) == nullptr);
  b.setConfig(before);
}

TEST_CASE("M4: route banks, meters and clips through the bridge without a device; a Mixer claims outputs like any role") {
  Bridge& b = noDeviceBridge();
  const uint32_t m = b.attach();
  const uint32_t v = b.attach();
  REQUIRE(m != 0);
  RouteBank bank;
  bank.generation = 1;
  mixWith(bank, 0b100);
  CHECK(b.publishRoutes(m, bank) == RoutePublish::Stale);   // stopped: generation 0, nothing pushed
  CHECK(b.publishRoutes(0, bank) == RoutePublish::NotLive);
  InputsSnapshot meters;
  REQUIRE(b.readInputs(meters));                  // stopped: the blank snapshot of the last stop
  CHECK(meters.generation == 0);
  CHECK(meters.cycle == 0);
  CHECK_FALSE(meters.in[0].delivered);
  CHECK(meters.outputClips[2] == 0);
  CHECK(b.takeRouteClips(m) == 0);
  const PortId out3{V01Port::Es8Out, 3};
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.claim(out3, Claim{m, "Mix", "mixer", "mix 3"}); }) == ClaimResult::Ok);
  CHECK(b.withRegistry([&](PortRegistry& r) { return r.claim(out3, Claim{v, "Lead", "voice", "pitch 1"}); }) == ClaimResult::Taken);
  CHECK(b.holdInput(m, 1, 1) == 0);               // stopped, and not the measurement holder: refused
  const uint32_t arm = b.armTrimStats(1);
  CHECK(arm != 0);
  CHECK(b.armTrimStats(0) == arm + 1);
  {
    BridgeStatsSource src(b, 1);   // stopped: no rate, lost at once (a trim run refuses InputLost)
    CHECK(src.sampleRate() == 0.0);
    CHECK(src.latencySeconds() == 0.0);
    CHECK(src.lost());
    InputCycleStats rec[4];
    CHECK(src.pop(rec, 4) == 0);
  }
  b.detach(v);
  b.detach(m);
}

TEST_CASE("M4: Retry and the holds without a device") {
  Bridge& b = noDeviceBridge();
  const uint32_t a = b.attach();
  REQUIRE(a != 0);
  // Requested is not active (Codex round 1 #8): Retry restarts only a running client that reads no input; never here.
  CHECK_FALSE(b.retryInputs());                   // the latch is off
  b.setInputsEnabled(true);
  CHECK_FALSE(b.retryInputs());                   // nothing runs: nothing to restart, and the latch stays requested
  CHECK(b.inputsEnabled());
  b.setInputsEnabled(false);
  CHECK(b.roundTripFrames() == 0);
  REQUIRE(b.tryBeginCalibration(a, 0, "Trim"));
  CHECK(b.holdInput(a, 1, 2) == 0);               // stopped: no hold to take
  CHECK(b.inputHeld() == 0);
  b.releaseInputWhenClear(a, 1);                  // nothing on record: the measurement hold goes back
  CHECK(b.calibrating() == 0);
  CHECK_FALSE(b.inputReleasePending());
  const uint32_t t = b.setOutputHeld(PortId(V01Port::Es8Out, 3), true);
  CHECK(b.outputHeld() == maskPorts(0b100));
  CHECK_FALSE(b.holdSettled(t));                  // no io thread: nothing settles
  b.setOutputHeld(PortId(V01Port::Es8Out, 3), false);
  b.detach(a);
}

namespace {
// The fake client's io thread: renders cycles until told to stop (or the fake stops).
struct FakeIoThread {
  Bridge& b;
  int frames;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> cycles{0};
  std::thread t;
  FakeIoThread(Bridge& bridge, int f) : b(bridge), frames(f), t([this] {
    while (!stop.load(std::memory_order_acquire)) {
      if (b.fakeCycle(frames)) cycles.fetch_add(1, std::memory_order_relaxed);
      else std::this_thread::yield();
    }
  }) {}
  ~FakeIoThread() { stop.store(true, std::memory_order_release); t.join(); }
};
// Renders cycles on this thread until `done` or `max` cycles; returns the frames rendered.
template <typename F> uint64_t cycleUntil(Bridge& b, int frames, F done, int max = 4000) {
  uint64_t n = 0;
  for (int k = 0; k < max && !done(); ++k) {
    REQUIRE(b.fakeCycle(frames));
    n += uint64_t(frames);
  }
  return n;
}
RouteBank mixerBank(uint32_t generation) {
  RouteBank bank;
  bank.generation = generation;
  mixWith(bank, 0b1);
  bank.routes[0].id = 1;
  bank.routes[0].source = 1;
  bank.routes[0].dest = RouteDest::Mixer;
  bank.routes[0].index = 1;
  bank.count = 1;
  return bank;
}
}  // namespace

TEST_CASE("M4: bank publications race another instance's stop and reclaim on a fake client") {
  // Codex rounds 1 and 2, #4: the fake client gives a real epoch, so publications are Pushed and acknowledged while
  // another thread (an AUv2's off-main disposal) stops the device and reclaims every slot. Bridge::publishRoutes takes
  // the mutex the stop holds; without it TSan reports the slot's routePushed race (checked by removing the lock).
  Bridge& b = noDeviceBridge();
  const uint32_t a = b.attach();
  const uint32_t keep = b.attach();
  REQUIRE(a != 0);
  b.requestHardware(keep);                        // the device stays wanted: detach never stops it here
  REQUIRE(b.fakeStart(48000.0, 64));
  constexpr int kStops = rbtest::scaled(60, 8);   // each stop and restart of the fake client is slow under TSan: half as many
  std::atomic<bool> done{false};
  std::atomic<int> stops{0};
  std::atomic<int> pushedSinceStop{0};
  std::thread disposal([&] {                      // stop and start again, each time right after a publication landed
    for (int k = 0; k < kStops; ++k) {
      while (pushedSinceStop.load(std::memory_order_acquire) == 0 && !done.load()) std::this_thread::yield();
      pushedSinceStop.store(0, std::memory_order_release);
      b.fakeStop();
      b.fakeStart(48000.0, 64);
      stops.fetch_add(1);
    }
    done.store(true, std::memory_order_release);
  });
  int pushed = 0;
  {
    FakeIoThread io(b, 64);
    while (!done.load(std::memory_order_acquire)) {
      const RoutePublish p = b.publishRoutes(a, mixerBank(b.generation()));
      CHECK((p == RoutePublish::Pushed || p == RoutePublish::Busy || p == RoutePublish::Stale));
      if (p == RoutePublish::Pushed) {
        ++pushed;
        pushedSinceStop.fetch_add(1, std::memory_order_release);
      }
    }
  }
  disposal.join();
  CHECK(stops.load() == kStops);
  CHECK(pushed >= kStops);
  b.fakeStop();
  b.detach(a);
  b.detach(keep);
}

TEST_CASE("M4: a trim run's input release waits for its source and a whole round trip, longer than 250 ms") {
  // Codex round 2 #3: 4096 frames at 48 kHz, a fake round trip of four buffers (16384 frames, 341 ms) plus the fade.
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t keep = b.attach();
  b.requestHardware(keep);
  REQUIRE(b.fakeStart(48000.0, 4096));
  CHECK(b.roundTripFrames() == 16384);
  CHECK(b.holdInput(x, 1, 1) == 0);               // not the measurement holder
  REQUIRE(b.tryBeginCalibration(x, 0, "Old"));
  const uint32_t t = b.holdInput(x, 1, 1);
  REQUIRE(t != 0);
  CHECK(b.holdInput(x, 2, 2) == 0);               // one hold on record
  cycleUntil(b, 4096, [&] { return b.holdSettled(t); });
  b.releaseInputWhenClear(x, 1);                  // the run ended; the reference still drives its output
  CHECK(b.inputReleasePending());
  cycleUntil(b, 4096, [] { return false; }, 8);
  CHECK_FALSE(b.serviceInputRelease());           // no source report: no fence, nothing released
  CHECK(b.inputHeld() == 0b1);
  CHECK_FALSE(b.tryBeginCalibration(x, 1, "Old"));   // its own instance is refused too, while the release is pending
  b.inputSourceGone(x, 1);                        // the plug-in: the grant without the reference is reported
  const uint64_t frames = cycleUntil(b, 4096, [&] { return b.serviceInputRelease(); });
  CHECK(frames >= 16384 + 481);                   // the whole round trip and the fade, never cut short
  CHECK(b.inputHeld() == 0);
  CHECK(b.calibrating() == 0);                    // the measurement hold went with it
  b.fakeStop();
  b.detach(x);
  b.detach(keep);
}

TEST_CASE("M4: a disposed run's release survives a stalled device, then a new run and a restart keep theirs") {
  // Codex round 2 #1 and #3: the AUv2's disposal detaches while no cycle runs (a zombie); the bounded wait gives up
  // without releasing; the device resumes and the release completes; a new run takes the input; the old run's late
  // calls touch nothing; a restart between the new run's fence and its release discards that release, never a newer hold.
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t y = b.attach();
  b.requestHardware(y);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.tryBeginCalibration(x, 0, "Old"));
  const uint32_t t = b.holdInput(x, 2, 1);
  cycleUntil(b, 512, [&] { return b.holdSettled(t); });
  b.releaseInputWhenClear(x, 2);                  // the destructor's EndTrim
  b.detach(x);                                    // no cycle runs: the retirement times out (a zombie)
  CHECK_FALSE(b.waitInputRelease(std::chrono::milliseconds(50)));   // bounded, and nothing released
  CHECK(b.inputHeld() == 0b1);
  CalibrationHold holder;
  CHECK_FALSE(b.tryBeginCalibration(y, 0, "New", &holder));
  CHECK(holder.label == "Old");
  cycleUntil(b, 512, [&] { return b.serviceInputRelease(); });   // the device resumes: retired, fenced, released
  CHECK(b.inputHeld() == 0);
  REQUIRE(b.tryBeginCalibration(y, 0, "New"));
  const uint32_t ty = b.holdInput(y, 7, 1);
  REQUIRE(ty != 0);
  b.releaseInputWhenClear(x, 2);                  // the old run's late calls: not its hold
  b.inputSourceGone(x, 2);
  CHECK(b.serviceInputRelease());
  CHECK(b.inputHeld() == 0b1);
  CHECK(b.calibrating() == y);
  // The new run ends; its fence is posted; the device restarts before it settles.
  b.releaseInputWhenClear(y, 7);
  b.inputSourceGone(y, 7);
  CHECK(b.inputReleasePending());
  b.fakeStop();                                   // a confirmed stop: every hold cleared, the release discarded
  CHECK_FALSE(b.inputReleasePending());
  CHECK(b.calibrating() == 0);
  REQUIRE(b.fakeStart(48000.0, 512));
  const uint32_t z = b.attach();
  REQUIRE(b.tryBeginCalibration(z, 0, "Newer"));
  REQUIRE(b.holdInput(z, 9, 1) != 0);
  b.releaseInputWhenClear(y, 7);                  // y's late calls after the restart: z's hold stays
  b.inputSourceGone(y, 7);
  CHECK(b.serviceInputRelease());
  CHECK(b.inputHeld() == 0b1);
  CHECK(b.calibrating() == z);
  b.fakeStop();                                   // z's live run: the stop clears the hold; z ends it itself
  CHECK(b.inputHeld() == 0);
  b.releaseInputWhenClear(z, 9);
  CHECK(b.calibrating() == 0);
  b.detach(z);
  b.detach(y);
}

TEST_CASE("M4: a calibration's late output-hold release never shortens a trim run's round-trip fence") {
  // Codex round 3 #2: an M3 teardown paused after it gave the measurement hold back; another instance trims and ends,
  // its fence posted; the teardown resumes and lifts its output hold (a change with no fence). The trim's release still
  // waits the whole round trip (4 x 512 frames here) and the fade from the fence's own first cycle.
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t y = b.attach();
  b.requestHardware(y);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.tryBeginCalibration(x, 1, "Cal"));
  const uint32_t out = b.setOutputHeld(PortId(V01Port::Es8Out, 3), true);
  cycleUntil(b, 512, [&] { return b.holdSettled(out); });
  b.endCalibration(x);                            // the teardown pauses here: ownership back, the output still held
  REQUIRE(b.tryBeginCalibration(y, 0, "Trim"));
  const uint32_t t = b.holdInput(y, 1, 1);
  cycleUntil(b, 512, [&] { return b.holdSettled(t); });
  b.releaseInputWhenClear(y, 1);
  b.inputSourceGone(y, 1);                        // the fence of 2048 frames is posted now
  REQUIRE(b.fakeCycle(512));
  b.setOutputHeld(PortId(V01Port::Es8Out, 3), false);                      // the teardown resumes
  const uint64_t frames = 512 + cycleUntil(b, 512, [&] { return b.serviceInputRelease(); });
  CHECK(frames >= 2048 + 481);
  CHECK(b.inputHeld() == 0);
  CHECK(b.calibrating() == 0);
  b.fakeStop();
  b.detach(x);
  b.detach(y);
}

// ---- Fix batch B (T4-T7 reviews, Codex B gate) ----

TEST_CASE("M4: the release fence counts every buffer at the device maximum: a buffer that grows cannot cut it short") {
  // Codex B gate: started at 64 frames (device maximum 4096); the fence is posted, then the buffer grows to 4096 with
  // no restart. Sized from the current buffer (4 x 64 + the fade) one 4096-frame cycle would complete it.
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t keep = b.attach();
  b.requestHardware(keep);
  REQUIRE(b.fakeStart(48000.0, 64, 4096));
  CHECK(b.roundTripFrames() == 4 * 4096);
  REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));
  const uint32_t t = b.holdInput(x, 1, 1);
  REQUIRE(t != 0);
  cycleUntil(b, 64, [&] { return b.holdSettled(t); });
  b.releaseInputWhenClear(x, 1);
  b.inputSourceGone(x, 1);                        // the fence is posted at 64 frames per cycle
  CHECK(b.inputReleasePending());
  const uint64_t frames = cycleUntil(b, 4096, [&] { return b.serviceInputRelease(); });   // the buffer grew
  CHECK(frames >= 4 * 4096 + 481);
  CHECK(b.inputHeld() == 0);
  CHECK(b.calibrating() == 0);
  b.fakeStop();
  REQUIRE(b.fakeStart(48000.0, 512));             // no maximum reported beyond the buffer: the buffer itself
  CHECK(b.roundTripFrames() == 4 * 512);
  b.fakeStop();
  b.detach(x);
  b.detach(keep);
}

TEST_CASE("M4: an instance's own live trim run refuses its own calibration of a voice") {
  // T6 review: granted, the trim's release would give the voice's hold back while that calibration still runs.
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t keep = b.attach();
  b.requestHardware(keep);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));
  const uint32_t t = b.holdInput(x, 1, 1);
  REQUIRE(t != 0);
  CalibrationHold holder;
  CHECK_FALSE(b.tryBeginCalibration(x, 2, "Cal", &holder));
  CHECK(holder.instanceId == x);
  CHECK(holder.voice == 0);
  CHECK(b.tryBeginCalibration(x, 0, "Trim"));     // the trim itself asking again: still its hold
  b.releaseInputWhenClear(x, 1);
  b.inputSourceGone(x, 1);
  cycleUntil(b, 512, [&] { return b.serviceInputRelease(); });
  CHECK(b.calibrating() == 0);
  REQUIRE(b.tryBeginCalibration(x, 2, "Cal"));    // once the trim's release completed
  CHECK(b.status().calibration->voice == 2);
  b.endCalibration(x);
  b.fakeStop();
  b.detach(x);
  b.detach(keep);
}

TEST_CASE("M4: the trim holder asking for the hold again keeps its run, so a late release after a restart gives it back") {
  // Codex fix C2: a repeated tryBeginCalibration(id, 0) while the run's input hold is live is not a new acquisition.
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t y = b.attach();
  b.requestHardware(x);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));
  REQUIRE(b.holdInput(x, 1, 1) != 0);
  REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));   // the same run asking again: permitted, still its hold
  b.restart();                                    // the input hold is discarded, x still holds the measurement
  CHECK(b.inputHeld() == 0);
  CHECK(b.calibrating() == x);
  b.releaseInputWhenClear(x, 1);                  // the run's end: its measurement hold goes back
  CHECK(b.calibrating() == 0);
  CHECK(b.tryBeginCalibration(y, 1, "Cal"));      // nothing blocks the next measurement
  b.endCalibration(y);
  b.fakeStop();
  b.detach(x);
  b.detach(y);
}

TEST_CASE("M4: after a restart a run's late release gives back only its own measurement hold") {
  // T6 review: x's run 1 lost its hold to a restart; x began run 2 (the hold taken again) before run 1's late release.
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t keep = b.attach();
  b.requestHardware(keep);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));
  REQUIRE(b.holdInput(x, 1, 1) != 0);
  b.restart();                                    // the fake restarts: the hold is gone, x still holds the measurement
  CHECK(b.inputHeld() == 0);
  CHECK(b.calibrating() == x);
  REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));   // run 2 takes the hold
  b.releaseInputWhenClear(x, 1);                  // run 1's late end
  CHECK(b.calibrating() == x);                    // run 2 keeps it
  const uint32_t t2 = b.holdInput(x, 2, 1);
  CHECK(t2 != 0);
  b.restart();                                    // run 2 loses its hold too
  b.releaseInputWhenClear(x, 1);                  // run 1 once more: still not its hold
  CHECK(b.calibrating() == x);
  b.releaseInputWhenClear(x, 2);                  // run 2's own end gives it back
  CHECK(b.calibrating() == 0);
  b.fakeStop();
  b.detach(x);
  b.detach(keep);
}

TEST_CASE("M4: setConfig never takes the input trims from its argument; removeInputTrim reports a failed save, nothing removed") {
  Bridge& b = noDeviceBridge();
  const StudioConfig before = b.config();
  StudioConfig stale = b.config();                // a Device page's copy, read before the trim run stored its result
  InputTrim t;
  t.deviceUid = "Clarett-UID";
  t.input = 3;
  t.gain = 10.02;
  t.offset = 0.004;
  t.reference = "es8.out1";
  t.date = "2026-11-02T10:00:00Z";
  std::string error;
  REQUIRE(b.saveInputTrim(t, error));
  stale.trimMs = 2.5;
  b.setConfig(stale);
  const StudioConfig now = b.config();
  CHECK(now.trimMs == 2.5);
  CHECK(findInputTrim(now, "Clarett-UID", 3) != nullptr);   // the newer trim survives the stale copy
  CHECK(findInputTrim(ConfigStore(ConfigStore::defaultDir()).load(), "Clarett-UID", 3) != nullptr);
  const auto dir = ConfigStore::defaultDir();
  const auto file = dir / "config.json";
  std::filesystem::remove(file);
  std::filesystem::create_directories(file / "blocker");   // the save fails
  error.clear();
  CHECK_FALSE(b.removeInputTrim("Clarett-UID", 3, error));
  CHECK(error == "could not save config.json: nothing changed");
  CHECK(findInputTrim(b.config(), "Clarett-UID", 3) != nullptr);   // gate F #4: kept, as config.json still has it
  std::filesystem::remove_all(file);
  CHECK(b.removeInputTrim("Clarett-UID", 3, error));
  b.setConfig(before);
  CHECK(findInputTrim(ConfigStore(dir).load(), "Clarett-UID", 3) == nullptr);
}

TEST_CASE("M4: a stats source keeps only its own arm's records of its own start; a stale disarm leaves a newer arm") {
  Bridge& b = noDeviceBridge();
  REQUIRE(b.fakeStart(48000.0, 512));
  InputCycleStats rec[64];
  {
    BridgeStatsSource earlier(b, 1);
    for (int i = 0; i < 5; ++i) REQUIRE(b.fakeCycle(512));
  }                                               // destroyed unread: its five records stay in the ring
  {
    BridgeStatsSource s(b, 1);
    for (int i = 0; i < 3; ++i) REQUIRE(b.fakeCycle(512));
    CHECK(s.pop(rec, 64) == 3);                   // the earlier arm's backlog is dropped
    CHECK_FALSE(s.lost());
    for (int i = 0; i < 2; ++i) REQUIRE(b.fakeCycle(512));
    b.fakeStop();
    REQUIRE(b.fakeStart(48000.0, 512));           // the arm survives the restart; its records carry the new generation
    for (int i = 0; i < 4; ++i) REQUIRE(b.fakeCycle(512));
    CHECK(s.lost());
    CHECK(s.pop(rec, 64) == 2);                   // the two of its own start, none of the restarted device's
  }
  auto older = std::make_unique<BridgeStatsSource>(b, 1);
  BridgeStatsSource newer(b, 2);                  // a newer run's source while the older one is still alive
  older.reset();                                  // the older run's teardown: not its arm any more
  for (int i = 0; i < 3; ++i) REQUIRE(b.fakeCycle(512));
  CHECK(newer.pop(rec, 64) == 3);
  b.fakeStop();
}

TEST_CASE("M4: the latch's restart and Retry's restart end an M3 calibration and a trim run (fake client)") {
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t keep = b.attach();
  b.requestHardware(keep);
  for (int path = 0; path < 2; ++path) {
    CAPTURE(path);
    if (path == 1) { b.setInputsEnabled(true); b.fakeRefuseInputs(true); }   // Retry: on, but started output-only
    REQUIRE(b.fakeStart(48000.0, 512));
    if (path == 1) {
      CHECK_FALSE(b.status().inputsOn);
      CHECK(b.status().inputError == "fake inputs refused");
      b.fakeRefuseInputs(false);
    }
    // An M3 calibration: its voice output held and settled.
    REQUIRE(b.tryBeginCalibration(x, 1, "Cal"));
    const uint32_t out = b.setOutputHeld(PortId(V01Port::Es8Out, 3), true);
    cycleUntil(b, 512, [&] { return b.holdSettled(out); });
    const uint32_t g0 = b.generation();
    CHECK((path == 0 ? b.setInputsEnabled(true) : b.retryInputs()));
    CHECK(b.generation() != g0);                  // the new generation ends the instance's run (the plug-in's rule)
    CHECK(b.status().inputsOn);
    CHECK(b.outputHeld() == maskPorts(0));
    for (int i = 0; i < 4; ++i) REQUIRE(b.fakeCycle(512));
    CHECK_FALSE(b.holdSettled(out));              // its old ticket can never report a settled hold again
    b.endCalibration(x);
    // A trim run: the input held, its stream armed.
    REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));
    const uint32_t in = b.holdInput(x, 5, 1);
    REQUIRE(in != 0);
    cycleUntil(b, 512, [&] { return b.holdSettled(in); });
    auto src = std::make_unique<BridgeStatsSource>(b, 1);
    const uint32_t g1 = b.generation();
    if (path == 0) {
      CHECK(b.setInputsEnabled(false));           // the Device page's switch: a restart without inputs
    } else {
      b.fakeRefuseInputs(true);
      b.restart();                                // output-only again, then Retry
      b.fakeRefuseInputs(false);
      CHECK(b.retryInputs());
    }
    CHECK(b.generation() != g1);
    CHECK(src->lost());                           // the trimmer refuses InputLost
    CHECK(b.inputHeld() == 0);
    CHECK_FALSE(b.inputReleasePending());         // the stop discarded the hold; nothing for the bridge to fence
    for (int i = 0; i < 4; ++i) REQUIRE(b.fakeCycle(512));
    CHECK_FALSE(b.holdSettled(in));
    src.reset();
    b.releaseInputWhenClear(x, 5);                // the run's end: the measurement hold goes back
    CHECK(b.calibrating() == 0);
    b.fakeStop();
    b.setInputsEnabled(false);
  }
  b.detach(x);
  b.detach(keep);
}

TEST_CASE("M4: stored trims apply on the running device, across a restart, and go with removeInputTrim") {
  Bridge& b = noDeviceBridge();
  const StudioConfig before = b.config();
  const uint32_t a = b.attach();
  b.requestHardware(a);                           // wanted: a restart starts the fake again
  b.setInputsEnabled(true);
  REQUIRE(b.fakeStart(48000.0, 512));
  CHECK(b.status().inputsOn);
  CHECK(b.deviceUid() == "fake-device");
  const std::array<float, 4> raw{{0.2f, 0.2f, 0.2f, 0.2f}};
  REQUIRE(b.fakeCycle(512, &raw));
  InputsSnapshot s;
  REQUIRE(b.readInputs(s));
  CHECK(s.in[1].delivered);
  CHECK_FALSE(s.in[1].trimmed);
  CHECK(s.in[1].volts == doctest::Approx(2.0));   // untrimmed: 10 V per full scale
  InputTrim t;
  t.deviceUid = "fake-device";
  t.input = 2;
  t.gain = 10.5;
  t.offset = 0.1;
  t.reference = "es8.out1";
  t.date = "2026-11-02T10:00:00Z";
  std::string error;
  REQUIRE(b.saveInputTrim(t, error));
  InputTrim other = t;
  other.deviceUid = "another-device";
  other.input = 1;
  REQUIRE(b.saveInputTrim(other, error));          // another device's trim: not applied here
  REQUIRE(b.fakeCycle(512, &raw));
  REQUIRE(b.readInputs(s));
  CHECK(s.in[1].trimmed);
  CHECK(s.in[1].volts == doctest::Approx(10.5 * 0.2 + 0.1));
  CHECK_FALSE(s.in[0].trimmed);
  CHECK(s.in[0].volts == doctest::Approx(2.0));
  b.restart();                                    // the start applies the device's stored trims before its first cycle
  REQUIRE(b.fakeCycle(512, &raw));
  REQUIRE(b.readInputs(s));
  CHECK(s.in[1].trimmed);
  CHECK(s.in[1].volts == doctest::Approx(2.2));
  REQUIRE(b.removeInputTrim("fake-device", 2, error));
  REQUIRE(b.fakeCycle(512, &raw));
  REQUIRE(b.readInputs(s));
  CHECK_FALSE(s.in[1].trimmed);
  CHECK(s.in[1].volts == doctest::Approx(2.0));
  REQUIRE(b.removeInputTrim("another-device", 1, error));
  b.fakeStop();
  b.detach(a);
  CHECK_FALSE(b.inputsEnabled());
  b.setConfig(before);
}

TEST_CASE("M4: generation 0 while running (a rewind): no new hold, the release waits for the restart, which discards it") {
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t y = b.attach();
  b.requestHardware(y);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));
  const uint32_t t = b.holdInput(x, 3, 1);
  REQUIRE(t != 0);
  cycleUntil(b, 512, [&] { return b.holdSettled(t); });
  b.releaseInputWhenClear(x, 3);                  // the reference still drives its output: pending
  REQUIRE(b.fakeRewind());
  const BridgeStatus s = b.status();
  CHECK(s.generation == 0);                       // running, but the io thread closed the epoch
  CHECK(s.restartRequested);
  CHECK(b.holdInput(x, 4, 2) == 0);               // no hold under a closed epoch
  CHECK_FALSE(b.serviceInputRelease());           // kept: the restart decides
  CHECK(b.inputReleasePending());
  CHECK(b.calibrating() == x);
  CHECK(b.serviceRestart());                      // stop (discards the release, gives the hold back), start
  CHECK(b.generation() != 0);
  CHECK_FALSE(b.inputReleasePending());
  CHECK(b.calibrating() == 0);
  CHECK(b.inputHeld() == 0);
  CHECK_FALSE(b.status().restartRequested);
  b.fakeStop();
  b.detach(x);
  b.detach(y);
}

TEST_CASE("M4: detaching an instance whose trim run is live hands its release to the bridge, completed by the io thread's cycles") {
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  const uint32_t keep = b.attach();
  b.requestHardware(keep);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.tryBeginCalibration(x, 0, "Trim"));
  const uint32_t t = b.holdInput(x, 8, 4);
  REQUIRE(t != 0);
  cycleUntil(b, 512, [&] { return b.holdSettled(t); });
  {
    FakeIoThread io(b, 512);                      // the device keeps running: the retirement is acknowledged at once
    b.detach(x);                                  // the run never ended itself
    CHECK(b.inputReleasePending());               // the source is gone (retired), the fence posted
    CHECK(b.calibrating() == x);                  // the measurement hold stays until the release completes
    CHECK(b.inputHeld() == 0b1000);
    CalibrationHold holder;
    CHECK_FALSE(b.tryBeginCalibration(keep, 0, "Next", &holder));
    CHECK(holder.instanceId == x);
    CHECK(b.waitInputRelease(std::chrono::milliseconds(5000)));
  }
  CHECK(b.inputHeld() == 0);
  CHECK(b.calibrating() == 0);
  b.releaseInputWhenClear(x, 8);                  // a late call from the gone instance touches nothing
  CHECK(b.calibrating() == 0);
  b.fakeStop();
  b.detach(keep);
}

TEST_CASE("M4 part 2: the Device page's inputs switch is saved without a restart and gates the latch") {
  Bridge& b = noDeviceBridge();
  const StudioConfig before = b.config();
  const uint32_t a = b.attach();
  REQUIRE(a != 0);
  const uint32_t token = b.clientInvalidations();
  b.setInputsEnabled(true);
  REQUIRE(b.inputsEnabled());
  std::string error;
  CHECK_FALSE(b.setInputsAllowed(false, error));   // nothing runs: nothing to restart
  CHECK(error.empty());
  CHECK_FALSE(b.inputsEnabled());                  // off takes the latch with it
  CHECK_FALSE(b.config().inputsAllowed);
  CHECK_FALSE(ConfigStore(ConfigStore::defaultDir()).load().inputsAllowed);   // saved
  CHECK(b.clientInvalidations() == token);         // no teardown
  CHECK_FALSE(b.setInputsEnabled(true));           // a route asks: refused while the switch is off
  CHECK_FALSE(b.inputsEnabled());
  CHECK_FALSE(b.setInputsAllowed(true, error));
  CHECK(b.config().inputsAllowed);
  CHECK_FALSE(b.inputsEnabled());                  // on does not turn the latch on: the next route does
  b.setInputsEnabled(true);
  CHECK(b.inputsEnabled());
  b.setInputsEnabled(false);
  b.detach(a);
  b.setConfig(before);
}

TEST_CASE("M4 part 2: the inputs switch reports a failed save, changes nothing, and clears a stale error") {
  Bridge& b = noDeviceBridge();
  const StudioConfig before = b.config();
  REQUIRE(before.inputsAllowed);
  const auto dir = ConfigStore::defaultDir();
  const auto file = dir / "config.json";
  std::filesystem::remove(file);
  std::filesystem::create_directories(file / "blocker");   // the save fails
  std::string error = "an earlier caller's text";
  b.setInputsEnabled(true);
  CHECK_FALSE(b.setInputsAllowed(false, error));
  CHECK(error == "could not save config.json: nothing changed");
  CHECK(b.config().inputsAllowed);                         // gate F #4: unchanged, as config.json says
  CHECK(b.inputsEnabled());                                // the latch too
  std::filesystem::remove_all(file);
  CHECK_FALSE(b.setInputsAllowed(false, error));           // saved now: the old error does not stay
  CHECK(error.empty());
  CHECK_FALSE(ConfigStore(dir).load().inputsAllowed);
  CHECK_FALSE(b.setInputsAllowed(true, error));
  CHECK(ConfigStore(dir).load().inputsAllowed);
  b.setConfig(before);
}

TEST_CASE("M7 gate F #4: a failed save changes no running configuration and says so; a later save goes through") {
  Bridge& b = noDeviceBridge();
  const StudioConfig before = b.config();
  const auto dir = ConfigStore::defaultDir();
  const auto bytes = [&] {
    std::ifstream in(dir / "config.json");
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  REQUIRE(b.setConfig(before).empty());   // config.json exists and holds `before`
  const std::string onDisk = bytes();
  // An explicit studio, as the Hardware page's Apply hands it over (setStudio: studioApplied).
  StudioConfig next = before;
  StudioModule es3;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev1";
  es3.outs = {1, 2, 3, 4, 5, 6, 7, 8};
  next.studio = migratedStudio(before.legacyKeys());
  next.studio.modules.push_back(es3);
  next.origin = StudioOrigin::Explicit;
  next.version = 3;
  next.trimMs = 3.5;
  REQUIRE(studioError(next.studio) == "");
  const uint32_t epoch = b.studioEpoch();
  const uint32_t invalidations = b.clientInvalidations();
  REQUIRE(::chmod(dir.c_str(), 0555) == 0);   // the directory is unwritable
  const std::string error = b.setConfig(next);
  std::string switchError, trimError, removeError;
  const bool restarted = b.setInputsAllowed(!before.inputsAllowed, switchError);
  InputTrim t;
  t.deviceUid = "SAVE-UID";
  t.input = 1;
  t.gain = 10.0;
  t.reference = "es8.out1";
  const bool trimSaved = b.saveInputTrim(t, trimError);
  REQUIRE(::chmod(dir.c_str(), 0755) == 0);
  CHECK(error == "could not save config.json: nothing changed");
  const StudioConfig now = b.config();
  CHECK(now.trimMs == before.trimMs);              // the running configuration is the saved one
  CHECK(now.origin == before.origin);
  CHECK(findModule(now.studio, "es3") == nullptr);
  CHECK(b.studioEpoch() == epoch);                 // no rebuild, no restart
  CHECK(b.clientInvalidations() == invalidations);
  CHECK(bytes() == onDisk);
  CHECK_FALSE(restarted);
  CHECK(switchError == "could not save config.json: nothing changed");
  CHECK(now.inputsAllowed == before.inputsAllowed);
  CHECK_FALSE(trimSaved);
  CHECK(trimError == "could not save config.json: nothing changed");
  CHECK(findInputTrim(now, "SAVE-UID", 1) == nullptr);
  // Writable again: the same Apply goes through (the page kept its draft for the retry).
  CHECK(b.setConfig(next).empty());
  CHECK(b.config().trimMs == 3.5);
  CHECK(findModule(b.config().studio, "es3") != nullptr);
  CHECK(b.studioEpoch() == epoch + 1);
  CHECK(findModule(ConfigStore(dir).load().studio, "es3") != nullptr);
  b.setConfig(before);
}

TEST_CASE("M4 part 2: a stale config copy keeps the inputs switch, and the switch restarts a running client with inputs") {
  Bridge& b = noDeviceBridge();
  const StudioConfig stale = b.config();           // inputsAllowed true
  std::string error;
  b.setInputsAllowed(false, error);
  b.setConfig(stale);
  CHECK_FALSE(b.config().inputsAllowed);           // setConfig does not carry the switch
  b.setInputsAllowed(true, error);
  CHECK(b.config().inputsAllowed);
  const uint32_t x = b.attach();
  b.requestHardware(x);
  b.setInputsEnabled(true);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.inputsEnabled());
  const uint32_t token = b.clientInvalidations();
  CHECK(b.setInputsAllowed(false, error));         // a running client with inputs restarts once without
  CHECK_FALSE(b.inputsEnabled());
  CHECK(b.clientInvalidations() != token);
  CHECK(b.generation() != 0);
  b.fakeStop();
  CHECK_FALSE(b.setInputsAllowed(true, error));
  b.detach(x);
  b.setConfig(stale);
}

TEST_CASE("M7: an explicit studio's ports: the registry, the resolver and a level rendered by ordinal") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  StudioConfig c = saved;
  StudioModule es3;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev1";
  es3.outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio = migratedStudio(c.legacyKeys());
  c.studio.modules.insert(c.studio.modules.begin() + 1, es3);   // es8, es3, es5: es3.out2 is ordinal 9, the gates 16..23
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  CHECK(b.withRegistry([](PortRegistry& r) { return r.size(); }) == 24);
  const std::shared_ptr<const StudioPortResolver> ports = b.ports();
  REQUIRE(ports->output("es3.out2") == PortId(9));
  CHECK(ports->output("es5.gate1") == PortId(16));
  CHECK(b.withRegistry([](PortRegistry& r) { return r.reservedReason(PortId(6)); }) == std::optional<std::string>("ES-5 data"));
  REQUIRE(b.fakeStart(48000.0, 64));
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  Command cv;
  cv.type = CommandType::SetCv;
  cv.instanceId = id;
  cv.generation = b.generation();
  cv.port = PortId(9);
  cv.value = 0.25f;
  REQUIRE(b.controlRing(id).push(cv));
  for (int k = 0; k < 4; ++k) REQUIRE(b.fakeCycle(64));
  InputsSnapshot snap;
  REQUIRE(b.readInputs(snap));
  CHECK(snap.outputVolts[9] == doctest::Approx(2.5));   // es3.out2 by its ordinal
  CHECK(std::isnan(snap.outputVolts[6]));              // ES-8 out 7 carries the ES-5's data
  b.detach(id);
  b.fakeStop();
  b.setConfig(saved);
  CHECK(b.withRegistry([](PortRegistry& r) { return r.size(); }) == 16);
}

TEST_CASE("M7: ids come from the bridge's one sequence; a refused studio never starts") {
  Bridge& b = noDeviceBridge();
  const uint32_t a = b.attach();
  const uint32_t c = b.attach();
  REQUIRE(a != 0);
  REQUIRE(c != 0);
  CHECK((c >> 4) == (a >> 4) + 1);   // consecutive sequences, whatever the slots
  b.detach(a);
  b.detach(c);
  // A refused studio: setConfig keeps it for this session (the save is refused) and nothing starts, the fake included.
  const StudioConfig saved = b.config();
  StudioConfig bad = saved;
  bad.origin = StudioOrigin::Explicit;
  bad.studio.modules[0].outs[1] = bad.studio.modules[0].outs[0];
  bad.studioRefused = studioError(bad.studio);
  REQUIRE_FALSE(bad.studioRefused.empty());
  REQUIRE(b.fakeStart(48000.0, 64));
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  b.requestHardware(id);   // an instance wants the device: setConfig restarts it
  b.setConfig(bad);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config.json: studio refused: " + bad.studioRefused);
  b.setConfig(saved);
  CHECK(b.generation() != 0);   // the fake again
  b.detach(id);
  b.fakeStop();
}

namespace {
// M7 phase D: fake CoreAudio devices and Live cycles.
DeviceInfo fakeDevice(const char* uid, const char* name, double rate, uint32_t outs = 16, uint32_t ins = 12) {
  DeviceInfo d;
  d.uid = uid;
  d.name = name;
  d.outputChannels = outs;
  d.inputChannels = ins;
  d.nominalRate = rate;
  return d;
}
LiveCycle liveCycleN(uint32_t gen, int64_t k) {
  LiveCycle c;
  c.generation = gen;
  c.startNanos = 1'000'000 + uint64_t(k) * 5'333'333;
  c.outputSample = 1000 + k * 256;
  c.outputHostNanos = c.startNanos + 10'666'666;
  c.frames = 256;
  c.rate = 48000.0;
  return c;
}
}  // namespace

TEST_CASE("live device at a start: same device, another device (foreign), missing, and recorded by UID") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0].uid = "";
  c.studio.devices[0].name = "ES-8";
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"", "ES-8", 1};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  b.requestHardware(id);
  CHECK(b.generation() != 0);
  CHECK_FALSE(b.timeline().foreign);
  CHECK_FALSE(b.status().foreign);
  CHECK(b.status().liveDevice == "ES-8");
  CHECK(b.status().deviceUid == "es8-uid");
  CHECK(b.config().studio.devices[0].uid == "es8-uid");   // recorded by the start

  c = b.config();
  c.studio.liveDevice = LiveDevice{"", "Clarett", 1};    // the name rule: one substring match
  b.setConfig(c);
  CHECK(b.generation() != 0);
  CHECK(b.timeline().foreign);
  CHECK(b.timeline().deltaNanos == 8'000'000);   // the fake's alignment: 3 x 128 frames at 48 kHz, no latencies (Task 13)
  const BridgeStatus st = b.status();
  CHECK(st.foreign);
  CHECK(st.liveDevice == "Clarett 8Pre");
  CHECK(st.liveRate == 48000.0);
  CHECK(st.liveBufferFrames == 256);
  CHECK(b.config().studio.liveDevice.uid == "clarett-uid");
  b.fakeLiveCycle(liveCycleN(9, 1));
  LiveCycle lc;
  REQUIRE(b.liveCycle(lc));
  CHECK(lc.generation == 9);

  c = b.config();
  c.studio.liveDevice = LiveDevice{"gone-uid", "Babyface", 1};
  b.setConfig(c);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "Live's device 'Babyface' is not connected");
  REQUIRE(b.liveCycle(lc));
  CHECK(lc.generation == 0);   // the stop invalidated Live's timeline

  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Phase G: the first-run setup (no interface) opens nothing: attach works, a start says the setup has no device") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0)});   // an interface is connected, but the setup names none
  REQUIRE(b.setConfig(firstRunConfig()) == "");
  CHECK(b.config().studio.devices.empty());
  CHECK(b.withRegistry([](PortRegistry& r) { return r.size(); }) == 0);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  b.requestHardware(id);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config: the studio has no device");
  CHECK(b.status().deviceName == "");   // nothing named: no device of anyone's rig in the status
  CHECK(ConfigStore(ConfigStore::defaultDir()).load().studio.devices.empty());   // saved as it is
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("the rate rule is the studio's, per device: an ES-3 refuses 96 kHz, an ES-8 on USB alone runs") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 96000.0)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.liveDevice = LiveDevice{"es8-uid", "ES-8", 1};
  c.studio.modules.resize(1);   // the ES-8 alone (no ES-5: encoded data needs 44.1/48)
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  REQUIRE(b.fakeStart(96000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  CHECK(b.generation() != 0);
  StudioModule es3;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev1";
  es3.outs = {9, 10, 11, 12, 13, 14, 15, 16};
  c.studio.modules.push_back(es3);
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config: ES-3 needs 44.1 or 48 kHz");
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("review round 1: a rate that moves between the preflight and the open is checked again (rule text, or one retry)") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.liveDevice = LiveDevice{"es8-uid", "ES-8", 1};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  b.fakeRateAtOpen(96000.0);   // the ES-8 on USB alone allows 96 kHz: one retry at the new rate
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  REQUIRE(id != 0);
  b.requestHardware(id);
  CHECK(b.generation() != 0);
  CHECK(b.status().sampleRate == 96000.0);
  StudioModule es3;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev1";
  es3.outs = {9, 10, 11, 12, 13, 14, 15, 16};
  c.studio.modules.push_back(es3);
  b.fakeStop();
  REQUIRE(b.fakeStart(48000.0, 128));
  b.fakeRateAtOpen(96000.0);   // with an ES-3 the new rate is refused with the rule's own text, and nothing starts
  b.setConfig(c);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config: ES-3 needs 44.1 or 48 kHz");
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("review round 1: a timing change of Live's device or a foreign engine's restarts it under a new epoch") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"es8-uid", "ES-8", 1};
  c.origin = StudioOrigin::Explicit;
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  const uint32_t same = b.generation();
  REQUIRE(same != 0);
  b.fakeTimingChanged(false);   // Live and the engine share the device: the buffer size is republished, no new epoch
  CHECK(b.generation() == same);
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  b.setConfig(c);
  const uint32_t g1 = b.generation();
  REQUIRE(g1 != 0);
  REQUIRE(b.timeline().foreign);
  DeviceLatency liveLat;        // phase D fixes (T11-4): a restart needs a changed fact; Live's buffer grows to 512
  liveLat.rate = 48000.0;
  liveLat.bufferFrames = 512;
  liveLat.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", liveLat);
  b.fakeTimingChanged(true);    // Live's device latency (or buffer) changed: alignment again, a new epoch
  const uint32_t g2 = b.generation();
  CHECK(g2 != 0);
  CHECK(g2 != g1);
  CHECK(b.timeline().foreign);
  DeviceLatency devLat;         // the ES-8's buffer goes to 256
  devLat.rate = 48000.0;
  devLat.bufferFrames = 256;
  devLat.streams = {StreamLatency{1, 16, 0}};
  b.fakeLatency("es8-uid", devLat);
  b.fakeTimingChanged(false);   // the foreign engine's own device: likewise
  CHECK(b.generation() != g2);
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeLatency("es8-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("review round 2: a lost tap holds the instances with the engine running; Restart audio restarts the tap") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.origin = StudioOrigin::Explicit;
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  const uint32_t g1 = b.generation();
  REQUIRE(g1 != 0);
  b.fakeLiveCycle(liveCycleN(9, 1));
  b.fakeTapFailed();
  CHECK(b.generation() == g1);                       // the engine keeps running
  CHECK(b.timeline().foreign);
  CHECK(b.status().liveError == "Live's device 'Clarett 8Pre': device lost; timing stopped");
  LiveCycle lc;
  REQUIRE(b.liveCycle(lc));
  CHECK(lc.generation == 0);                         // the instances' frame locks see no record: they hold
  b.fakeTapFailed();                                 // a second event of the failed tap is stale
  b.restart();                                       // "Restart audio": the tap again, a new epoch
  CHECK(b.generation() != 0);
  CHECK(b.generation() != g1);
  CHECK(b.status().liveError.empty());
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("status (v9): the timeline filters' counters come through status, cumulative across a restart") {
  Bridge& b = noDeviceBridge();
  const uint32_t x = b.attach();
  b.requestHardware(x);
  REQUIRE(b.fakeStart(48000.0, 512));
  const BridgeStatus::TimelineFilterCounts before = b.status().timelineFilter;
  REQUIRE(b.fakeCycle(512));   // the fake's cycles carry synthesised stamps: the filter is not fed
  CHECK(b.status().timelineFilter.deviceReanchors == before.deviceReanchors);
  CHECK(b.status().timelineFilter.deviceOutliers == before.deviceOutliers);
  REQUIRE(b.fakeRewind());     // two valid cycles, the second back in sample time: a sample-time break
  CHECK(b.status().timelineFilter.deviceReanchors == before.deviceReanchors + 1);
  CHECK(b.serviceRestart());   // the new start resets the filter and keeps its counters
  CHECK(b.status().timelineFilter.deviceReanchors == before.deviceReanchors + 1);
  CHECK(b.status().timelineFilter.liveReanchors == before.liveReanchors);   // no tap runs in the fake
  CHECK(b.status().timelineFilter.liveOutliers == before.liveOutliers);
  b.fakeStop();
  b.detach(x);
}

TEST_CASE("M7 phase D: a foreign engine's alignment: commonDelay, Δ with the device trim, the budget and its refusal") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.deviceTrimMs["dev1"] = 0.4;
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  CHECK(b.timeline().foreign);
  CHECK(b.timeline().deltaNanos == 8'400'000);   // commonDelay 8 ms (3 x 128 / 48 kHz) + the device trim
  BridgeStatus st = b.status();
  CHECK(st.commonDelayMs == doctest::Approx(8.0));
  CHECK(st.deltaMs == doctest::Approx(8.4));
  CHECK(st.liveBlocksHeld == 10);                // ceil((2.667 + 8 + 0.4 trim + 10.667 Live's lead) / 5.333) = 5, x2 for loop splits
                                                 // (review round 2: the trim waits too; phase D fixes, T13-1: Live's output lead)
  CHECK(st.residuals.empty());
  b.detach(id);
  b.fakeStop();
  // A 4096-frame engine under Live's 256: 128 Live blocks in flight: refused.
  REQUIRE(b.fakeStart(48000.0, 4096));
  const uint32_t id2 = b.attach();
  b.requestHardware(id2);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "ES-8 buffer too large for Live's block (4096 frames against 256)");
  CHECK_FALSE(b.timeline().foreign);
  b.detach(id2);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("v9.5: the late-anchor allowance: a foreign engine at 64 or 32 frames keeps 2.5 ms of margin, a same-device one none") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  // The fake's latencies are its buffers alone: commonDelay = 3 B / 48 kHz + max(0, 2.5 ms − B / 48 kHz); Live's 256.
  struct Row {
    uint32_t frames;
    int64_t delta;
    int blocks;
  };
  for (const Row& row : {Row{64, 4'000'000 + 1'166'667, 8}, Row{32, 2'000'000 + 1'833'333, 6}}) {
    CAPTURE(row.frames);
    REQUIRE(b.fakeStart(48000.0, row.frames));
    const uint32_t id = b.attach();
    b.requestHardware(id);
    REQUIRE(b.generation() != 0);
    CHECK(b.timeline().foreign);
    CHECK(b.timeline().deltaNanos == row.delta);   // 5.167 ms at 64 frames (4 ms before v9.5), 3.833 ms at 32 (2 ms)
    const BridgeStatus st = b.status();
    CHECK(st.commonDelayMs == doctest::Approx(double(row.delta) / 1e6));
    CHECK(st.liveBlocksHeld == row.blocks);        // with Live's output lead (512 frames, T13-1): ceil((1.333 + 5.167 + 10.667) /
                                                   // 5.333) = 4, x2; ceil((0.667 + 3.833 + 10.667) / 5.333) = 3, x2
    b.detach(id);
    b.fakeStop();
  }
  // The engine on Live's own device at 64 frames: no foreign engine, no commonDelay, no allowance.
  c.studio.liveDevice = LiveDevice{"es8-uid", "ES-8", 1};
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 64));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  CHECK_FALSE(b.timeline().foreign);
  CHECK(b.status().commonDelayMs == 0.0);
  CHECK(b.status().liveBlocksHeld == 0);
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("review round 1: a latency-only change of Live's device recomputes the alignment under a new epoch") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.origin = StudioOrigin::Explicit;
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  const uint32_t g1 = b.generation();
  REQUIRE(g1 != 0);
  CHECK(b.status().commonDelayMs == doctest::Approx(8.0));
  DeviceLatency live;   // Live's device now reports 1 ms of device latency (48 frames), nothing else changed
  live.rate = 48000.0;
  live.bufferFrames = 256;
  live.deviceLatency = 48;
  live.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", live);
  b.fakeTimingChanged(true);
  CHECK(b.generation() != g1);
  CHECK(b.status().commonDelayMs == doctest::Approx(7.0));   // Live's audio is 1 ms later: 1 ms less to wait
  CHECK(b.timeline().deltaNanos == 8'000'000);               // Δ = jackLive - jackDev + commonDelay: unchanged
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("review round 2: admission counts the trims; the alignment is recomputed from the timing the device opened with") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.deviceTrimMs["dev1"] = 50.0;
  c.trimMs = 50.0;
  c.origin = StudioOrigin::Explicit;
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  CHECK(b.generation() == 0);   // 8 + 50 + 50 ms of lead over 5.3 ms blocks: refused, with the trims named
  CHECK(b.status().error == "ES-8: the trims hold commands too long for Live's block (lead 108.0 ms; at most 32 blocks of 5.3 ms)");
  c.deviceTrimMs.clear();
  c.trimMs = 0.0;
  b.setConfig(c);
  REQUIRE(b.generation() != 0);
  CHECK(b.status().commonDelayMs == doctest::Approx(8.0));
  // The ES-8's buffer grows to 4096 frames between the preliminary alignment and the listeners' installation: the
  // authoritative alignment sees it and refuses; a smaller change is simply taken.
  DeviceLatency big;
  big.rate = 48000.0;
  big.bufferFrames = 4096;
  big.streams = {StreamLatency{1, 16, 0}};
  b.fakeLatencyAtOpen("es8-uid", big);
  b.restart();
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "ES-8 buffer too large for Live's block (4096 frames against 256)");
  b.fakeLatency("es8-uid", DeviceLatency{});   // the buffer back to 128 frames (what the next preliminary read sees) ...
  DeviceLatency moved = big;
  moved.bufferFrames = 256;
  b.fakeLatencyAtOpen("es8-uid", moved);           // ... and 256 once the device is opened
  b.restart();
  CHECK(b.generation() != 0);
  CHECK(b.status().commonDelayMs == doctest::Approx(16.0));   // 3 x 256 / 48 kHz
  CHECK(b.epoch().bufferFrames == 256);   // review round 3: the epoch opens with the accepted snapshot's buffer, not the first read's
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("es8-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("M7: an aggregate's facts at a start: ES-5 data on a resampled sub-device refused, level notices shown") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 36, 32)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "agg-uid", "Clarett + ES-8"};
  c.studio.liveDevice = LiveDevice{"agg-uid", "Clarett + ES-8", 1};
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {21, 22, 23, 24, 25, 26, 27, 28};   // the ES-8's 1-8 behind the Clarett's 20
  c.studio.modules[0].ins = {21, 22, 23, 24};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  AggregateFacts f;
  f.isAggregate = true;
  f.clockMasterUid = "clarett-uid";
  f.subs = {SubDeviceFacts{"clarett-uid", "Clarett 8Pre", 20, false, true, false}, SubDeviceFacts{"es8-uid", "ES-8", 16, true, true, false}};
  b.fakeAggregate("agg-uid", f);
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config: ES-5 data on ES-8: turn drift correction off and lock its clock, or make it the clock source");
  // Without the ES-5 the ES-8's outputs run, with a notice.
  c.studio.modules.pop_back();
  REQUIRE(c.studio.modules.back().type == ModuleType::Es8);
  b.setConfig(c);
  CHECK(b.generation() != 0);
  CHECK(b.status().deviceNotices == std::vector<std::string>{"ES-8 on ES-8: drift correction resamples its outputs"});
  b.detach(id);
  b.fakeStop();
  b.fakeAggregate("agg-uid", AggregateFacts{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("review round 1: an aggregate's listeners come first; a failed watch or a change during the start refuses its ES-5") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 36, 32)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "agg-uid", "Clarett + ES-8"};
  c.studio.liveDevice = LiveDevice{"agg-uid", "Clarett + ES-8", 1};
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {21, 22, 23, 24, 25, 26, 27, 28};
  c.studio.modules[0].ins = {21, 22, 23, 24};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");   // the ES-5 on the ES-8's pair 4: aggregate 27/28
  AggregateFacts good;
  good.isAggregate = true;
  good.clockMasterUid = "es8-uid";
  good.subs = {SubDeviceFacts{"clarett-uid", "Clarett 8Pre", 20, true, true, false}, SubDeviceFacts{"es8-uid", "ES-8", 16, false, true, false}};
  AggregateFacts bad = good;
  bad.subs[1].driftCompensation = true;
  bad.clockMasterUid = "clarett-uid";
  b.fakeAggregate("agg-uid", good);
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);   // the ES-8 is the clock master: its words pass
  // A listener cannot be installed: a change would go unseen, so the encoded data is refused.
  b.fakeAggregateWatchFails(true);
  b.restart();
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config: ES-5 data on Clarett + ES-8: the aggregate's changes cannot be watched (restart RackBridge, or "
                               "check the aggregate in Audio MIDI Setup)");
  b.fakeAggregateWatchFails(false);
  // Drift correction turned on between the first read and the subscription: the read after it sees the change.
  b.fakeAggregateChange("agg-uid", bad, 1);
  b.restart();
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config: ES-5 data on ES-8: turn drift correction off and lock its clock, or make it the clock source");
  // ... or between the check and the epoch: the re-read before it refuses the start.
  b.fakeAggregate("agg-uid", good);
  b.fakeAggregateChange("agg-uid", bad, 2);
  b.restart();
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config: ES-5 data on ES-8: turn drift correction off and lock its clock, or make it the clock source");
  b.fakeAggregate("agg-uid", good);
  b.restart();
  CHECK(b.generation() != 0);
  b.detach(id);
  b.fakeStop();
  b.fakeAggregate("agg-uid", AggregateFacts{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("phase D fixes (T13-4): a refusal caused by Live's output latency names it, not the engine's buffer") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.origin = StudioOrigin::Explicit;
  b.setConfig(c);
  DeviceLatency live;   // Live's jack 100 ms after the ES-8's: every command waits that long beyond the alignment
  live.rate = 48000.0;
  live.bufferFrames = 256;
  live.deviceLatency = 4800;
  live.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", live);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  CHECK(b.generation() == 0);
  CHECK(b.status().error ==
        "ES-8: Live's output latency holds commands too long for Live's block (Live's jack 100.0 ms after the ES-8's; at most 32 "
        "blocks of 5.3 ms)");
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

namespace {
// Phase D fixes: the ES-8 as the engine's device, Live on the Clarett (a foreign engine).
StudioConfig foreignStudio(const StudioConfig& saved) {
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.origin = StudioOrigin::Explicit;
  return c;
}
}  // namespace

TEST_CASE("phase D fixes (T11-4, T13-2, T11-5): a timing notification that changes nothing leaves a foreign engine running") {
  // The fake's events go through the real handlers (onClientEvent, onTapEvent); each re-reads the alignment's inputs and
  // restarts only on a difference.
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  b.setConfig(foreignStudio(saved));
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  const uint32_t g1 = b.generation();
  REQUIRE(g1 != 0);
  REQUIRE(b.timeline().foreign);
  b.fakeTimingChanged(true);    // Live's device re-announced its latency: nothing changed
  b.fakeTimingChanged(false);   // the engine's device likewise
  CHECK(b.generation() == g1);
  DeviceLatency dev;            // the ES-8's safety offset moved: the alignment's input changed
  dev.rate = 48000.0;
  dev.bufferFrames = 128;
  dev.safetyOffset = 24;
  dev.streams = {StreamLatency{1, 16, 0}};
  b.fakeLatency("es8-uid", dev);
  b.fakeTimingChanged(false);
  const uint32_t g2 = b.generation();
  CHECK(g2 != 0);
  CHECK(g2 != g1);
  b.fakeTimingChanged(false);   // the same facts again: no second restart
  CHECK(b.generation() == g2);
  b.fakeTapFailed();            // the tap's later events are stale: no restart from them
  b.fakeTimingChanged(true);
  CHECK(b.generation() == g2);
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("es8-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("phase D fixes (T14-3, T14-5): an aggregate notification restarts the engine only when the checked facts changed") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 36, 32)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "agg-uid", "Clarett + ES-8"};
  c.studio.liveDevice = LiveDevice{"agg-uid", "Clarett + ES-8", 1};
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {21, 22, 23, 24, 25, 26, 27, 28};
  c.studio.modules[0].ins = {21, 22, 23, 24};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");   // the ES-5 on the ES-8's pair 4: aggregate 27/28
  AggregateFacts good;
  good.isAggregate = true;
  good.clockMasterUid = "es8-uid";
  good.subs = {SubDeviceFacts{"clarett-uid", "Clarett 8Pre", 20, true, true, false}, SubDeviceFacts{"es8-uid", "ES-8", 16, false, true, false}};
  b.fakeAggregate("agg-uid", good);
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  const uint32_t g1 = b.generation();
  REQUIRE(g1 != 0);
  b.fakeAggregateEvent();   // a notification with the same facts (a driver re-posting its stream configuration)
  CHECK(b.generation() == g1);
  AggregateFacts passing = good;   // the Clarett's drift correction off: changed, still passing: a restart, new notices
  passing.subs[0].driftCompensation = false;
  b.fakeAggregate("agg-uid", passing);
  b.fakeAggregateEvent();
  const uint32_t g2 = b.generation();
  CHECK(g2 != 0);
  CHECK(g2 != g1);
  CHECK(b.status().deviceNotices.empty());
  AggregateFacts bad = passing;   // the ES-8 drift-corrected under the Clarett's clock: refused while running
  bad.subs[1].driftCompensation = true;
  bad.clockMasterUid = "clarett-uid";
  b.fakeAggregate("agg-uid", bad);
  b.fakeAggregateEvent();
  CHECK(b.generation() == 0);
  CHECK(b.status().error.find("ES-5 data on ES-8") != std::string::npos);
  CHECK(b.status().deviceNotices.empty());
  b.fakeAggregate("agg-uid", good);   // set back, then restarted: runs again
  b.fakeAggregateEvent();             // stopped: the watch is gone, nothing restarts on its own
  CHECK(b.generation() == 0);
  b.restart();
  CHECK(b.generation() != 0);
  b.detach(id);
  b.fakeStop();
  b.fakeAggregate("agg-uid", AggregateFacts{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("phase D fixes (T13-3): the authoritative alignment's HAL reads must agree with the accepted timing snapshot") {
  DeviceLatency lat;
  lat.bufferFrames = 128;
  lat.safetyOffset = 32;
  DeviceTiming t;
  t.bufferFrames = 128;
  t.safetyOffset = 32;
  CHECK(timingAgrees(lat, t));
  t.bufferFrames = 256;   // the HAL read saw a buffer change the snapshot does not hold yet: retry
  CHECK_FALSE(timingAgrees(lat, t));
  t.bufferFrames = 128;
  t.safetyOffset = 16;
  CHECK_FALSE(timingAgrees(lat, t));
}

TEST_CASE("phase D fixes (T11-2): a failed fake start keeps no UID the name rule found") {
  // Task 11's review probe: the ES-8 at 96 kHz with an ES-3, the device recorded by name only: the rate rule refuses the
  // start, and the UID found by the name rule is not recorded (as with hardware).
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 96000.0)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "", "ES-8"};
  c.studio.liveDevice = LiveDevice{"", "ES-8", 1};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  StudioModule es3;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev1";
  es3.outs = {9, 10, 11, 12, 13, 14, 15, 16};
  c.studio.modules.push_back(es3);
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  REQUIRE(b.fakeStart(96000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "config: ES-3 needs 44.1 or 48 kHz");
  CHECK(b.config().studio.devices[0].uid == "");
  CHECK(b.config().studio.liveDevice.uid == "");
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("phase D fixes (T11-1): Live's UID found by the name rule is kept only when the start succeeds") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = foreignStudio(saved);
  c.studio.liveDevice = LiveDevice{"", "Clarett 8Pre", 1};   // by name only
  c.deviceTrimMs["dev1"] = 50.0;                              // refused by the budget, after Live's device was found
  c.trimMs = 50.0;
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  CHECK(b.generation() == 0);
  CHECK(b.config().studio.liveDevice.uid == "");
  c.deviceTrimMs.clear();
  c.trimMs = 0.0;
  b.setConfig(c);
  CHECK(b.generation() != 0);
  CHECK(b.config().studio.liveDevice.uid == "clarett-uid");   // recorded once it ran
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("phase D fixes (T14-2): a start refused after the aggregate gate leaves no notices of it behind") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 36, 32), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "agg-uid", "Clarett + ES-8"};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {21, 22, 23, 24, 25, 26, 27, 28};
  c.studio.modules[0].ins = {21, 22, 23, 24};
  c.deviceTrimMs["dev1"] = 50.0;   // the budget refuses it after the aggregate's check passed with a notice
  c.trimMs = 50.0;
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  AggregateFacts f;
  f.isAggregate = true;
  f.clockMasterUid = "clarett-uid";
  f.subs = {SubDeviceFacts{"clarett-uid", "Clarett 8Pre", 20, false, true, false}, SubDeviceFacts{"es8-uid", "ES-8", 16, true, true, false}};
  b.fakeAggregate("agg-uid", f);
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  CHECK(b.generation() == 0);
  CHECK(b.status().error.find("the trims hold commands too long") != std::string::npos);
  CHECK(b.status().deviceNotices.empty());
  b.detach(id);
  b.fakeStop();
  b.fakeAggregate("agg-uid", AggregateFacts{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("phase D fixes (T15-2): a generic input reads with its own volts, and a stored trim only while it fits them") {
  // Task 15 Step 3b's bridge wiring (applyInputTrimsLocked: each device input with its port's voltsFs, index-aligned with
  // the table): a 5 V DC interface input reads 0.2 of full scale as 1.0 V untrimmed; its stored trim applies; once the
  // input is 20 V, the trim no longer fits (10..40) and the input reads untrimmed with its new volts.
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.liveDevice = LiveDevice{"es8-uid", "ES-8", 1};
  StudioModule g;
  g.id = "generic";
  g.type = ModuleType::Generic;
  g.label = "Lines";
  g.device = "dev1";
  g.outs = {1, 2};
  g.outVolts = 10.0;
  g.ins = {1, 2};
  g.inVolts = 5.0;
  g.inDc = true;
  c.studio.modules = {g};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  const uint32_t a = b.attach();
  b.requestHardware(a);
  b.setInputsEnabled(true);
  REQUIRE(b.fakeStart(48000.0, 512));
  REQUIRE(b.status().inputsOn);
  const std::array<float, 4> raw{{0.2f, 0.2f, 0.2f, 0.2f}};
  REQUIRE(b.fakeCycle(512, &raw));
  InputsSnapshot s;
  REQUIRE(b.readInputs(s));
  CHECK(s.in[0].delivered);
  CHECK_FALSE(s.in[0].trimmed);
  CHECK(s.in[0].volts == doctest::Approx(1.0));   // 5 V per full scale
  InputTrim t;
  t.deviceUid = "es8-uid";
  t.inputPort = "generic.in1";
  t.gain = 5.2;
  t.offset = 0.05;
  t.reference = "generic.out1";
  t.date = "2026-11-10T10:00:00Z";
  std::string error;
  REQUIRE(b.saveInputTrim(t, error));
  REQUIRE(b.fakeCycle(512, &raw));
  REQUIRE(b.readInputs(s));
  CHECK(s.in[0].trimmed);
  CHECK(s.in[0].volts == doctest::Approx(5.2 * 0.2 + 0.05));
  c.studio.modules[0].inVolts = 20.0;
  b.setConfig(c);   // a restart: the trims applied again, by the port's new volts
  REQUIRE(b.generation() != 0);
  REQUIRE(b.fakeCycle(512, &raw));
  REQUIRE(b.readInputs(s));
  CHECK_FALSE(s.in[0].trimmed);
  CHECK(s.in[0].volts == doctest::Approx(4.0));   // 20 V per full scale, the stored trim kept but not applied
  REQUIRE(b.removeInputTrim("es8-uid", 1, error));
  b.fakeStop();
  b.detach(a);
  b.fakeDevices({});
  b.setConfig(saved);
}

namespace {
// Phase D fixes B: topology C on the aggregate "Clarett + ES-8" (the Clarett's 20 outputs, then the ES-8's 16), the
// ES-8 module on 21-28 with its ES-5 on pair 4 (27/28), the ES-8 the clock master: its words pass.
StudioConfig aggregateStudio(const StudioConfig& saved) {
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "agg-uid", "Clarett + ES-8"};
  c.studio.liveDevice = LiveDevice{"agg-uid", "Clarett + ES-8", 1};
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {21, 22, 23, 24, 25, 26, 27, 28};
  c.studio.modules[0].ins = {21, 22, 23, 24};
  c.origin = StudioOrigin::Explicit;
  return c;
}
AggregateFacts passingFacts() {
  AggregateFacts f;
  f.isAggregate = true;
  f.clockMasterUid = "es8-uid";
  f.subs = {SubDeviceFacts{"clarett-uid", "Clarett 8Pre", 20, true, true, false}, SubDeviceFacts{"es8-uid", "ES-8", 16, false, true, false}};
  return f;
}
}  // namespace

TEST_CASE("phase D fixes B (Codex fixD #4): an aggregate that becomes multi-output while running is refused at its notification") {
  // The aggregate's own output count is read with the facts at the notification (not the start's cached count): a plain
  // 36-output aggregate whose own count no longer adds up (32: stacked), its sub-devices unchanged, is a change.
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 36, 32)});
  const StudioConfig c = aggregateStudio(saved);
  REQUIRE(studioError(c.studio) == "");
  b.fakeAggregate("agg-uid", passingFacts());
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 32, 32)});   // the HAL now reports 32 outputs, not 20 + 16
  b.fakeAggregateEvent();
  CHECK(b.generation() == 0);
  CHECK(b.status().error.find("a multi-output aggregate cannot carry encoded data") != std::string::npos);
  b.detach(id);
  b.fakeStop();
  b.fakeAggregate("agg-uid", AggregateFacts{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("phase D fixes B (Codex fixD #5): the watch follows the sub-devices the start accepted, not those it first subscribed to") {
  // The active list changes from A/B to A/C between the subscription and the read after it: the start must not accept
  // A/C while its listeners still watch A/B (a later drift change on C would go unseen). The fake's watch subscribes to
  // the list its first read saw; the gate subscribes again when the accepted list differs.
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 36, 32)});
  const StudioConfig c = aggregateStudio(saved);
  AggregateFacts ac = passingFacts();
  ac.subs[1] = SubDeviceFacts{"es8b-uid", "ES-8 b", 16, false, true, false};
  ac.clockMasterUid = "es8b-uid";
  b.fakeAggregate("agg-uid", passingFacts());
  b.fakeAggregateChange("agg-uid", ac, 1);   // after the first read (the subscription's list): A/C
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  const uint32_t g = b.generation();
  REQUIRE(g != 0);
  CHECK(b.fakeWatchedSubs() == std::vector<std::string>{"clarett-uid", "es8b-uid"});
  b.fakeAggregateEvent();   // the queued notification of that change: the facts and the watch agree, nothing to redo
  CHECK(b.generation() == g);
  AggregateFacts drifted = ac;   // drift correction on C under the Clarett's clock: seen, refused
  drifted.subs[1].driftCompensation = true;
  drifted.clockMasterUid = "clarett-uid";
  b.fakeAggregate("agg-uid", drifted);
  b.fakeAggregateEvent();
  CHECK(b.generation() == 0);
  b.detach(id);
  b.fakeStop();
  b.fakeAggregate("agg-uid", AggregateFacts{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("phase D fixes C (Codex fixD2 #3): a sub-device removed and added again as a new object is a change, though its UID is the same") {
  // The watch listens to the sub-device objects of the active list; a sub-device re-added under the same UID is a new
  // object (its drift listener is on the old one). Its notification, with otherwise equal facts, restarts the engine so
  // the watch subscribes to the new object.
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 36, 32)});
  const StudioConfig c = aggregateStudio(saved);
  AggregateFacts f = passingFacts();
  f.subs[0].objectId = 21;
  f.subs[1].objectId = 22;
  b.fakeAggregate("agg-uid", f);
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  const uint32_t g1 = b.generation();
  REQUIRE(g1 != 0);
  b.fakeAggregateEvent();   // nothing changed
  CHECK(b.generation() == g1);
  f.subs[1].objectId = 23;   // the ES-8 unplugged and plugged in again: same UID, same facts, a new object
  b.fakeAggregate("agg-uid", f);
  b.fakeAggregateEvent();
  const uint32_t g2 = b.generation();
  CHECK(g2 != 0);
  CHECK(g2 != g1);
  b.fakeAggregateEvent();   // the watch follows object 23 now: nothing to redo
  CHECK(b.generation() == g2);
  b.detach(id);
  b.fakeStop();
  b.fakeAggregate("agg-uid", AggregateFacts{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("status (Task 15a, v9.12): the cut counters come through status; dropped does not show every cut") {
  Bridge& b = noDeviceBridge();
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.fakeStart(48000.0, 512));
  const BridgeStatus before = b.status();
  CHECK(before.cuts == 0);         // since this start
  CHECK(before.cutFenced == 0);
  const auto dueGate = [&](uint16_t cutGeneration) {
    Command c;
    c.type = CommandType::SetGate;
    c.instanceId = id;
    c.generation = b.generation();
    c.value = 1.f;
    c.timeBase = rackbridge::TimeBase::DueHost;
    c.hostNanos = 1'000'000'000'000ull;
    c.cutGeneration = cutGeneration;
    return c;
  };
  // A DueHost command stamped before a cut (an older cut generation): dropped by the fence, counted in cutFenced only.
  REQUIRE(b.renderRing(id).push(dueGate(uint16_t(b.cutsOf(id) + 1))));
  REQUIRE(b.fakeCycle(512));
  CHECK(b.status().cutFenced == 1);
  CHECK(b.status().cuts == 0);
  CHECK(b.cutsOf(id) == 0);
  // A current one drained in a cycle without timestamps (every fake cycle): the instance is cut (cuts) and the command
  // is discarded as it is drained (unanchored, inside dropped).
  REQUIRE(b.renderRing(id).push(dueGate(uint16_t(b.cutsOf(id)))));
  REQUIRE(b.fakeCycle(512));
  CHECK(b.status().cuts == 1);
  CHECK(b.status().cutFenced == 1);
  CHECK(b.cutsOf(id) == 1);
  CHECK(b.status().dropped == before.dropped + 1);
  b.fakeStop();
  REQUIRE(b.fakeStart(48000.0, 512));   // a new start: the counters start again (cutsOf, the slot's generation, never resets)
  CHECK(b.status().cuts == 0);
  CHECK(b.status().cutFenced == 0);
  b.fakeStop();
  b.detach(id);
}

TEST_CASE("status (Task 15c): the cut record comes through status; dropped and cuts are its totals, per status") {
  Bridge& b = noDeviceBridge();
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.fakeStart(48000.0, 512));
  const auto identity = [](const BridgeStatus& s) {
    CHECK(s.dropped == s.cutRecord.dropped());
    CHECK(s.cuts == s.cutRecord.cuts());
    CHECK(s.unanchored == s.cutRecord.unanchored());
    CHECK(s.cutFenced == s.cutRecord.cutFenced);
  };
  CHECK(b.status().cutRecord == CutRecord{});   // a start zeroes it
  identity(b.status());
  const auto dueGate = [&]() {
    Command c;
    c.type = CommandType::SetGate;
    c.instanceId = id;
    c.generation = b.generation();
    c.value = 1.f;
    c.timeBase = rackbridge::TimeBase::DueHost;
    c.hostNanos = 1'000'000'000'000ull;
    c.cutGeneration = uint16_t(b.cutsOf(id));
    return c;
  };
  // Two DueHost commands drained in a cycle without timestamps (every fake cycle): one cut, undecided, two discards.
  REQUIRE(b.renderRing(id).push(dueGate()));
  REQUIRE(b.renderRing(id).push(dueGate()));
  REQUIRE(b.fakeCycle(512));
  BridgeStatus s = b.status();
  identity(s);
  CHECK(s.cutRecord.undecidedCuts == 1);
  CHECK(s.cutRecord.undecidedDiscards == 2);
  CHECK(s.cuts == 1);
  CHECK(s.dropped == 2);
  CHECK(s.unanchored == 2);
  // fakeRewind's first cycle is valid and continuous (the line's start, not a break): the stretch is InvalidContinuous.
  REQUIRE(b.fakeRewind());
  s = b.status();
  identity(s);
  CHECK(s.cutRecord.undecidedCuts == 0);
  CHECK(s.cutRecord.failingCuts == 1);
  CHECK(s.cutRecord.failingDiscards == 2);
  CHECK(s.cutRecord.failingBy.invalidContinuous == 1);
  CHECK(s.cuts == 1);
  b.fakeStop();
  b.detach(id);
}

TEST_CASE("status (Task 15a, v9.7): the tap's large outliers and early starts come through status with the filters' counters") {
  Bridge& b = noDeviceBridge();
  const BridgeStatus s = b.status();
  CHECK(s.timelineFilter.liveLargeOutliers == 0);   // no tap runs in the fake
  CHECK(s.timelineFilter.tapEarlyStarts == 0);
  CHECK(s.timelineFilter.livePeriodPpm == 0.0);      // Gate D rerun: the tap filter's period, and the rule of its line
  CHECK(s.timelineFilter.liveLastRestart == "none");
}

namespace {
// Task 15b: topology A's shape in the fake: the ES-8 the engine's device, Live on the Clarett (foreign) unless sameDevice.
StudioConfig bufferStudio(const StudioConfig& saved, bool sameDevice) {
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules.resize(1);
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = sameDevice ? LiveDevice{"es8-uid", "ES-8", 1} : LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.origin = StudioOrigin::Explicit;
  c.deviceTrimMs.clear();
  c.deviceBufferFrames.clear();
  c.trimMs = 0.0;
  REQUIRE(studioError(c.studio) == "");
  return c;
}
}  // namespace

TEST_CASE("Task 15b: a foreign engine opens at the configured buffer; a change restarts it; absent: the device as it is") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = bufferStudio(saved, false);
  b.setConfig(c);
  const int sets0 = b.fakeBufferSets("es8-uid");
  REQUIRE(b.fakeStart(48000.0, 128));   // absent key: the fake's default, nothing set
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  REQUIRE(b.timeline().foreign);
  const BridgeStatus at128 = b.status();
  CHECK(at128.bufferFrames == 128);
  CHECK(b.fakeBufferSets("es8-uid") == sets0);
  b.fakeStop();
  // The device at 256, 128 configured: set before the open, the alignment's numbers those of 128.
  c.deviceBufferFrames["dev1"] = 128;
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 256));
  REQUIRE(b.generation() != 0);
  CHECK(b.timeline().foreign);
  BridgeStatus st = b.status();
  CHECK(st.bufferFrames == 128);
  CHECK(b.epoch().bufferFrames == 128);
  CHECK(st.commonDelayMs == doctest::Approx(8.0));   // 3 x 128 / 48 kHz
  CHECK(st.commonDelayMs == doctest::Approx(at128.commonDelayMs));
  CHECK(st.deltaMs == doctest::Approx(at128.deltaMs));
  CHECK(st.liveBlocksHeld == at128.liveBlocksHeld);
  CHECK(st.deviceNotices.empty());
  CHECK(b.fakeBufferSets("es8-uid") == sets0 + 1);
  // A change of the setting restarts the engine at the new size (setConfig: a new epoch).
  const uint32_t g1 = b.generation();
  c.deviceBufferFrames["dev1"] = 64;
  b.setConfig(c);
  REQUIRE(b.generation() != 0);
  CHECK(b.generation() != g1);
  CHECK(b.status().bufferFrames == 64);
  CHECK(b.status().commonDelayMs == doctest::Approx(4.0 + 2.5 - 64.0 / 48.0));   // with the late-anchor allowance
  CHECK(b.fakeBufferSets("es8-uid") == sets0 + 2);
  // Later another client in this process moves the running engine's buffer: a restart as today, which sets it again.
  const uint32_t g2 = b.generation();
  b.fakeTimingChanged(false, 256);
  REQUIRE(b.generation() != 0);
  CHECK(b.generation() != g2);
  CHECK(b.status().bufferFrames == 64);
  CHECK(b.fakeBufferSets("es8-uid") == sets0 + 3);
  // Removed again: the device is left as it is (64 now), nothing set.
  c.deviceBufferFrames.clear();
  b.setConfig(c);
  REQUIRE(b.generation() != 0);
  CHECK(b.status().bufferFrames == 64);
  CHECK(b.fakeBufferSets("es8-uid") == sets0 + 3);
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Task 15b: each failure of the setting refuses the start with its text and leaves the bridge stopped") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = bufferStudio(saved, false);
  c.deviceBufferFrames["dev1"] = 128;
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 256));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  struct Row {
    FakeBufferStep step;
    uint32_t reports;
    const char* error;
  };
  const Row rows[] = {
      {FakeBufferStep::Range, 0, "config: 'ES-8': cannot read its buffer range"},
      {FakeBufferStep::Set, 0, "config: 'ES-8': buffer 128 frames could not be set"},
      {FakeBufferStep::Get, 0, "config: 'ES-8': cannot read its buffer back after setting 128 frames"},
      {FakeBufferStep::Reports, 512, "config: 'ES-8': buffer 128 frames did not take (it reports 512)"},
  };
  for (const Row& r : rows) {
    b.fakeBufferFailure("es8-uid", r.step, r.reports);
    b.restart();
    CHECK(b.generation() == 0);
    CHECK(b.status().error == r.error);
    CHECK_FALSE(b.timeline().foreign);
    CHECK(b.status().deviceNotices.empty());
  }
  b.fakeBufferFailure("es8-uid", FakeBufferStep::None);
  b.restart();
  REQUIRE(b.generation() != 0);
  CHECK(b.status().error == "");
  CHECK(b.status().bufferFrames == 128);
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Task 15b: the budget refusal (Decision 33) is evaluated against the size in force") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  DeviceLatency live64;   // Live at 64 frames
  live64.rate = 48000.0;
  live64.bufferFrames = 64;
  live64.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", live64);
  StudioConfig c = bufferStudio(saved, false);
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 256));   // the ES-8 at 256 under Live's 64: refused
  const uint32_t id = b.attach();
  b.requestHardware(id);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "ES-8 buffer too large for Live's block (256 frames against 64)");
  c.deviceBufferFrames["dev1"] = 128;   // at 128 it fits
  b.setConfig(c);
  REQUIRE(b.generation() != 0);
  CHECK(b.status().bufferFrames == 128);
  c.deviceBufferFrames["dev1"] = 1024;  // set, then refused by the budget at the size it took
  b.setConfig(c);
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "ES-8 buffer too large for Live's block (1024 frames against 64)");
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Task 15b: the interleaving: another client changes the size between the setting and the open") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = bufferStudio(saved, false);
  c.deviceBufferFrames["dev1"] = 128;
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  DeviceLatency other;   // what the other client leaves: 256 frames
  other.rate = 48000.0;
  other.bufferFrames = 256;
  other.streams = {StreamLatency{1, 16, 0}};
  // Once: the first authoritative read sees 256; one re-set takes and the epoch opens at 128.
  int sets = b.fakeBufferSets("es8-uid");
  b.fakeLatencyAtOpenFor("es8-uid", other, 1);
  b.restart();
  REQUIRE(b.generation() != 0);
  CHECK(b.status().bufferFrames == 128);
  CHECK(b.epoch().bufferFrames == 128);
  CHECK(b.status().commonDelayMs == doctest::Approx(8.0));
  CHECK(b.fakeBufferSets("es8-uid") == sets + 2);   // the setting and one re-set
  // Twice: the second attempt's accepted buffer still differs: refused, no epoch published.
  const uint32_t g = b.generation();
  sets = b.fakeBufferSets("es8-uid");
  b.fakeLatencyAtOpenFor("es8-uid", other, 2);
  b.restart();
  CHECK(b.generation() == 0);
  CHECK(b.status().error ==
        "config: 'ES-8': buffer 128 frames requested, but its timing settled at 256 frames (another client in this process changed it)");
  CHECK_FALSE(b.timeline().foreign);
  CHECK(b.fakeBufferSets("es8-uid") == sets + 2);   // one re-set at most
  b.restart();   // the device left at 256: the next start sets it again
  REQUIRE(b.generation() != 0);
  CHECK(b.generation() == g + 1);   // the refused start published no epoch (the fake's generation moved by this one only)
  CHECK(b.status().bufferFrames == 128);
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("es8-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Task 15b: on Live's own device the setting is skipped, with a notice; a buffer change republishes, no restart") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = bufferStudio(saved, true);
  c.deviceBufferFrames["dev1"] = 128;
  b.setConfig(c);
  const int sets = b.fakeBufferSets("es8-uid");
  REQUIRE(b.fakeStart(48000.0, 64));   // Live runs its device at 64
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  CHECK_FALSE(b.timeline().foreign);
  const std::vector<std::string> notice{"deviceBufferFrames.dev1 is not applied: 'ES-8' is Live's device, whose buffer Live sets"};
  CHECK(b.status().bufferFrames == 64);
  CHECK(b.status().deviceNotices == notice);
  CHECK(b.fakeBufferSets("es8-uid") == sets);
  const uint32_t g = b.generation();
  b.fakeTimingChanged(false, 32);   // Live moves its buffer to 32: republished, the same epoch
  CHECK(b.generation() == g);
  CHECK(b.status().bufferFrames == 32);
  CHECK(b.status().deviceNotices == notice);
  CHECK(b.fakeBufferSets("es8-uid") == sets);
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Task 16 (v9.12, T15-1): an input past the device: inputs on, status().inputSkipped says why, inputError empty") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0, 16, 12)});
  StudioConfig c = saved;
  c.studio.devices[0].uid = "";
  c.studio.devices[0].name = "ES-8";
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 13};   // the fake ES-8 has 12 inputs: in 4 cannot be carried
  c.studio.liveDevice = LiveDevice{"", "ES-8", 1};
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  const uint32_t id = b.attach();
  b.requestHardware(id);
  b.setInputsEnabled(true);
  REQUIRE(b.fakeStart(48000.0, 128));
  BridgeStatus st = b.status();
  REQUIRE(b.generation() != 0);
  CHECK(st.inputsOn);
  CHECK(st.inputError == "");
  CHECK(st.inputSkipped == "input 4: device input 13 does not exist");

  c = b.config();
  c.studio.modules[0].ins = {1, 2, 3, 4};   // every input fits: nothing left out
  b.setConfig(c);
  st = b.status();
  CHECK(st.inputsOn);
  CHECK(st.inputSkipped == "");

  c = b.config();
  c.studio.modules[0].ins = {1, 2, 3, 13};
  b.setConfig(c);
  CHECK(b.status().inputSkipped != "");
  b.setInputsEnabled(false);   // inputs off: nothing is reported as left out
  CHECK_FALSE(b.status().inputsOn);
  CHECK(b.status().inputSkipped == "");

  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

// M7 Task 18 (Step 2): the Hardware page's Apply (studioApplied, then setConfig) and the refused studio's recovery draft.
namespace {
StudioConfig refusedStudio(StudioConfig c) {
  c.origin = StudioOrigin::Explicit;
  c.studio.modules[0].outs[6] = 0;   // es8 out 7 unmapped under the ES-5: studioError refuses it
  REQUIRE(c.studio.modules.size() >= 2);
  REQUIRE(c.studio.modules[1].type == ModuleType::Es5);
  return c;
}
void writeFile(const std::filesystem::path& p, const std::string& text) {
  std::ofstream out(p);
  out << text;
}
}  // namespace

TEST_CASE("Task 18: migratedDraft from a refused studio and a config.v2.json naming an ES-8: one ES-8 on USB, valid") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  const std::filesystem::path backup = ConfigStore::defaultDir() / "config.v2.json";
  REQUIRE_FALSE(std::filesystem::exists(backup));
  writeFile(backup, R"({"version":2,"deviceName":"ES-8","es8OutDeviceChannels":[1,2,3,4,5,6,7,8],"es8InDeviceChannels":[1,2,3,4],"es5Enabled":false})");
  b.setConfig(refusedStudio(saved));
  REQUIRE(b.config().studioRefused == "ES-5: its data output (ES-8 out 7) is not mapped");
  const StudioConfig d = b.migratedDraft();
  REQUIRE(d.studio.modules.size() == 1);
  CHECK(d.studio.modules[0].type == ModuleType::Es8);
  CHECK(d.studio.modules[0].link == Es8Link::Usb);
  CHECK(d.studio.devices[0].name == "ES-8");
  CHECK(studioError(d.studio) == "");
  CHECK(b.config().studioRefused != "");   // nothing applied by the draft
  std::filesystem::remove(backup);
  b.setConfig(saved);
}

TEST_CASE("Task 18 (Codex item 87): the recovery draft carries the backup's trims, applied and saved exactly") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  const std::filesystem::path dir = ConfigStore::defaultDir();
  const std::filesystem::path backup = dir / "config.v2.json";
  writeFile(backup, R"({"version":2,"deviceName":"ES-8","es8OutDeviceChannels":[1,2,3,4,5,6,7,8],"es8InDeviceChannels":[1,2,3,4],)"
                    R"("es5Enabled":true,"es8OutScale":[1.02,1,1,1,1,1,1,1],"es8OutOffset":[0,0,-0.003,0,0,0,0,0]})");
  StudioConfig refused = refusedStudio(saved);
  refused.outputTrims = {{"es8.out1", {0.98, 0.0}}};   // the refused config's own trims: not the draft's
  b.setConfig(refused);
  REQUIRE(b.config().studioRefused != "");
  const StudioConfig d = b.migratedDraft();
  CHECK(d.outputTrims.size() == 2);
  CHECK(d.outputTrims.at("es8.out1").scale == doctest::Approx(1.02));
  CHECK(d.outputTrims.at("es8.out3").offset == doctest::Approx(-0.003));
  // The page's Apply sends the draft's studio and its trims.
  std::string err;
  const auto next = studioApplied(b.config(), studioJson(d.studio), std::nullopt, d.outputTrims, {}, err);
  REQUIRE_MESSAGE(next.has_value(), err);
  b.setConfig(*next);
  CHECK(b.config().studioRefused == "");
  const StudioConfig back = ConfigStore(dir).load();
  CHECK(back.studioRefused == "");
  CHECK(back.origin == StudioOrigin::Explicit);
  REQUIRE(back.outputTrims.size() == 2);
  CHECK(back.outputTrims.at("es8.out1").scale == doctest::Approx(1.02));
  CHECK(back.outputTrims.at("es8.out3").offset == doctest::Approx(-0.003));
  std::filesystem::remove(backup);
  b.setConfig(saved);
}

TEST_CASE("Gate F fixes (H6, Note 6): the recovery's Apply saves the backup's input trims; any other Apply keeps the bridge's") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  const std::filesystem::path dir = ConfigStore::defaultDir();
  const std::filesystem::path backup = dir / "config.v2.json";
  writeFile(backup, R"({"version":2,"deviceName":"Clarett 8Pre","es5Enabled":true,"es8OutScale":[1.006,1,1,1,1,1,1,1],)"
                    R"("inputTrims":[{"input":1,"deviceUid":"FocusritePCIe-00001","gain":10.05,"offset":-0.002,)"
                    R"("reference":"es8.out2","referenceScale":1.0,"referenceOffset":0.0,"checkMv":[0.4,-0.3],"date":"2026-11-03"}]})");
  b.setConfig(refusedStudio(saved));
  REQUIRE(b.config().studioRefused != "");
  REQUIRE(b.config().inputTrims.empty());
  const StudioConfig d = b.migratedDraft();
  REQUIRE(d.inputTrims.size() == 1);
  std::string err;
  auto next = studioApplied(b.config(), studioJson(d.studio), std::nullopt, d.outputTrims, {}, err);
  REQUIRE_MESSAGE(next.has_value(), err);
  StudioConfig plain = *next;
  plain.inputTrims = d.inputTrims;   // a stale copy handed to an ordinary Apply: the bridge's own trims win (batch B)
  b.setConfig(plain);
  CHECK(b.config().inputTrims.empty());
  b.setConfig(refusedStudio(saved));
  REQUIRE(b.config().studioRefused != "");
  next->inputTrims = d.inputTrims;   // the recovery's Apply: its input trims are saved with the studio
  b.setConfig(*next, true);
  CHECK(b.config().studioRefused == "");
  const StudioConfig back = ConfigStore(dir).load();
  CHECK(back.studioRefused == "");
  REQUIRE(back.inputTrims.size() == 1);
  const InputTrim* t = findInputTrim(back, "FocusritePCIe-00001", "es8.in1");
  REQUIRE(t != nullptr);
  CHECK(t->gain == doctest::Approx(10.05));
  CHECK(t->reference == "es8.out2");
  CHECK(t->date == "2026-11-03");
  CHECK(back.outputTrims.at("es8.out1").scale == doctest::Approx(1.006));
  std::filesystem::remove(backup);
  b.setConfig(saved, true);   // the test's own trims back
}

TEST_CASE("Task 18: an applied studio with deviceTrimMs {dev1: -0.3} moves a foreign engine's delta from 8.0 to 7.7 ms") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig c = saved;
  c.studio.devices[0] = StudioDevice{"dev1", "es8-uid", "ES-8"};
  c.studio.modules[0].link = Es8Link::Usb;
  c.studio.modules[0].outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules[0].ins = {1, 2, 3, 4};
  c.studio.liveDevice = LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  c.deviceTrimMs.clear();
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  b.setConfig(c);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  CHECK(b.status().deltaMs == doctest::Approx(8.0));
  std::string err;
  const auto next = studioApplied(b.config(), studioJson(b.config().studio), std::map<std::string, double>{{"dev1", -0.3}},
                                  std::nullopt, {}, err);
  REQUIRE_MESSAGE(next.has_value(), err);
  b.setConfig(*next);
  REQUIRE(b.generation() != 0);
  CHECK(b.status().deltaMs == doctest::Approx(7.7));
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

// ---- M7 Task 15c (GD-3): why an engine restarted ----

namespace {
// The attempts recorded since `before` (the ring keeps the newest kRestartsKept; attempt numbers are cumulative).
std::vector<RestartAttempt> attemptsSince(const BridgeStatus& before, const BridgeStatus& now) {
  const uint32_t last = before.restarts.empty() ? 0 : before.restarts.back().attempt;
  std::vector<RestartAttempt> out;
  for (const RestartAttempt& a : now.restarts)
    if (a.attempt > last) out.push_back(a);
  return out;
}
}  // namespace

TEST_CASE("restarts (Task 15c, GD-3): the pure comparisons name the fact that changed") {
  DeviceLatency a;
  a.rate = 48000.0;
  a.bufferFrames = 128;
  a.safetyOffset = 32;
  a.streams = {StreamLatency{1, 16, 0}, StreamLatency{17, 8, 0}};
  CHECK_FALSE(latencyChange(a, a).changed());
  DeviceLatency b = a;
  b.bufferFrames = 256;
  CHECK(latencyChange(a, b).cause == "buffer");
  CHECK(latencyChange(a, b).detail == "buffer 128 -> 256");
  b = a;
  b.safetyOffset = 48;
  CHECK(latencyChange(a, b).cause == "latency");
  CHECK(latencyChange(a, b).detail == "safety offset 32 -> 48");
  b = a;
  b.streams[1].latencyFrames = 12;
  CHECK(latencyChange(a, b).cause == "latency");
  CHECK(latencyChange(a, b).detail == "stream 2 latency 0 -> 12");
  b = a;
  b.deviceLatency = 7;
  CHECK(latencyChange(a, b).detail == "device latency 0 -> 7");
  b = a;
  b.rate = 44100.0;
  CHECK(latencyChange(a, b).cause == "rate");
  CHECK(latencyChange(a, b).detail == "rate 48000 -> 44100");
  b = a;
  b.streams.pop_back();
  CHECK(latencyChange(a, b).cause == "stream layout");
  CHECK(latencyChange(a, b).detail == "streams 2 -> 1");
  b = a;
  b.streams[1].channels = 10;
  CHECK(latencyChange(a, b).cause == "stream layout");
  CHECK(latencyChange(a, b).detail == "stream 2 channels 8 -> 10");
  b = a;
  b.rateScalar = 1.0001;
  CHECK(latencyChange(a, b).cause == "rate");

  AggregateFacts f;
  f.isAggregate = true;
  f.subs = {SubDeviceFacts{"es8-uid", "ES-8", 16, false, true, false, 22}};
  CHECK(aggregateChange(f, f) == "");
  AggregateFacts g = f;
  g.subs[0].objectId = 23;
  CHECK(aggregateChange(f, g) == "sub-device ES-8 object 22 -> 23");
  g = f;
  g.subs[0].driftCompensation = true;
  CHECK(aggregateChange(f, g) == "sub-device ES-8 drift correction off -> on");
  g = f;
  g.readable = false;
  CHECK(aggregateChange(f, g) == "unreadable");
  g = f;
  g.subs.push_back(SubDeviceFacts{"cl-uid", "Clarett 8Pre", 20, true, true, false, 30});
  CHECK(aggregateChange(f, g) == "sub-devices 1 -> 2");
  g = f;
  g.outputs = 36;
  CHECK(aggregateChange(f, g) == "outputs -1 -> 36");
}

TEST_CASE("restarts (Task 15c, GD-3): a buffer or latency change of a foreign engine records its cause; nothing changed, nothing recorded") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  b.setConfig(foreignStudio(saved));
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  REQUIRE(b.timeline().foreign);
  BridgeStatus before = b.status();
  b.fakeTimingChanged(false);   // re-announced, nothing changed: no attempt
  b.fakeTimingChanged(true);
  CHECK(attemptsSince(before, b.status()).empty());
  // The ES-8's buffer 128 -> 256 (another client in this process): one attempt, from the generation before to the one after.
  const uint32_t g1 = b.generation();
  b.fakeTimingChanged(false, 256);
  BridgeStatus now = b.status();
  std::vector<RestartAttempt> got = attemptsSince(before, now);
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "buffer");
  CHECK(got[0].device == "ES-8");
  CHECK(got[0].detail == "buffer 128 -> 256");
  CHECK(got[0].fromGeneration == g1);
  CHECK(got[0].toGeneration == b.generation());
  CHECK(got[0].toGeneration != g1);
  CHECK(got[0].result == "started");
  CHECK(now.generation == got[0].toGeneration);
  // A stream latency change of the ES-8: `latency`, the stream and its values.
  before = now;
  DeviceLatency dev;
  dev.rate = 48000.0;
  dev.bufferFrames = 256;
  dev.streams = {StreamLatency{1, 16, 12}};
  b.fakeLatency("es8-uid", dev);
  b.fakeTimingChanged(false);
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "latency");
  CHECK(got[0].detail == "stream 1 latency 0 -> 12");
  CHECK(got[0].result == "started");
  // Live's device's buffer through the tap: the cause names Live's device.
  before = b.status();
  b.fakeTimingChanged(true, 512);
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "buffer");
  CHECK(got[0].device == "Clarett 8Pre");
  CHECK(got[0].detail == "buffer 256 -> 512");
  b.fakeLatency("es8-uid", DeviceLatency{});
  b.detach(id);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Gate F fixes (M2, Note 2): a start the budget refused is tried again, once per change of Live's buffer or rate") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  DeviceLatency live;   // Live on the Clarett at 64 frames, the ES-8 at 512 (M2 step 9)
  live.rate = 48000.0;
  live.bufferFrames = 64;
  live.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", live);
  b.setConfig(bufferStudio(saved, false));
  REQUIRE(b.fakeStart(48000.0, 512));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() == 0);
  CHECK(b.status().error == "ES-8 buffer too large for Live's block (512 frames against 64)");
  // A notification that changes nothing the refusal read (re-announced, a latency alone): no attempt.
  BridgeStatus before = b.status();
  b.fakeLiveDeviceChanged();
  live.safetyOffset = 16;
  b.fakeLatency("clarett-uid", live);
  b.fakeLiveDeviceChanged();
  CHECK(attemptsSince(before, b.status()).empty());
  // Live 64 -> 128: tried again by the restart path, refused again: the attempt says why, the text the new numbers.
  live.bufferFrames = 128;
  b.fakeLatency("clarett-uid", live);
  b.fakeLiveDeviceChanged();
  std::vector<RestartAttempt> got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "buffer");
  CHECK(got[0].device == "Clarett 8Pre");
  CHECK(got[0].detail == "buffer 64 -> 128 (refused start retried)");
  CHECK(got[0].fromGeneration == 0);
  CHECK(got[0].result == "refused: ES-8 buffer too large for Live's block (512 frames against 128)");
  CHECK(b.generation() == 0);
  CHECK(b.status().error == "ES-8 buffer too large for Live's block (512 frames against 128)");
  // The same facts notified again: no second attempt (once per change, no loop).
  before = b.status();
  b.fakeLiveDeviceChanged();
  b.fakeLiveDeviceChanged();
  CHECK(attemptsSince(before, b.status()).empty());
  // A rate change of Live's device is a change too.
  live.rate = 44100.0;
  b.fakeLatency("clarett-uid", live);
  b.fakeLiveDeviceChanged();
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "rate");
  CHECK(got[0].detail == "rate 48000 -> 44100 (refused start retried)");
  CHECK(got[0].result.rfind("refused: ES-8 buffer too large for Live's block (512 frames against 128)", 0) == 0);
  // Live 128 -> 256 at 48 kHz: the retry starts it (22 Live blocks held in M2).
  live.rate = 48000.0;
  live.bufferFrames = 256;
  b.fakeLatency("clarett-uid", live);
  before = b.status();
  b.fakeLiveDeviceChanged();
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "rate");   // the first fact that differs from the last refusal's: its rate, 44100 -> 48000
  CHECK(got[0].result == "started");
  REQUIRE(b.generation() != 0);
  CHECK(b.status().error == "");
  CHECK(b.timeline().foreign);
  // Running: the refusal's watch is gone (a running engine's changes come through the tap).
  before = b.status();
  live.bufferFrames = 64;
  b.fakeLatency("clarett-uid", live);
  b.fakeLiveDeviceChanged();
  CHECK(attemptsSince(before, b.status()).empty());
  CHECK(b.generation() != 0);
  // Refused again by Restart audio (Live now at 64), then nobody wants the hardware: a change tries nothing.
  b.restart();
  REQUIRE(b.generation() == 0);
  b.detach(id);
  before = b.status();
  live.bufferFrames = 256;
  b.fakeLatency("clarett-uid", live);
  b.fakeLiveDeviceChanged();
  CHECK(attemptsSince(before, b.status()).empty());
  CHECK(b.generation() == 0);
  // A refusal of another kind (Live's device not connected) is not tried again by a change.
  const uint32_t id2 = b.attach();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0)});
  b.requestHardware(id2);
  REQUIRE(b.generation() == 0);
  CHECK(b.status().error == "Live's device 'Clarett 8Pre' is not connected");
  before = b.status();
  b.fakeLiveDeviceChanged();
  CHECK(attemptsSince(before, b.status()).empty());
  b.detach(id2);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Gate F fixes (review #2): a change of Live's buffer before the refusal's listener is in place still retries once") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  DeviceLatency live;
  live.rate = 48000.0;
  live.bufferFrames = 64;
  live.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", live);
  b.setConfig(bufferStudio(saved, false));
  REQUIRE(b.fakeStart(48000.0, 512));
  DeviceLatency at256 = live;   // Live moves to 256 between the refusal and the listener's registration: no notification
  at256.bufferFrames = 256;
  b.fakeLiveChangeBeforeWatch(at256);
  const BridgeStatus before = b.status();
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() == 0);
  CHECK(b.status().error == "ES-8 buffer too large for Live's block (512 frames against 64)");
  // The registration's own read found the change and queued one retry for main.
  CHECK(b.fakeDeliverLiveRetryPosts() == 1);
  std::vector<RestartAttempt> got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 2);   // the first start, then the retry
  CHECK(got[1].cause == "buffer");
  CHECK(got[1].detail == "buffer 64 -> 256 (refused start retried)");
  CHECK(got[1].result == "started");
  REQUIRE(b.generation() != 0);
  CHECK(b.fakeDeliverLiveRetryPosts() == 0);
  // Without a change before the registration nothing is queued.
  b.fakeLatency("clarett-uid", live);   // back to 64
  b.restart();
  REQUIRE(b.generation() == 0);
  CHECK(b.fakeDeliverLiveRetryPosts() == 0);
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Gate F fixes (review #3): the refusal's watch follows Live's device out and back in under a new object id") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  DeviceInfo clarett = fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20);
  clarett.id = 41;
  const DeviceInfo es8 = fakeDevice("es8-uid", "ES-8", 48000.0);
  b.fakeDevices({es8, clarett});
  DeviceLatency live;
  live.rate = 48000.0;
  live.bufferFrames = 64;
  live.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", live);
  b.setConfig(bufferStudio(saved, false));
  REQUIRE(b.fakeStart(48000.0, 512));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() == 0);
  REQUIRE(b.fakeLiveWatch() == std::optional<AudioObjectID>(41));
  b.fakeDevices({es8});   // unplugged: the watch retires
  CHECK(b.fakeLiveWatch() == std::nullopt);
  BridgeStatus before = b.status();
  b.fakeLiveDeviceChanged();   // no listener: nothing can arrive
  CHECK(attemptsSince(before, b.status()).empty());
  clarett.id = 57;   // back, same UID, a new object: watched again there; nothing changed, nothing queued
  b.fakeDevices({es8, clarett});
  CHECK(b.fakeLiveWatch() == std::optional<AudioObjectID>(57));
  CHECK(b.fakeDeliverLiveRetryPosts() == 0);
  live.bufferFrames = 256;   // a later buffer change reaches the new registration
  b.fakeLatency("clarett-uid", live);
  b.fakeLiveDeviceChanged();
  std::vector<RestartAttempt> got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].detail == "buffer 64 -> 256 (refused start retried)");
  CHECK(got[0].result == "started");
  REQUIRE(b.generation() != 0);
  CHECK(b.fakeLiveWatch() == std::nullopt);   // running: no refusal to watch for
  // Refused again; unplugged; Live changed while away; back under a new object: the registration's read queues the retry.
  live.bufferFrames = 64;
  b.fakeLatency("clarett-uid", live);
  b.restart();
  REQUIRE(b.generation() == 0);
  b.fakeDevices({es8});
  live.bufferFrames = 256;
  b.fakeLatency("clarett-uid", live);
  clarett.id = 63;
  b.fakeDevices({es8, clarett});
  CHECK(b.fakeLiveWatch() == std::optional<AudioObjectID>(63));
  CHECK(b.fakeDeliverLiveRetryPosts() == 1);
  CHECK(b.generation() != 0);
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Gate F fixes (confirmation #1): a notification queued before the watch retired retries nothing; the replug still does") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  DeviceInfo clarett = fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20);
  clarett.id = 41;
  const DeviceInfo es8 = fakeDevice("es8-uid", "ES-8", 48000.0);
  b.fakeDevices({es8, clarett});
  DeviceLatency live;
  live.rate = 48000.0;
  live.bufferFrames = 64;
  live.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", live);
  b.setConfig(bufferStudio(saved, false));
  REQUIRE(b.fakeStart(48000.0, 512));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() == 0);
  CHECK(b.fakeDeliverLiveRetryPosts() == 0);
  b.fakeLiveListenerFires();   // the property callback posts its event to main ...
  b.fakeDevices({es8});        // ... and Live's device goes before main runs it
  live.bufferFrames = 256;     // the retired object still reads (a change it reports)
  b.fakeLatency("clarett-uid", live);
  BridgeStatus before = b.status();
  CHECK(b.fakeDeliverLiveRetryPosts() == 1);
  CHECK(attemptsSince(before, b.status()).empty());   // no retry while Live's device is absent
  clarett.id = 57;   // the replug: watched again, its read finds the change and queues one retry
  b.fakeDevices({es8, clarett});
  CHECK(b.fakeLiveWatch() == std::optional<AudioObjectID>(57));
  CHECK(b.fakeDeliverLiveRetryPosts() == 1);
  const std::vector<RestartAttempt> got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].detail == "buffer 64 -> 256 (refused start retried)");
  CHECK(got[0].result == "started");
  CHECK(b.generation() != 0);
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("Gate F fixes (confirmation #3): Live's device unplugged during the retry's start: the watch comes back with the replug") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  DeviceInfo clarett = fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20);
  clarett.id = 41;
  const DeviceInfo es8 = fakeDevice("es8-uid", "ES-8", 48000.0);
  b.fakeDevices({es8, clarett});
  DeviceLatency live;
  live.rate = 48000.0;
  live.bufferFrames = 64;
  live.streams = {StreamLatency{1, 20, 0}};
  b.fakeLatency("clarett-uid", live);
  b.setConfig(bufferStudio(saved, false));
  REQUIRE(b.fakeStart(48000.0, 512));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() == 0);
  live.bufferFrames = 256;   // a legitimate change, notified while the device is there ...
  b.fakeLatency("clarett-uid", live);
  b.fakeUnplugDuringNextStart("clarett-uid");   // ... and the device goes during the retry's start (the cache still lists it)
  BridgeStatus before = b.status();
  b.fakeLiveDeviceChanged();
  std::vector<RestartAttempt> got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].result.rfind("refused: Live's device 'Clarett 8Pre'", 0) == 0);
  CHECK(b.generation() == 0);
  b.fakeDevices({es8});   // the device list's own notification arrives after the retry
  CHECK(b.fakeLiveWatch() == std::nullopt);
  clarett.id = 57;   // the replug: watched again; its read queues the retry, which starts
  b.fakeDevices({es8, clarett});
  CHECK(b.fakeLiveWatch() == std::optional<AudioObjectID>(57));
  CHECK(b.fakeDeliverLiveRetryPosts() == 1);
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 2);
  CHECK(got[1].result == "started");
  CHECK(b.generation() != 0);
  b.detach(id);
  b.fakeStop();
  b.fakeLatency("clarett-uid", DeviceLatency{});
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("restarts (Task 15c, GD-3): an aggregate's re-added sub-device, a new studio, Restart audio, a rewind, a refused start") {
  Bridge& b = noDeviceBridge();
  const StudioConfig saved = b.config();
  // The aggregate: the ES-8 unplugged and plugged in again (a new object).
  b.fakeDevices({fakeDevice("agg-uid", "Clarett + ES-8", 48000.0, 36, 32)});
  AggregateFacts f = passingFacts();
  f.subs[0].objectId = 21;
  f.subs[1].objectId = 22;
  b.fakeAggregate("agg-uid", f);
  b.setConfig(aggregateStudio(saved));
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.generation() != 0);
  BridgeStatus before = b.status();
  b.fakeAggregateEvent();   // nothing changed: nothing recorded
  CHECK(attemptsSince(before, b.status()).empty());
  f.subs[1].objectId = 23;
  b.fakeAggregate("agg-uid", f);
  b.fakeAggregateEvent();
  std::vector<RestartAttempt> got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "aggregate");
  CHECK(got[0].device == "Clarett + ES-8");
  CHECK(got[0].detail == "sub-device ES-8 object 22 -> 23");
  CHECK(got[0].result == "started");
  b.detach(id);
  b.fakeStop();
  b.fakeAggregate("agg-uid", AggregateFacts{});

  // setConfig with a new studio, then Restart audio, then a rewind serviced.
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  b.setConfig(foreignStudio(saved));
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id2 = b.attach();
  b.requestHardware(id2);
  REQUIRE(b.generation() != 0);
  before = b.status();
  StudioConfig c = foreignStudio(saved);
  c.studio.modules[0].label = "ES-8 left";
  CHECK(b.setConfig(c) == "");
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "studio");
  CHECK(got[0].result == "started");
  CHECK(got[0].toGeneration == b.generation());
  before = b.status();
  b.restart();
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "restart audio");
  CHECK(got[0].fromGeneration == before.generation);
  CHECK(got[0].result == "started");
  before = b.status();
  REQUIRE(b.fakeRewind());
  REQUIRE(b.serviceRestart());
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "rewind");
  CHECK(got[0].result == "started");
  b.detach(id2);
  b.fakeStop();
  b.setConfig(saved);

  // A start refused after the change: the buffer configured, its setting failing at the restart.
  b.fakeDevices({fakeDevice("es8-uid", "ES-8", 48000.0), fakeDevice("clarett-uid", "Clarett 8Pre", 48000.0, 20, 20)});
  StudioConfig r = foreignStudio(saved);
  r.deviceBufferFrames["dev1"] = 128;
  b.setConfig(r);
  REQUIRE(b.fakeStart(48000.0, 128));
  const uint32_t id3 = b.attach();
  b.requestHardware(id3);
  REQUIRE(b.generation() != 0);
  before = b.status();
  b.fakeBufferFailure("es8-uid", FakeBufferStep::Set);
  b.fakeTimingChanged(false, 256);
  got = attemptsSince(before, b.status());
  REQUIRE(got.size() == 1);
  CHECK(got[0].cause == "buffer");
  CHECK(got[0].detail == "buffer 128 -> 256");
  CHECK(got[0].toGeneration == 0);
  CHECK(got[0].result == "refused: config: 'ES-8': buffer 128 frames could not be set");
  b.fakeBufferFailure("es8-uid", FakeBufferStep::None);
  b.detach(id3);
  b.fakeStop();
  b.fakeDevices({});
  b.setConfig(saved);
}

TEST_CASE("restarts (Task 15c, GD-3): the status keeps the newest 8, newest last, numbered cumulatively") {
  Bridge& b = noDeviceBridge();
  REQUIRE(b.fakeStart(48000.0, 512));
  const uint32_t id = b.attach();
  b.requestHardware(id);
  for (int k = 0; k < 11; ++k) b.restart();
  const BridgeStatus s = b.status();
  REQUIRE(s.restarts.size() == kRestartsKept);
  for (size_t i = 1; i < s.restarts.size(); ++i) CHECK(s.restarts[i].attempt == s.restarts[i - 1].attempt + 1);
  CHECK(s.restarts.back().cause == "restart audio");
  CHECK(s.restarts.back().toGeneration == s.generation);
  b.detach(id);
  b.fakeStop();
}

TEST_CASE("status (Task 15c fixes, Codex review of 43aee1c #2): a torn cut-record read after a new start never shows the old run's record") {
  Bridge& b = noDeviceBridge();
  const uint32_t id = b.attach();
  b.requestHardware(id);
  REQUIRE(b.fakeStart(48000.0, 512));
  Command c;
  c.type = CommandType::SetGate;
  c.instanceId = id;
  c.generation = b.generation();
  c.value = 1.f;
  c.timeBase = rackbridge::TimeBase::DueHost;
  c.hostNanos = 1'000'000'000'000ull;
  c.cutGeneration = uint16_t(b.cutsOf(id));
  REQUIRE(b.renderRing(id).push(c));
  REQUIRE(b.fakeCycle(512));
  REQUIRE(b.status().cuts == 1);   // the old run: one cut, one discard
  b.fakeStop();
  REQUIRE(b.fakeStart(48000.0, 512));
  b.fakeCutRecordReadFails(true);   // every read meets a publication in flight
  const BridgeStatus s = b.status();
  CHECK(s.cutRecord == CutRecord{});   // the new start's (zero) record, never the old run's
  CHECK(s.cuts == 0);
  CHECK(s.dropped == 0);
  b.fakeCutRecordReadFails(false);
  b.fakeStop();
  b.detach(id);
}
