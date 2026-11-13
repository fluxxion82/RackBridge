// rb_hil: the hardware test host (docs/plans/2026-10-28-hil-rig.md, Phase A). Loads the installed RackBridge.vst3
// like tests/vst3_smoke.cpp, configures it only through what a host can reach (state envelopes, host parameters,
// MIDI) and prints JSON lines on stdout.
//
//   rb_hil --check-case FILE                       parse and validate a case; no bundle (exit 0 or 2)
//   rb_hil --self-test --bundle PATH --case FILE... [--rate 44100] [--block 512]   RACKBRIDGE_NO_DEVICE=1 required
//   rb_hil --hardware --bundle PATH --case FILE [--auto] [--auto-hold-ms 1000] [--ready-timeout-s 10] [--timeout-s 300]
//          [--click-out N] [--engine-buffer N] [--live-buffer N] [--device-rate R]
//
// A --hardware run ends through its teardown (the plug-in stopped, the device settings restored) on "stop", on stdin at
// EOF (the parent runner gone), on SIGINT, SIGTERM or SIGHUP, on a fault and at its timeout; only SIGKILL skips it.
//
// M7 Task 15a, --hardware: the host is Live. It plays on the studio's Live device (config.json's liveDevice: by UID, else
// the name rule with exactly one match; an empty record means module es8's device), never on the v2 deviceName, at that
// device's own rate and buffer; RackBridge's engine runs on its own device at its own. Its IOProc writes zeros plus a 50 ms
// full-scale pulse at every quarter note of its transport on channel --click-out of Live's device (default
// liveDevice.channel; 0: no click), from the exact frame of the beat inside the block (hil_case.h Click). For Gate D's
// runs, --engine-buffer and --live-buffer set this process's IO buffer size on the engine's and Live's device and
// --device-rate both devices' nominal rate, before the plug-in loads (read back; a mismatch is a setup failure). On a
// foreign timeline readiness needs the FrameLock locked (hil_case.h readiness), and a hold after ready is recorded in the
// snapshots, not a fault (the timing case's evaluator classifies it).
//
// Exit codes: 0 ok; 1 a run-time check failed; 2 usage, case file or environment error; 3 hardware refused (lock
// held, Live running, or --hardware without RACKBRIDGE_HIL=1); 4 setup failed (not ready in time); 5 bundle load or plug-in
// initialisation failed.
#import <Foundation/Foundation.h>
#include "hil_case.h"
#include "hil_host.h"
#include "rackbridge/bridge/config_store.h"
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace rackbridge::hil;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

enum Exit { kOk = 0, kCheckFailed = 1, kUsage = 2, kRefused = 3, kSetupFailed = 4, kLoadFailed = 5 };

int gChecks = 0;
// M7 Task 15a fixes (Codex gate 13): the device settings applyDeviceSettings changed, put back when rb_hil ends.
SettingsRestore gRestore;

// The event stream: the original stdout, line-buffered. main() points fd 1 at stderr before anything loads, so the
// plug-in's own printf output (a Debug build's DBGMSG) cannot interleave with the JSON lines.
FILE* gOut = stdout;

void emit(const json& j) {
  const std::string s = j.dump(-1, ' ', false, json::error_handler_t::replace);
  std::fprintf(gOut, "%s\n", s.c_str());
}

// One line on stderr and an error event on stdout, then the exit code to return.
int fail(int code, const std::string& message) {
  std::fprintf(stderr, "rb_hil: %s\n", message.c_str());
  emit(json{{"ev", "error"}, {"code", code}, {"message", message}});
  return code;
}

#define CHECK_RUN(x)                                                                    \
  do {                                                                                  \
    if (!(x)) return fail(kCheckFailed, std::string("self-test check failed: ") + #x);  \
    ++gChecks;                                                                          \
  } while (0)

bool readText(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream s;
  s << f.rdbuf();
  out = s.str();
  return true;
}

struct Options {
  enum Mode { None, CheckCase, SelfTest, Hardware } mode = None;
  std::string bundle;
  std::vector<std::string> cases;
  double rate = 44100;
  int block = 512;
  bool rateGiven = false, blockGiven = false;
  bool autoMode = false;
  double autoHoldMs = 1000;
  double readyTimeoutS = 10;
  double timeoutS = 300;
  int clickOut = -1;                // M7 Task 15a: -1 = liveDevice.channel, 0 = no click
  int engineBuffer = 0, liveBuffer = 0;   // 0 = as the device is
  double deviceRate = 0;
};

bool parseNumber(const char* s, double& out) {
  char* end = nullptr;
  out = std::strtod(s, &end);
  return end && end != s && *end == 0 && std::isfinite(out);
}

int usage(const std::string& why) {
  return fail(kUsage, why + " (usage: rb_hil --check-case FILE | --self-test --bundle PATH --case FILE... [--rate R] [--block N]"
                            " | --hardware --bundle PATH --case FILE [--auto] [--auto-hold-ms MS] [--ready-timeout-s S] [--timeout-s S]"
                            " [--click-out N] [--engine-buffer N] [--live-buffer N] [--device-rate R])");
}

// Returns -1 when the options are fine, else the exit code.
int parseArgs(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto value = [&](const char*& v) {
      if (i + 1 >= argc) return false;
      v = argv[++i];
      return true;
    };
    const char* v = nullptr;
    double d = 0;
    if (a == "--check-case") {
      if (o.mode != Options::None || !value(v)) return usage("--check-case needs a file");
      o.mode = Options::CheckCase;
      o.cases.push_back(v);
    } else if (a == "--self-test" || a == "--hardware") {
      if (o.mode != Options::None) return usage("one mode only");
      o.mode = a == "--self-test" ? Options::SelfTest : Options::Hardware;
    } else if (a == "--bundle") {
      if (!value(v)) return usage("--bundle needs a path");
      o.bundle = v;
    } else if (a == "--case") {
      if (!value(v)) return usage("--case needs a file");
      o.cases.push_back(v);
      while (i + 1 < argc && argv[i + 1][0] != '-') o.cases.push_back(argv[++i]);
    } else if (a == "--rate") {
      if (!value(v) || !parseNumber(v, d) || d < 8000 || d > 384000) return usage("--rate needs a sample rate");
      o.rate = d;
      o.rateGiven = true;
    } else if (a == "--block") {
      if (!value(v) || !parseNumber(v, d) || d < 16 || d > 8192 || d != std::floor(d)) return usage("--block needs 16..8192 frames");
      o.block = int(d);
      o.blockGiven = true;
    } else if (a == "--auto") {
      o.autoMode = true;
    } else if (a == "--auto-hold-ms") {
      if (!value(v) || !parseNumber(v, d) || d < 0) return usage("--auto-hold-ms needs milliseconds");
      o.autoHoldMs = d;
    } else if (a == "--ready-timeout-s") {
      if (!value(v) || !parseNumber(v, d) || d <= 0) return usage("--ready-timeout-s needs seconds");
      o.readyTimeoutS = d;
    } else if (a == "--timeout-s") {
      if (!value(v) || !parseNumber(v, d) || d <= 0) return usage("--timeout-s needs seconds");
      o.timeoutS = d;
    } else if (a == "--click-out") {
      if (!value(v) || !parseNumber(v, d) || d < 0 || d > 256 || d != std::floor(d)) return usage("--click-out needs a channel 1..256 (0: no click)");
      o.clickOut = int(d);
    } else if (a == "--engine-buffer" || a == "--live-buffer") {
      if (!value(v) || !parseNumber(v, d) || d < 16 || d > 8192 || d != std::floor(d)) return usage(a + " needs 16..8192 frames");
      (a == "--engine-buffer" ? o.engineBuffer : o.liveBuffer) = int(d);
    } else if (a == "--device-rate") {
      if (!value(v) || !parseNumber(v, d) || d < 8000 || d > 384000) return usage("--device-rate needs a sample rate");
      o.deviceRate = d;
    } else {
      return usage("unknown argument " + a);
    }
  }
  if (o.mode == Options::None) return usage("no mode");
  if (o.cases.empty()) return usage("no case file");
  if (o.mode != Options::CheckCase && o.bundle.empty()) return usage("no --bundle");
  if (o.mode == Options::Hardware && o.cases.size() != 1) return usage("--hardware runs one case");
  if (o.mode == Options::Hardware && (o.rateGiven || o.blockGiven)) return usage("--rate and --block come from the device with --hardware");
  if (o.mode != Options::Hardware && (o.clickOut >= 0 || o.engineBuffer || o.liveBuffer || o.deviceRate > 0))
    return usage("--click-out, --engine-buffer, --live-buffer and --device-rate need --hardware");
  if (o.mode == Options::SelfTest) { o.autoMode = true; o.autoHoldMs = 0; }
  return -1;
}

std::string envOf(const char* name) {
  const char* v = std::getenv(name);
  return v ? std::string(v) : std::string();
}

