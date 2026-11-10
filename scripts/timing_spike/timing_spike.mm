// RackBridge M7 timing spike (docs/plans/2026-11-06-m7-module-chains.md, Task 9b; design section 13, Decision 59).
//
// Two CoreAudio devices, one plain IOProc each, both writing a 1 ms full-scale pulse at host times T_k = T_0 + k*P, each
// placed at the frame its own inOutputTime (sample time, host time, rate scalar) says T_k plays. The owner puts both
// jacks on one scope; analyse.py reads the scope's edge differences and this tool's log. Nothing from engine/ or bridge/.
//
// IOProc rules: no allocation, no lock, no Objective-C, no logging. Everything the IOProc touches is preallocated static
// storage; it talks to the main thread through a fixed single-producer single-consumer ring and a few atomics.
//
// The overrun experiment (--overrun-pct): device A's IOProc deliberately spins past its cycle on every n-th cycle (the one
// exception to the rules above: a busy-wait on mach_absolute_time, no sleep, no syscall), to see whether the next cycle's
// inNow is its scheduled start or the late wake (analyse.py overrun).
//
// This tool opens audio devices and changes their nominal rate and buffer size. It restores nothing: it prints what it
// changed. Run only as README.md says (Live quit).

#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

#include <mach/mach_time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "spike_math.h"

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// The ring: one record per IOProc cycle.

struct Record {
  double sampleTime;
  uint64_t hostTime;
  double rateScalar;     // the effective scalar used (1 when absent or unusable)
  int64_t startedFrame;  // the frame a pulse started at in this cycle (valid when startedK >= 0)
  uint32_t frames;       // buffer frames of the output buffer
  uint64_t nowHostTime;    // inNow's host time; 0 unless bit 2 of flags is set (never a value that looks real)
  uint64_t entryHostTime;  // mach_absolute_time() read first thing in the IOProc (always valid)
  uint32_t flags;        // bit 0: cycle valid, bit 1: the device's rate scalar was valid and used, bit 2: now_valid,
                         // bit 3: overrun (the IOProc spun past this cycle on purpose)
  uint32_t written;      // pulse frames written in this cycle (a straddling pulse writes in two cycles)
  uint32_t late;         // pulses whose frame was already past in this cycle: skipped, not played
  int32_t startedK;      // index of the pulse started in this cycle, -1 none
  int32_t activeK;       // index of the pulse whose frames were written in this cycle, -1 none
};

constexpr uint64_t kRingSize = 1u << 16;
static_assert((kRingSize & (kRingSize - 1)) == 0, "ring size is a power of two");
static_assert(std::atomic<uint64_t>::is_always_lock_free, "ring indices must be lock free");

struct Ring {
  Record slots[kRingSize];
  std::atomic<uint64_t> head{0};     // written by the IOProc
  std::atomic<uint64_t> tail{0};     // written by main
  std::atomic<uint64_t> dropped{0};  // records the IOProc could not push

  bool push(const Record& r) noexcept {
    const uint64_t h = head.load(std::memory_order_relaxed);
    if (h - tail.load(std::memory_order_acquire) >= kRingSize) {
      dropped.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    slots[h & (kRingSize - 1)] = r;
    head.store(h + 1, std::memory_order_release);
    return true;
  }
  bool pop(Record& r) noexcept {
    const uint64_t t = tail.load(std::memory_order_relaxed);
    if (t == head.load(std::memory_order_acquire)) return false;
    r = slots[t & (kRingSize - 1)];
    tail.store(t + 1, std::memory_order_release);
    return true;
  }
};

// ---------------------------------------------------------------------------------------------------------------------
// One device's state. The first block is written by main before the device starts and only read afterwards; the second
// block belongs to the IOProc; the counters are atomics main reads.

std::atomic<uint64_t> gT0{0};  // host ticks of T_0; 0 until main sets it (the IOProcs write zeros until then)
std::atomic<uint64_t> gOverrunFrom{0};  // host ticks the overrun experiment starts at (after its warm-up); 0: not yet
int gSides = 2;                         // devices in use: 2, or 1 (device A only, the overrun experiment without --b)

struct Side {
  char label = 'A';
  AudioObjectID device = kAudioObjectUnknown;
  AudioDeviceIOProcID procID = nullptr;
  bool procCreated = false;
  bool started = false;
  double rate = 0.0;
  uint32_t outChannel = 0;  // 0-based global output channel
  uint32_t pulseFrames = 0;
  bool noPulses = false;
  uint64_t periodTicks = 0;
  double ticksPerSecond = 0.0;
  uint64_t overrunEvery = 0;       // 0: no overrun experiment on this device
  uint64_t overrunSpinTicks = 0;   // (1 + p/100) x the nominal period, host ticks

  // IOProc-private.
  int64_t nextK = 0;
  int64_t activeStart = 0;
  int64_t activeEnd = 0;
  int32_t activeK = -1;
  uint64_t overrunCount = 0;  // eligible cycles since the warm-up

  std::atomic<uint64_t> cycles{0};
  std::atomic<uint64_t> overruns{0};
  std::atomic<uint64_t> invalidCycles{0};
  std::atomic<uint64_t> pulsesStarted{0};
  std::atomic<uint64_t> pulsesLate{0};
  std::atomic<uint64_t> pulsesStraddled{0};

