// rb_hil: the hardware test host (docs/plans/2026-10-28-hil-rig.md, Phase A). Loads the installed RackBridge.vst3
// like tests/vst3_smoke.cpp, configures it only through what a host can reach (state envelopes, host parameters,
// MIDI) and prints JSON lines on stdout.
//
//   rb_hil --check-case FILE                       parse and validate a case; no bundle (exit 0 or 2)
//   rb_hil --self-test --bundle PATH --case FILE... [--rate 44100] [--block 512]   RACKBRIDGE_NO_DEVICE=1 required
//   rb_hil --hardware --bundle PATH --case FILE [--auto] [--auto-hold-ms 1000] [--ready-timeout-s 10] [--timeout-s 300]
//
// Exit codes: 0 ok; 1 a run-time check failed; 2 usage, case file or environment error; 3 hardware refused (lock
// held, or --hardware without RACKBRIDGE_HIL=1); 4 setup failed (not ready in time); 5 bundle load or plug-in
// initialisation failed.
#import <Foundation/Foundation.h>
#include "hil_case.h"
#include "hil_host.h"
#include "rackbridge/bridge/config_store.h"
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
};

bool parseNumber(const char* s, double& out) {
  char* end = nullptr;
  out = std::strtod(s, &end);
  return end && end != s && *end == 0 && std::isfinite(out);
}

int usage(const std::string& why) {
  return fail(kUsage, why + " (usage: rb_hil --check-case FILE | --self-test --bundle PATH --case FILE... [--rate R] [--block N]"
                            " | --hardware --bundle PATH --case FILE [--auto] [--auto-hold-ms MS] [--ready-timeout-s S] [--timeout-s S])");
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
    } else {
      return usage("unknown argument " + a);
    }
  }
  if (o.mode == Options::None) return usage("no mode");
  if (o.cases.empty()) return usage("no case file");
  if (o.mode != Options::CheckCase && o.bundle.empty()) return usage("no --bundle");
  if (o.mode == Options::Hardware && o.cases.size() != 1) return usage("--hardware runs one case");
  if (o.mode == Options::Hardware && (o.rateGiven || o.blockGiven)) return usage("--rate and --block come from the device with --hardware");
  if (o.mode == Options::SelfTest) { o.autoMode = true; o.autoHoldMs = 0; }
  return -1;
}

