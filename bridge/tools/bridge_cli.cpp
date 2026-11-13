// bridge_cli: hardware-in-the-loop checks against the real device.
//
//   bridge_cli --list
//   bridge_cli [STUDIO] --square N [HZ] [AMP] [--seconds N]     port es8.out<N>, N 1..8
//   bridge_cli [STUDIO] --es5-chase [--seconds N]               ports es5.gate1..es5.gate8
//   bridge_cli [STUDIO] --clock BPM [--rate 24ppqn|48ppqn|1/4|1/8|1/16|1/32]
//              [--clock-port es5.gate1] [--run-port es5.gate2] [--reset-port es5.gate3] [--seconds N]
//   bridge_cli [STUDIO] --status [--seconds N]
//   bridge_cli [STUDIO] --print-studio
//   bridge_cli [--device NAME] --probe-buffer-size FRAMES [--seconds N] [--force]
//   STUDIO = [--device NAME] [--live-device NAME]
//
// M7 Task 23: outside --probe-buffer-size, --device NAME sets the studio's record of the instances' device and
// --live-device NAME Live's device record, for this run only (cli_run.h), found by that name (the stored UID cleared, even
// for the record's own name; --device drops the record's trim and buffer size): config.json is read, never written; the edited
// studio goes to a scratch directory handed to the bridge as $RACKBRIDGE_CONFIG_DIR (v3, no v2 key) and removed at the
// end. --status starts the bridge on the studio with no port and prints its status, the M7 line included (foreign,
// liveDevice, commonDelayMs, liveBlocksHeld, residuals, deviceNotices), which every bridge mode prints too.
//
// --square, --es5-chase and --clock go through Bridge::shared(), exactly like a plug-in instance: attach, claim
// the ports in the registry, requestHardware (device, channel map and trim from the studio config file, the
// process-wide hardware lock), ClockPorts on the control ring (main thread), then commands on the render ring
// from a producer thread. Commands are stamped with device samples from the write head (dueSample =
// sampleTime + 2 * frames of one write-head read, hostNanos = 0; never deviceSampleNow(), which lags the write head by about
// buffer + safety offset) and the bridge's current generation. On exit the instance detaches: the io thread
// retires it (its clock and gates drop), and the bridge presents silence before it stops the device.
// --list and --probe-buffer-size stay standalone (their own CoreAudioClient, no bridge, no lock). --print-studio (M7
// Task 22) opens no device at all: it reads config.json's bytes once ($RACKBRIDGE_CONFIG_DIR, else the user's), parses them
// as ConfigStore::load() would but through a path that cannot write (configFromFileText), and prints the studio as v3 with
// its origin (cli_studio.h). Ctrl-C
// (SIGINT, SIGTERM, SIGHUP) stops cleanly and, for the probe, restores the buffer size. Every producer wait goes
// through one StopWait (stop_wait.h), which the main loop stops before the join: the main loop sees the signal
// flag within 10 ms, so Ctrl-C or --seconds expiry never waits out a long square half period. The main loop also
// calls Bridge::serviceRestart() once per status period (the restart the io thread requests after a sample-time
// rewind), as the plug-in does from OnIdle.
#include "rackbridge/bridge/cli_numbers.h"
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include "rackbridge/bridge/bridge.h"
#include "rackbridge/bridge/cli_run.h"
#include "rackbridge/bridge/cli_studio.h"
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/bridge/coreaudio_client.h"
#include "rackbridge/bridge/stop_wait.h"
#include "rackbridge/bridge/timing.h"
#include "rackbridge/command.h"
#include "rackbridge/config.h"
#include "rackbridge/port_registry.h"
#include "rackbridge/ports.h"
#include "rackbridge/renderer.h"
#include "rackbridge/spsc_ring.h"

using namespace rackbridge;
using namespace rackbridge::bridge;
using Clock = std::chrono::steady_clock;