// Live's executable, as `pgrep -f "Contents/MacOS/Live$"` matches it (not LiveHelper or other bundled tools).
bool isLiveExecutable(const std::string& path) {
  static const std::string kTail = "/Contents/MacOS/Live";
  return path.size() >= kTail.size() && path.compare(path.size() - kTail.size(), kTail.size(), kTail) == 0;
}

// Every process whose executable path this user can read. false (with err) when the process list itself fails.
bool processPaths(std::vector<std::pair<pid_t, std::string>>& out, std::string& err) {
  out.clear();
  const int n0 = proc_listallpids(nullptr, 0);
  if (n0 <= 0) { err = "proc_listallpids failed"; return false; }
  std::vector<pid_t> pids(size_t(n0) + 256);
  const int n = proc_listallpids(pids.data(), int(pids.size() * sizeof(pid_t)));
  if (n <= 0) { err = "proc_listallpids failed"; return false; }
  pids.resize(std::min(size_t(n), pids.size()));
  char buf[PROC_PIDPATHINFO_MAXSIZE];
  for (pid_t pid : pids)
    if (pid > 0 && proc_pidpath(pid, buf, sizeof buf) > 0) out.emplace_back(pid, std::string(buf));
  return true;
}

// The environment checks, in the plan's order. Returns -1 when fine.
int checkEnvironment(const Options& o) {
  using rackbridge::bridge::ConfigStore;
  using rackbridge::bridge::HardwareLock;
  if (o.mode == Options::SelfTest) {
    if (envOf("RACKBRIDGE_NO_DEVICE") != "1") return fail(kUsage, "--self-test needs RACKBRIDGE_NO_DEVICE=1");
    if (envOf("RACKBRIDGE_CONFIG_DIR").empty() || envOf("RACKBRIDGE_LOCK_DIR").empty())
      return fail(kUsage, "--self-test needs RACKBRIDGE_CONFIG_DIR and RACKBRIDGE_LOCK_DIR");
    return -1;
  }
  if (o.mode != Options::Hardware) return -1;
  if (envOf("RACKBRIDGE_HIL") != "1") return fail(kRefused, "rb_hil drives the rack: set RACKBRIDGE_HIL=1");
  {
    // Live without a RackBridge instance holds no lock, but its audio engine may be running on the device.
    std::vector<std::pair<pid_t, std::string>> procs;
    std::string perr;
    if (!processPaths(procs, perr)) return fail(kRefused, "cannot list processes to check for Live (" + perr + ")");
    for (const auto& [pid, path] : procs)
      if (isLiveExecutable(path)) return fail(kRefused, "Live is running (pid " + std::to_string(pid) + ", " + path + "): close it and retry");
  }
  const std::string noDevice = envOf("RACKBRIDGE_NO_DEVICE");
  if (!noDevice.empty() && noDevice != "0") return fail(kUsage, "--hardware needs RACKBRIDGE_NO_DEVICE unset or 0");
  if (std::getenv("RACKBRIDGE_LOCK_DIR")) return fail(kUsage, "RACKBRIDGE_LOCK_DIR would bypass the hardware lock");
  const std::string configDir = envOf("RACKBRIDGE_CONFIG_DIR");
  std::error_code ec1, ec2;
  if (configDir.empty() || fs::weakly_canonical(configDir, ec1) == fs::weakly_canonical(ConfigStore::userDir(), ec2))
    return fail(kUsage, "use a scratch config dir; the owner's config must not be written");
  const passwd* pw = ::getpwuid(::getuid());
  if (!pw || envOf("HOME") != pw->pw_dir) return fail(kUsage, "$HOME differs from the password database: the lock path follows $HOME");
  HardwareLock probe(HardwareLock::defaultDir());
  if (!probe.tryLock())
    return fail(kRefused, "the RackBridge hardware lock is held (Live with RackBridge, bridge_cli or another rb_hil is running): close it and retry");
  probe.unlock();
  return -1;
}

// A case file, parsed and validated at `rate` (hil_case.h). Exit-2 errors name the file and the entry.
std::optional<Case> loadCase(const std::string& path, double rate, std::string& err) {
  std::string text;
  if (!readText(path, text)) { err = "cannot read " + path; return std::nullopt; }
  auto c = parseCase(text, rate, err);
  if (!c) err = path + ": " + err;
  return c;
}

std::string stateText(IComponent* c) {
  Stream s;
  if (c->getState(&s) != kResultOk) return {};
  return std::string(s.bytes.begin(), s.bytes.end());
}

// The instance JSON inside a v2 state (u8 version, i32 length, payload, ...), or null.
json statePayload(const std::string& state) {
  if (state.size() < 5) return json();
  int32_t len = 0;
  std::memcpy(&len, state.data() + 1, 4);
  if (len < 0 || size_t(len) > state.size() - 5) return json();
  return json::parse(state.substr(5, size_t(len)), nullptr, false);
}

bool setStateFrom(IComponent* c, const std::vector<uint8_t>& bytes) {
  Stream s;
  s.bytes.assign(bytes.begin(), bytes.end());
  s.pos = 0;
  return c->setState(&s) == kResultOk;
}

double plainOf(IEditController* ctl, ParamID id) { return ctl->normalizedParamToPlain(id, ctl->getParamNormalized(id)); }

uint64_t monoNs() { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }

volatile sig_atomic_t gSignal = 0;
void onSignal(int) { gSignal = 1; }

// ---- The block path ----

enum class RecType : uint8_t { Skip, Overrun, Go, Entry, Resume, End, Warn };
enum WarnCode : int32_t { kWarnParamTwice = 1, kWarnEventsFull = 2, kWarnParamsFull = 3 };
struct Rec {
  RecType type{};
  int32_t index = -1;     // timeline entry
  int64_t block = 0;      // block number
  int32_t offset = 0;     // sample offset in the block
  uint64_t tNs = 0;
  int64_t sample = 0;     // timeline sample
  int32_t frames = 0;
  int32_t extra = 0;
};

struct Host {
  Plugin& p;
  bool hardware = false;
  double rate = 44100;
  int block = 512;       // nominal block (self-test) or the device's buffer size (hardware)
  int maxBlock = 512;    // ProcessSetup::maxSamplesPerBlock and the scratch size
  std::vector<float> left, right;
  float* outs[2]{};
  AudioBusBuffers bus{};
  ProcessContext ctx{};
  bool playing = false;
  double tempo = 120;
  Spsc<Rec, 8192> recs;
  std::atomic<int64_t> blocks{0};
  std::atomic<uint64_t> overruns{0}, skips{0};
  std::atomic<int64_t> maxLateNs{0};
  std::atomic<uint64_t> firstNs{0}, lastNs{0};
  std::atomic<int64_t> lastFrames{0};
  // M7 Task 15a: the transport the last process() saw (the block's start), for the click (block path only).
  double blockPpq = 0, blockTempo = 120;
  bool blockPlaying = false;

  // The timeline: immutable once the pacing starts. Main starts it (go) and releases holds; the rest is the block
  // path's own.
  Case cs;
  std::atomic<bool> go{false};
  std::atomic<int> released{-1};   // the entry index main released the hold at
  bool started = false, holding = false, ended = false;
  int holdIndex = -1;
  size_t next = 0;
  int64_t tl = 0;                  // timeline sample at the start of the next block
  EventList events;
  ParamChanges changes;
  // A hold entry (state, wait mark) ends the block's assembly; its record is published only after process() has
  // finished that block, so main never acts on it (setState) while the block's earlier stimulus is still running.
  bool holdPending = false;
  Rec holdRec{};

  explicit Host(Plugin& plugin) : p(plugin) {}

  void prepare() {
    left.assign(size_t(maxBlock), 0.f);
    right.assign(size_t(maxBlock), 0.f);
    outs[0] = left.data();
    outs[1] = right.data();
    bus.numChannels = 2;
    bus.channelBuffers32 = outs;
    ctx = ProcessContext{};
    ctx.sampleRate = rate;
    ctx.tempo = tempo;
  }

  void setTransport(bool play, double bpm, double ppq) {
    playing = play;
    tempo = bpm;
    ctx.tempo = bpm;
    ctx.projectTimeMusic = ppq;
  }

  static Rec makeRec(RecType t, int index, int64_t blk, int offset, uint64_t tNs, int64_t sample, int32_t extra = 0) {
    Rec r;
    r.type = t;
    r.index = index;
    r.block = blk;
    r.offset = offset;
    r.tNs = tNs;
    r.sample = sample;
    r.extra = extra;
    return r;
  }
  void record(RecType t, int index, int64_t blk, int offset, uint64_t tNs, int64_t sample, int32_t extra = 0) {
    recs.push(makeRec(t, index, blk, offset, tNs, sample, extra));
  }