std::string envOf(const char* name) {
  const char* v = std::getenv(name);
  return v ? std::string(v) : std::string();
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

// Task 1's case reader (the full rules come with the timeline): name, envelope, params.
struct CaseLite {
  std::string name;
  json envelope;
  std::map<int, double> params;
  bool playing = false;
  double tempo = 120, ppq = 0;
};

std::optional<CaseLite> readCase(const std::string& path, std::string& err) {
  std::string text;
  if (!readText(path, text)) { err = "cannot read " + path; return std::nullopt; }
  const json j = json::parse(text, nullptr, false);
  if (!j.is_object()) { err = path + ": not a JSON object"; return std::nullopt; }
  CaseLite c;
  if (!j.contains("name") || !j["name"].is_string()) { err = path + ": no name"; return std::nullopt; }
  c.name = j["name"].get<std::string>();
  if (!j.contains("envelope") || !j["envelope"].is_object() || !j["envelope"].contains("role")) { err = path + ": envelope needs a role"; return std::nullopt; }
  c.envelope = j["envelope"];
  if (j.contains("params")) {
    if (!j["params"].is_object()) { err = path + ": params is not an object"; return std::nullopt; }
    for (const auto& [k, v] : j["params"].items()) {
      char* end = nullptr;
      const long id = std::strtol(k.c_str(), &end, 10);
      if (!end || *end || id < 0 || id >= kOwnParams || !v.is_number() || !std::isfinite(v.get<double>())) {
        err = path + ": bad params entry " + k;
        return std::nullopt;
      }
      c.params[int(id)] = v.get<double>();
    }
  }
  if (j.contains("transport")) {
    const json& t = j["transport"];
    if (!t.is_object()) { err = path + ": transport is not an object"; return std::nullopt; }
    c.playing = t.value("playing", false);
    c.tempo = t.value("tempo", 120.0);
    c.ppq = t.value("ppq", 0.0);
  }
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

enum class RecType : uint8_t { Skip, Overrun };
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

  // One block: assembly, process(), records. No I/O, no allocation. Returns the process() duration in ns.
  int64_t processBlock(uint64_t tNs, int frames) {
    frames = std::clamp(frames, 1, maxBlock);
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
    const uint64_t t0 = monoNs();
    p.processor->process(data);
    const int64_t took = int64_t(monoNs() - t0);
    // Transport time advances on every block, whatever the timeline does (plan, Task 2 Step 1).
    ctx.projectTimeSamples += frames;
    ctx.continousTimeSamples += frames;
    ctx.projectTimeMusic += frames / rate * tempo / 60.0;
    if (blocks.load(std::memory_order_relaxed) == 0) firstNs.store(tNs, std::memory_order_relaxed);
    lastNs.store(tNs, std::memory_order_relaxed);
    lastFrames.store(frames, std::memory_order_relaxed);
    blocks.fetch_add(1, std::memory_order_release);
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
  explicit DeviceProc(Host& host) : h(host) {}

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
    return noErr;   // nothing is written to the device buffers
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
  std::vector<std::string> read() {
    std::vector<std::string> lines;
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
    size_t pos = 0, nl = 0;
    while ((nl = partial.find('\n', pos)) != std::string::npos) {
      lines.push_back(partial.substr(pos, nl - pos));
      pos = nl + 1;
    }
    partial.erase(0, pos);
    return lines;
  }
};

// ---- One run ----

int runCase(const Options& o, Plugin& p, const CaseLite& c, const std::string& label) {
  const bool hw = o.mode == Options::Hardware;
  Host h(p);
  h.hardware = hw;
  DeviceProc dp(h);
  if (hw) {
    const auto cfg = rackbridge::bridge::ConfigStore(rackbridge::bridge::ConfigStore::defaultDir()).load();
    const auto d = findDevice(cfg.deviceName);
    if (!d) return fail(kSetupFailed, "no output device matches \"" + cfg.deviceName + "\"");
    dp.dev = d->id;
    Float64 sr = 0;
    UInt32 buf = 0;
    AudioValueRange range{0, 0};
    if (getProp(d->id, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, sr) != noErr ||
        getProp(d->id, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, buf) != noErr ||
        getProp(d->id, kAudioDevicePropertyBufferFrameSizeRange, kAudioObjectPropertyScopeGlobal, range) != noErr || sr <= 0 || buf == 0)
      return fail(kSetupFailed, "cannot read the device's rate and buffer size");
    h.rate = sr;
    h.block = int(buf);
    h.maxBlock = int(std::clamp<double>(std::max<double>(buf, range.mMaximum), buf, 1 << 16));
  } else {
    h.rate = o.rate;
    h.block = o.block;
    h.maxBlock = o.block;
  }
  h.setTransport(c.playing, c.tempo, c.ppq);
  h.prepare();

  ProcessSetup setup{kRealtime, kSample32, h.maxBlock, h.rate};
  if (p.processor->setupProcessing(setup) != kResultOk) return fail(kLoadFailed, "setupProcessing failed");
  if (p.component->setActive(true) != kResultOk || p.processor->setProcessing(true) != kResultOk)
    return fail(kLoadFailed, "activation failed");

  LogTail log;
  log.begin();
  emit(json{{"ev", "hello"}, {"t_ns", monoNs()}, {"pid", ::getpid()}, {"label", label}, {"mode", hw ? "hardware" : "self-test"},
            {"bundle", o.bundle}, {"rate", h.rate}, {"block", h.block}, {"maxBlock", h.maxBlock}});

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
  uint64_t lastTail = 0;
  const int64_t maxBlocks = hw ? -1 : 200;   // Task 2: the self-test runs 200 blocks
  while (result == kOk && !gSignal) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.005, true);
    Rec r;
    while (h.recs.pop(r)) {
      if (r.type == RecType::Skip)
        emit(json{{"ev", "skip"}, {"t_ns", r.tNs}, {"frames", r.frames}, {"why", r.extra ? "overload" : "gap"}});
      else if (r.type == RecType::Overrun)
        emit(json{{"ev", "warn"}, {"t_ns", r.tNs}, {"msg", "self-test block " + std::to_string(r.extra) + " us late"}});
    }
    const uint64_t now = monoNs();
    if (now - lastTail >= 100000000ull) {
      lastTail = now;
      for (const auto& line : log.read())
        if (line.find(labelKey) != std::string::npos) ++snapshotLines;
    }
    if (maxBlocks >= 0 && h.blocks.load(std::memory_order_acquire) >= maxBlocks) break;
    if (double(now - t0) / 1e9 > o.timeoutS) {
      result = fail(kCheckFailed, "timeout after " + std::to_string(int(o.timeoutS)) + " s");
      break;
    }
  }
  // Teardown: no process() overlaps what follows.
  if (hw) dp.stop(); else pt.join();
  for (const auto& line : log.read())
    if (line.find(labelKey) != std::string::npos) ++snapshotLines;
  p.processor->setProcessing(false);
  p.component->setActive(false);

  const int64_t blocks = h.blocks.load();
  const double periodMs = h.block / h.rate * 1000.0;
  const double elapsedMs = blocks > 0 ? double(h.lastNs.load() - h.firstNs.load()) / 1e6 + double(h.lastFrames.load()) / h.rate * 1000.0 : 0.0;
  json done{{"ev", "done"}, {"t_ns", monoNs()}, {"blocks", blocks}, {"maxLateUs", h.maxLateNs.load() / 1000}, {"elapsedMs", elapsedMs}};
  if (hw) done["skips"] = h.skips.load(); else done["overruns"] = h.overruns.load();
  emit(done);
  if (result != kOk || hw) return result;

  // Self-test checks (Task 2).
  const double expectMs = double(blocks) * periodMs;
  if (std::fabs(elapsedMs - expectMs) > 0.02 * expectMs + 20.0)
    return fail(kCheckFailed, "elapsed " + std::to_string(elapsedMs) + " ms for " + std::to_string(expectMs) + " ms of blocks");
  ++gChecks;
  std::fprintf(stderr, "rb_hil: %llu overruns, max lateness %lld us\n", (unsigned long long)h.overruns.load(), (long long)(h.maxLateNs.load() / 1000));
  if (h.overruns.load() != 0) return fail(kCheckFailed, std::to_string(h.overruns.load()) + " self-test overruns");
  ++gChecks;
  if (snapshotLines < 1) return fail(kCheckFailed, "no snapshot line for " + label + " in " + log.path + ": OnIdle did not run");
  ++gChecks;
  return kOk;
}

