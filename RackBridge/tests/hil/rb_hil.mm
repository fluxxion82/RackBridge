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
#include <pwd.h>
#include <unistd.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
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

  const std::string label = "hil-" + std::to_string(::getpid());
  Plugin p;
  std::string err;
  if (!loadPlugin(o.bundle.c_str(), p, err)) return fail(kLoadFailed, err);
  int result = kOk;
  do {
    SpeakerArrangement stereo = SpeakerArr::kStereo;
    if (p.processor->setBusArrangements(nullptr, 0, &stereo, 1) != kResultOk ||
        p.component->activateBus(kAudio, kOutput, 0, true) != kResultOk) {
      result = fail(kLoadFailed, "bus setup failed");
      break;
    }
    const CaseLite& c = cases.front();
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
  } while (false);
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