  // This block's events and parameter changes from the timeline (plan, Task 3 Step 4).
  void assemble(uint64_t tNs, int frames, int64_t blk) {
    events.clear();
    changes.clear();
    if (!started) {
      if (!go.load(std::memory_order_acquire)) return;
      started = true;
      record(RecType::Go, -1, blk, 0, tNs, 0);
    }
    if (ended) return;
    if (holding) {
      if (released.load(std::memory_order_acquire) != holdIndex) return;
      holding = false;
      record(RecType::Resume, holdIndex, blk, 0, tNs, tl);
    }
    const int64_t s0 = tl;
    const int64_t limit = std::min<int64_t>(s0 + frames, cs.durationSamples + 1);   // an entry at duration_ms still fires
    const auto& t = cs.timeline;
    while (next < t.size() && t[next].sample < limit) {
      const Entry& e = t[next];
      const int off = int(e.sample - s0);
      const uint64_t at = tNs + uint64_t(std::llround(off / rate * 1e9));
      switch (e.kind) {
        case Kind::NoteOn:
        case Kind::NoteOff:
        case Kind::PolyPressure: {
          Event ev{};
          ev.busIndex = 0;
          ev.sampleOffset = off;
          if (e.kind == Kind::NoteOn) {
            ev.type = Event::kNoteOnEvent;
            ev.noteOn.channel = 0;
            ev.noteOn.pitch = e.d1;
            ev.noteOn.velocity = float(e.norm);
            ev.noteOn.noteId = -1;
          } else if (e.kind == Kind::NoteOff) {
            ev.type = Event::kNoteOffEvent;
            ev.noteOff.channel = 0;
            ev.noteOff.pitch = e.d1;
            ev.noteOff.velocity = 0.f;
            ev.noteOff.noteId = -1;
          } else {
            ev.type = Event::kPolyPressureEvent;
            ev.polyPressure.channel = 0;
            ev.polyPressure.pitch = e.d1;
            ev.polyPressure.pressure = float(e.norm);
            ev.polyPressure.noteId = -1;
          }
          if (!events.add(ev)) record(RecType::Warn, e.index, blk, off, at, e.sample, kWarnEventsFull);
          record(RecType::Entry, e.index, blk, off, at, e.sample);
          break;
        }
        case Kind::Param: {
          int32 qi = 0, pi = 0;
          IParamValueQueue* q = changes.addParameterData(ParamID(e.paramId), qi);
          if (!q || q->addPoint(off, e.norm, pi) != kResultOk) record(RecType::Warn, e.index, blk, off, at, e.sample, kWarnParamsFull);
          else if (q->getPointCount() > 1) record(RecType::Warn, e.index, blk, off, at, e.sample, kWarnParamTwice);
          record(RecType::Entry, e.index, blk, off, at, e.sample);
          break;
        }
        case Kind::Transport:
          // The context is per block: it applies from this block's start. t_ns is the entry's own time, like every
          // other entry (so t_ns never decreases); main reports the block start as applied_t_ns.
          setTransport(e.playing, e.tempo, e.ppq);
          record(RecType::Entry, e.index, blk, off, at, e.sample);
          break;
        case Kind::State:
        case Kind::Mark:
          if (e.kind == Kind::State || e.wait) {
            holdRec = makeRec(RecType::Entry, e.index, blk, off, at, e.sample);
            holdPending = true;   // published by processBlock after process()
            holding = true;   // timeline time stops here until main releases it
            holdIndex = e.index;
            tl = e.sample;
            ++next;
            return;
          }
          record(RecType::Entry, e.index, blk, off, at, e.sample);
          break;
      }
      ++next;
    }
    tl = limit;
    if (tl > cs.durationSamples) {
      ended = true;
      record(RecType::End, -1, blk, 0, tNs, tl);
    }
  }

  // One block: assembly, process(), records. No I/O, no allocation. Returns the process() duration in ns.
  int64_t processBlock(uint64_t tNs, int frames) {
    frames = std::clamp(frames, 1, maxBlock);
    const int64_t blk = blocks.load(std::memory_order_relaxed);
    assemble(tNs, frames, blk);
    ctx.state = ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid | (playing ? ProcessContext::kPlaying : 0);
    ctx.sampleRate = rate;
    ctx.systemTime = int64(tNs);
    ProcessData data{};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = frames;
    data.numInputs = 0;
    data.inputs = nullptr;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.processContext = &ctx;
    data.inputEvents = &events;
    data.inputParameterChanges = &changes;
    blockPpq = ctx.projectTimeMusic;   // M7 Task 15a: the click follows the ppq the plug-in is handed
    blockTempo = ctx.tempo;
    blockPlaying = playing;
    const uint64_t t0 = monoNs();
    p.processor->process(data);
    const int64_t took = int64_t(monoNs() - t0);
    // Transport time advances on every block, whatever the timeline does (plan, Task 2 Step 1).
    ctx.projectTimeSamples += frames;
    ctx.continousTimeSamples += frames;
    ctx.projectTimeMusic += frames / rate * tempo / 60.0;
    if (blk == 0) firstNs.store(tNs, std::memory_order_relaxed);
    lastNs.store(tNs, std::memory_order_relaxed);
    lastFrames.store(frames, std::memory_order_relaxed);
    blocks.fetch_add(1, std::memory_order_release);
    if (holdPending) {   // after the block count: main sees blocks > the record's block (the completion boundary)
      recs.push(holdRec);
      holdPending = false;
    }
    return took;
  }
};

// ---- Pacing, self-test: a time-constraint thread on absolute deadlines ----

struct PacedThread {
  Host& h;
  std::thread th;
  std::atomic<bool> stop{false};
  explicit PacedThread(Host& host) : h(host) {}

  void start() {
    th = std::thread([this] { loop(); });
  }
  void join() {
    stop.store(true);
    if (th.joinable()) th.join();
  }
  void loop() {
    mach_timebase_info_data_t tb{};
    mach_timebase_info(&tb);
    const double nsPerAbs = double(tb.numer) / double(tb.denom);
    const double periodNs = h.block / h.rate * 1e9;
    const double periodAbs = periodNs / nsPerAbs;
    thread_time_constraint_policy_data_t pol{};
    pol.period = uint32_t(periodAbs);
    pol.computation = uint32_t(1e6 / nsPerAbs);   // 1 ms
    pol.constraint = uint32_t(periodAbs / 2);
    pol.preemptible = 1;
    thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&pol, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    const uint64_t start = mach_absolute_time() + uint64_t(periodAbs);
    for (int64_t k = 0; !stop.load(std::memory_order_relaxed); ++k) {
      const uint64_t deadline = start + uint64_t(std::llround(double(k) * periodAbs));
      mach_wait_until(deadline);
      const uint64_t woke = mach_absolute_time();
      const uint64_t tNs = monoNs();
      const int64_t lateNs = woke > deadline ? int64_t(double(woke - deadline) * nsPerAbs) : 0;
      if (lateNs > h.maxLateNs.load(std::memory_order_relaxed)) h.maxLateNs.store(lateNs, std::memory_order_relaxed);
      if (double(lateNs) > periodNs / 2) {
        h.overruns.fetch_add(1, std::memory_order_relaxed);
        Rec r;
        r.type = RecType::Overrun;
        r.tNs = tNs;
        r.extra = int32_t(lateNs / 1000);
        h.recs.push(r);
      }
      h.processBlock(tNs, h.block);
    }
  }
};

// ---- Pacing, hardware: rb_hil's own IOProc on the device, one block per IO cycle ----

struct DeviceProc {
  Host& h;
  AudioDeviceID dev = kAudioObjectUnknown;
  AudioDeviceIOProcID procId = nullptr;
  bool started = false, listener = false;
  std::atomic<uint32_t> overloads{0};
  uint32_t seenOverloads = 0;     // io thread
  bool havePrev = false;          // io thread
  double expectSample = 0;        // io thread
  // M7 Task 15a: the click on channel clickOut (1-based; 0 = none) of the device's output buffers; mono scratch sized
  // before the start (no allocation on the io thread).
  int clickOut = 0;
  Click click;
  std::vector<float> clickBuf;
  explicit DeviceProc(Host& host) : h(host) {}

  // The IOProc's output: zeros everywhere, the click's samples on clickOut (when a buffer carries it).
  void writeOutput(AudioBufferList* outData, int frames) noexcept {
    if (!outData) return;
    for (UInt32 b = 0; b < outData->mNumberBuffers; ++b)
      if (outData->mBuffers[b].mData) std::memset(outData->mBuffers[b].mData, 0, outData->mBuffers[b].mDataByteSize);
    if (clickOut <= 0 || frames <= 0 || size_t(frames) > clickBuf.size()) return;
    click.render(clickBuf.data(), frames, h.blockPpq, h.blockTempo, h.rate, h.blockPlaying);
    std::array<uint32_t, 64> channels{};
    const size_t n = std::min<size_t>(outData->mNumberBuffers, channels.size());
    for (size_t b = 0; b < n; ++b) channels[b] = outData->mBuffers[b].mNumberChannels;
    int buffer = -1, index = -1;
    if (!outputChannelSlot(channels.data(), n, clickOut, buffer, index)) return;
    AudioBuffer& ab = outData->mBuffers[buffer];
    float* dst = static_cast<float*>(ab.mData);
    const int stride = int(ab.mNumberChannels);
    if (!dst || stride <= 0) return;
    const int fit = std::min(frames, int(ab.mDataByteSize / (sizeof(float) * size_t(stride))));
    for (int i = 0; i < fit; ++i) dst[size_t(i) * size_t(stride) + size_t(index)] = clickBuf[size_t(i)];
  }