namespace {

std::atomic<bool> gStop{false};
void onSignal(int) { gStop.store(true); }

enum class Mode { None, List, Square, Es5Chase, ClockRun, ProbeBuffer, PrintStudio, Status };

struct Options {
  Mode mode{Mode::None};
  // --probe-buffer-size: the device to probe (default "Clarett"). Task 23: in the bridge modes and --print-studio, the
  // studio's record of the instances' device for this run (cli::RunOverrides::device), with --live-device beside it.
  std::string device{"Clarett"};
  bool deviceGiven{false};
  std::optional<std::string> liveDevice;
  double seconds{0};             // 0 = until Ctrl-C (probe: 3 s after the change)
  int squareOut{1};
  double hz{1.0};
  float amp{0.5f};
  Clock::duration halfPeriod{};   // --square: 0.5 / hz, checked representable at parse time
  double bpm{120.0};
  ClockRate rate{ClockRate::Ppqn24};
  // M7: ports by name; runOnBridge resolves them on the bridge's studio (an ordinal is only valid for its epoch).
  std::string clockPortName{"es5.gate1"}, runPortName{"es5.gate2"}, resetPortName{"es5.gate3"};
  PortId clockPort, runPort, resetPort, squarePort;   // resolved
  std::array<PortId, 8> chasePorts{};                 // resolved: es5.gate1..8
  uint32_t probeFrames{0};
  bool force{false};
};

const char* stateName(ClientState s) {
  switch (s) {
    case ClientState::Stopped: return "Stopped";
    case ClientState::Running: return "Running";
    case ClientState::DeviceLost: return "DeviceLost";
    case ClientState::Error: return "Error";
  }
  return "?";
}

void usage() {
  std::fprintf(stderr,
               "usage:\n"
               "  bridge_cli --list\n"
               "  bridge_cli [STUDIO] --square N [HZ] [AMP] [--seconds N]    a square on port es8.out<N>, N 1..8\n"
               "             HZ in [0.1, 50] (default 1), AMP in [0, 1] (default 0.5)\n"
               "  bridge_cli [STUDIO] --es5-chase [--seconds N]              ports es5.gate1..es5.gate8, 4 steps/s\n"
               "  bridge_cli [STUDIO] --clock BPM [--rate 24ppqn|48ppqn|1/4|1/8|1/16|1/32]\n"
               "             [--clock-port es5.gate1] [--run-port es5.gate2] [--reset-port es5.gate3] [--seconds N]\n"
               "             ports by name (es8.out3, es3.out1, es5.gate4, ...): the studio's\n"
               "  bridge_cli [STUDIO] --status [--seconds N]\n"
               "             starts the bridge on the studio with no port and prints its status each second,\n"
               "             with Live's device: foreign, liveDevice, commonDelayMs, liveBlocksHeld, residuals,\n"
               "             deviceNotices (every bridge mode prints that line too)\n"
               "  bridge_cli [STUDIO] --print-studio\n"
               "             loads config.json and prints its studio as v3 (the trims by name) with its origin\n"
               "             (migrated or explicit) and a refusal; no device, nothing written\n"
               "  bridge_cli [--device NAME] --probe-buffer-size FRAMES [--seconds N] [--force]\n"
               "             changes the buffer size of device NAME (default Clarett) for 3 s (or N), logs\n"
               "             mSampleTime, restores it; refuses while another process runs the device unless --force\n"
               "  STUDIO = [--device NAME] [--live-device NAME], for this run only (config.json is not written):\n"
               "             --device NAME: the studio's device (module es8's) is the device NAME, found by name\n"
               "             (its own name too: the stored UID is cleared); its modules keep their channels, its\n"
               "             trim and buffer size are dropped\n"
               "             --live-device NAME: Live's device is the device NAME, found by name (UID cleared)\n"
               "  --seconds N: 0.5 <= N <= 86400; without it, runs until Ctrl-C (the probe: 3 s after the change)\n"
               "  --square, --es5-chase, --clock and --status run on the bridge: the studio (devices, modules,\n"
               "  Live's device) and the trims come from config.json in ~/Library/Application Support/RackBridge\n"
               "  (or $RACKBRIDGE_CONFIG_DIR); the hardware lock always lives in ~/Library/Application Support/RackBridge\n");
}

std::optional<ClockRate> parseRate(const std::string& s) {
  if (s == "24ppqn" || s == "24") return ClockRate::Ppqn24;
  if (s == "48ppqn" || s == "48") return ClockRate::Ppqn48;
  if (s == "1/4") return ClockRate::Quarter;
  if (s == "1/8") return ClockRate::Eighth;
  if (s == "1/16") return ClockRate::Sixteenth;
  if (s == "1/32") return ClockRate::ThirtySecond;
  return std::nullopt;
}

bool parse(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto need = [&](int k) {
      if (i + k >= argc) { std::fprintf(stderr, "%s needs %d argument(s)\n", a.c_str(), k); return false; }
      return true;
    };
    auto port = [&](std::string& p) {
      if (!need(1)) return false;
      p = argv[++i];
      if (!isOutputPortName(p)) { std::fprintf(stderr, "bad port '%s' (a port name: es8.out1, es5.gate1, ...)\n", argv[i]); return false; }
      return true;
    };
    if (a == "--list") o.mode = Mode::List;
    else if (a == "--print-studio") o.mode = Mode::PrintStudio;
    else if (a == "--status") o.mode = Mode::Status;
    else if (a == "--help" || a == "-h") return false;
    else if (a == "--device") { if (!need(1)) return false; o.device = argv[++i]; o.deviceGiven = true; }
    else if (a == "--live-device") { if (!need(1)) return false; o.liveDevice = argv[++i]; }
    else if (a == "--seconds") {
      if (!need(1)) return false;
      ++i;
      const auto parsedSecs = cli::parseDouble(argv[i]);
      if (!parsedSecs) { std::fprintf(stderr, "--seconds needs a number\n"); return false; }
      const double secs = *parsedSecs;
      if (!(secs >= 0.5 && secs <= 86400.0)) { std::fprintf(stderr, "--seconds needs a number in [0.5, 86400]\n"); return false; }
      o.seconds = secs;
    }
    else if (a == "--force") o.force = true;
    else if (a == "--square") {
      if (!need(1)) return false;
      o.mode = Mode::Square;
      const auto out = cli::parseInt(argv[++i], 1, 8);
      if (!out) { std::fprintf(stderr, "--square OUT needs a number, 1..8\n"); return false; }
      o.squareOut = *out;
      if (i + 1 < argc) if (const auto hz = cli::parseDouble(argv[i + 1])) { o.hz = *hz; ++i; }
      if (i + 1 < argc) if (const auto amp = cli::parseDouble(argv[i + 1])) { o.amp = float(*amp); ++i; }
      // At most 50 Hz: one command per half period, stamped at the write head, so faster edges would pile onto one
      // due sample. At least 0.1 Hz: a 5 s half period is the longest wait worth having (the wait is interruptible
      // anyway, see StopWait).
      if (!(o.hz >= 0.1 && o.hz <= 50.0)) { std::fprintf(stderr, "--square HZ must be in [0.1, 50]\n"); return false; }
      if (!(o.amp >= 0.f && o.amp <= 1.f)) { std::fprintf(stderr, "--square AMP must be in [0, 1]\n"); return false; }
      const double halfSeconds = 0.5 / o.hz;
      const double maxSeconds = std::chrono::duration<double>(Clock::duration::max()).count();
      if (!(std::isfinite(halfSeconds) && halfSeconds > 0.0 && halfSeconds < maxSeconds)) {
        std::fprintf(stderr, "--square HZ gives a period that is not representable\n");
        return false;
      }
      o.halfPeriod = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(halfSeconds));
      if (o.halfPeriod <= Clock::duration::zero()) { std::fprintf(stderr, "--square HZ gives a period that is not representable\n"); return false; }
    }
    else if (a == "--es5-chase") o.mode = Mode::Es5Chase;
    else if (a == "--clock") {
      if (!need(1)) return false;
      o.mode = Mode::ClockRun;
      const auto bpm = cli::parseDouble(argv[++i]);
      if (!bpm) { std::fprintf(stderr, "--clock needs a number (BPM)\n"); return false; }
      o.bpm = *bpm;
      if (!(o.bpm >= 20.0 && o.bpm <= 400.0)) { std::fprintf(stderr, "--clock BPM must be 20..400\n"); return false; }
    }
    else if (a == "--rate") {
      if (!need(1)) return false;
      const auto r = parseRate(argv[++i]);
      if (!r) { std::fprintf(stderr, "bad rate '%s'\n", argv[i]); return false; }
      o.rate = *r;
    }
    else if (a == "--clock-port") { if (!port(o.clockPortName)) return false; }
    else if (a == "--run-port") { if (!port(o.runPortName)) return false; }
    else if (a == "--reset-port") { if (!port(o.resetPortName)) return false; }
    else if (a == "--probe-buffer-size") {
      if (!need(1)) return false;
      o.mode = Mode::ProbeBuffer;
      const auto frames = cli::parseInt(argv[++i], 1, INT_MAX);
      if (!frames) { std::fprintf(stderr, "--probe-buffer-size needs a number (frame count)\n"); return false; }
      o.probeFrames = uint32_t(*frames);
    }
    else { std::fprintf(stderr, "unknown argument %s\n", a.c_str()); return false; }
  }
  if (o.mode == Mode::ClockRun && (o.clockPortName == o.runPortName || o.clockPortName == o.resetPortName || o.runPortName == o.resetPortName)) {
    std::fprintf(stderr, "--clock-port, --run-port and --reset-port must be three different ports\n");
    return false;
  }
  // Task 23: --device is the probed device for --probe-buffer-size and the studio's device elsewhere; --list takes
  // neither, and --live-device belongs to the studio modes only.
  if (o.mode == Mode::List && (o.deviceGiven || o.liveDevice)) {
    std::fprintf(stderr, "--list takes no --device or --live-device\n");
    return false;
  }
  if (o.mode == Mode::ProbeBuffer && o.liveDevice) {
    std::fprintf(stderr, "--live-device applies to the bridge modes and --print-studio, not to --probe-buffer-size\n");
    return false;
  }
  return o.mode != Mode::None;
}

