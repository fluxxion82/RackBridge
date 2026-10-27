// bridge_cli: hardware-in-the-loop checks for the CoreAudio client, against the real device.
//
//   bridge_cli --list
//   bridge_cli [--device NAME] --square OUT [HZ] [AMP] [--seconds N]      OUT = ES-8 output 1..8
//   bridge_cli [--device NAME] --es5-chase [--seconds N]
//   bridge_cli [--device NAME] --clock BPM [--rate 24ppqn|48ppqn|1/4|1/8|1/16|1/32]
//              [--clock-port es5.gate1] [--run-port es5.gate2] [--reset-port es5.gate3] [--seconds N]
//   bridge_cli [--device NAME] --probe-buffer-size FRAMES [--seconds N] [--force]
//
// The CLI drives a private Renderer straight from the client's render callback. Commands are made on
// a timer thread, stamped with device samples from the published write head (dueSample = the latest
// snapshot's sampleTime + 2 buffers, hostNanos = 0; never deviceSampleNow(), which lags the write head by
// about buffer + safety offset) and handed to the io thread through an SpscRing. Default device: the first
// whose name contains "Clarett". Ctrl-C (SIGINT, SIGTERM, SIGHUP) stops and, for the probe, restores the
// buffer size.
#include <CoreAudio/CoreAudio.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include "rackbridge/bridge/coreaudio_client.h"
#include "rackbridge/bridge/timing.h"
#include "rackbridge/command.h"
#include "rackbridge/config.h"
#include "rackbridge/ports.h"
#include "rackbridge/renderer.h"
#include "rackbridge/spsc_ring.h"

using namespace rackbridge;
using namespace rackbridge::bridge;
using Clock = std::chrono::steady_clock;

