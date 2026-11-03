#pragma once

// RackBridge Input's pure parts (M4 design §6): where config.json is, the device the trims belong to, the trim an
// ES-8 input gets, one block of audio to volts / 10 with the facts that say whether the signal fits the trim, and the
// editor's texts. RackBridgeInput.cpp (iPlug2: main for the config, render for the block) calls them;
// tests/input_effect_test.cpp tests them with plain clang++ (tests/run_input_effect.sh, part of check.sh --plugin).
// Header-only; no iPlug2, CoreAudio or bridge: the effect never opens a device and never talks to the bridge.

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "rackbridge/config.h"
#include "rackbridge/input_trim.h"

namespace rackbridge::input {

inline constexpr double kClipFraction = 0.999;      // a raw sample at full scale (the bridge's kTrimClipFraction)
inline constexpr double kRangeVolts = 10.5;         // beyond what an ES-8 input can carry: gain before this effect
inline constexpr double kChannelTolerance = 0.002;  // full-scale fractions (20 mV raw) the two channels may differ by

// config.json as the bridge's ConfigStore finds it, read only: $RACKBRIDGE_CONFIG_DIR when set and not empty (tests),
// else <home>/Library/Application Support/RackBridge. "" without either.
inline std::string configPath(const char* configDirEnv, const char* home)
{
  if (configDirEnv && *configDirEnv)
    return std::string(configDirEnv) + "/config.json";
  if (home && *home)
    return std::string(home) + "/Library/Application Support/RackBridge/config.json";
  return {};
}

inline std::string lowered(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

// The bridge's device rule (coreaudio_client.mm findDevice): an exact name (case-insensitive) first, else the first
// name containing it. The index into `names`, or -1.
inline int matchDevice(const std::vector<std::string>& names, const std::string& configured)
{
  const std::string want = lowered(configured);
  for (size_t i = 0; i < names.size(); ++i)
    if (lowered(names[i]) == want)
      return int(i);
  for (size_t i = 0; i < names.size(); ++i)
    if (lowered(names[i]).find(want) != std::string::npos)
      return int(i);
  return -1;
}

// The trim ES-8 input `input` (1..4) gets.
struct Pick
{
  bool trimmed{false};
  double gain{kUntrimmedGain};   // volts per unit sample: untrimmed reads 10 V per full scale
  double offset{0.0};
  std::string reference;         // "es8.out2"
  std::string date;
  bool otherDevice{false};       // the trim was stored for another device UID than the configured one's
};

// The configured device's trim (deviceUid, when the effect could resolve it) first; else, when exactly one trim is
// stored for that input (the studio has one interface), that one, marked otherDevice when a UID was known and differs;
// else untrimmed.
inline Pick pickTrim(const StudioConfig& c, int input, const std::string& deviceUid)
{
  Pick p;
  const InputTrim* t = deviceUid.empty() ? nullptr : findInputTrim(c, deviceUid, input);
  if (!t)
  {
    const InputTrim* only = nullptr;
    int n = 0;
    for (const InputTrim& e : c.inputTrims)
      if (e.input == input)
      {
        only = &e;
        ++n;
      }
    if (n == 1)
    {
      t = only;
      p.otherDevice = !deviceUid.empty();
    }
  }
  if (!t)
    return p;
  p.trimmed = true;
  p.gain = t->gain;
  p.offset = t->offset;
  p.reference = t->reference;
  p.date = t->date;
  return p;
}

// Main. The configured device's identity and the trim each ES-8 input gets. The UID is resolved again at every poll,
// not only when config.json changes (M4 review): two interfaces with one name swapped, or the device appearing after
// the effect loaded, pick that device's trims. `lookup(name)` returns the UID of the output device the bridge would
// open for `name` ("" when none): RackBridgeInput.cpp passes its CoreAudio property read, the test a fake.
struct TrimChoice
{
  StudioConfig config;          // the last config.json read; no inputTrims (none read): every input raw
  std::string deviceUid;        // the last UID resolved
  std::array<Pick, 4> picks{};  // ES-8 in 1..4

  // True when the picks were computed again (the UID or the config changed): the caller publishes them to render.
  template <class Lookup>
  bool refresh(Lookup&& lookup, bool configChanged)
  {
    std::string uid = lookup(config.deviceName);
    if (!configChanged && uid == deviceUid)
      return false;
    deviceUid = std::move(uid);
    for (int i = 0; i < 4; ++i)
      picks[size_t(i)] = pickTrim(config, i + 1, deviceUid);
    return true;
  }
};

// One input's gain and offset, published together (main -> render): both floats in one 64-bit word, as the bridge's
// IoCore packs its input trims, so one store publishes a pair and one load reads one, and a block never applies one
// trim's gain with another's offset (a config refresh between two loads would step the volts). Float precision is the
// bridge's own (a relative 6e-8: under 1 uV at 10 V). A gain or offset that is not finite stores the untrimmed pair.
class TrimCell
{
public:
  TrimCell() { store(kUntrimmedGain, 0.0); }
  void store(double gain, double offset)   // main
  {
    if (!std::isfinite(gain) || !std::isfinite(offset))
    {
      gain = kUntrimmedGain;
      offset = 0.0;
    }
    word_.store(pack(float(gain), float(offset)), std::memory_order_release);
  }
  void load(double& gain, double& offset) const   // render: lock-free, no allocation
  {
    const uint64_t w = word_.load(std::memory_order_acquire);
    const uint32_t g = uint32_t(w >> 32), o = uint32_t(w);
    float fg = 0.f, fo = 0.f;
    std::memcpy(&fg, &g, sizeof fg);
    std::memcpy(&fo, &o, sizeof fo);
    gain = double(fg);
    offset = double(fo);
  }

private:
  static uint64_t pack(float gain, float offset)
  {
    uint32_t g = 0, o = 0;
    std::memcpy(&g, &gain, sizeof g);
    std::memcpy(&o, &offset, sizeof o);
    return (uint64_t(g) << 32) | o;
  }
  std::atomic<uint64_t> word_{0};
  static_assert(std::atomic<uint64_t>::is_always_lock_free, "the render thread's load must not lock");
};

// What one block said about the signal (render thread: no allocation).
struct BlockFacts
{
  double peakVolts{0.0};         // the largest |V|
  double sumVolts{0.0};
  uint32_t frames{0};
  bool clipped{false};           // a raw sample at full scale
  bool channelsDiffer{false};    // two inputs that are not one mono input twice
  bool outOfRange{false};        // trimmed volts beyond kRangeVolts
};

// Render thread. V = gain x in0 + offset; every output channel gets V / 10 (so +1 V = 0.1). in1 (null for a mono
// track) is only compared with in0. Both inputs of a frame are read before any output of it is written: a host may
// process in place (outs[0] == in0, outs[1] == in1). Accumulates into `f`.
inline void processBlock(const double* in0, const double* in1, double* const* outs, int nOuts, int frames, double gain,
                         double offset, BlockFacts& f)
{
  for (int s = 0; s < frames; ++s)
  {
    const double x = in0 ? in0[s] : 0.0;
    const double x1 = in1 ? in1[s] : x;   // before the writes below: in1 may be an output buffer
    const double v = gain * x + offset;
    const double y = v / 10.0;
    for (int c = 0; c < nOuts; ++c)
      outs[c][s] = y;
    const double a = std::fabs(v);
    if (a > f.peakVolts)
      f.peakVolts = a;
    f.sumVolts += v;
    if (std::fabs(x) >= kClipFraction)
      f.clipped = true;
    if (a > kRangeVolts)
      f.outOfRange = true;
    if (std::fabs(x1 - x) > kChannelTolerance)
      f.channelsDiffer = true;
  }
  f.frames += uint32_t(std::max(frames, 0));
}

// Design §6: "warns when the signal does not fit the chosen trim (a stereo pair, gain upstream)". "" when it fits.
inline std::string warningText(const BlockFacts& f)
{
  if (f.channelsDiffer)
    return "The two channels differ: give the track one mono input (13-16)";
  if (f.clipped)
    return "The input reaches full scale: is there gain before this effect?";
  if (f.outOfRange)
    return "Beyond the ES-8's range: is there gain before this effect?";
  return {};
}

// "ES-8 in 1: trimmed 2026-10-30 against ES-8 out 2", "ES-8 in 3: not trimmed (raw, 10 V per full scale)".
inline std::string statusText(const Pick& p, int input)
{
  const std::string in = "ES-8 in " + std::to_string(input) + ": ";
  if (!p.trimmed)
    return in + "not trimmed (raw, 10 V per full scale)";
  std::string ref = p.reference;
  if (ref.rfind("es8.out", 0) == 0)
    ref = "ES-8 out " + ref.substr(7);
  std::string s = in + "trimmed " + p.date.substr(0, 10) + (ref.empty() ? "" : " against " + ref);
  if (p.otherDevice)
    s += " (another device)";
  return s;
}

// "+2.250 V", "-0.004 V", "0.000 V".
inline std::string voltsText(double v)
{
  char buf[32];
  const double r = std::round(v * 1000.0) / 1000.0;
  std::snprintf(buf, sizeof buf, r == 0.0 ? "%.3f V" : "%+.3f V", r == 0.0 ? 0.0 : r);
  return buf;
}

}  // namespace rackbridge::input