// Task 23: the studio overrides of a bridge mode or --print-studio.
cli::RunOverrides runOverrides(const Options& o) {
  cli::RunOverrides r;
  if (o.deviceGiven) r.device = o.device;
  r.liveDevice = o.liveDevice;
  return r;
}

template <typename T>
OSStatus getDeviceProp(AudioDeviceID dev, AudioObjectPropertySelector sel, T& out) {
  const AudioObjectPropertyAddress a{sel, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  UInt32 size = sizeof(T);
  return AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, &out);
}

int listDevices() {
  const auto devs = listOutputDevices();
  if (devs.empty()) { std::printf("no output devices\n"); return 1; }
  for (const auto& d : devs) {
    UInt32 buffer = 0;   // this process's view of the IO buffer size
    const OSStatus st = getDeviceProp(d.id, kAudioDevicePropertyBufferFrameSize, buffer);
    std::printf("[%u] %s  outs=%u ins=%u  buffer=", d.id, d.name.c_str(), d.outputChannels, d.inputChannels);
    if (st == noErr) std::printf("%u", buffer); else std::printf("? (status %d)", int(st));
    std::printf("  rate=%.0f  uid=%s\n", d.nominalRate, d.uid.c_str());
    for (size_t c = 0; c < d.channelNames.size(); ++c) std::printf("    out %2zu: %s\n", c + 1, d.channelNames[c].c_str());
    for (size_t c = 0; c < d.inputChannelNames.size(); ++c) std::printf("    in  %2zu: %s\n", c + 1, d.inputChannelNames[c].c_str());
  }
  return 0;
}