namespace {

std::atomic<bool> gStop{false};
void onSignal(int) { gStop.store(true); }

enum class Mode { None, List, Square, Es5Chase, ClockRun, ProbeBuffer };

struct Options {
  Mode mode{Mode::None};
  std::string device{"Clarett"};
  double seconds{0};             // 0 = until Ctrl-C (probe: 3 s after the change)
  int squareOut{1};
  double hz{1.0};
  float amp{0.5f};
  double bpm{120.0};
  ClockRate rate{ClockRate::Ppqn24};
  PortId clockPort{PortKind::Es5Gate, 1}, runPort{PortKind::Es5Gate, 2}, resetPort{PortKind::Es5Gate, 3};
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
               "  bridge_cli [--device NAME] --square OUT [HZ] [AMP] [--seconds N]      OUT = ES-8 output 1..8\n"
               "  bridge_cli [--device NAME] --es5-chase [--seconds N]\n"
               "  bridge_cli [--device NAME] --clock BPM [--rate 24ppqn|48ppqn|1/4|1/8|1/16|1/32]\n"
               "             [--clock-port es5.gate1] [--run-port es5.gate2] [--reset-port es5.gate3] [--seconds N]\n"
               "  bridge_cli [--device NAME] --probe-buffer-size FRAMES [--seconds N] [--force]\n"
               "             changes the device buffer size for 3 s (or N), logs mSampleTime, restores it;\n"
               "             refuses while another process runs the device unless --force\n"
               "  --seconds N: N >= 0.5; without it, runs until Ctrl-C (the probe: 3 s after the change)\n");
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

bool isNumber(const char* s) {
  char* end = nullptr;
  std::strtod(s, &end);
  return end && end != s && *end == '\0';
}

bool parse(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto need = [&](int k) {
      if (i + k >= argc) { std::fprintf(stderr, "%s needs %d argument(s)\n", a.c_str(), k); return false; }
      return true;
    };
    auto port = [&](PortId& p) {
      if (!need(1)) return false;
      const auto parsed = parsePort(argv[++i]);
      if (!parsed) { std::fprintf(stderr, "bad port '%s' (es8.out1..8, es5.gate1..8)\n", argv[i]); return false; }
      p = *parsed;
      return true;
    };
    if (a == "--list") o.mode = Mode::List;
    else if (a == "--help" || a == "-h") return false;
    else if (a == "--device") { if (!need(1)) return false; o.device = argv[++i]; }
    else if (a == "--seconds") {
      if (!need(1)) return false;
      ++i;
      if (!isNumber(argv[i]) || !(std::atof(argv[i]) >= 0.5)) { std::fprintf(stderr, "--seconds needs a number >= 0.5\n"); return false; }
      o.seconds = std::atof(argv[i]);
    }
    else if (a == "--force") o.force = true;
    else if (a == "--square") {
      if (!need(1)) return false;
      o.mode = Mode::Square;
      o.squareOut = std::atoi(argv[++i]);
      if (i + 1 < argc && isNumber(argv[i + 1])) o.hz = std::atof(argv[++i]);
      if (i + 1 < argc && isNumber(argv[i + 1])) o.amp = float(std::atof(argv[++i]));
      if (o.squareOut < 1 || o.squareOut > 8) { std::fprintf(stderr, "--square OUT must be 1..8\n"); return false; }
      if (!(o.hz > 0.0 && o.hz <= 50.0)) { std::fprintf(stderr, "--square HZ must be in (0, 50]\n"); return false; }
      if (!(o.amp >= -1.f && o.amp <= 1.f)) { std::fprintf(stderr, "--square AMP must be in [-1, 1]\n"); return false; }
    }
    else if (a == "--es5-chase") o.mode = Mode::Es5Chase;
    else if (a == "--clock") {
      if (!need(1)) return false;
      o.mode = Mode::ClockRun;
      o.bpm = std::atof(argv[++i]);
      if (!(o.bpm >= 20.0 && o.bpm <= 400.0)) { std::fprintf(stderr, "--clock BPM must be 20..400\n"); return false; }
    }
    else if (a == "--rate") {
      if (!need(1)) return false;
      const auto r = parseRate(argv[++i]);
      if (!r) { std::fprintf(stderr, "bad rate '%s'\n", argv[i]); return false; }
      o.rate = *r;
    }
    else if (a == "--clock-port") { if (!port(o.clockPort)) return false; }
    else if (a == "--run-port") { if (!port(o.runPort)) return false; }
    else if (a == "--reset-port") { if (!port(o.resetPort)) return false; }
    else if (a == "--probe-buffer-size") {
      if (!need(1)) return false;
      o.mode = Mode::ProbeBuffer;
      o.probeFrames = uint32_t(std::strtoul(argv[++i], nullptr, 10));
      if (o.probeFrames == 0) { std::fprintf(stderr, "--probe-buffer-size needs a frame count\n"); return false; }
    }
    else { std::fprintf(stderr, "unknown argument %s\n", a.c_str()); return false; }
  }
  return o.mode != Mode::None;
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
    std::printf("  uid=%s\n", d.uid.c_str());
    for (size_t c = 0; c < d.channelNames.size(); ++c) std::printf("    out %2zu: %s\n", c + 1, d.channelNames[c].c_str());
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

void printStatus(Session& s, double t, uint64_t& lastCycles) {
  const uint64_t cyc = s.client.cycles();
  const auto st = s.renderer.stats();
  std::printf("t=%5.1fs cycles=%llu (+%llu) bad=%u late=%u lateAnchors=%u dropped=%u overloads=%u pushFail=%u jumps=%u state=%s\n", t,
              (unsigned long long)cyc, (unsigned long long)(cyc - lastCycles), s.client.badCycles(), st.late, st.lateAnchors,
              st.dropped, s.client.overloads(), s.pushFailures.load(), s.jumps.load(), stateName(s.client.state()));
  std::fflush(stdout);
  lastCycles = cyc;
}

void printTiming(const CoreAudioClient& c) {
  const DeviceTiming t = c.deviceTiming();
  std::printf("timing: rate=%.0f buffer=%u safetyOffset=%u outputLatency=%u generation=%u\n", t.sampleRate, t.bufferFrames,
              t.safetyOffset, t.outputLatency, c.generation());
  std::fflush(stdout);
}

bool sleepUnless(Clock::time_point until) {
  while (!gStop.load()) {
    const auto now = Clock::now();
    if (now >= until) return true;
    std::this_thread::sleep_for(std::min<Clock::duration>(until - now, std::chrono::milliseconds(10)));
  }
  return false;
}

Command baseCommand(CommandType type, const Session& s) {
  Command c;
  c.type = type;
  c.instanceId = 1;
  c.generation = s.client.generation();
  return c;
}

// The due sample for a command made now: two buffers past the write head the IOProc published last. The
// snapshot's sampleTime is frame 0 of the buffer already written, so the next cycle covers
// [sampleTime + B, sampleTime + 2B) and sampleTime + 2B is at least one whole buffer ahead of anything
// rendered: never late unless this thread stalls for over a buffer. nullopt until the IOProc has published.
std::optional<int64_t> dueFromWriteHead(const Session& s) {
  TimingSnapshot snap;
  if (!s.client.tryTiming(snap) || !snap.valid) return std::nullopt;
  return snap.sampleTime + 2 * int64_t(s.client.deviceTiming().bufferFrames);
}

// Producer thread body for --square / --es5-chase / --clock.
void produce(Session& s, const Options& o, std::atomic<bool>& run, double sampleRate) {
  auto next = Clock::now();
  if (o.mode == Mode::Square) {
    const auto half = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(0.5 / o.hz));
    bool high = false;
    while (run.load()) {
      if (const auto due = dueFromWriteHead(s)) {
        high = !high;
        Command c = baseCommand(CommandType::SetCv, s);
        c.port = PortId{PortKind::Es8Out, uint8_t(o.squareOut)};
        c.value = high ? o.amp : -o.amp;
        c.dueSample = *due;
        s.push(c);
      }
      next += half;
      std::this_thread::sleep_until(next);
    }
  } else if (o.mode == Mode::Es5Chase) {
    int step = 0;
    while (run.load()) {
      if (const auto due = dueFromWriteHead(s)) {
        Command off = baseCommand(CommandType::SetGate, s);
        off.port = PortId{PortKind::Es5Gate, uint8_t((step + 7) % 8 + 1)};
        off.value = 0.f;
        off.dueSample = *due;
        Command on = off;
        on.port = PortId{PortKind::Es5Gate, uint8_t(step % 8 + 1)};
        on.value = 1.f;
        s.push(off);
        s.push(on);
        ++step;
      }
      next += std::chrono::milliseconds(250);   // 4 steps per second, as the spike
      std::this_thread::sleep_until(next);
    }
  } else if (o.mode == Mode::ClockRun) {
    Command ports = baseCommand(CommandType::ClockPorts, s);
    ports.flags = 7;
    ports.rate = o.rate;
    ports.port = o.clockPort;
    ports.port2 = o.runPort;
    ports.port3 = o.resetPort;
    ports.pulseWidthMs = 5.0;
    s.push(ports);
    while (run.load()) {
      if (const auto due = dueFromWriteHead(s)) {
        Command t = baseCommand(CommandType::Transport, s);
        t.running = 1;
        t.tempo = o.bpm;
        t.dueSample = *due;
        t.ppq = double(t.dueSample) / sampleRate * o.bpm / 60.0;
        s.push(t);
      }
      next += std::chrono::milliseconds(10);
      std::this_thread::sleep_until(next);
    }
  }
}