  static OSStatus overloadProc(AudioObjectID, UInt32, const AudioObjectPropertyAddress*, void* data) {
    static_cast<DeviceProc*>(data)->overloads.fetch_add(1, std::memory_order_relaxed);
    return noErr;
  }
  static OSStatus ioProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                         AudioBufferList* outData, const AudioTimeStamp* outTime, void* data) {
    auto& self = *static_cast<DeviceProc*>(data);
    Host& h = self.h;
    const uint64_t tNs = monoNs();
    int frames = h.block;
    if (outData && outData->mNumberBuffers > 0 && outData->mBuffers[0].mNumberChannels > 0)
      frames = int(outData->mBuffers[0].mDataByteSize / (outData->mBuffers[0].mNumberChannels * sizeof(float)));
    const uint32_t ov = self.overloads.load(std::memory_order_relaxed);
    if (ov != self.seenOverloads) {
      self.seenOverloads = ov;
      h.skips.fetch_add(1, std::memory_order_relaxed);
      Rec r;
      r.type = RecType::Skip;
      r.tNs = tNs;
      r.frames = frames;
      r.extra = 1;   // overload
      h.recs.push(r);
    }
    if (outTime && (outTime->mFlags & kAudioTimeStampSampleTimeValid)) {
      if (self.havePrev && outTime->mSampleTime != self.expectSample) {
        h.skips.fetch_add(1, std::memory_order_relaxed);
        Rec r;
        r.type = RecType::Skip;
        r.tNs = tNs;
        r.frames = int32_t(std::llround(outTime->mSampleTime - self.expectSample));
        r.extra = 0;   // gap
        h.recs.push(r);
      }
      self.havePrev = true;
      self.expectSample = outTime->mSampleTime + frames;
    }
    const int64_t took = h.processBlock(tNs, frames);
    if (took > h.maxLateNs.load(std::memory_order_relaxed)) h.maxLateNs.store(took, std::memory_order_relaxed);
    self.writeOutput(outData, frames);   // M7 Task 15a: zeros plus the click (it wrote nothing before)
    return noErr;
  }

  // Creates the IOProc, turns its input streams off and starts it. Returns "" or the error.
  std::string start() {
    OSStatus st = AudioDeviceCreateIOProcID(dev, &DeviceProc::ioProc, this, &procId);
    if (st != noErr || !procId) { procId = nullptr; return "AudioDeviceCreateIOProcID failed (status " + std::to_string(st) + ")"; }
    if (disableInputStreams(dev, procId) != noErr) return "could not disable input streams";
    const AudioObjectPropertyAddress a{kAudioDeviceProcessorOverload, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectAddPropertyListener(dev, &a, &DeviceProc::overloadProc, this) == noErr) listener = true;
    st = AudioDeviceStart(dev, procId);
    if (st != noErr) return "AudioDeviceStart failed (status " + std::to_string(st) + ")";
    started = true;
    return {};
  }
  void stop() {
    if (started) { AudioDeviceStop(dev, procId); started = false; }
    if (listener) {
      const AudioObjectPropertyAddress a{kAudioDeviceProcessorOverload, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
      AudioObjectRemovePropertyListener(dev, &a, &DeviceProc::overloadProc, this);
      listener = false;
    }
    if (procId) { AudioDeviceDestroyIOProcID(dev, procId); procId = nullptr; }
  }
};

// ---- The snapshot log ----

std::string snapshotLogPath() {
  @autoreleasepool {
    NSString* home = NSHomeDirectory();
    return home ? std::string([[home stringByAppendingPathComponent:@"Library/Logs/RackBridge/snapshots.log"] UTF8String]) : std::string();
  }
}

// New complete lines of the log since the offset recorded at start (a partial last line waits for the next read).
struct LogTail {
  std::string path;
  uint64_t offset = 0;
  std::string partial;
  void begin() {
    path = snapshotLogPath();
    struct stat st{};
    offset = ::stat(path.c_str(), &st) == 0 ? uint64_t(st.st_size) : 0;
  }
  uint64_t size() const {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 ? uint64_t(st.st_size) : 0;
  }
  struct Line { uint64_t start; std::string text; };   // start: the line's byte offset in the file
  std::vector<Line> read() {
    std::vector<Line> lines;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return lines;
    if (::fseeko(f, off_t(offset), SEEK_SET) == 0) {
      char buf[65536];
      size_t n = 0;
      while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        offset += n;
        partial.append(buf, n);
      }
    }
    std::fclose(f);
    const uint64_t base = offset - partial.size();
    size_t pos = 0, nl = 0;
    while ((nl = partial.find('\n', pos)) != std::string::npos) {
      lines.push_back({base + pos, partial.substr(pos, nl - pos)});
      pos = nl + 1;
    }
    partial.erase(0, pos);
    return lines;
  }
};

// The snapshot event: hil_case.h snapshotEvent (M7 Task 15a: moved there, tested in hil_case_test.cpp).

// The values the settle rule compares between two snapshots.
struct SettleKey {
  double generation = -1, settingsPushFailures = -1, pushFailures = -1;
  bool operator==(const SettleKey& o) const {
    return generation == o.generation && settingsPushFailures == o.settingsPushFailures && pushFailures == o.pushFailures;
  }
};
SettleKey settleKey(const json& snap) {
  const json b = snap.value("bridge", json::object());
  const json pr = snap.value("producer", json::object());
  return {b.value("generation", -1.0), pr.value("settingsPushFailures", -1.0), b.value("pushFailures", -1.0)};
}

int64_t counter(const json& snap, const char* section, const char* key) {
  const json s = snap.value(section, json::object());
  return std::llround(s.value(key, 0.0));
}

// ---- stdin: go, continue <label>, stop ----

struct StdinLines {
  bool open = true;
  std::string partial;
  std::vector<std::string> poll() {
    std::vector<std::string> lines;
    while (open) {
      pollfd pfd{STDIN_FILENO, POLLIN, 0};
      if (::poll(&pfd, 1, 0) <= 0 || !(pfd.revents & (POLLIN | POLLHUP))) break;
      char buf[1024];
      const ssize_t n = ::read(STDIN_FILENO, buf, sizeof buf);
      if (n <= 0) { open = false; break; }
      partial.append(buf, size_t(n));
    }
    size_t pos = 0, nl = 0;
    while ((nl = partial.find('\n', pos)) != std::string::npos) {
      std::string l = partial.substr(pos, nl - pos);
      while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
      lines.push_back(l);
      pos = nl + 1;
    }
    partial.erase(0, pos);
    return lines;
  }
};

// Every leaf of `want` is in `have` at the same path (arrays element by element, numbers compared as numbers).
bool subsetOf(const json& want, const json& have) {
  if (want.is_object()) {
    if (!have.is_object()) return false;
    for (const auto& [k, v] : want.items())
      if (!have.contains(k) || !subsetOf(v, have[k])) return false;
    return true;
  }
  if (want.is_array()) {
    if (!have.is_array() || have.size() < want.size()) return false;
    for (size_t i = 0; i < want.size(); ++i)
      if (!subsetOf(want[i], have[i])) return false;
    return true;
  }
  if (want.is_number() && have.is_number()) return want.get<double>() == have.get<double>();
  return want == have;
}

// The plug-in's own parameter values as it serialises them: the 13 doubles after the payload of getState. The
// controller's getParamNormalized reads the VST3 parameter container, which a change through the processor's
// parameter queue does not update. rb_hil does not mirror into it: in iPlug2's combined component
// setParamNormalized also writes the processor's IParam, so a mirror applied while main lags would put an older
// value back under the DSP. rb_hil keeps its own host-side table instead (`mirror` in runCase).
std::optional<std::array<double, kOwnParams>> currentPlain(IComponent* c) {
  const std::string state = stateText(c);
  if (state.size() < 5) return std::nullopt;
  int32_t len = 0;
  std::memcpy(&len, state.data() + 1, 4);
  if (len < 0 || state.size() < 5 + size_t(len) + sizeof(double) * kOwnParams) return std::nullopt;
  std::array<double, kOwnParams> plain{};
  std::memcpy(plain.data(), state.data() + 5 + len, sizeof(double) * kOwnParams);
  return plain;
}

// ---- One run ----