OSStatus setBufferFrames(AudioDeviceID dev, UInt32 frames) {
  const AudioObjectPropertyAddress a{kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  return AudioObjectSetPropertyData(dev, &a, 0, nullptr, sizeof frames, &frames);
}

// Everything the io thread and the timer thread share. The renderer is io-owned once the client runs.
// The client is declared last so it is destroyed (and its IOProc stopped) before anything it renders into.
struct Session {
  Renderer renderer;
  SpscRing<Command, 1024> ring;        // timer thread -> io thread
  std::atomic<uint32_t> pushFailures{0};
  std::atomic<uint32_t> stateEvents{0};
  // Sample-timeline continuity as the io thread sees it (outputSample != previous + frames).
  int64_t expectNext{-1};              // io thread only
  std::atomic<uint32_t> jumps{0};
  std::atomic<int64_t> lastJumpExpected{0}, lastJumpActual{0};
  CoreAudioClient client;

  void push(const Command& c) { if (!ring.push(c)) pushFailures.fetch_add(1, std::memory_order_relaxed); }

  void render(const CycleInfo& c, float* const* chans, int nChans) {
    if (expectNext >= 0 && c.outputSample != expectNext) {
      lastJumpExpected.store(expectNext, std::memory_order_relaxed);
      lastJumpActual.store(c.outputSample, std::memory_order_relaxed);
      jumps.fetch_add(1, std::memory_order_relaxed);
    }
    expectNext = c.outputSample + c.frames;
    Command cmd;
    while (ring.pop(cmd)) {
      if (cmd.type == CommandType::ClockPorts) renderer.applyNow(cmd);
      else renderer.queueCommand(cmd);
    }
    renderer.render(c.outputSample, c.frames, chans, nChans);
  }
};

void printTiming(const CoreAudioClient& c) {
  const DeviceTiming t = c.deviceTiming();
  std::printf("timing: rate=%.0f buffer=%u safetyOffset=%u outputLatency=%u generation=%u\n", t.sampleRate, t.bufferFrames,
              t.safetyOffset, t.outputLatency, c.generation());
  std::fflush(stdout);
}

// Waits on the main thread's run loop, so blocks the bridge posts to the main queue (client state changes) run here.
bool sleepUnless(Clock::time_point until) {
  while (!gStop.load()) {
    const auto now = Clock::now();
    if (now >= until) return true;
    const double left = std::chrono::duration<double>(std::min<Clock::duration>(until - now, std::chrono::milliseconds(10))).count();
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, left, true);
  }
  return false;
}

const char* claimResultName(ClaimResult r) {
  switch (r) {
    case ClaimResult::Ok: return "ok";
    case ClaimResult::Taken: return "taken";
    case ClaimResult::Reserved: return "reserved";
    case ClaimResult::Invalid: return "invalid";
  }
  return "?";
}

void printBridgeStatus(Bridge& b, double t, uint64_t& lastCycles) {
  const BridgeStatus st = b.status();
  const auto now = b.deviceSampleNow();   // diagnostics only
  std::printf("t=%5.1fs cycles=%llu (+%llu) bad=%u late=%u lateAnchors=%u dropped=%u overloads=%u pushFailures=%u zombies=%u "
              "rejected=%u refused=%u fenced=%u order=%s clocks=%d gen=%u buffer=%u now=%lld state=%s%s%s\n",
              t, (unsigned long long)st.cycles,
              (unsigned long long)(st.cycles >= lastCycles ? st.cycles - lastCycles : st.cycles),   // cycles restart at 0 with the device
              st.badCycles, st.late, st.lateAnchors,
              st.dropped, st.overloads, st.pushFailures, st.zombies, st.rejected, st.refused, st.fenced, renderOrderName(st.renderOrder), st.clocks,
              st.generation, st.bufferFrames, now ? (long long)*now : -1LL, clientStateName(st.state), st.error.empty() ? "" : " error: ",
              st.error.c_str());
  std::printf("%s\n", cli::liveStatusLine(st).c_str());   // Task 23: Live's device and the timing (cli_run.h)
  if (!st.warning.empty()) std::printf("  warning: %s\n", st.warning.c_str());
  std::fflush(stdout);
  lastCycles = st.cycles;
}