int run(const Options& o) {
  if (int e = checkEnvironment(o); e >= 0) return e;
  std::vector<CaseLite> cases;
  for (const auto& path : o.cases) {
    std::string err;
    auto c = readCase(path, err);
    if (!c) return fail(kUsage, err);
    cases.push_back(std::move(*c));
  }
  if (o.mode == Options::CheckCase) return kOk;
  // The plug-in reads RACKBRIDGE_LOG at construction; rb_hil reads its state back from the snapshot log.
  ::setenv("RACKBRIDGE_LOG", "1", 1);
  ::signal(SIGINT, onSignal);
  ::signal(SIGTERM, onSignal);

  const std::string label = "hil-" + std::to_string(::getpid());
  Plugin p;
  std::string err;
  if (!loadPlugin(o.bundle.c_str(), p, err)) return fail(kLoadFailed, err);
  int result = kOk;
  SpeakerArrangement stereo = SpeakerArr::kStereo;
  if (p.processor->setBusArrangements(nullptr, 0, &stereo, 1) != kResultOk ||
      p.component->activateBus(kAudio, kOutput, 0, true) != kResultOk)
    result = fail(kLoadFailed, "bus setup failed");
  for (size_t k = 0; result == kOk && k < cases.size(); ++k) {
    const CaseLite& c = cases[k];
    std::array<double, kOwnParams> plain{};
    for (int i = 0; i < kOwnParams; ++i) plain[size_t(i)] = kDefaults[i];
    for (const auto& [id, v] : c.params) plain[size_t(id)] = v;
    const auto payload = labelledPayload(c.envelope, label, err);
    if (!payload) { result = fail(kUsage, c.name + ": " + err); break; }
    if (!setStateFrom(p.component, buildEnvelope(*payload, plain))) { result = fail(kLoadFailed, "setState refused the case's envelope"); break; }
    const json back = statePayload(stateText(p.component));
    if (!back.is_object() || back.value("label", "") != label || back.value("role", "") != c.envelope["role"].get<std::string>()) {
      result = fail(kLoadFailed, "getState does not show label " + label + " and the case's role");
      break;
    }
    if (o.mode == Options::SelfTest) {
      ++gChecks;   // the state check above
      for (const auto& [id, v] : c.params) {
        const double got = plainOf(p.controller, ParamID(id));
        if (std::fabs(got - v) > 1e-6) { result = fail(kCheckFailed, "parameter " + std::to_string(id) + " reads " + std::to_string(got)); break; }
        ++gChecks;
      }
      if (result != kOk) break;
    }
    result = runCase(o, p, c, label);
  }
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
    return run(o);
  }
}