int runCase(const Options& o, Plugin& p, const std::string& path, const std::string& label) {
  const bool hw = o.mode == Options::Hardware;
  Host h(p);
  h.hardware = hw;
  DeviceProc dp(h);
  std::string liveName;
  // M7 Task 22: the case's studio (the scratch config.json run.py seeded, which the plug-in's bridge loads too): the
  // expected claims and the inputs decision resolve against it, for its instances' device, as the bridge's resolver does.
  const auto cfg = rackbridge::bridge::ConfigStore(rackbridge::bridge::ConfigStore::defaultDir()).load();
  const rackbridge::StudioPortResolver casePorts(cfg.studio, rackbridge::defaultInstanceDevice(cfg.studio));
  if (hw) {
    // M7 Task 15a: the host is Live: it plays on the studio's Live device at that device's own rate and buffer.
    std::vector<AudioDeviceID> ids;
    std::vector<rackbridge::NamedDevice> named;
    if (!outputDevicesNamed(ids, named)) return fail(kSetupFailed, "cannot list the output devices");
    std::string derr;
    const int li = liveDeviceIndex(cfg.studio, named, derr);
    if (li < 0) return fail(kSetupFailed, derr);
    dp.dev = ids[size_t(li)];
    liveName = named[size_t(li)].name;
    Float64 sr = 0;
    UInt32 buf = 0;
    AudioValueRange range{0, 0};
    if (getProp(dp.dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, sr) != noErr ||
        getProp(dp.dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, buf) != noErr ||
        getProp(dp.dev, kAudioDevicePropertyBufferFrameSizeRange, kAudioObjectPropertyScopeGlobal, range) != noErr || sr <= 0 || buf == 0)
      return fail(kSetupFailed, "cannot read the device's rate and buffer size");
    h.rate = sr;
    h.block = int(buf);
    h.maxBlock = int(std::clamp<double>(std::max<double>(buf, range.mMaximum), buf, 1 << 16));
    dp.clickOut = o.clickOut >= 0 ? o.clickOut : std::max(1, cfg.studio.liveDevice.channel);
    // Task 15a fixes (Codex gate 12): the click is the reference the alignment measures against.
    if (const std::string e = clickChannelError(dp.clickOut, cfg.studio); !e.empty()) return fail(kUsage, e);
    dp.click.prepare(h.rate);
    dp.clickBuf.assign(size_t(h.maxBlock), 0.0f);
  } else {
    h.rate = o.rate;
    h.block = o.block;
    h.maxBlock = o.block;
  }
  {
    std::string err;
    auto c = loadCase(path, h.rate, err);
    if (!c) return fail(kUsage, err);
    h.cs = std::move(*c);
  }
  Case& cs = h.cs;

  // Initial state: the case's envelope (label hil-<pid>), the defaults overridden by the case's params.
  std::array<double, kOwnParams> plain{};
  for (int i = 0; i < kOwnParams; ++i) plain[size_t(i)] = kDefaults[i];
  for (const auto& [id, v] : cs.params) plain[size_t(id)] = v;
  std::string err;
  const auto payload = labelledPayload(cs.envelope, label, err);
  if (!payload) return fail(kUsage, cs.name + ": " + err);
  if (!setStateFrom(p.component, buildEnvelope(*payload, plain))) return fail(kLoadFailed, "setState refused the case's envelope");
  {
    const json back = statePayload(stateText(p.component));
    if (!back.is_object() || back.value("label", "") != label || back.value("role", "") != cs.envelope["role"].get<std::string>())
      return fail(kLoadFailed, "getState does not show label " + label + " and the case's role");
    if (!hw) {
      ++gChecks;
      for (const auto& [id, v] : cs.params) {
        const double got = plainOf(p.controller, ParamID(id));
        if (std::fabs(got - v) > 1e-6) return fail(kCheckFailed, "parameter " + std::to_string(id) + " reads " + std::to_string(got));
        ++gChecks;
      }
    }
  }
  // Own parameters in the timeline: normalised on main, before the start.
  for (auto& e : cs.timeline)
    if (e.kind == Kind::Param && e.paramId < kOwnParams) e.norm = p.controller->plainParamToNormalized(ParamID(e.paramId), e.plain);

  h.setTransport(cs.playing, cs.tempo, cs.ppq);
  h.prepare();
  ProcessSetup setup{kRealtime, kSample32, h.maxBlock, h.rate};
  if (p.processor->setupProcessing(setup) != kResultOk) return fail(kLoadFailed, "setupProcessing failed");
  if (p.component->setActive(true) != kResultOk || p.processor->setProcessing(true) != kResultOk)
    return fail(kLoadFailed, "activation failed");

  LogTail log;
  log.begin();
  json hello{{"ev", "hello"}, {"t_ns", monoNs()}, {"pid", ::getpid()}, {"label", label}, {"mode", hw ? "hardware" : "self-test"},
             {"bundle", o.bundle}, {"case", cs.name}, {"rate", h.rate}, {"block", h.block}, {"maxBlock", h.maxBlock}};
  if (hw) {   // M7 Task 15a: the host plays on Live's device; the click's channel (0: none)
    hello["liveDevice"] = liveName;
    hello["clickOut"] = dp.clickOut;
  }
  emit(hello);

  PacedThread pt(h);
  int result = kOk;
  if (hw) {
    const std::string e = dp.start();
    if (!e.empty()) {
      dp.stop();
      result = fail(kSetupFailed, e);
    }
  } else {
    pt.start();
  }

  const uint64_t t0 = monoNs();
  int snapshotLines = 0;
  const std::string labelKey = "\"label\":\"" + label + "\"";
  bool goReceived = false, finished = false;
  int holdIdx = -1;               // the entry the timeline is held at, main's view
  uint64_t releaseAtNs = 0;       // --auto: when the held wait mark resumes
  std::vector<int> printed;       // entry indices, in print order
  uint64_t lastEntryNs = 0;
  bool entryOrderOk = true;
  std::vector<std::string> resumed;
  std::map<int, double> mirror;   // the host's view of each own parameter the timeline set (plain), main only
  int holdsChecked = 0;           // hold entries that arrived after their block completed
  StdinLines in;
  auto release = [&](int idx) {
    h.released.store(idx, std::memory_order_release);
    releaseAtNs = 0;
  };

  // Read-back (Task 4): the claims we want, the settle rule, ready, faults.
  std::vector<Claim> want, refusedClaims;
  {
    std::string cerr;
    want = expectedClaims(*payload, casePorts, refusedClaims, cerr);
  }
  // M4: a case whose routes read an ES-8 input is ready only once the inputs are on: after the microphone answer and
  // the duplex restart's new generation (the settle rule then needs two passing snapshots of that generation). While
  // the prompt is up the timeouts pause: the run waits for the answer, however long it takes.
  bool wantInputs = readsInputs(*payload, casePorts);
  uint64_t pausedNs = 0;          // time spent with the microphone prompt up, left out of every timeout
  bool askingNow = false;
  uint64_t lastLoopNs = 0;
  bool ready = false;
  json readySnap, lastSnap, prevPass;      // prevPass: the previous snapshot when it passed readiness (else null)
  int settlingIdx = -1;                    // a state entry waiting to settle
  uint64_t settleBoundary = 0;             // log offset when its setState returned: only later lines count
  uint64_t settleStartNs = 0;
  std::string readyOrder;
  bool faulted = false;
  bool finalWait = false;                  // the timeline ended: one more snapshot, or 1.5 s
  uint64_t finalWaitStartNs = 0;
  int snapsSinceFinalWait = 0;
  std::vector<std::string> settledLabels;  // "t_ms" of every settled state entry, for the self-test
  uint64_t lastTail = 0;

  auto onSnapshot = [&](const json& snap, uint64_t start) {
    // M7 Task 15c (GD-3): a moved engine generation is reported with the restart attempt that explains it.
    if (lastSnap.is_object()) {
      const json rs = restartEvent(lastSnap, snap, monoNs());
      if (!rs.is_null()) emit(rs);
    }
    lastSnap = snap;
    if (finalWait) ++snapsSinceFinalWait;
    emit(snapshotEvent(snap, monoNs()));
    const json bridge = snap.value("bridge", json::object());
    const std::string error = bridge.value("error", "");
    if (!ready && error.find("another RackBridge bridge owns the hardware") != std::string::npos) {
      result = fail(kRefused, "the RackBridge hardware lock is held: " + error);
      finished = true;
      return;
    }
    const bool inSettle = settlingIdx >= 0;
    if (inSettle && start < settleBoundary) return;   // written before the new state: neither settles nor faults
    askingNow = hw && wantInputs && micAsking(snap);
    if (hw && wantInputs && !micRefused(snap).empty()) {
      result = fail(kSetupFailed, "the case reads ES-8 in 1-4 but the microphone permission was refused: " + micRefused(snap));
      finished = true;
      return;
    }
    const Readiness rd = readiness(snap, want, hw, wantInputs);
    if (ready && !faulted) {
      // Faults after ready: state, generation and render order always; claims and port errors once settled.
      std::string what;
      const json rb = readySnap.value("bridge", json::object());
      if (hw && bridge.value("state", "") != "running") what = "bridge.state is " + bridge.value("state", std::string("?"));
      else if (bridge.value("generation", -1.0) != rb.value("generation", -1.0))
        what = "generation changed (" + restartText(snap) + ")";   // Task 15c (GD-3): the attempt that explains it
      else if (hw && bridge.value("renderOrder", "") != readyOrder) what = "render order changed to " + bridge.value("renderOrder", std::string("?"));
      // M7 Task 15a: a hold of the foreign timeline after ready (a genuine break, a stale tap) is in the snapshots for the
      // timing case's evaluator; it does not end the run.
      else if (!inSettle && !rd.ready && rd.why.rfind(kTimelineHeld, 0) != 0) what = rd.why;
      if (!what.empty()) {
        emit(json{{"ev", "fault"}, {"t_ns", monoNs()}, {"what", what}});
        std::fprintf(stderr, "rb_hil: fault: %s\n", what.c_str());
        faulted = true;
        finished = true;
        return;
      }
    }
    const bool settled = rd.ready && prevPass.is_object() && settleKey(prevPass) == settleKey(snap);
    prevPass = rd.ready ? snap : json();
    if (!settled) return;
    if (!ready) {
      ready = true;
      readySnap = snap;
      readyOrder = bridge.value("renderOrder", "");
      const double sr = bridge.value("sampleRate", 0.0);
      // M7 Task 15a: a foreign engine runs at its own device's rate, not necessarily Live's.
      const bool foreign = bridge.value("foreign", false);
      const bool mismatch = hw && !foreign && sr != h.rate;
      emit(json{{"ev", "ready"}, {"t_ns", monoNs()}, {"generation", bridge.value("generation", 0)}, {"sampleRate", sr},
                {"bufferFrames", bridge.value("bufferFrames", 0)}, {"renderOrder", readyOrder}, {"rateMismatch", mismatch},
                {"foreign", foreign}, {"commonDelayMs", bridge.value("commonDelayMs", 0.0)},
                {"liveBlocksHeld", bridge.value("liveBlocksHeld", 0)}, {"hostRate", h.rate}, {"hostBlock", h.block}});
      if (mismatch) {
        result = fail(kSetupFailed, "the bridge runs at " + std::to_string(sr) + " Hz, rb_hil at " + std::to_string(h.rate) + " Hz");
        finished = true;
        return;
      }
      if (readyOrder == "before-host") emit(json{{"ev", "warn"}, {"t_ns", monoNs()}, {"msg", "render order before-host: host timing to one buffer"}});
    } else if (inSettle) {
      const Entry& e = cs.timeline[size_t(settlingIdx)];
      emit(json{{"ev", "settled"}, {"t_ns", monoNs()}, {"t_ms", e.tMs}});
      settledLabels.push_back(std::to_string(e.index));
      release(settlingIdx);
      settlingIdx = -1;
    }
  };

  while (result == kOk && !finished && !gSignal) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.005, true);
    Rec r;
    while (result == kOk && !finished && h.recs.pop(r)) {
      const Entry* e = r.index >= 0 && size_t(r.index) < cs.timeline.size() ? &cs.timeline[size_t(r.index)] : nullptr;
      switch (r.type) {
        case RecType::Skip:
          emit(json{{"ev", "skip"}, {"t_ns", r.tNs}, {"frames", r.frames}, {"why", r.extra ? "overload" : "gap"}});
          break;
        case RecType::Overrun:
          emit(json{{"ev", "warn"}, {"t_ns", r.tNs}, {"msg", "self-test block " + std::to_string(r.extra) + " us late"}});
          break;
        case RecType::Warn: {
          std::string msg = r.extra == kWarnParamTwice ? "param " + std::to_string(e ? e->paramId : 0) + " twice in one block: iPlug2 applies the last"
                          : r.extra == kWarnEventsFull ? "event list full: entry " + std::to_string(r.index) + " dropped"
                                                       : "parameter queue full: entry " + std::to_string(r.index) + " dropped";
          emit(json{{"ev", "warn"}, {"t_ns", r.tNs}, {"msg", msg}});
          break;
        }
        case RecType::Go:
          emit(json{{"ev", "go"}, {"t_ns", r.tNs}});
          break;
        case RecType::Resume:
          if (e && e->kind == Kind::Mark) {
            emit(json{{"ev", "resume"}, {"t_ns", r.tNs}, {"label", e->label}});
            resumed.push_back(e->label);
          }
          holdIdx = -1;
          break;
        case RecType::End:
          finalWait = true;
          finalWaitStartNs = monoNs();
          break;
        case RecType::Entry: {
          if (!e) break;
          if (e->kind == Kind::State || (e->kind == Kind::Mark && e->wait)) {
            // The completion boundary: a hold entry is published after process() finished its block.
            if (h.blocks.load(std::memory_order_acquire) <= r.block) {
              result = fail(kCheckFailed, "hold entry " + std::to_string(e->index) + " arrived before block " + std::to_string(r.block) + " completed");
              break;
            }
            ++holdsChecked;
          }
          printed.push_back(e->index);
          if (r.tNs < lastEntryNs) entryOrderOk = false;
          lastEntryNs = r.tNs;
          if (e->nbytes > 0) {
            json bytes = json::array({e->status, e->d1});
            if (e->nbytes > 2) bytes.push_back(e->d2);
            emit(json{{"ev", "midi"}, {"t_ns", r.tNs}, {"t_ms", e->tMs}, {"bytes", bytes}, {"block", r.block}, {"offset", r.offset}});
          } else if (e->kind == Kind::Param) {
            mirror[e->paramId] = e->plain;   // the host's own table: nothing is written back into the plug-in
            emit(json{{"ev", "param"}, {"t_ns", r.tNs}, {"t_ms", e->tMs}, {"id", e->paramId}, {"plain", e->plain}, {"norm", e->norm},
                      {"block", r.block}, {"offset", r.offset}});
          } else if (e->kind == Kind::Transport) {
            const uint64_t applied = r.tNs - uint64_t(std::llround(r.offset / h.rate * 1e9));   // the block's start
            emit(json{{"ev", "transport"}, {"t_ns", r.tNs}, {"t_ms", e->tMs}, {"playing", e->playing}, {"tempo", e->tempo}, {"ppq", e->ppq},
                      {"block", r.block}, {"offset", r.offset}, {"applied_t_ns", applied}});
          } else if (e->kind == Kind::Mark) {
            emit(json{{"ev", "mark"}, {"t_ns", r.tNs}, {"t_ms", e->tMs}, {"label", e->label}, {"wait", e->wait}});
            if (e->wait) {
              holdIdx = e->index;
              if (o.autoMode) releaseAtNs = monoNs() + uint64_t(o.autoHoldMs * 1e6);
            }
          } else if (e->kind == Kind::State) {
            // setState on main with the current plain parameter values, so a state change does not reset them.
            holdIdx = e->index;
            const json st = json::parse(e->payload);
            const auto pl = labelledPayload(st, label, err);
            const auto now = currentPlain(p.component);
            bool ok = pl && now && setStateFrom(p.component, buildEnvelope(*pl, *now));
            const json back = ok ? statePayload(stateText(p.component)) : json();
            ok = ok && back.is_object() && back.value("role", "") == st["role"].get<std::string>() && back.value("label", "") == label;
            emit(json{{"ev", "state"}, {"t_ns", r.tNs}, {"t_ms", e->tMs}, {"ok", ok}, {"role", st["role"]}});
            if (!ok) { result = kCheckFailed; finished = true; break; }
            // The new claims replace the old; the timeline stays stopped until two snapshots written after this
            // setState returned (both on main, so the log offset now is the boundary) are settled.
            std::string cerr;
            want = expectedClaims(*pl, casePorts, refusedClaims, cerr);
            wantInputs = readsInputs(*pl, casePorts);
            settlingIdx = e->index;
            settleBoundary = log.size();
            settleStartNs = monoNs();
            prevPass = json();
          }
          break;
        }
      }
    }
    if (result != kOk || finished) break;
    const uint64_t now = monoNs();
    if (askingNow && lastLoopNs) {   // the microphone prompt is up: pause the ready, settle and case timeouts
      pausedNs += now - lastLoopNs;
      if (settlingIdx >= 0) settleStartNs += now - lastLoopNs;
    }
    lastLoopNs = now;
    // The start and wait protocol.
    for (const auto& line : in.poll()) {
      if (line == "go") goReceived = true;
      else if (line == "stop") finished = true;
      else if (line.rfind("continue ", 0) == 0) {
        const std::string label2 = line.substr(9);
        if (holdIdx >= 0 && cs.timeline[size_t(holdIdx)].kind == Kind::Mark && cs.timeline[size_t(holdIdx)].label == label2) release(holdIdx);
      }
    }
    // M7 Task 15a fixes 8: a parent-controlled hardware run whose parent is gone (stdin at EOF: the runner exited or was
    // killed) ends like "stop", through the normal teardown and main()'s restoration of the device settings.
    if (hw && !in.open) finished = true;
    if (ready && !h.go.load() && (o.autoMode || goReceived)) h.go.store(true, std::memory_order_release);
    if (releaseAtNs != 0 && now >= releaseAtNs && holdIdx >= 0) release(holdIdx);
    if (now - lastTail >= 100000000ull) {
      lastTail = now;
      for (const auto& line : log.read()) {
        if (line.text.find(labelKey) != std::string::npos) ++snapshotLines;
        if (const auto snap = snapshotLine(line.text, label)) {
          onSnapshot(*snap, line.start);
          if (result != kOk || finished) break;
        }
      }
    }
    if (result != kOk || finished) break;
    if (!ready && double(now - t0 - pausedNs) / 1e9 > o.readyTimeoutS) {
      const Readiness rd = lastSnap.is_object() ? readiness(lastSnap, want, hw, wantInputs) : Readiness{false, "no snapshot for " + label};
      std::fprintf(stderr, "rb_hil: not ready: %s\n", rd.why.c_str());
      emit(json{{"ev", "error"}, {"code", int(kSetupFailed)}, {"message", "not ready: " + rd.why}, {"snapshot", lastSnap}});
      result = kSetupFailed;
      break;
    }
    if (settlingIdx >= 0 && double(now - settleStartNs) / 1e9 > o.readyTimeoutS) {
      const Readiness rd = lastSnap.is_object() ? readiness(lastSnap, want, hw, wantInputs) : Readiness{false, "no snapshot"};
      std::fprintf(stderr, "rb_hil: state not settled: %s\n", rd.why.c_str());
      emit(json{{"ev", "error"}, {"code", int(kSetupFailed)}, {"message", "state not settled: " + rd.why}, {"snapshot", lastSnap}});
      result = kSetupFailed;
      break;
    }
    if (finalWait && (snapsSinceFinalWait > 0 || double(now - finalWaitStartNs) / 1e9 > 1.5)) finished = true;
    if (double(now - t0 - pausedNs) / 1e9 > o.timeoutS) {
      result = fail(kCheckFailed, "timeout after " + std::to_string(int(o.timeoutS)) + " s");
      break;
    }
  }
  // Teardown: no process() overlaps what follows.
  if (hw) dp.stop(); else pt.join();
  for (const auto& line : log.read())
    if (line.text.find(labelKey) != std::string::npos) ++snapshotLines;
  p.processor->setProcessing(false);
  p.component->setActive(false);

  const int64_t blocks = h.blocks.load();
  const double periodMs = h.block / h.rate * 1000.0;
  const double elapsedMs = blocks > 0 ? double(h.lastNs.load() - h.firstNs.load()) / 1e6 + double(h.lastFrames.load()) / h.rate * 1000.0 : 0.0;
  const json finalState = statePayload(stateText(p.component));
  json done{{"ev", "done"}, {"t_ns", monoNs()}, {"blocks", blocks}, {"maxLateUs", h.maxLateNs.load() / 1000}, {"elapsedMs", elapsedMs},
            {"state", finalState}};
  if (hw) done["skips"] = h.skips.load(); else done["overruns"] = h.overruns.load();
  {
    json params = json::object();   // the host's table: the last plain value the timeline set per own parameter
    for (const auto& [id, v] : mirror) params[std::to_string(id)] = v;
    done["params"] = params;
  }
  if (lastSnap.is_object()) done["final"] = json{{"bridge", lastSnap.value("bridge", json::object())}, {"producer", lastSnap.value("producer", json::object())}};
  if (ready && lastSnap.is_object()) {
    done["delta"] = json{{"late", counter(lastSnap, "bridge", "late") - counter(readySnap, "bridge", "late")},
                         {"lateAnchors", counter(lastSnap, "bridge", "lateAnchors") - counter(readySnap, "bridge", "lateAnchors")},
                         {"dropped", counter(lastSnap, "bridge", "dropped") - counter(readySnap, "bridge", "dropped")},
                         {"pushFailures", counter(lastSnap, "bridge", "pushFailures") - counter(readySnap, "bridge", "pushFailures")},
                         {"cuts", counter(lastSnap, "bridge", "cuts") - counter(readySnap, "bridge", "cuts")},   // M7 Task 15a
                         {"cutFenced", counter(lastSnap, "bridge", "cutFenced") - counter(readySnap, "bridge", "cutFenced")},
                         {"overflow", counter(lastSnap, "producer", "overflow") - counter(readySnap, "producer", "overflow")},
                         {"overloads", counter(lastSnap, "bridge", "overloads") - counter(readySnap, "bridge", "overloads")}};
  }
  emit(done);
  if (h.recs.dropped() != 0) emit(json{{"ev", "warn"}, {"msg", std::to_string(h.recs.dropped()) + " event records dropped"}});
  if (result == kOk && faulted) result = kCheckFailed;
  if (result != kOk || hw) return result;

  // ---- Self-test checks ----
  const double expectMs = double(blocks) * periodMs;
  if (std::fabs(elapsedMs - expectMs) > 0.02 * expectMs + 20.0)
    return fail(kCheckFailed, "elapsed " + std::to_string(elapsedMs) + " ms for " + std::to_string(expectMs) + " ms of blocks");
  ++gChecks;
  std::fprintf(stderr, "rb_hil: %llu overruns, max lateness %lld us\n", (unsigned long long)h.overruns.load(), (long long)(h.maxLateNs.load() / 1000));
  if (h.overruns.load() != 0) return fail(kCheckFailed, std::to_string(h.overruns.load()) + " self-test overruns");
  ++gChecks;
  if (snapshotLines < 1) return fail(kCheckFailed, "no snapshot line for " + label + " in " + log.path + ": OnIdle did not run");
  ++gChecks;
  if (gSignal) return fail(kCheckFailed, "interrupted");
  // Every entry printed exactly once, in order, t_ns non-decreasing.
  if (printed.size() != cs.timeline.size()) return fail(kCheckFailed, std::to_string(printed.size()) + " of " + std::to_string(cs.timeline.size()) + " entries printed");
  for (size_t i = 0; i < printed.size(); ++i)
    if (printed[i] != int(i)) return fail(kCheckFailed, "entry " + std::to_string(printed[i]) + " printed in place " + std::to_string(i));
  ++gChecks;
  if (!entryOrderOk) return fail(kCheckFailed, "entry t_ns decreases");
  ++gChecks;
  // Every hold entry (state, wait mark) reached main after its block completed.
  {
    int holds = 0;
    for (const auto& e : cs.timeline) holds += (e.kind == Kind::State || (e.kind == Kind::Mark && e.wait)) ? 1 : 0;
    if (holdsChecked != holds) return fail(kCheckFailed, std::to_string(holdsChecked) + " of " + std::to_string(holds) + " hold entries checked");
    ++gChecks;
  }
  // Every wait mark resumed.
  for (const auto& e : cs.timeline)
    if (e.kind == Kind::Mark && e.wait) {
      if (std::find(resumed.begin(), resumed.end(), e.label) == resumed.end()) return fail(kCheckFailed, "wait mark " + e.label + " never resumed");
      ++gChecks;
    }
  // The last value of every own parameter in the timeline reads back: in the host's table and in the plug-in's own
  // serialised values (the processor's IParam, which only the parameter queue changed).
  std::map<int, double> lastParam;
  for (const auto& e : cs.timeline)
    if (e.kind == Kind::Param && e.paramId < kOwnParams) lastParam[e.paramId] = e.plain;
  const auto serialised = currentPlain(p.component);
  if (!serialised) return fail(kCheckFailed, "getState has no parameter trailer");
  for (const auto& [id, v] : lastParam) {
    const double got = mirror.count(id) ? mirror[id] : std::nan("");
    const double inState = (*serialised)[size_t(id)];
    if (std::fabs(got - v) > 1e-6 || std::fabs(inState - v) > 1e-6)
      return fail(kCheckFailed, "parameter " + std::to_string(id) + " reads " + std::to_string(got) + " (state " + std::to_string(inState) +
                                    ") after the run, not " + std::to_string(v) + " (host table / state)");
    ++gChecks;
  }
  // Read-back: ready was reached with the envelope's claims (they need no device), every state entry settled with
  // its own claims, and done carries the final snapshot.
  if (!ready) return fail(kCheckFailed, "never ready");
  ++gChecks;
  size_t states = 0;
  for (const auto& e : cs.timeline) states += e.kind == Kind::State ? 1 : 0;
  if (settledLabels.size() != states) return fail(kCheckFailed, std::to_string(settledLabels.size()) + " of " + std::to_string(states) + " state entries settled");
  ++gChecks;
  if (!lastSnap.is_object() || !readiness(lastSnap, want, false).ready)
    return fail(kCheckFailed, "the last snapshot lacks the final claims: " + readiness(lastSnap, want, false).why);
  ++gChecks;
  if (!done.contains("final") || !done.contains("delta")) return fail(kCheckFailed, "done lacks final or delta");
  ++gChecks;
  // getState shows the last state entry (its role and every field it sets).
  const Entry* lastState = nullptr;
  for (const auto& e : cs.timeline)
    if (e.kind == Kind::State) lastState = &e;
  if (lastState) {
    json want = json::parse(lastState->payload);
    want.erase("label");
    want.erase("labelFollowsTrack");
    want.erase("version");
    if (!subsetOf(want, finalState)) return fail(kCheckFailed, "getState after the run is not the last state entry: " + finalState.dump());
    ++gChecks;
  }
  return kOk;
}