// A command for the render ring, stamped two buffers past the write head of the bridge's current timeline, from one
// snapshot read (sampleTime and that cycle's frames, never epoch().bufferFrames, which a buffer-size listener updates
// later than the IOProc sees the change). The next cycle covers [head + B, head + 2B), so head + 2B is at least one
// whole buffer ahead of anything rendered: never late unless this thread stalls for over a buffer. nullopt (skip this
// step) while the bridge is not running, before its first cycle, or with an empty cycle.
std::optional<Command> stamped(const Bridge& b, uint32_t id, CommandType type) {
  const uint32_t gen = b.generation();
  const auto head = b.writeHead();
  if (gen == 0 || !head) return std::nullopt;
  Command c;
  c.type = type;
  c.instanceId = id;    // producers stamp their own id; the io thread drops a mismatch
  c.generation = gen;   // a restart between the two reads only gets the command dropped on the io thread
  c.dueSample = head->sampleTime + 2 * int64_t(head->frames);
  return c;
}

// Producer thread body for --square / --es5-chase / --clock: the only pusher on this instance's render ring. Every
// wait is stop.waitUntil(), so stop.stop() ends it within a wake-up whatever the period.
void produce(Bridge& b, uint32_t id, const Options& o, StopWait& stop) {
  RenderRing& ring = b.renderRing(id);
  auto push = [&](const Command& c) { if (!ring.push(c)) b.countPushFailure(id); };
  auto next = Clock::now();
  if (o.mode == Mode::Square) {
    const Clock::duration half = o.halfPeriod;
    bool high = false;
    while (!stop.stopped()) {
      if (auto c = stamped(b, id, CommandType::SetCv)) {
        high = !high;
        c->port = o.squarePort;
        c->value = high ? o.amp : -o.amp;
        push(*c);
      }
      next += half;
      if (!stop.waitUntil(next)) return;
    }
  } else if (o.mode == Mode::Es5Chase) {
    int step = 0;
    while (!stop.stopped()) {
      if (auto off = stamped(b, id, CommandType::SetGate)) {
        off->port = o.chasePorts[size_t((step + 7) % 8)];
        off->value = 0.f;
        Command on = *off;
        on.port = o.chasePorts[size_t(step % 8)];
        on.value = 1.f;
        push(*off);
        push(on);
        ++step;
      }
      next += std::chrono::milliseconds(250);   // 4 steps per second, as the spike
      if (!stop.waitUntil(next)) return;
    }
  } else if (o.mode == Mode::ClockRun) {
    uint32_t rateGen = 0;
    double sampleRate = 0;
    while (!stop.stopped()) {
      if (auto t = stamped(b, id, CommandType::Transport)) {
        // A restart may change the rate. status() takes the bridge's mutex: fine on this (non-real-time) thread.
        if (t->generation != rateGen) { sampleRate = b.status().sampleRate; rateGen = t->generation; }
        if (sampleRate > 0) {
          t->running = 1;
          t->tempo = o.bpm;
          t->ppq = double(t->dueSample) / sampleRate * o.bpm / 60.0;   // synthetic: the beat follows the device timeline
          push(*t);
        }
      }
      next += std::chrono::milliseconds(10);
      if (!stop.waitUntil(next)) return;
    }
  }
}

// Main thread: the clock's ports on the control ring, for the bridge's current generation.
bool pushClockPorts(Bridge& b, uint32_t id, const Options& o) {
  Command ports;
  ports.type = CommandType::ClockPorts;
  ports.instanceId = id;
  ports.generation = b.generation();
  ports.flags = 7;
  ports.rate = o.rate;
  ports.port = o.clockPort;
  ports.port2 = o.runPort;
  ports.port3 = o.resetPort;
  ports.pulseWidthMs = 5.0;
  if (ports.generation == 0) return false;
  if (!b.controlRing(id).push(ports)) { b.countPushFailure(id); return false; }
  return true;
}