  Ring ring;
};

Side gSide[2];

volatile sig_atomic_t gStop = 0;
extern "C" void onSigint(int) { gStop = 1; }

bool has(UInt32 flags, UInt32 bit) { return (flags & bit) != 0; }

OSStatus ioProc(AudioObjectID, const AudioTimeStamp* inNow, const AudioBufferList*, const AudioTimeStamp*, AudioBufferList* out,
                const AudioTimeStamp* outTime, void* client) {
  const uint64_t entry = mach_absolute_time();  // first thing: the IOProc's own wake, in the host clock of the stamps
  Side* s = static_cast<Side*>(client);
  Record rec{};
  rec.entryHostTime = entry;
  const bool nowValid = inNow != nullptr && has(inNow->mFlags, kAudioTimeStampHostTimeValid);
  rec.nowHostTime = nowValid ? inNow->mHostTime : 0;
  rec.startedK = -1;
  rec.activeK = -1;

  // Zeros everywhere first; find the output buffer and channel that carry the pulse.
  float* base = nullptr;
  uint32_t chans = 1, frames = 0;
  if (out != nullptr) {
    uint32_t g = 0;
    for (UInt32 i = 0; i < out->mNumberBuffers; ++i) {
      AudioBuffer& b = out->mBuffers[i];
      if (b.mData != nullptr && b.mDataByteSize > 0) std::memset(b.mData, 0, b.mDataByteSize);
      const uint32_t n = b.mNumberChannels > 0 ? b.mNumberChannels : 1;
      if (base == nullptr && b.mData != nullptr && s->outChannel >= g && s->outChannel < g + n) {
        base = static_cast<float*>(b.mData) + (s->outChannel - g);
        chans = n;
        frames = b.mDataByteSize / (n * uint32_t(sizeof(float)));
      }
      g += n;
    }
  }

  // The valid-timestamp rule of bridge/src/io_cycle.cpp: both flags set and a finite, sane sample time.
  const bool valid = outTime != nullptr && base != nullptr && has(outTime->mFlags, kAudioTimeStampSampleTimeValid) &&
                     has(outTime->mFlags, kAudioTimeStampHostTimeValid) && std::isfinite(outTime->mSampleTime) &&
                     std::fabs(outTime->mSampleTime) < 4.0e18;
  rec.frames = frames;
  if (!valid) {
    if (outTime != nullptr) {
      rec.sampleTime = std::isfinite(outTime->mSampleTime) ? outTime->mSampleTime : 0.0;
      rec.hostTime = outTime->mHostTime;
    }
    rec.rateScalar = 1.0;
    rec.flags = nowValid ? 4u : 0u;
    s->activeK = -1;  // an invalid cycle schedules nothing and drops a pulse in progress
    s->invalidCycles.fetch_add(1, std::memory_order_relaxed);
    s->ring.push(rec);
    s->cycles.fetch_add(1, std::memory_order_relaxed);
    return noErr;
  }

  const double scalar = spike::effectiveScalar(outTime->mFlags, outTime->mRateScalar);
  rec.sampleTime = outTime->mSampleTime;
  rec.hostTime = outTime->mHostTime;
  rec.rateScalar = scalar;
  rec.flags = 1u | (has(outTime->mFlags, kAudioTimeStampRateScalarValid) ? 2u : 0u) | (nowValid ? 4u : 0u);

  const int64_t S = int64_t(std::llround(outTime->mSampleTime));
  const int64_t E = S + int64_t(frames);

  // Start every pulse whose frame falls in this buffer; one pulse per buffer at most (main refuses a period too short).
  const uint64_t t0 = gT0.load(std::memory_order_acquire);
  if (t0 != 0 && !s->noPulses) {
    for (int guard = 0; guard < 64; ++guard) {
      const uint64_t Tk = t0 + uint64_t(s->nextK) * s->periodTicks;
      const int64_t f = int64_t(std::llround(
          spike::frameAtHost(outTime->mSampleTime, outTime->mHostTime, scalar, s->rate, s->ticksPerSecond, Tk)));
      if (f >= E) break;
      if (f < S) {  // already past: not playable, never shifted
        ++rec.late;
        s->pulsesLate.fetch_add(1, std::memory_order_relaxed);
        ++s->nextK;
        continue;
      }
      s->activeStart = f;
      s->activeEnd = f + int64_t(s->pulseFrames);
      s->activeK = int32_t(s->nextK);
      rec.startedK = int32_t(s->nextK);
      rec.startedFrame = f;
      s->pulsesStarted.fetch_add(1, std::memory_order_relaxed);
      ++s->nextK;
    }
  }

  // Write the part of the active pulse that lies in this buffer; the rest continues next cycle.
  if (s->activeK >= 0) {
    const int64_t lo = std::max(S, s->activeStart);
    const int64_t hi = std::min(E, s->activeEnd);
    if (hi > lo) {
      for (int64_t fr = lo; fr < hi; ++fr) base[(fr - S) * int64_t(chans)] = 1.0f;
      rec.written = uint32_t(hi - lo);
      rec.activeK = s->activeK;
    }
    if (s->activeEnd <= E) {
      s->activeK = -1;
    } else {
      s->pulsesStraddled.fetch_add(1, std::memory_order_relaxed);
    }
  }

  // The overrun experiment, after the normal work: on every n-th valid cycle with a valid inNow after the warm-up, spin until
  // inNow + (1 + p/100) x the period (capped at entry + that, see overrunDeadline). mach_absolute_time reads the commpage:
  // no syscall, no lock.
  if (s->overrunEvery != 0 && nowValid) {
    const uint64_t from = gOverrunFrom.load(std::memory_order_acquire);
    if (from != 0 && entry >= from && spike::isOverrunCycle(++s->overrunCount, s->overrunEvery)) {
      const uint64_t deadline = spike::overrunDeadline(inNow->mHostTime, entry, s->overrunSpinTicks);
      while (mach_absolute_time() < deadline) {
      }
      rec.flags |= 8u;
      s->overruns.fetch_add(1, std::memory_order_relaxed);
    }
  }

  s->ring.push(rec);
  s->cycles.fetch_add(1, std::memory_order_relaxed);
  return noErr;
}

// ---------------------------------------------------------------------------------------------------------------------
// Options.

struct Options {
  std::string a, b, log;
  long aOut = 0, bOut = 0, bufferA = 0, bufferB = 0;
  double rate = 0.0;
  double seconds = 60.0;
  double periodMs = 250.0;
  bool help = false;
  bool noPulses = false;
  double overrunPct = -1.0;  // < 0: off
  long overrunEvery = 400;
};

constexpr double kOverrunMaxPct = 300.0;
constexpr double kOverrunWarmupS = 5.0;

void usage(FILE* f) {
  std::fprintf(f,
               "usage: timing_spike --a NAME|UID --a-out N --b NAME|UID --b-out N --rate HZ --buffer-a FRAMES\n"
               "                    --buffer-b FRAMES --log PATH [--seconds S] [--period-ms P] [--no-pulses]\n"
               "                    [--overrun-pct P [--overrun-every N]]\n"
               "\n"
               "Plays a 1 ms full-scale pulse every P ms (default 250) on output channel N of each of two devices, each\n"
               "placed from that device's own output timestamps, and writes a per-cycle CSV log. Runs S seconds (default 60)\n"
               "after the first pulse time, or until Ctrl-C.\n"
               "\n"
               "  --a, --b            device: exact name, else a unique substring of one name, else a UID\n"
               "  --a-out, --b-out    output channel, 1-based\n"
               "  --rate HZ           nominal sample rate set on both devices (refused when it does not take)\n"
               "  --buffer-a/-b       buffer size in frames set on each device (refused when it does not take)\n"
               "  --log PATH          CSV log; refused when the file exists\n"
               "  --no-pulses         write zeros only (nothing scheduled, --period-ms ignored); the log still has every cycle's\n"
               "                      output stamps, inNow and the IOProc's own entry time (for analyse.py timeline)\n"
               "  --overrun-pct P     with --no-pulses only: device A's IOProc busy-waits, on every N-th cycle after a 5 s\n"
               "                      warm-up, until that cycle's inNow + (1 + P/100) x the buffer period (0 < P <= 300);\n"
               "                      the log's last column `overrun` marks those cycles (for analyse.py overrun). --b,\n"
               "                      --b-out and --buffer-b may then be left out (device A only)\n"
               "  --overrun-every N   the N of --overrun-pct (default 400, at least 4)\n"
               "\n"
               "It changes the devices' nominal rate and buffer size and restores nothing; it prints what it changed.\n"
               "Quit Live and every other audio app first. See scripts/timing_spike/README.md.\n"
               "--help touches no audio device.\n");
}

bool parseNumber(const char* s, double& out) {
  char* end = nullptr;
  errno = 0;
  const double v = std::strtod(s, &end);
  if (end == s || *end != '\0' || errno != 0 || !std::isfinite(v)) return false;
  out = v;
  return true;
}

bool parseInteger(const char* s, long& out) {
  double v = 0.0;
  if (!parseNumber(s, v) || v != std::floor(v) || std::fabs(v) > 1e9) return false;
  out = long(v);
  return true;
}

// Returns an error text, "" on success. Touches no CoreAudio.
std::string parseArgs(int argc, char** argv, Options& o) {
  bool haveA = false, haveB = false, haveAOut = false, haveBOut = false, haveRate = false, haveBufA = false,
       haveBufB = false, haveLog = false, haveEvery = false;
  for (int i = 1; i < argc; ++i) {
    const std::string k = argv[i];
    if (k == "--help" || k == "-h") {
      o.help = true;
      return "";
    }
    if (k == "--no-pulses") {
      o.noPulses = true;
      continue;
    }
    auto value = [&](const char*& v) {
      if (i + 1 >= argc) return false;
      v = argv[++i];
      return true;
    };
    const char* v = nullptr;
    if (k == "--a" || k == "--b" || k == "--log" || k == "--a-out" || k == "--b-out" || k == "--rate" ||
        k == "--buffer-a" || k == "--buffer-b" || k == "--seconds" || k == "--period-ms" || k == "--overrun-pct" ||
        k == "--overrun-every") {
      if (!value(v)) return k + " needs a value";
    } else {
      return "unknown option " + k;
    }
    if (k == "--a") { o.a = v; haveA = true; }
    else if (k == "--b") { o.b = v; haveB = true; }
    else if (k == "--log") { o.log = v; haveLog = true; }
    else if (k == "--a-out") { if (!parseInteger(v, o.aOut) || o.aOut < 1) return "--a-out must be an integer >= 1"; haveAOut = true; }
    else if (k == "--b-out") { if (!parseInteger(v, o.bOut) || o.bOut < 1) return "--b-out must be an integer >= 1"; haveBOut = true; }
    else if (k == "--buffer-a") { if (!parseInteger(v, o.bufferA) || o.bufferA < 1) return "--buffer-a must be an integer >= 1"; haveBufA = true; }
    else if (k == "--buffer-b") { if (!parseInteger(v, o.bufferB) || o.bufferB < 1) return "--buffer-b must be an integer >= 1"; haveBufB = true; }
    else if (k == "--rate") { if (!parseNumber(v, o.rate) || o.rate < 8000.0 || o.rate > 768000.0) return "--rate must be 8000..768000"; haveRate = true; }
    else if (k == "--seconds") { if (!parseNumber(v, o.seconds) || o.seconds <= 0.0) return "--seconds must be > 0"; }
    else if (k == "--period-ms") { if (!parseNumber(v, o.periodMs) || o.periodMs < 5.0) return "--period-ms must be >= 5"; }
    else if (k == "--overrun-pct") { if (!parseNumber(v, o.overrunPct) || o.overrunPct <= 0.0 || o.overrunPct > kOverrunMaxPct) return "--overrun-pct must be > 0 and <= 300"; }
    else if (k == "--overrun-every") { if (!parseInteger(v, o.overrunEvery) || o.overrunEvery < 4) return "--overrun-every must be an integer >= 4"; haveEvery = true; }
  }
  const bool overrun = o.overrunPct > 0.0;
  if (haveEvery && !overrun) return "--overrun-every needs --overrun-pct";
  if (overrun && !o.noPulses) return "--overrun-pct needs --no-pulses";
  if (!haveA) return "--a is required";
  if (!haveAOut) return "--a-out is required";
  // Device A alone is allowed for the overrun experiment only; then --b-out and --buffer-b go with --b.
  if (!haveB && !(overrun && !haveBOut && !haveBufB)) return overrun ? "--b-out and --buffer-b need --b" : "--b is required";
  if (!haveB) {
    if (!haveRate) return "--rate is required";
    if (!haveBufA) return "--buffer-a is required";
    if (!haveLog) return "--log is required";
    return "";
  }
  if (!haveBOut) return "--b-out is required";
  if (!haveRate) return "--rate is required";
  if (!haveBufA) return "--buffer-a is required";
  if (!haveBufB) return "--buffer-b is required";
  if (!haveLog) return "--log is required";
  return "";
}

// ---------------------------------------------------------------------------------------------------------------------
// CoreAudio property helpers (main thread only).

AudioObjectPropertyAddress addr(AudioObjectPropertySelector sel, AudioObjectPropertyScope scope) {
  return AudioObjectPropertyAddress{sel, scope, kAudioObjectPropertyElementMain};
}

template <typename T>
bool getValue(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, T& out) {
  AudioObjectPropertyAddress a = addr(sel, scope);
  UInt32 size = sizeof(T);
  return AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, &out) == noErr && size == sizeof(T);
}