// M7 Task 15a: Gate D's configurations. Before the plug-in (and with it the bridge) loads: the nominal rate of the engine's
// device (module es8's: RackBridge's one device in M7) and of Live's device, then this process's IO buffer size on each
// (a per-process HAL setting: the bridge opens the engine's device and its timing tap Live's at it, the host's IOProc
// Live's). Read back; -1 when done, else the exit code.
int applyDeviceSettings(const Options& o) {
  const auto cfg = rackbridge::bridge::ConfigStore(rackbridge::bridge::ConfigStore::defaultDir()).load();
  std::vector<AudioDeviceID> ids;
  std::vector<rackbridge::NamedDevice> named;
  if (!outputDevicesNamed(ids, named)) return fail(kSetupFailed, "cannot list the output devices");
  std::string err;
  const int li = liveDeviceIndex(cfg.studio, named, err);
  if (li < 0) return fail(kSetupFailed, err);
  rackbridge::Studio engineOnly = cfg.studio;
  engineOnly.liveDevice = rackbridge::LiveDevice{"", "", 1};   // an empty record resolves module es8's device
  const int ei = liveDeviceIndex(engineOnly, named, err);
  if (ei < 0) return fail(kSetupFailed, "the engine's device: " + err);
  const AudioDeviceID live = ids[size_t(li)], engine = ids[size_t(ei)];
  // Task 15a fixes (Codex gate 13): each device's settings as found, registered for restoration before it changes; main()
  // restores them at the end, after a failed setup too, and reports a restoration that failed.
  const auto remember = [&](AudioDeviceID d, bool rate, bool buffer) {
    const std::string n = deviceName(d);
    Float64 sr = 0;
    UInt32 buf = 0;
    if (rate) {
      if (getProp(d, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, sr) != noErr || sr <= 0) return false;
      gRestore.add("'" + n + "' rate " + std::to_string(int(sr)) + " Hz", [d, sr] { return setNominalRate(d, sr); });
    }
    if (buffer) {
      if (getProp(d, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, buf) != noErr || buf == 0) return false;
      gRestore.add("'" + n + "' buffer " + std::to_string(buf), [d, buf] { return setBufferFrames(d, buf); });
    }
    return true;
  };
  json ev{{"ev", "devices"}, {"t_ns", monoNs()}, {"engineDevice", named[size_t(ei)].name}, {"liveDevice", named[size_t(li)].name}};
  if (o.deviceRate > 0) {
    std::vector<AudioDeviceID> devs{engine};
    if (live != engine) devs.push_back(live);   // one device: set once
    for (AudioDeviceID d : devs) {
      if (!remember(d, true, false)) return fail(kSetupFailed, "cannot read the rate of '" + deviceName(d) + "'");
      if (const std::string e = setNominalRate(d, o.deviceRate, &gSignal); !e.empty()) return fail(kSetupFailed, e);
      if (gSignal) return fail(kCheckFailed, "interrupted during the device settings");
    }
    ev["rate"] = o.deviceRate;
  }
  if (o.engineBuffer) {
    if (!remember(engine, false, true)) return fail(kSetupFailed, "cannot read the buffer size of '" + deviceName(engine) + "'");
    if (const std::string e = setBufferFrames(engine, uint32_t(o.engineBuffer)); !e.empty()) return fail(kSetupFailed, e);
    ev["engineBuffer"] = o.engineBuffer;
  }
  if (o.liveBuffer) {
    if (engine == live && o.engineBuffer && o.engineBuffer != o.liveBuffer)
      return fail(kUsage, "--engine-buffer and --live-buffer differ but Live and the engine share one device");
    if (!remember(live, false, true)) return fail(kSetupFailed, "cannot read the buffer size of '" + deviceName(live) + "'");
    if (const std::string e = setBufferFrames(live, uint32_t(o.liveBuffer)); !e.empty()) return fail(kSetupFailed, e);
    ev["liveBuffer"] = o.liveBuffer;
  }
  emit(ev);
  return -1;
}