// The bridge modes (--square, --es5-chase, --clock, --status) on the bridge whose config directory is `runDir` (the
// run's edited studio) or, without one, `userDir`.
int runSession(const Options& given, const std::filesystem::path& userDir, const std::optional<std::filesystem::path>& runDir) {
  Bridge& b = Bridge::shared();
  const StudioConfig cfg = b.config();
  // M7: the names resolved on the bridge's studio, for its instances' device.
  Options o = given;
  const std::shared_ptr<const StudioPortResolver> ports = b.ports();
  const auto resolve = [&](const std::string& name, PortId& out) {
    std::string why;
    if (const std::optional<PortId> p = ports->output(name, &why)) { out = *p; return true; }
    std::fprintf(stderr, "port %s: %s\n", name.c_str(), why.c_str());
    return false;
  };
  bool resolved = true;
  if (o.mode == Mode::ClockRun)
    resolved = resolve(o.clockPortName, o.clockPort) && resolve(o.runPortName, o.runPort) && resolve(o.resetPortName, o.resetPort);
  else if (o.mode == Mode::Square)
    resolved = resolve("es8.out" + std::to_string(o.squareOut), o.squarePort);
  else if (o.mode == Mode::Es5Chase)
    for (int g = 0; g < 8 && resolved; ++g) resolved = resolve("es5.gate" + std::to_string(g + 1), o.chasePorts[size_t(g)]);
  if (!resolved) return 2;
  // Task 23: the studio by its records (the v2 deviceName is gone from v3 files): the instances' device and Live's.
  const std::string instanceDevice = defaultInstanceDevice(cfg.studio);
  const StudioDevice* dev = findStudioDevice(cfg.studio, instanceDevice);
  std::printf("config: %s%s%s  device %s '%s', Live's device '%s', trimMs=%.2f%s%s\n", (userDir / "config.json").c_str(),
              runDir ? ", for this run " : "", runDir ? (*runDir / "config.json").c_str() : "", instanceDevice.c_str(),
              dev ? dev->name.c_str() : "", cfg.studio.liveDevice.name.c_str(), cfg.trimMs,
              cfg.studioRefused.empty() ? "" : " studio refused: ", cfg.studioRefused.c_str());
  std::fflush(stdout);

  const uint32_t id = b.attach();
  if (id == 0) { std::fprintf(stderr, "attach failed: %s\n", b.status().error.c_str()); return 1; }

  struct Want { PortId port; const char* signal; };
  std::vector<Want> wants;   // --status claims none
  const char* role = "cv";
  if (o.mode == Mode::ClockRun) {
    role = "clock";
    wants = {{o.clockPort, "clock"}, {o.runPort, "run"}, {o.resetPort, "reset"}};
  } else if (o.mode == Mode::Square) {
    wants = {{o.squarePort, "square"}};
  } else if (o.mode == Mode::Es5Chase) {
    role = "gates";
    for (const PortId g : o.chasePorts) wants.push_back({g, "chase"});
  }
  for (const Want& w : wants) {
    std::string why;
    const ClaimResult r = b.withRegistry([&](PortRegistry& reg) {
      const ClaimResult res = reg.claim(w.port, Claim{id, "bridge_cli", role, w.signal});
      if (res == ClaimResult::Reserved) why = reg.reservedReason(w.port).value_or("");
      if (res == ClaimResult::Taken) why = reg.owner(w.port) ? reg.owner(w.port)->label : "";
      return res;
    });
    if (r != ClaimResult::Ok) {
      const TableOutput* t = ports->table().output(portOrdinal(w.port));
      std::fprintf(stderr, "claim %s failed: %s%s%s\n", t ? t->name.c_str() : "?", claimResultName(r), why.empty() ? "" : ": ", why.c_str());
      b.detach(id);
      return 1;
    }
  }

  b.requestHardware(id);
  const BridgeStatus st0 = b.status();
  if (st0.state != ClientState::Running) {
    std::fprintf(stderr, "bridge: %s: %s\n", clientStateName(st0.state), st0.error.c_str());
    b.detach(id);
    std::printf("stopped (nothing driven)\n");
    return 1;
  }
  std::printf("bridge: device '%s' rate=%.0f buffer=%u generation=%u instance=%u\n", st0.deviceName.c_str(), st0.sampleRate,
              st0.bufferFrames, st0.generation, id);
  if (o.mode == Mode::ClockRun)
    std::printf("clock: %.1f BPM, ports %s/%s/%s\n", o.bpm, o.clockPortName.c_str(), o.runPortName.c_str(), o.resetPortName.c_str());
  else if (o.mode == Mode::Square)
    std::printf("square: es8.out%d %.2f Hz amp %.2f\n", o.squareOut, o.hz, double(o.amp));
  else if (o.mode == Mode::Es5Chase)
    std::printf("es5-chase: es5.gate1..8 at 4 steps/s\n");
  else
    std::printf("status: no port claimed, nothing driven\n");
  std::fflush(stdout);

  uint32_t portsGen = 0;
  if (o.mode == Mode::ClockRun && pushClockPorts(b, id, o)) portsGen = b.generation();

  StopWait producerStop;
  std::thread producer([&] { produce(b, id, o, producerStop); });
  const auto t0 = Clock::now();
  uint64_t lastCycles = 0;
  int ret = 0;
  int notRunning = 0;   // consecutive status periods without a running bridge
  for (int sec = 1; o.seconds <= 0 || sec <= int(o.seconds + 0.5); ++sec) {
    if (!sleepUnless(t0 + std::chrono::seconds(sec))) break;
    // The io thread saw the sample time rewind and closed the epoch: restart here, on the main thread.
    if (b.serviceRestart()) std::printf("bridge: sample time went backwards; restarted (generation %u)\n", b.generation());
    // A restart (sample-rate change) publishes a new generation: re-send the ports, as a plug-in instance does.
    if (o.mode == Mode::ClockRun && b.generation() != 0 && b.generation() != portsGen && pushClockPorts(b, id, o)) portsGen = b.generation();
    printBridgeStatus(b, sec, lastCycles);
    const BridgeStatus st = b.status();
    if (st.state == ClientState::Running) { notRunning = 0; continue; }
    // The client tears itself down on its control queue before the main-thread event runs (and a sample-rate change
    // then restarts by itself): give it two more status periods before giving up.
    if (++notRunning > 2) {
      std::fprintf(stderr, "bridge left running: %s: %s\n", clientStateName(st.state), st.error.c_str());
      ret = 1;
      break;
    }
  }
  producerStop.stop();   // wakes the producer from any wait at once
  producer.join();
  b.detach(id);   // retire on the io thread (clock and gates drop), present silence, stop the device, release the lock
  printBridgeStatus(b, std::chrono::duration<double>(Clock::now() - t0).count(), lastCycles);
  std::printf("stopped\n");
  return ret;
}