bool getBytes(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, std::vector<uint8_t>& out) {
  AudioObjectPropertyAddress a = addr(sel, scope);
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(obj, &a, 0, nullptr, &size) != noErr) return false;
  out.assign(size, 0);
  if (size == 0) return true;
  if (AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, out.data()) != noErr) return false;
  out.resize(size);
  return true;
}

std::string getString(AudioObjectID obj, AudioObjectPropertySelector sel) {
  AudioObjectPropertyAddress a = addr(sel, kAudioObjectPropertyScopeGlobal);
  CFStringRef cf = nullptr;
  UInt32 size = sizeof(cf);
  if (AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, &cf) != noErr || cf == nullptr) return "";
  char buf[512];
  const bool ok = CFStringGetCString(cf, buf, sizeof buf, kCFStringEncodingUTF8);
  CFRelease(cf);
  return ok ? std::string(buf) : std::string();
}

struct DevInfo {
  AudioObjectID id;
  std::string name, uid;
};

std::vector<DevInfo> allDevices() {
  std::vector<uint8_t> raw;
  std::vector<DevInfo> out;
  if (!getBytes(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, raw)) return out;
  const size_t n = raw.size() / sizeof(AudioObjectID);
  const AudioObjectID* ids = reinterpret_cast<const AudioObjectID*>(raw.data());
  for (size_t i = 0; i < n; ++i) {
    out.push_back({ids[i], getString(ids[i], kAudioObjectPropertyName), getString(ids[i], kAudioDevicePropertyDeviceUID)});
  }
  return out;
}

