// Golden test for the editor snapshot: plugin::snapshotJson() (RackBridge/snapshot_json.cpp, the code the plug-in
// runs) must produce exactly the bytes of the committed fixtures that the Swift decoder's tests read
// (tests/RackBridgeUICoreTests/Fixtures). Any change to a key, a type (an integer written as a double) or the
// ordering fails here; update the fixtures deliberately with
//   RACKBRIDGE_WRITE_FIXTURES=1 RackBridge/tests/run_snapshot_golden.sh
// and then make `swift test` pass against them.
//
//   snapshot_golden <fixture dir>           compare (fails when a fixture is missing or differs)
//   snapshot_golden <fixture dir> --write   (re)write the fixtures

#include "snapshot_json.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

using rackbridge::plugin::SnapshotData;

namespace {

// Instance 7, running on a Clarett at 48 kHz: clock and run claimed, reset chosen on ES-8 out 7 (reserved for the
// ES-5 data, so it is in portErrors), a second instance (2, "Drums é") holding ES-8 out 1, an eviction, a refused
// command. Every counter differs from the others so a swapped field shows.
SnapshotData running()
{
  SnapshotData s;
  s.instanceId = 7;
  s.hostSampleRate = 48000;
  s.hostBlockSize = 512;
  s.lastBlockFrames = 256;
  s.lastCycleOffset = 256;
  s.commandError = "setPort: unknown port \"es9.out1\"";
  s.instance.version = 1;
  s.instance.role = "clock";
  s.instance.label = "Clock A";
  s.instance.labelFollowsTrack = false;
  s.instance.clockPort = "es5.gate1";
  s.instance.runPort = "es5.gate2";
  s.instance.resetPort = "es8.out7";
  s.portErrors = {{"reset", "ES-5 data"}};

  SnapshotData::Bridge& b = s.bridge;
  b.state = "running";
  b.device = "Clarett 8Pre";
  b.error = "";
  b.warning = "silence not confirmed before stop";
  b.sampleRate = 48000;
  b.bufferFrames = 512;
  b.generation = 3;
  b.instances = 2;
  b.clockOwner = 7;
  b.renderOrder = "after-host";
  b.late = 1;
  b.lateAnchors = 2;
  b.dropped = 3;
  b.overloads = 4;
  b.badCycles = 5;
  b.pushFailures = 6;
  b.zombies = 7;
  b.cycles = 123456789;
  b.rejected = 8;
  b.evicted = 9;
  b.lastEviction = SnapshotData::Eviction{"es8.out7", 2, "Drums é", "ES-5 data"};
  b.restartRequested = true;
  b.rewinds = 10;
  b.registryRevision = 11;

  s.config = {"Clarett", true, -0.4};

  for (int i = 1; i <= 8; ++i)
  {
    SnapshotData::Port p;
    p.id = "es8.out" + std::to_string(i);
    if (i == 1)
      p.owner = SnapshotData::Owner{2, "Drums é", "clock", "clock"};
    if (i == 7)
      p.reserved = "ES-5 data";
    s.ports.push_back(p);
  }
  for (int i = 1; i <= 8; ++i)
  {
    SnapshotData::Port p;
    p.id = "es5.gate" + std::to_string(i);
    if (i == 1)
      p.owner = SnapshotData::Owner{7, "Clock A", "clock", "clock"};
    if (i == 2)
      p.owner = SnapshotData::Owner{7, "Clock A", "clock", "run"};
    s.ports.push_back(p);
  }
  s.devices = {"Clarett 8Pre", "MacBook Pro Speakers"};
  return s;
}

// RACKBRIDGE_NO_DEVICE before the first real-time block (errata, Task 15 (6)): the bridge has not tried to start,
// so it reads "stopped" with no error; nothing is enumerated, nothing claimed, ES-8 out 7 reserved for the ES-5.
SnapshotData noDevice()
{
  SnapshotData s;
  s.instanceId = 1;
  s.hostSampleRate = 44100;
  s.hostBlockSize = 512;
  s.instance.label = "Clock";
  s.bridge.state = "stopped";
  s.bridge.device = "Clarett";
  s.bridge.instances = 1;
  s.config = {"Clarett", true, 0.0};
  for (int i = 1; i <= 8; ++i)
  {
    SnapshotData::Port p;
    p.id = "es8.out" + std::to_string(i);
    if (i == 7)
      p.reserved = "ES-5 data";
    s.ports.push_back(p);
  }
  for (int i = 1; i <= 8; ++i)
  {
    SnapshotData::Port p;
    p.id = "es5.gate" + std::to_string(i);
    s.ports.push_back(p);
  }
  return s;
}

bool readFile(const std::string& path, std::string& out)
{
  std::ifstream f(path, std::ios::binary);
  if (!f)
    return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

bool check(const std::string& dir, const char* name, const SnapshotData& data, bool write)
{
  const std::string path = dir + "/" + name;
  const std::string got = rackbridge::plugin::snapshotJson(data);
  if (write)
  {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << got;
    if (!f)
    {
      std::fprintf(stderr, "FAIL %s: could not write\n", path.c_str());
      return false;
    }
    std::printf("wrote %s (%zu bytes)\n", path.c_str(), got.size());
    return true;
  }
  std::string want;
  if (!readFile(path, want))
  {
    std::fprintf(stderr, "FAIL %s: missing (RACKBRIDGE_WRITE_FIXTURES=1 writes it)\n", path.c_str());
    return false;
  }
  if (got == want)
  {
    std::printf("ok   %s (%zu bytes)\n", name, got.size());
    return true;
  }
  size_t i = 0;
  while (i < got.size() && i < want.size() && got[i] == want[i])
    ++i;
  const size_t from = i > 40 ? i - 40 : 0;
  std::fprintf(stderr, "FAIL %s: snapshotJson() differs from the fixture at byte %zu\n  fixture: ...%s\n  plug-in: ...%s\n",
               name, i, want.substr(from, 100).c_str(), got.substr(from, 100).c_str());
  return false;
}

}  // namespace

int main(int argc, char** argv)
{
  if (argc < 2 || argc > 3 || (argc == 3 && std::strcmp(argv[2], "--write") != 0))
  {
    std::fprintf(stderr, "usage: %s <fixture dir> [--write]\n", argv[0]);
    return 2;
  }
  const std::string dir = argv[1];
  const bool write = argc == 3;
  bool ok = check(dir, "snapshot-running.json", running(), write);
  ok = check(dir, "snapshot-no-device.json", noDevice(), write) && ok;
  return ok ? 0 : 1;
}