// Task 23: the studio for this run (--device, --live-device) is set up before Bridge::shared() reads
// $RACKBRIDGE_CONFIG_DIR: the user's config.json read (never written), edited, written to a scratch directory that the
// bridge then uses, and removed when the run ends.
int runOnBridge(const Options& o) {
  const std::filesystem::path userDir = ConfigStore::defaultDir();
  const cli::RunOverrides over = runOverrides(o);
  std::optional<std::filesystem::path> runDir;
  if (over.any()) {
    StudioConfig c;
    std::string err;
    if (cli::loadForRun(userDir, c, err) != 0) {
      std::fprintf(stderr, "%s\n", err.c_str());
      return 2;
    }
    std::vector<std::string> notes;
    if (const std::string e = cli::applyRunOverrides(c, over, &notes); !e.empty()) {
      std::fprintf(stderr, "%s\n", e.c_str());
      return 2;
    }
    runDir = cli::writeRunConfig(c, err);
    if (!runDir) {
      std::fprintf(stderr, "%s\n", err.c_str());
      return 1;
    }
    for (const std::string& n : notes) std::printf("studio: %s\n", n.c_str());
    ::setenv("RACKBRIDGE_CONFIG_DIR", runDir->c_str(), 1);
  }
  const int ret = runSession(o, userDir, runDir);
  if (runDir) {
    std::error_code ec;
    std::filesystem::remove_all(*runDir, ec);
  }
  return ret;
}

// The probe's own client and renderer (no bridge, no lock).
bool startSession(Session& s, const DeviceInfo& dev, double& sampleRate) {
  Float64 sr = 0;
  if (OSStatus st = getDeviceProp(dev.id, kAudioDevicePropertyNominalSampleRate, sr); st != noErr) {
    std::fprintf(stderr, "could not read the sample rate (status %d)\n", int(st));
    return false;
  }
  StudioConfig cfg;   // the default studio map: ES-8 outs 1..8 on device outs 11..18, ES-5 on ES-8 out 7
  const HardwareMap map = cfg.hardwareMap();
  for (int ch : map.es8OutChannel)
    if (ch >= int(dev.outputChannels)) std::fprintf(stderr, "warning: device has %u outputs; mapped channel %d is missing\n", dev.outputChannels, ch + 1);
  s.renderer.setHardwareMap(map);
  s.renderer.setSampleRate(sr);   // device stopped: allowed
  s.client.onStateChange = [&s](ClientState st) {   // control queue
    s.stateEvents.fetch_add(1);
    const DeviceTiming t = s.client.deviceTiming();
    std::printf("[client] state -> %s (buffer=%u)%s%s\n", stateName(st), t.bufferFrames, st == ClientState::Running ? "" : " error: ",
                st == ClientState::Running ? "" : s.client.lastError().c_str());
    std::fflush(stdout);
  };
  std::string error;
  if (!s.client.start(dev.id, [&s](const CycleInfo& c, const InputBlock&, float* const* ch, int n) { s.render(c, ch, n); }, error)) {
    std::fprintf(stderr, "start failed: %s (lastError: %s)\n", error.c_str(), s.client.lastError().c_str());
    return false;
  }
  if (s.client.deviceTiming().sampleRate != sr) {   // changed between our read and the start
    std::fprintf(stderr, "sample rate moved during start; try again\n");
    s.client.stop();
    return false;
  }
  sampleRate = sr;
  std::printf("device: [%u] %s  outs=%u\n", dev.id, dev.name.c_str(), dev.outputChannels);
  printTiming(s.client);
  return true;
}