// Exact name, else a unique substring of a name, else a UID.
std::string resolveDevice(const std::string& q, const std::vector<DevInfo>& all, DevInfo& out) {
  std::vector<const DevInfo*> hits;
  for (const auto& d : all) if (d.name == q) hits.push_back(&d);
  if (hits.size() == 1) { out = *hits[0]; return ""; }
  if (hits.size() > 1) return "'" + q + "' is the exact name of " + std::to_string(hits.size()) + " devices; use a UID";
  for (const auto& d : all) if (!q.empty() && d.name.find(q) != std::string::npos) hits.push_back(&d);
  if (hits.size() == 1) { out = *hits[0]; return ""; }
  if (hits.size() > 1) {
    std::string m = "'" + q + "' matches several devices:";
    for (const auto* d : hits) m += " '" + d->name + "'";
    return m + "; use the exact name or a UID";
  }
  for (const auto& d : all) if (d.uid == q) { out = d; return ""; }
  std::string m = "no device matches '" + q + "'. Devices:";
  for (const auto& d : all) m += "\n  '" + d.name + "'  uid " + d.uid;
  return m;
}

struct Facts {
  std::string name, uid;
  double rate = 0.0;
  uint32_t buffer = 0, safety = 0, latency = 0, streamLatency = 0, channels = 0;
  bool hasSafety = false;
};

uint32_t outputChannels(AudioObjectID dev) {
  std::vector<uint8_t> raw;
  if (!getBytes(dev, kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput, raw) || raw.size() < sizeof(UInt32)) return 0;
  const AudioBufferList* l = reinterpret_cast<const AudioBufferList*>(raw.data());
  uint32_t n = 0;
  for (UInt32 i = 0; i < l->mNumberBuffers; ++i) n += l->mBuffers[i].mNumberChannels;
  return n;
}