int run(const Options& o) {
  if (int e = checkEnvironment(o); e >= 0) return e;
  for (const auto& path : o.cases) {
    std::string err;
    if (!loadCase(path, 44100, err)) return fail(kUsage, err);
  }
  if (o.mode == Options::CheckCase) return kOk;
  if (o.mode == Options::SelfTest) {
    // The hardware refusals' building blocks, without hardware: Live's path rule, the process list (it sees rb_hil
    // itself), and a failed stream query reported as a failure rather than "no input streams".
    CHECK_RUN(isLiveExecutable("/Applications/Ableton Live 12 Suite.app/Contents/MacOS/Live"));
    CHECK_RUN(!isLiveExecutable("/Applications/Ableton Live 12 Suite.app/Contents/MacOS/LiveHelper"));
    CHECK_RUN(!isLiveExecutable("/usr/local/bin/Live"));
    std::vector<std::pair<pid_t, std::string>> procs;
    std::string perr;
    CHECK_RUN(processPaths(procs, perr));
    CHECK_RUN(std::any_of(procs.begin(), procs.end(), [](const auto& pp) { return pp.first == ::getpid(); }));
    std::vector<AudioObjectID> none{1};
    CHECK_RUN(objectList(kAudioObjectUnknown, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, none) != noErr && none.empty());
    CHECK_RUN(disableInputStreams(kAudioObjectUnknown, nullptr) != noErr);
  }
  // Task 15a fixes 2 (Codex 10): the handlers before any device setting changes, so an interrupted setup returns through
  // main()'s restoration instead of ending the process.
  ::signal(SIGINT, onSignal);
  ::signal(SIGTERM, onSignal);
  ::signal(SIGHUP, onSignal);   // Task 15a fixes 8: a closed terminal too ends the run through its teardown
  ::signal(SIGPIPE, SIG_IGN);
  if (o.mode == Options::Hardware && (o.engineBuffer || o.liveBuffer || o.deviceRate > 0)) {
    if (int e = applyDeviceSettings(o); e >= 0) return e;
    if (gSignal) return fail(kCheckFailed, "interrupted during the device settings");
  }
  // The plug-in reads RACKBRIDGE_LOG at construction; rb_hil reads its state back from the snapshot log.
  ::setenv("RACKBRIDGE_LOG", "1", 1);

  const std::string label = "hil-" + std::to_string(::getpid());
  Plugin p;
  std::string err;
  if (!loadPlugin(o.bundle.c_str(), p, err)) return fail(kLoadFailed, err);
  int result = kOk;
  SpeakerArrangement stereo = SpeakerArr::kStereo;
  if (p.processor->setBusArrangements(nullptr, 0, &stereo, 1) != kResultOk ||
      p.component->activateBus(kAudio, kOutput, 0, true) != kResultOk)
    result = fail(kLoadFailed, "bus setup failed");
  for (size_t k = 0; result == kOk && k < o.cases.size(); ++k) result = runCase(o, p, o.cases[k], label);
  unloadPlugin(p);
  if (result == kOk && o.mode == Options::SelfTest) std::fprintf(gOut, "rb_hil self-test: %d checks passed\nOK\n", gChecks);
  return result;
}

}  // namespace

int main(int argc, char** argv) {
  // JSON events go to the original stdout; fd 1 becomes stderr for everything else in the process.
  std::fflush(stdout);
  const int eventFd = ::dup(STDOUT_FILENO);
  if (eventFd >= 0 && (gOut = ::fdopen(eventFd, "w")) != nullptr && ::dup2(STDERR_FILENO, STDOUT_FILENO) >= 0) {
    setvbuf(gOut, nullptr, _IOLBF, 0);
  } else {
    gOut = stdout;
  }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  Options o;
  if (int e = parseArgs(argc, argv, o); e >= 0) return e;
  @autoreleasepool {
    int code = run(o);
    // M7 Task 15a fixes (Codex gate 13): the devices as found, whatever happened; a failed restoration is reported and
    // fails the run.
    if (!gRestore.empty()) {
      const std::vector<std::string> failed = gRestore.restoreAll();
      emit(json{{"ev", "restore"}, {"t_ns", monoNs()}, {"ok", failed.empty()}, {"failed", failed}});
      for (const auto& f : failed) std::fprintf(stderr, "rb_hil: could not restore %s\n", f.c_str());
      if (!failed.empty() && code == kOk) code = kSetupFailed;
    }
    return code;
  }
}