// Does a buffer-size change restart the device's sample timeline? Logs mSampleTime around the change.
int probeBufferSize(const DeviceInfo& dev, const Options& o) {
  UInt32 original = 0;
  if (OSStatus st = getDeviceProp(dev.id, kAudioDevicePropertyBufferFrameSize, original); st != noErr) {
    std::fprintf(stderr, "could not read the buffer size (status %d)\n", int(st));
    return 1;
  }
  AudioValueRange range{0, 0};
  getDeviceProp(dev.id, kAudioDevicePropertyBufferFrameSizeRange, range);
  if (o.probeFrames < range.mMinimum || o.probeFrames > range.mMaximum) {
    std::fprintf(stderr, "%u frames is outside the device range %.0f..%.0f\n", o.probeFrames, range.mMinimum, range.mMaximum);
    return 1;
  }
  UInt32 elsewhere = 1;   // fail safe: an unreadable answer counts as "running somewhere"
  if (OSStatus st = getDeviceProp(dev.id, kAudioDevicePropertyDeviceIsRunningSomewhere, elsewhere); st != noErr) {
    std::fprintf(stderr, "could not read whether the device runs elsewhere (status %d); assuming it does\n", int(st));
    elsewhere = 1;
  }
  if (elsewhere && !o.force) {
    std::fprintf(stderr, "the device is running in another process; refusing to change its buffer size (use --force)\n");
    return 1;
  }
  std::printf("probe: original buffer=%u, new buffer=%u, device range %.0f..%.0f\n", original, o.probeFrames, range.mMinimum, range.mMaximum);

  struct Restore {   // every exit path restores the original size
    AudioDeviceID dev; UInt32 frames; bool armed{false};
    ~Restore() { run(); }
    void run() {
      if (!armed) return;
      armed = false;
      const OSStatus st = setBufferFrames(dev, frames);
      UInt32 now = 0;
      getDeviceProp(dev, kAudioDevicePropertyBufferFrameSize, now);
      std::printf("probe: restored buffer=%u (status %d, reads back %u)\n", frames, int(st), now);
      std::fflush(stdout);
    }
  } restore{dev.id, original};

  Session s;
  double sr = 0;
  if (!startSession(s, dev, sr)) return 1;
  const auto t0 = Clock::now();
  auto log = [&](const char* phase) {
    TimingSnapshot snap;
    const bool ok = s.client.tryTiming(snap);
    UInt32 buf = 0;
    getDeviceProp(dev.id, kAudioDevicePropertyBufferFrameSize, buf);
    std::printf("  %-7s t=%5.2fs snap{ok=%d valid=%d gen=%u sampleTime=%lld hostNanos=%llu} deviceBuf=%u timing.buffer=%u cycles=%llu "
                "bad=%u jumps=%u (last expected %lld got %lld) stateEvents=%u state=%s\n",
                phase, std::chrono::duration<double>(Clock::now() - t0).count(), int(ok), int(snap.valid), snap.generation,
                (long long)snap.sampleTime, (unsigned long long)snap.hostNanos, buf, s.client.deviceTiming().bufferFrames,
                (unsigned long long)s.client.cycles(), s.client.badCycles(), s.jumps.load(), (long long)s.lastJumpExpected.load(),
                (long long)s.lastJumpActual.load(), s.stateEvents.load(), stateName(s.client.state()));
    std::fflush(stdout);
  };
  auto phase = [&](const char* name, double from, double to) {
    for (double t = from + 0.25; t <= to + 1e-9; t += 0.25) {
      if (!sleepUnless(t0 + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(t)))) return false;
      log(name);
    }
    return true;
  };
  const double after = o.seconds > 0 ? o.seconds : 3.0;
  bool ok = phase("before", 0.0, 2.0);
  if (ok) {
    restore.armed = true;
    const OSStatus st = setBufferFrames(dev.id, o.probeFrames);
    std::printf("probe: set buffer=%u at t=%.2fs (status %d)\n", o.probeFrames, std::chrono::duration<double>(Clock::now() - t0).count(), int(st));
    std::fflush(stdout);
    ok = phase("after", 2.0, 2.0 + after);
  }
  if (restore.armed) {
    restore.run();
    if (ok) phase("restored", 2.0 + after, 3.0 + after);
  }
  s.client.stop();
  std::printf("probe: done; jumps=%u stateEvents=%u bad=%u\n", s.jumps.load(), s.stateEvents.load(), s.client.badCycles());
  return 0;
}

// M7 Task 22: no device, no bridge, no lock (RACKBRIDGE_NO_DEVICE changes nothing here: nothing is opened).
// Task 23: with --device / --live-device, the studio this run would use (nothing written: no scratch directory either).
int printStudio(const Options& o) {
  const auto dir = ConfigStore::defaultDir();
  std::string out, err;
  const cli::RunOverrides over = runOverrides(o);
  if (over.any()) {
    StudioConfig c;
    std::vector<std::string> notes;
    if (cli::loadForRun(dir, c, err) != 0) {
      std::fprintf(stderr, "%s\n", err.c_str());
      return 1;
    }
    if (const std::string e = cli::applyRunOverrides(c, over, &notes); !e.empty()) {
      std::fprintf(stderr, "%s\n", e.c_str());
      return 2;
    }
    for (const std::string& n : notes) std::fprintf(stderr, "studio: %s\n", n.c_str());
    out = cli::printStudioText(c);
  } else if (cli::printStudioFromDir(dir, out, err) != 0) {
    std::fprintf(stderr, "%s\n", err.c_str());
    return 1;
  }
  std::fprintf(stderr, "config: %s\n", (dir / "config.json").c_str());
  std::printf("%s\n", out.c_str());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  if (!parse(argc, argv, o)) { usage(); return 2; }
  if (o.mode == Mode::List) return listDevices();
  if (o.mode == Mode::PrintStudio) return printStudio(o);   // no device: before the signal handlers
  std::signal(SIGINT, onSignal);
  std::signal(SIGTERM, onSignal);
  std::signal(SIGHUP, onSignal);   // a closed terminal: still stop cleanly and restore the buffer size
  std::signal(SIGPIPE, SIG_IGN);   // `| head` closing stdout must not kill us before the buffer size is restored
  if (o.mode != Mode::ProbeBuffer) return runOnBridge(o);
  const auto devs = listOutputDevices();
  const auto dev = findDevice(devs, o.device);
  if (!dev) { std::fprintf(stderr, "no output device matching '%s' (see --list)\n", o.device.c_str()); return 1; }
  return probeBufferSize(*dev, o);
}