// What the callback assumes about one device's output: the channel count, the output streams and the stream carrying the
// pulse channel, with its format. Read after the rate is set (a rate change can change all of it) and again after the start.
struct Layout {
  uint32_t channels = 0;
  std::vector<AudioObjectID> streams;
  AudioObjectID stream = kAudioObjectUnknown;  // the stream carrying the pulse channel
  UInt32 startChannel = 0, channelsPerFrame = 0;
  AudioStreamBasicDescription fmt{};
};

bool sameLayout(const Layout& a, const Layout& b) {
  return a.channels == b.channels && a.streams == b.streams && a.stream == b.stream && a.startChannel == b.startChannel &&
         a.channelsPerFrame == b.channelsPerFrame && a.fmt.mSampleRate == b.fmt.mSampleRate && a.fmt.mFormatID == b.fmt.mFormatID &&
         a.fmt.mFormatFlags == b.fmt.mFormatFlags && a.fmt.mBitsPerChannel == b.fmt.mBitsPerChannel &&
         a.fmt.mChannelsPerFrame == b.fmt.mChannelsPerFrame;
}

// Reads and validates the output layout for 1-based channel `ch`. Returns an error text, "" on success. Refuses anything
// but 32-bit float linear PCM on the pulse channel's stream.
std::string inspectLayout(AudioObjectID dev, uint32_t ch, Layout& out) {
  out = Layout{};
  out.channels = outputChannels(dev);
  if (ch > out.channels) return "has " + std::to_string(out.channels) + " output channels; asked for " + std::to_string(ch);
  std::vector<uint8_t> raw;
  if (!getBytes(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, raw)) return "cannot read the output streams";
  const size_t n = raw.size() / sizeof(AudioObjectID);
  const AudioObjectID* ids = reinterpret_cast<const AudioObjectID*>(raw.data());
  for (size_t i = 0; i < n; ++i) out.streams.push_back(ids[i]);
  for (size_t i = 0; i < n; ++i) {
    UInt32 start = 0;
    AudioStreamBasicDescription fmt{};
    if (!getValue(ids[i], kAudioStreamPropertyStartingChannel, kAudioObjectPropertyScopeGlobal, start)) continue;
    if (!getValue(ids[i], kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, fmt)) continue;
    if (ch >= start && ch < start + fmt.mChannelsPerFrame) {
      const bool f32 = fmt.mFormatID == kAudioFormatLinearPCM && (fmt.mFormatFlags & kAudioFormatFlagIsFloat) != 0 &&
                       fmt.mBitsPerChannel == 32 && (fmt.mFormatFlags & kAudioFormatFlagIsBigEndian) == 0;
      if (!f32) return "output channel " + std::to_string(ch) + "'s stream is not 32-bit float linear PCM";
      out.stream = ids[i];
      out.startChannel = start;
      out.channelsPerFrame = fmt.mChannelsPerFrame;
      out.fmt = fmt;
      return "";
    }
  }
  return "no output stream carries channel " + std::to_string(ch);
}

bool waitRate(AudioObjectID dev, double want) {
  for (int i = 0; i < 60; ++i) {
    Float64 got = 0;
    if (getValue(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, got) && std::fabs(got - want) < 0.5) return true;
    usleep(50000);
  }
  return false;
}

bool waitBuffer(AudioObjectID dev, uint32_t want) {
  for (int i = 0; i < 60; ++i) {
    UInt32 got = 0;
    if (getValue(dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, got) && got == want) return true;
    usleep(50000);
  }
  return false;
}

// Sets rate and buffer, verifies they took, prints what changed. Returns an error text, "" on success.
std::string configure(const char* label, const DevInfo& d, double rate, uint32_t buffer) {
  Float64 oldRate = 0;
  UInt32 oldBuf = 0;
  getValue(d.id, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, oldRate);
  getValue(d.id, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, oldBuf);
  if (std::fabs(oldRate - rate) >= 0.5) {
    AudioObjectPropertyAddress a = addr(kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal);
    Float64 v = rate;
    const OSStatus st = AudioObjectSetPropertyData(d.id, &a, 0, nullptr, sizeof v, &v);
    if (st != noErr || !waitRate(d.id, rate)) return std::string(label) + ": the nominal rate did not take (asked " + std::to_string(rate) + " Hz)";
    std::printf("changed %s '%s': rate %.0f -> %.0f Hz\n", label, d.name.c_str(), oldRate, rate);
  } else {
    std::printf("%s '%s': rate %.0f Hz (already set)\n", label, d.name.c_str(), oldRate);
  }
  if (oldBuf != buffer) {
    AudioObjectPropertyAddress a = addr(kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal);
    UInt32 v = buffer;
    const OSStatus st = AudioObjectSetPropertyData(d.id, &a, 0, nullptr, sizeof v, &v);
    if (st != noErr || !waitBuffer(d.id, buffer)) return std::string(label) + ": the buffer size did not take (asked " + std::to_string(buffer) + " frames)";
    std::printf("changed %s '%s': buffer %u -> %u frames\n", label, d.name.c_str(), oldBuf, buffer);
  } else {
    std::printf("%s '%s': buffer %u frames (already set)\n", label, d.name.c_str(), oldBuf);
  }
  return "";
}

bool settingsHold(const DevInfo& d, double rate, uint32_t buffer) {
  Float64 r = 0;
  UInt32 b = 0;
  return getValue(d.id, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, r) && std::fabs(r - rate) < 0.5 &&
         getValue(d.id, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, b) && b == buffer;
}