// Leave the outputs low before the IOProc goes away.
void quiesce(Session& s, const Options& o) {
  const auto due = dueFromWriteHead(s);   // deadlines: stamped like the rest, never late
  if (!due) return;
  if (o.mode == Mode::ClockRun) {
    // The io thread applies ClockPorts at once (applyNow) but queues the Transport, so the release below
    // frees the clock and drops its gates first; the stop Transport then comes from a non-owner and is
    // ignored (no late anchor either). Outcome: clock, run and reset low from the next buffer.
    Command t = baseCommand(CommandType::Transport, s);
    t.running = 0;
    t.tempo = o.bpm;
    t.dueSample = 0;
    s.push(t);
    Command free = baseCommand(CommandType::ClockPorts, s);
    free.flags = 0;    // releases the clock and drops its gates
    s.push(free);
  } else if (o.mode == Mode::Square) {
    Command c = baseCommand(CommandType::SetCv, s);
    c.port = PortId{PortKind::Es8Out, uint8_t(o.squareOut)};
    c.value = 0.f;
    c.dueSample = *due;
    s.push(c);
  } else if (o.mode == Mode::Es5Chase) {
    for (uint8_t g = 1; g <= 8; ++g) {
      Command c = baseCommand(CommandType::SetGate, s);
      c.port = PortId{PortKind::Es5Gate, g};
      c.value = 0.f;
      c.dueSample = *due;
      s.push(c);
    }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
}

bool startSession(Session& s, const DeviceInfo& dev, const Options& o, double& sampleRate) {
  Float64 sr = 0;
  if (OSStatus st = getDeviceProp(dev.id, kAudioDevicePropertyNominalSampleRate, sr); st != noErr) {
    std::fprintf(stderr, "could not read the sample rate (status %d)\n", int(st));
    return false;
  }
  StudioConfig cfg;   // the default studio map: ES-8 outs 1..8 on device outs 11..18, ES-5 on ES-8 out 7
  HardwareMap map = cfg.hardwareMap();
  if (o.mode == Mode::Square && o.squareOut == 7) map.es5Enabled = false;   // out 7 carries the square, not ES-5 data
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
  if (!s.client.start(dev.id, [&s](const CycleInfo& c, float* const* ch, int n) { s.render(c, ch, n); }, error)) {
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

int runOutputs(const DeviceInfo& dev, const Options& o) {
  Session s;
  double sr = 0;
  if (!startSession(s, dev, o, sr)) return 1;
  if (o.mode == Mode::ClockRun)
    std::printf("clock: %.1f BPM, ports %s/%s/%s\n", o.bpm, portName(o.clockPort).c_str(), portName(o.runPort).c_str(), portName(o.resetPort).c_str());
  else if (o.mode == Mode::Square)
    std::printf("square: es8.out%d %.2f Hz amp %.2f\n", o.squareOut, o.hz, double(o.amp));
  else
    std::printf("es5-chase: es5.gate1..8 at 4 steps/s\n");
  std::fflush(stdout);

  std::atomic<bool> run{true};
  std::thread producer([&] { produce(s, o, run, sr); });
  const auto t0 = Clock::now();
  uint64_t lastCycles = 0;
  int ret = 0;
  for (int sec = 1; o.seconds <= 0 || sec <= int(o.seconds + 0.5); ++sec) {
    if (!sleepUnless(t0 + std::chrono::seconds(sec))) break;
    printStatus(s, sec, lastCycles);
    if (s.client.state() != ClientState::Running) {
      std::fprintf(stderr, "client left Running: %s\n", s.client.lastError().c_str());
      ret = 1;
      break;
    }
  }
  run.store(false);
  producer.join();
  if (s.client.state() == ClientState::Running) quiesce(s, o);
  s.client.stop();
  printStatus(s, std::chrono::duration<double>(Clock::now() - t0).count(), lastCycles);
  std::printf("stopped\n");
  return ret;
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
  if (!startSession(s, dev, o, sr)) return 1;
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

}  // namespace

int main(int argc, char** argv) {
  Options o;
  if (!parse(argc, argv, o)) { usage(); return 2; }
  if (o.mode == Mode::List) return listDevices();
  std::signal(SIGINT, onSignal);
  std::signal(SIGTERM, onSignal);
  std::signal(SIGHUP, onSignal);   // a closed terminal: still stop cleanly and restore the buffer size
  const auto devs = listOutputDevices();
  const auto dev = findDevice(devs, o.device);
  if (!dev) { std::fprintf(stderr, "no output device matching '%s' (see --list)\n", o.device.c_str()); return 1; }
  if (o.mode == Mode::ProbeBuffer) return probeBufferSize(*dev, o);
  return runOutputs(*dev, o);
}