// Reads the facts the analysis needs. Rate, buffer, device latency and the stream's latency must read successfully: a failed
// read is an error, never a logged zero. The safety offset is informational and logged as "unavailable" when it cannot be read.
std::string readFacts(const DevInfo& d, const Layout& layout, Facts& f) {
  f = Facts{};
  f.name = d.name;
  f.uid = d.uid;
  Float64 r = 0;
  if (!getValue(d.id, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, r)) return "cannot read the nominal rate";
  f.rate = r;
  if (!getValue(d.id, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, f.buffer)) return "cannot read the buffer size";
  if (!getValue(d.id, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput, f.latency)) return "cannot read the device's output latency";
  if (layout.stream == kAudioObjectUnknown ||
      !getValue(layout.stream, kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, f.streamLatency)) {
    return "cannot read the output stream's latency";
  }
  f.hasSafety = getValue(d.id, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput, f.safety);
  f.channels = layout.channels;
  return "";
}

// ---------------------------------------------------------------------------------------------------------------------
// Log.

FILE* gLog = nullptr;

// A double with enough digits to read back the same value.
std::string num17(double v) {
  char b[40];
  std::snprintf(b, sizeof b, "%.17g", v);
  return b;
}

void logFact(char label, const char* key, const std::string& value) {
  std::string v = value;
  std::replace(v.begin(), v.end(), '\n', ' ');
  std::fprintf(gLog, "# fact,%c,%s,%s\n", label, key, v.c_str());
}

void logFacts(char label, const Facts& f, long outChannel) {
  logFact(label, "name", f.name);
  logFact(label, "uid", f.uid);
  logFact(label, "out_channel", std::to_string(outChannel));
  logFact(label, "rate", num17(f.rate));
  logFact(label, "buffer", std::to_string(f.buffer));
  logFact(label, "safety_offset", f.hasSafety ? std::to_string(f.safety) : std::string("unavailable"));
  logFact(label, "latency", std::to_string(f.latency));
  logFact(label, "stream_latency", std::to_string(f.streamLatency));
}

uint64_t drain(Side& s, uint64_t& rows) {
  Record r;
  uint64_t n = 0;
  while (s.ring.pop(r)) {
    std::fprintf(gLog, "%c,%llu,%u,%.17g,%llu,%.17g,%u,%u,%d,%lld,%d,%u,%u,%u,%llu,%llu,%u\n", s.label, (unsigned long long)rows, r.flags & 1u, r.sampleTime,
                 (unsigned long long)r.hostTime, r.rateScalar, (r.flags >> 1) & 1u, r.frames, r.startedK, (long long)r.startedFrame, r.activeK,
                 r.written, r.late, (r.flags >> 2) & 1u, (unsigned long long)r.nowHostTime, (unsigned long long)r.entryHostTime,
                 (r.flags >> 3) & 1u);
    ++rows;
    ++n;
  }
  return n;
}

void drainBoth(uint64_t rows[2]) {
  for (int i = 0; i < gSides; ++i) drain(gSide[i], rows[i]);
}

void stopAll() {
  for (auto& s : gSide) {
    if (s.started) AudioDeviceStop(s.device, s.procID);
    s.started = false;
  }
  for (auto& s : gSide) {
    if (s.procCreated) AudioDeviceDestroyIOProcID(s.device, s.procID);
    s.procCreated = false;
  }
}

int fail(const std::string& msg) {
  std::fprintf(stderr, "timing_spike: %s\n", msg.c_str());
  return 1;
}

int run(int argc, char** argv) {
  Options o;
  const std::string perr = parseArgs(argc, argv, o);
  if (!perr.empty()) {
    std::fprintf(stderr, "timing_spike: %s\n\n", perr.c_str());
    usage(stderr);
    return 2;
  }
  if (o.help) {
    usage(stdout);
    return 0;
  }

  // From here on CoreAudio is touched.
  const std::vector<DevInfo> devices = allDevices();
  gSides = o.b.empty() ? 1 : 2;
  const int n = gSides;
  DevInfo da{}, db{};
  std::string e = resolveDevice(o.a, devices, da);
  if (!e.empty()) return fail("--a: " + e);
  if (n == 2) {
    e = resolveDevice(o.b, devices, db);
    if (!e.empty()) return fail("--b: " + e);
    if (da.id == db.id) return fail("--a and --b are the same device; the spike compares two devices' timelines");
  }

  const DevInfo* devs[2] = {&da, &db};
  const long outs[2] = {o.aOut, o.bOut};
  const long bufs[2] = {o.bufferA, o.bufferB};
  if (access(o.log.c_str(), F_OK) == 0) return fail("the log " + o.log + " exists; refusing to overwrite it");

  // A pulse and a buffer must fit inside the period, so one cycle never starts two pulses.
  for (int i = 0; i < 2 && !o.noPulses; ++i) {
    const double periodFrames = o.periodMs * 1e-3 * o.rate;
    if (periodFrames <= double(bufs[i]) + std::ceil(o.rate * 1e-3) + 1.0) return fail("--period-ms is shorter than one buffer plus the pulse; raise it");
  }

  if (n == 2) {
    std::printf("opening A '%s' (uid %s) out %ld, B '%s' (uid %s) out %ld\n", da.name.c_str(), da.uid.c_str(), o.aOut, db.name.c_str(), db.uid.c_str(), o.bOut);
  } else {
    std::printf("opening A '%s' (uid %s) out %ld; no B (device A only)\n", da.name.c_str(), da.uid.c_str(), o.aOut);
  }
  for (int i = 0; i < n; ++i) {
    e = configure(i == 0 ? "A" : "B", *devs[i], o.rate, uint32_t(bufs[i]));
    if (!e.empty()) return fail(e + "; refusing to run (nothing is restored)");
  }
  std::printf("rate and buffer stay as set; nothing is restored\n");
  if (o.noPulses) std::printf("--no-pulses: every buffer is zeros; --period-ms is ignored\n");
  if (o.overrunPct > 0.0) {
    std::printf("--overrun-pct %g: A's IOProc spins to inNow + %g x the period on every %ld-th cycle after a %g s warm-up\n", o.overrunPct,
                1.0 + o.overrunPct / 100.0, o.overrunEvery, kOverrunWarmupS);
  }

  // The rate change can change channel availability, streams and formats: read and validate the layout only now.
  Layout layouts[2];
  for (int i = 0; i < n; ++i) {
    e = inspectLayout(devs[i]->id, uint32_t(outs[i]), layouts[i]);
    if (!e.empty()) return fail(std::string(1, i == 0 ? 'A' : 'B') + " '" + devs[i]->name + "': " + e + " (after setting the rate)");
  }

  gLog = std::fopen(o.log.c_str(), "wx");
  if (gLog == nullptr) return fail("cannot create the log " + o.log + " (it must not exist): " + std::strerror(errno));

  const double ticksPerSecond = AudioGetHostClockFrequency();
  const uint64_t periodTicks = uint64_t(std::llround(o.periodMs * 1e-3 * ticksPerSecond));
  const uint32_t pulseFrames = uint32_t(std::max<long>(1, std::lround(o.rate * 1e-3)));
  for (int i = 0; i < n; ++i) {
    Side& s = gSide[i];
    s.label = i == 0 ? 'A' : 'B';
    s.device = devs[i]->id;
    s.rate = o.rate;
    s.outChannel = uint32_t(outs[i] - 1);
    s.pulseFrames = pulseFrames;
    s.noPulses = o.noPulses;
    s.periodTicks = periodTicks;
    s.ticksPerSecond = ticksPerSecond;
  }
  if (o.overrunPct > 0.0) {
    gSide[0].overrunEvery = uint64_t(o.overrunEvery);
    gSide[0].overrunSpinTicks = spike::overrunSpinTicks(o.overrunPct, double(bufs[0]), o.rate, ticksPerSecond);
  }

  struct sigaction sa;
  std::memset(&sa, 0, sizeof sa);
  sa.sa_handler = onSigint;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  uint64_t rows[2] = {0, 0};
  int code = 0;
  for (int i = 0; i < n && code == 0; ++i) {
    const OSStatus st = AudioDeviceCreateIOProcID(gSide[i].device, ioProc, &gSide[i], &gSide[i].procID);
    if (st != noErr) { code = fail(std::string("cannot create the IOProc on ") + gSide[i].label + " (" + std::to_string(st) + ")"); break; }
    gSide[i].procCreated = true;
  }
  for (int i = 0; i < n && code == 0; ++i) {
    const OSStatus st = AudioDeviceStart(gSide[i].device, gSide[i].procID);
    if (st != noErr) { code = fail(std::string("cannot start ") + gSide[i].label + " (" + std::to_string(st) + ")"); break; }
    gSide[i].started = true;
  }

  // Both must be running before T_0 is chosen.
  if (code == 0) {
    auto waiting = [&] { return gSide[0].cycles.load() == 0 || (n == 2 && gSide[1].cycles.load() == 0); };
    for (int i = 0; i < 100 && gStop == 0 && waiting(); ++i) usleep(50000);
    if (waiting()) {
      code = gStop != 0 ? 130 : fail("a device did not deliver a cycle within 5 s");
    }
  }
  if (code == 0 && !(settingsHold(*devs[0], o.rate, uint32_t(bufs[0])) && (n == 1 || settingsHold(*devs[1], o.rate, uint32_t(bufs[1]))))) {
    code = fail("a device's rate or buffer changed after the start (another app?); refusing to run");
  }

  // After the start nothing the callback assumes may have changed: layout, streams and format, rate, buffer.
  Facts facts[2];
  for (int i = 0; i < n && code == 0; ++i) {
    Layout now;
    e = inspectLayout(devs[i]->id, uint32_t(outs[i]), now);
    if (!e.empty()) code = fail(std::string(1, gSide[i].label) + ": after the start, " + e);
    else if (!sameLayout(now, layouts[i])) code = fail(std::string(1, gSide[i].label) + ": the output layout changed after the start (another app?); refusing to run");
    else {
      e = readFacts(*devs[i], now, facts[i]);
      if (!e.empty()) code = fail(std::string(1, gSide[i].label) + " '" + devs[i]->name + "': " + e + "; refusing to run");
    }
  }

  uint64_t endHost = 0;
  bool ranFull = false;  // the run lasted --seconds (not Ctrl-C, not an error)
  if (code == 0) {
    if (o.overrunPct > 0.0) {
      logFact('A', "overrun_pct", num17(o.overrunPct));
      logFact('A', "overrun_every", std::to_string(o.overrunEvery));
      logFact('A', "overrun_warmup_s", num17(kOverrunWarmupS));
      logFact('A', "overrun_spin_ticks", std::to_string(gSide[0].overrunSpinTicks));
    }
    for (int i = 0; i < n; ++i) {
      const Facts& f = facts[i];
      logFacts(gSide[i].label, f, outs[i]);
      if (f.hasSafety) {
        std::printf("%c: rate %.0f buffer %u safety offset %u latency %u stream latency %u (frames)\n", gSide[i].label, f.rate, f.buffer, f.safety, f.latency, f.streamLatency);
      } else {
        std::printf("%c: rate %.0f buffer %u safety offset unavailable latency %u stream latency %u (frames)\n", gSide[i].label, f.rate, f.buffer, f.latency, f.streamLatency);
      }
    }
    const uint64_t t0 = AudioGetCurrentHostTime() + uint64_t(ticksPerSecond);
    endHost = t0 + uint64_t(o.seconds * ticksPerSecond);
    if (o.noPulses) {
      // Nothing is scheduled or written: no T_0, no period; the run's seconds count from the same instant.
      std::fprintf(gLog, "# run,ticks_per_second,%s\n# run,rate,%s\n# run,seconds,%s\n# run,pulses,0\n", num17(ticksPerSecond).c_str(),
                   num17(o.rate).c_str(), num17(o.seconds).c_str());
    } else {
      std::fprintf(gLog, "# run,ticks_per_second,%s\n# run,t0_host,%llu\n# run,period_ticks,%llu\n# run,period_ms,%s\n# run,pulse_frames,%u\n# run,rate,%s\n# run,seconds,%s\n",
                   num17(ticksPerSecond).c_str(), (unsigned long long)t0, (unsigned long long)periodTicks, num17(o.periodMs).c_str(), pulseFrames,
                   num17(o.rate).c_str(), num17(o.seconds).c_str());
    }
    std::fprintf(gLog, "device,cycle,valid,sample_time,host_time,rate_scalar,scalar_valid,frames,started_k,started_frame,active_k,written,late,"
                       "now_valid,now_host_time,entry_host_time,overrun\n");
    if (o.noPulses) {
      std::printf("--no-pulses: zeros only; running %g s (Ctrl-C stops early)\n", o.seconds);
    } else {
      gT0.store(t0, std::memory_order_release);
      std::printf("T0 in 1 s; running %g s (Ctrl-C stops early)\n", o.seconds);
    }

    // The overrun experiment's warm-up: 5 s after the run's start instant.
    if (o.overrunPct > 0.0) gOverrunFrom.store(t0 + uint64_t(kOverrunWarmupS * ticksPerSecond), std::memory_order_release);

    uint64_t lastReport = AudioGetCurrentHostTime();
    while (gStop == 0 && AudioGetCurrentHostTime() < endHost) {
      drainBoth(rows);
      usleep(10000);
      if (AudioGetCurrentHostTime() - lastReport > uint64_t(5.0 * ticksPerSecond)) {
        lastReport = AudioGetCurrentHostTime();
        std::printf("  pulses A %llu B %llu, cycles A %llu B %llu, overruns A %llu\n", (unsigned long long)gSide[0].pulsesStarted.load(),
                    (unsigned long long)gSide[1].pulsesStarted.load(), (unsigned long long)gSide[0].cycles.load(),
                    (unsigned long long)gSide[1].cycles.load(), (unsigned long long)gSide[0].overruns.load());
        std::fflush(stdout);
      }
    }
    if (gStop != 0) code = 130;
    else ranFull = true;
  }

  // Stop both devices, drain what is left, close the log.
  stopAll();
  drainBoth(rows);
  if (gLog != nullptr) {
    // The completion summary analyse.py requires: the IOProc's own counters against the rows written.
    for (int i = 0; i < n; ++i) {
      const Side& s = gSide[i];
      std::fprintf(gLog, "# summary,%c,cycles,%llu\n# summary,%c,rows,%llu\n# summary,%c,dropped,%llu\n# summary,%c,invalid_cycles,%llu\n"
                         "# summary,%c,pulses_started,%llu\n# summary,%c,pulses_late,%llu\n# summary,%c,pulses_straddled,%llu\n",
                   s.label, (unsigned long long)s.cycles.load(), s.label, (unsigned long long)rows[i], s.label, (unsigned long long)s.ring.dropped.load(),
                   s.label, (unsigned long long)s.invalidCycles.load(), s.label, (unsigned long long)s.pulsesStarted.load(), s.label,
                   (unsigned long long)s.pulsesLate.load(), s.label, (unsigned long long)s.pulsesStraddled.load());
    }
    if (o.overrunPct > 0.0) std::fprintf(gLog, "# summary,A,overruns,%llu\n", (unsigned long long)gSide[0].overruns.load());
    std::fprintf(gLog, "# summary,complete,1\n");
    // The footer analyse.py timeline requires: records written and dropped per device, complete only after --seconds.
    for (int i = 0; i < n; ++i) {
      std::fprintf(gLog, "# end,%c,records,%llu,dropped,%llu\n", gSide[i].label, (unsigned long long)rows[i], (unsigned long long)gSide[i].ring.dropped.load());
    }
    std::fprintf(gLog, "# end,complete,%d\n", ranFull && code == 0 ? 1 : 0);
    if (std::fclose(gLog) != 0) std::fprintf(stderr, "timing_spike: closing the log failed: %s\n", std::strerror(errno));
    gLog = nullptr;
  }
  for (int i = 0; i < n; ++i) {
    const Side& s = gSide[i];
    std::printf("%c: %llu cycles (%llu invalid), %llu pulses started (%llu late, %llu straddled), %llu records dropped\n", s.label,
                (unsigned long long)s.cycles.load(), (unsigned long long)s.invalidCycles.load(), (unsigned long long)s.pulsesStarted.load(),
                (unsigned long long)s.pulsesLate.load(), (unsigned long long)s.pulsesStraddled.load(), (unsigned long long)s.ring.dropped.load());
  }
  if (o.overrunPct > 0.0) std::printf("A: %llu overrun cycles\n", (unsigned long long)gSide[0].overruns.load());
  std::printf("log: %s. Rate and buffer remain as set.\n", o.log.c_str());
  return code;
}

}  // namespace

int main(int argc, char** argv) {
  @autoreleasepool {
    return run(argc, argv);
  }
}
