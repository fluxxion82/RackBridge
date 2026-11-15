#pragma once

// RackBridge Input's pure parts (M4 design §6; M7 design §9.2, Decisions 41, 52, 56): where config.json is, the input
// port the effect reads (the state chunk, the "Input" parameter, the picker) and the device its trims belong to, the trim
// a port gets at its own volts, the processing snapshot the render thread reads through a seqlock, one block of audio to
// volts / 10 with the facts that say whether the signal fits the trim, and the editor's texts. RackBridgeInput.cpp
// (iPlug2: main for the config and the editor, any host thread for the state, render for the block) calls them;
// tests/input_effect_test.cpp tests them with plain clang++ (tests/run_input_effect.sh, part of check.sh --plugin).
// Header-only; no iPlug2 or CoreAudio. From the bridge only capture_ring.h (header-only, no CoreAudio): the device side of direct capture is RackBridgeInput.cpp's (capture_hub.h).

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <istream>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "nlohmann/json.hpp"
#include "rackbridge/bridge/capture_ring.h"
#include "rackbridge/config.h"
#include "rackbridge/input_trim.h"
#include "rackbridge/studio.h"
#include "rackbridge/studio_table.h"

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

// Phase G review round 3: config.json's whole text from `in`, opened on the file stat found `size` bytes long; nullopt
// when it cannot be read whole: not open, a stream error, or a byte count other than `size` (a read error part way, or
// the file replaced between the stat and the open). Partial text is never handed on: it can still name "modules" and
// be taken as a refused studio. LoadConfig retries at the next poll.
inline std::optional<std::string> readWholeText(std::istream& in, long long size)
{
  if (!in)
    return std::nullopt;
  std::string out;
  char buf[4096];
  for (;;)
  {
    in.read(buf, sizeof buf);
    out.append(buf, size_t(in.gcount()));
    if (!in)
      break;
  }
  if (in.bad() || !in.eof() || (long long) out.size() != size)
    return std::nullopt;
  return out;
}

// config.json's text as the effect takes it (the bridge's ConfigStore::load rule, read only): a config that parses
// (a refused studio included: studioRefused set, `studio` what was read up to the fault); a text that does not parse
// but names "modules" (a hand-edited v3 studio) refused as "config.json does not parse: <why>"; nullopt for any other
// unreadable text (the bridge renames such a file and writes the defaults: the next poll reads those).
inline std::optional<StudioConfig> readConfigText(const std::string& text)
{
  std::string error;
  if (std::optional<StudioConfig> c = studioConfigFromJson(text, error))
    return c;
  if (text.find("\"modules\"") == std::string::npos)
    return std::nullopt;
  StudioConfig r;
  r.version = 3;
  r.origin = StudioOrigin::Explicit;
  r.studioRefused = "config.json does not parse: " + error;
  return r;
}

// Gate F #3: why the effect plays nothing from this config ("" when the studio is not refused). The bridge refuses the
// same studio and stays stopped; the effect never plays from what a refused studio half describes.
inline std::string studioRefusal(const StudioConfig& c)
{
  return c.studioRefused.empty() ? std::string() : "config.json: studio refused: " + c.studioRefused;
}

// The table the effect resolves ports in: the studio's, or none for a refused studio (a partial studio may name an
// input on a device whose Live record was never read: host audio from an unrelated track, or a capture the bridge
// would never start). Every port then plays 0 V with studioRefusal's reason, and no capture reference is held.
inline StudioTable effectTable(const StudioConfig& c)
{
  return c.studioRefused.empty() ? StudioTable(c.studio) : StudioTable();
}

// The trim an input port gets (M7: by port name and the port's volts, Decision 56).
struct Pick
{
  bool trimmed{false};
  double gain{kUntrimmedGain};   // volts per unit sample: untrimmed reads the port's volts per full scale
  double offset{0.0};
  double voltsFs{kUntrimmedGain};   // the port's volts at full scale +1.0 (10 on Expert Sleepers inputs)
  std::string reference;         // "es8.out2"
  std::string date;
  bool otherDevice{false};       // the trim was stored for another device UID than the port's device's
};

// The port a stored trim belongs to: its inputPort, or es8.in<input> for a trim written by M4-M6 code.
inline std::string trimPort(const InputTrim& t)
{
  if (!t.inputPort.empty())
    return t.inputPort;
  return t.input >= 1 && t.input <= 4 ? "es8.in" + std::to_string(t.input) : std::string();
}

// The trim of input port `port` (volts at full scale `voltsFs`) on the device whose UID is `deviceUid` (when the effect
// could resolve it) first; else, when exactly one trim is stored for that port (the studio has one interface), that one,
// marked otherDevice when a UID was known and differs; else untrimmed. A trim applies only while it fits the port
// (inputTrimFits, as the bridge's appliedInputTrim): one that does not reads the port untrimmed at its own volts.
inline Pick pickTrim(const StudioConfig& c, const std::string& port, double voltsFs, const std::string& deviceUid)
{
  Pick p;
  p.voltsFs = voltsFs;
  p.gain = voltsFs;
  const InputTrim* t = deviceUid.empty() ? nullptr : findInputTrim(c, deviceUid, port);
  bool other = false;
  if (!t)
  {
    const InputTrim* only = nullptr;
    int n = 0;
    for (const InputTrim& e : c.inputTrims)
      if (trimPort(e) == port)
      {
        only = &e;
        ++n;
      }
    if (n == 1)
    {
      t = only;
      other = !deviceUid.empty();
    }
  }
  const AppliedInputTrim a = appliedInputTrim(voltsFs, t);
  if (!a.trimmed)
    return p;
  p.trimmed = true;
  p.gain = a.gain;
  p.offset = a.offset;
  p.reference = t->reference;
  p.date = t->date;
  p.otherDevice = other;
  return p;
}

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

// "+10", "+8.5": a port's volts at full scale, one decimal only when not whole.
inline std::string voltsNumber(double v)
{
  char buf[32];
  const double r = std::round(v * 10.0) / 10.0;
  std::snprintf(buf, sizeof buf, r == std::round(r) ? "%.0f" : "%.1f", r);
  return buf;
}

// "ES-8 in 1: trimmed 2026-10-30 against ES-8 out 2", "ES-8 in 3: not trimmed (raw, 10 V per full scale)".
inline std::string statusText(const Pick& p, const std::string& label)
{
  const std::string in = label + ": ";
  if (!p.trimmed)
    return in + "not trimmed (raw, " + voltsNumber(p.voltsFs) + " V per full scale)";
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

// ---- M7 (design §9.2): the state chunk ----
// Framed like RackBridge's own: magic "RBIn" (4 bytes), u8 version 1, i32 JSON length (0-4096, little-endian as
// iPlug2's IByteChunk writes it), the JSON {"inputPort": "es9.in11"} (a port name or null), then iPlug2's parameters
// (each a double). The whole chunk is parsed and validated before anything is committed. A chunk without the magic is a
// v0.1 state: parameters only, read as before, and it clears inputPort (the parameter decides).
inline constexpr char kChunkMagic[4] = {'R', 'B', 'I', 'n'};
inline constexpr uint8_t kChunkVersion = 1;
inline constexpr int32_t kMaxChunkJson = 4096;

struct ChunkState {
  bool framed{false};                 // the magic was there (false: a v0.1 state)
  std::optional<std::string> inputPort;   // nullopt: null (the parameter decides)
  size_t paramsAt{0};                 // where iPlug2's parameters start
};

// The header and JSON of `data` from `pos`; false with `error` (nothing to commit). A port name must be a valid input
// name of the studio's grammar (isInputPortName).
inline bool parseChunk(const uint8_t* data, size_t size, size_t pos, ChunkState& out, std::string& error)
{
  ChunkState st;
  if (pos > size || size - pos < 4 || std::memcmp(data + pos, kChunkMagic, 4) != 0)
  {
    st.paramsAt = pos;   // a v0.1 state
    out = st;
    return true;
  }
  st.framed = true;
  size_t p = pos + 4;
  if (size - p < 1 + 4) { error = "truncated header"; return false; }
  if (data[p] != kChunkVersion) { error = "unknown version " + std::to_string(int(data[p])); return false; }
  ++p;
  int32_t len = 0;
  std::memcpy(&len, data + p, 4);
  p += 4;
  if (len < 0 || len > kMaxChunkJson || size_t(len) > size - p) { error = "bad JSON length"; return false; }
  const std::string text(reinterpret_cast<const char*>(data + p), size_t(len));
  const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) { error = "not a JSON object"; return false; }
  const auto it = j.find("inputPort");
  if (it != j.end() && !it->is_null())
  {
    if (!it->is_string() || !isInputPortName(it->get<std::string>())) { error = "inputPort is not an input port name"; return false; }
    st.inputPort = it->get<std::string>();
  }
  st.paramsAt = p + size_t(len);
  out = st;
  return true;
}

// `nParams` doubles from `pos`, every one finite (the parameters' half of the validation).
inline bool paramsFinite(const uint8_t* data, size_t size, size_t pos, int nParams)
{
  if (pos > size || (size - pos) / sizeof(double) < size_t(nParams)) return false;
  for (int i = 0; i < nParams; ++i)
  {
    double v = 0;
    std::memcpy(&v, data + pos + size_t(i) * sizeof(double), sizeof v);
    if (!std::isfinite(v)) return false;
  }
  return true;
}

// The chunk's header and JSON (the parameters follow, written by iPlug2).
inline std::vector<uint8_t> chunkHeader(const std::optional<std::string>& inputPort)
{
  const std::string text = nlohmann::json{{"inputPort", inputPort ? nlohmann::json(*inputPort) : nlohmann::json(nullptr)}}.dump();
  std::vector<uint8_t> out(kChunkMagic, kChunkMagic + 4);
  out.push_back(kChunkVersion);
  const int32_t len = int32_t(text.size());
  const uint8_t* l = reinterpret_cast<const uint8_t*>(&len);
  out.insert(out.end(), l, l + 4);
  out.insert(out.end(), text.begin(), text.end());
  return out;
}

// The "Input" parameter (0-3 = es8.in1..4) and the port follow each other while the port is an es8 input; another
// module's input leaves the parameter ignored (-1: "from the picker").
inline int inputParamOf(const std::optional<std::string>& port)
{
  if (!port) return -1;
  for (int i = 0; i < 4; ++i)
    if (*port == "es8.in" + std::to_string(i + 1)) return i;
  return -1;
}
inline std::string portOfInputParam(int value) { return "es8.in" + std::to_string(std::clamp(value, 0, 3) + 1); }

// ---- M7 Task 19 (Decision 52): the processing snapshot, its seqlock, the render path's choice ----
// Writers (the picker, the config poll, OnIdle's reconciliation, SerializeState/UnserializeState) run on any non-render
// thread, serialised by the plug-in's mStateMutex; the render thread reads one POD snapshot of the selected port plus the
// four es8.in1..4 snapshots through the cell, never a lock, a string or a table. Automation (OnParamChange, possibly on
// the render thread) only stores the requested es8 index; render plays es8[requested] at once while the current port is
// an es8 input, and the next writer folds the request into the port (foldRequest).
struct InputProcessing {
  int16_t channel{-1};          // device input channel, 0-based; -1 none
  bool valid{false};
  float gain{1.f}, offset{0.f};
  uint32_t selectionSerial{0};  // the publication's serial (the two-field consistency test compares it)
  int8_t es8Index{-1};          // 0..3 for es8.in1..4, else -1
  uint8_t source{0};                                      // 0 host audio, 1 direct, 2 direct but refused (0 V: unresolved,
                                                          // not mapped, past the capture's channels, AC-coupled)
  int16_t captureChannel{-1};                             // direct: the port's device channel, 0-based
  const rackbridge::bridge::CaptureRing* ring{nullptr};   // direct: the instance's hub reference; null while opening
};

// A seqlock in the style of the bridge's (one writer at a time, readers that retry), over a fixed set of 64-bit atomic
// words: no allocation, no lifetime, nothing a torn read can leave half-applied. The writer is serialised by the
// caller's mutex (mStateMutex); publish() stamps every snapshot of one publication with one serial.
class InputProcessingCell {
public:
  static constexpr int kReadTries = 4;   // bounded: a render block never spins on a writer

  InputProcessingCell() noexcept { store(Payload{}); }

  // Caller holds mStateMutex (one serialised writer).
  void publish(const InputProcessing& current, const std::array<InputProcessing, 4>& es8)
  {
    Payload p;
    p.s[0] = current;
    for (size_t i = 0; i < 4; ++i)
      p.s[i + 1] = es8[i];
    ++serial_;
    for (InputProcessing& x : p.s)
      x.selectionSerial = serial_;
    const uint32_t q = seq_.load(std::memory_order_relaxed);
    seq_.store(q + 1, std::memory_order_relaxed);   // odd: a write in progress
    std::atomic_thread_fence(std::memory_order_release);
    store(p);
    seq_.store(q + 2, std::memory_order_release);
  }

  // Render: bounded retries; false on a torn read (the caller keeps its own last good copy: RenderView).
  bool read(InputProcessing& current, std::array<InputProcessing, 4>& es8) const noexcept
  {
    return read(current, es8, [] {});
  }
  // The same, calling `between()` after the payload's loads and before the second sequence load (the tests pause a
  // reader there; the plug-in passes nothing).
  template <class Between>
  bool read(InputProcessing& current, std::array<InputProcessing, 4>& es8, Between&& between) const noexcept
  {
    for (int t = 0; t < kReadTries; ++t)
    {
      const uint32_t q = seq_.load(std::memory_order_acquire);
      if (q & 1u)
        continue;
      uint64_t w[kWords];
      for (size_t i = 0; i < kWords; ++i)
        w[i] = words_[i].load(std::memory_order_relaxed);
      between();
      std::atomic_thread_fence(std::memory_order_acquire);
      if (seq_.load(std::memory_order_relaxed) != q)
        continue;
      Payload p;
      std::memcpy(static_cast<void*>(&p), w, sizeof p);
      current = p.s[0];
      for (size_t i = 0; i < 4; ++i)
        es8[i] = p.s[i + 1];
      return true;
    }
    return false;
  }

  uint32_t serial() const noexcept { return serial_; }   // the last publication's; the writer's side (under the mutex)

private:
  struct Payload {
    InputProcessing s[5];   // the current port, then es8.in1..4
  };
  static_assert(std::is_trivially_copyable<InputProcessing>::value, "the snapshot travels as words");
  static constexpr size_t kWords = (sizeof(Payload) + 7) / 8;
  void store(const Payload& p) noexcept
  {
    uint64_t w[kWords] = {};
    std::memcpy(w, static_cast<const void*>(&p), sizeof p);
    for (size_t i = 0; i < kWords; ++i)
      words_[i].store(w[i], std::memory_order_relaxed);
  }
  std::atomic<uint32_t> seq_{0};
  std::array<std::atomic<uint64_t>, kWords> words_{};
  uint32_t serial_{0};
  static_assert(std::atomic<uint64_t>::is_always_lock_free, "the render thread's loads must not lock");
};

// Render: the last good copy of the cell (kept across a torn read) and the snapshot a block plays: es8[requested] while
// the current port is an es8 input and automation asked for one (requested 0..3), else the current port's.
class RenderView {
public:
  bool update(const InputProcessingCell& cell) noexcept   // false: torn, the last good copy stays
  {
    return update(cell, [] {});
  }
  template <class Between>   // the tests' pause (InputProcessingCell::read)
  bool update(const InputProcessingCell& cell, Between&& between) noexcept
  {
    InputProcessing c;
    std::array<InputProcessing, 4> e;
    if (!cell.read(c, e, between))
      return false;
    current_ = c;
    es8_ = e;
    return true;
  }
  const InputProcessing& chosen(int requested) const noexcept
  {
    return current_.es8Index >= 0 && requested >= 0 && requested < 4 ? es8_[size_t(requested)] : current_;
  }
  const InputProcessing& current() const noexcept { return current_; }

private:
  InputProcessing current_;   // before any read: not valid (silence)
  std::array<InputProcessing, 4> es8_{};
};

// Render: one block of the chosen snapshot: processBlock with its gain and offset, or literal silence (0.0 on every
// output, never the offset) when it is not valid.
inline void playBlock(const InputProcessing& p, const double* in0, const double* in1, double* const* outs, int nOuts,
                      int frames, BlockFacts& f)
{
  if (!p.valid)
  {
    for (int c = 0; c < nOuts; ++c)
      std::fill(outs[c], outs[c] + std::max(frames, 0), 0.0);
    f.frames += uint32_t(std::max(frames, 0));
    return;
  }
  processBlock(in0, in1, outs, nOuts, frames, double(p.gain), double(p.offset), f);
}

// ---- M7 Task 19: the port the effect reads ----
// The port a state names (the chunk's inputPort), else the "Input" parameter's es8 input (a v0.1 state, a new instance).
inline std::string effectivePort(const std::optional<std::string>& inputPort, int paramValue)
{
  return inputPort ? *inputPort : portOfInputParam(paramValue);
}

// A writer folds automation's request (0..3, OnParamChange) into the state's port: an es8 port follows the parameter, no
// port stays none (the parameter already decides), another module's port ignores it (the picker decides).
inline std::optional<std::string> foldRequest(const std::optional<std::string>& inputPort, int requested)
{
  if (requested < 0 || requested > 3 || !inputPort || inputParamOf(inputPort) < 0)
    return inputPort;
  return portOfInputParam(requested);
}

// The editor's pick (RackBridgeInput::PickPort, under the state mutex): the state's port after it, the parameter value
// an es8 port moves to (-1: another module's port leaves the parameter), and whether the saved state moved: what
// SerializeState writes (the header of the folded port, then the parameter) before and after. When it moved the host is
// told (MarkStateDirty), for any port (gate F #1: a pick of es9.in11 changes only the chunk, which hosts see through
// no parameter). `requested` is automation's request not folded yet (-1 none), `param` the parameter's value (0-3).
struct PickStep
{
  std::optional<std::string> port;
  int es8{-1};
  bool stateMoved{false};
};
inline PickStep pickStep(const std::optional<std::string>& current, int requested, int param, const std::string& picked)
{
  PickStep st;
  st.port = picked;
  st.es8 = inputParamOf(st.port);
  const int paramAfter = st.es8 >= 0 ? st.es8 : param;
  st.stateMoved = chunkHeader(foldRequest(current, requested)) != chunkHeader(st.port) || paramAfter != param;
  return st;
}

// A studio device's CoreAudio UID as the bridge finds it (resolveStudioDevice): its record's UID; else the one device
// present whose name the record's name places (matchDeviceName, exactly one). "" when neither: the trims fall back to
// pickTrim's single-trim rule. `present`: the output devices CoreAudio lists (the bridge's list), main's last read.
inline std::string studioDeviceUid(const Studio& s, const std::string& deviceId, const std::vector<NamedDevice>& present)
{
  const StudioDevice* d = findStudioDevice(s, deviceId);
  if (!d)
    return {};
  if (!d->uid.empty())
    return d->uid;
  std::vector<std::string> names;
  for (const NamedDevice& x : present)
    names.push_back(x.name);
  const std::vector<size_t> hits = matchDeviceName(names, d->name);
  return hits.size() == 1 ? present[hits[0]].uid : std::string();
}

// What the effect knows about one input port of the studio config.json describes.
struct PortView {
  std::string port;              // "es9.in11"
  bool known{false};             // the studio has this input (a renamed or removed port: not known)
  std::string label;             // "ES-9 in 11"; the name itself when not known
  std::string reason;            // why the port plays 0 V ("not in this studio", kAcCoupledReason); "" when it plays
  std::string deviceUid;         // its device's UID as resolved ("" none)
  Pick pick;                     // its trim at its volts
  InputProcessing processing;    // what render plays (selectionSerial set by the cell)
};

// Main or any writer (allocates): the port's view. A port the studio does not have, or an AC-coupled one, is not valid
// (silence) and says why; the name is kept (Decision 13). With a refused studio (effectTable: no ports) every port says
// the refusal (gate F #3). An input that is not mapped stays valid: Live hands the track
// its audio whatever the studio maps (the effect never reads a device channel itself; channel is then -1).
inline PortView portView(const StudioConfig& c, const StudioTable& t, const std::vector<NamedDevice>& present,
                         const std::string& port)
{
  PortView v;
  v.port = port;
  v.label = port;
  v.processing.es8Index = int8_t(inputParamOf(port));
  const TableInput* in = t.input(t.inputOrdinal(port));
  if (!in)
  {
    const std::string refused = studioRefusal(c);
    v.reason = refused.empty() ? "not in this studio" : refused;
    return v;
  }
  v.known = true;
  v.label = in->label;
  v.deviceUid = studioDeviceUid(c.studio, in->device, present);
  v.pick = pickTrim(c, port, in->voltsFs, v.deviceUid);
  if (!in->dc)
    v.reason = kAcCoupledReason;
  v.processing.channel = int16_t(in->channel > 0 ? in->channel - 1 : -1);
  v.processing.valid = in->dc;
  v.processing.gain = float(v.pick.gain);
  v.processing.offset = float(v.pick.offset);
  return v;
}

// One publication: the effective port's snapshot and the four es8.in1..4 snapshots (automation's identity, §9.2).
struct Publication {
  InputProcessing current;
  std::array<InputProcessing, 4> es8{};
};
inline Publication publication(const StudioConfig& c, const StudioTable& t, const std::vector<NamedDevice>& present,
                               const std::string& port)
{
  Publication p;
  p.current = portView(c, t, present, port).processing;
  for (int i = 0; i < 4; ++i)
    p.es8[size_t(i)] = portView(c, t, present, portOfInputParam(i)).processing;
  return p;
}

// ---- M7 Task 19: the picker and the editor's texts ----
// "±10 V", "±8.5 V".
inline std::string rangeText(double voltsFs) { return "±" + voltsNumber(voltsFs) + " V"; }

// One row of the port picker: every input of the studio in table order (module order, then jack), grouped by module.
struct PickerRow {
  std::string port;      // "es9.in11"
  std::string title;     // "ES-9 in 11 · ±10 V"
  std::string group;     // the module's label: "ES-9"
  bool selectable{true};
  std::string reason;    // why not selectable (kAcCoupledReason)
};
inline std::vector<PickerRow> pickerRows(const StudioConfig& c, const StudioTable& t)
{
  std::vector<PickerRow> rows;
  for (const TableInput& in : t.inputs())
  {
    PickerRow r;
    r.port = in.name;
    r.title = in.label + " · " + rangeText(in.voltsFs);
    if (in.module >= 0 && size_t(in.module) < c.studio.modules.size())
      r.group = c.studio.modules[size_t(in.module)].label;
    if (!in.dc)
    {
      r.selectable = false;
      r.reason = kAcCoupledReason;
      r.title += " — " + r.reason;
    }
    else if (in.channel <= 0)
      r.title += " · not mapped";
    rows.push_back(std::move(r));
  }
  return rows;
}
// The rows a user can pick (an AC-coupled input is left out).
inline std::vector<PickerRow> pickerChoices(const std::vector<PickerRow>& rows)
{
  std::vector<PickerRow> out;
  for (const PickerRow& r : rows)
    if (r.selectable)
      out.push_back(r);
  return out;
}

// The status line: the trim of a port that plays, else why it plays 0 V ("es9.in11 — not in this studio (0 V)").
inline std::string statusText(const PortView& v)
{
  if (v.processing.valid)
    return statusText(v.pick, v.label);
  return v.label + " — " + v.reason + " (0 V)";
}
// The picker's own line: "Port: ES-9 in 11 · ±10 V", "Port: es9.in11 (not in this studio)".
inline std::string pickerText(const PortView& v)
{
  if (!v.known)
    return "Port: " + v.port + " (" + v.reason + ")";
  return "Port: " + v.label + " · " + rangeText(v.pick.voltsFs);
}
inline constexpr const char* kFromPickerText = "Input: from the picker";   // the parameter while the port is not es8's


// ---- M7 Task 19a (design §9.3): direct capture of a port that is not on Live's device ----
// The source rule, the main-thread plan for the hub reference, why a direct port plays 0 V, one direct block on the
// render thread, and the editor's texts. The ring and the drift controller are the bridge's
// (rackbridge/bridge/capture_ring.h, header-only and free of CoreAudio); the hub that opens devices is
// RackBridgeInput.cpp's business (capture_hub.h), never this header's.
enum class InputSource : uint8_t { Host, Direct, Unresolved };

struct SourceChoice {
  InputSource source{InputSource::Host};
  bool known{false};        // the port is one of the studio's inputs (else Task 19's rule: not valid, silence)
  bool acCoupled{false};    // Decision 56: a generic interface's AC-coupled input (TableInput::dc false): never captured
  std::string deviceUid;    // the port's device, resolved ("" when its record has no UID and its name places no device)
  std::string deviceName;   // "ES-8"
  std::string label;        // "ES-8 in 3"
  int channel{0};           // the port's 1-based device input channel; 0 not mapped
  std::string unresolved;   // Unresolved: the name that placed no device ("ES-8", or Live's "Clarett")
  bool liveUnresolved{false};
  size_t unresolvedMatches{0};   // Unresolved: how many present devices that name matches (0: none, 2+: ambiguous)
};

// "Clarett" and "clarett" are one record name (the name rule is case-insensitive).
inline std::string lowered(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
  return s;
}

// The present devices a record's name matches (matchDeviceName: exact, case-insensitive, else substring).
inline std::vector<size_t> nameMatches(const std::vector<NamedDevice>& present, const std::string& name)
{
  std::vector<std::string> names;
  names.reserve(present.size());
  for (const NamedDevice& d : present)
    names.push_back(d.name);
  return matchDeviceName(names, name);
}

// A studio or Live device record's CoreAudio UID: its own when it has one (present or not), else the one device of
// `present` its name places (exactly one match), else "".
inline std::string resolveDeviceUid(const std::vector<NamedDevice>& present, const std::string& uid, const std::string& name)
{
  if (!uid.empty())
    return uid;
  const std::vector<size_t> m = nameMatches(present, name);
  return m.size() == 1 ? present[m[0]].uid : std::string();
}

// Where `port`'s samples come from. `present` is the CoreAudio device list main last read (uid, name); writers on other
// threads pass that cached list, so no thread but main makes a HAL call. Both device references are resolved to UIDs
// first, so two accepted names of one device ("Clarett", "Clarett 8Pre") are one device. Host: the track's input
// carries the jack (sample-exact, as today); Direct: RackBridge Input captures the port's device; Unresolved: one of
// the two names places no device (or several), so the rule cannot tell: 0 V, decided again at the next config poll.
// Equal record names count as one device only while neither side resolved (both unplaced, neither with a UID: v0.1's
// single-device studio); once one side's identity is known, the other's failed resolution is never overridden by the
// names (gate F #6: a known Clarett and Live's ambiguous "Clarett" with two connected is Unresolved, not host audio).
// A liveDevice with neither UID nor name is unset: host audio (v0.1's model).
inline SourceChoice sourceOf(const Studio& s, const StudioTable& t, const std::string& port, const std::vector<NamedDevice>& present)
{
  SourceChoice c;
  const TableInput* in = t.input(t.inputOrdinal(port));
  const StudioDevice* d = in ? findStudioDevice(s, in->device) : nullptr;
  if (!d)
    return c;
  c.known = true;
  c.deviceName = d->name;
  c.label = in->label;
  c.channel = in->channel;
  c.acCoupled = !in->dc;   // the rule still runs, so the text can name the device
  c.deviceUid = resolveDeviceUid(present, d->uid, d->name);
  const LiveDevice& live = s.liveDevice;
  if (live.uid.empty() && live.name.empty())
    return c;   // Host
  const std::string liveUid = resolveDeviceUid(present, live.uid, live.name);
  if (!c.deviceUid.empty() && !liveUid.empty())
    c.source = c.deviceUid == liveUid ? InputSource::Host : InputSource::Direct;
  else if (c.deviceUid.empty() && liveUid.empty() && lowered(d->name) == lowered(live.name))
    c.source = InputSource::Host;   // the same record name, neither side known nor placed: one device, whatever it is
  else
  {
    c.source = InputSource::Unresolved;
    c.liveUnresolved = liveUid.empty();
    c.unresolved = c.liveUnresolved ? live.name : d->name;
    c.unresolvedMatches = nameMatches(present, c.unresolved).size();
  }
  return c;
}

// The device a direct choice reads ("" when it reads none: host audio, unresolved, not mapped, past the capture's
// channels, AC-coupled).
inline std::string directUid(const SourceChoice& c)
{
  return c.source == InputSource::Direct && !c.acCoupled && c.channel >= 1 && c.channel <= int(bridge::kCaptureChannels) &&
             !c.deviceUid.empty()
           ? c.deviceUid
           : std::string();
}

// 19a-R1: whether an instance may hold a hub reference at all. Nothing opens a device (nor reads Live's microphone
// authorization) at construction, at a state load, in a plug-in scan or under auval: only once a real-time render
// block played a direct port (request(), render: one relaxed store) and main's OnIdle took that request (service()).
// auval pumps no idle timer and a scan never renders, so neither opens anything; the device opens when a track plays a
// direct port. A reference goes back once no real-time block asked for kDirectUnused (a deactivated device, a track
// that stopped processing, an offline bounce: offline blocks never ask). Its next real-time block plays 0 V
// ("opening") and asks again.
inline constexpr std::chrono::seconds kDirectUnused{5};
class DirectDemand
{
public:
  // Render: a block that played the snapshot `source` (InputProcessing::source; 1 = direct), offline or not.
  void request(uint8_t source, bool offline) noexcept
  {
    if (source == 1 && !offline)
      asked_.store(true, std::memory_order_relaxed);
  }
  // Main (OnIdle, under the plug-in's mStateMutex): takes render's request; true when demanded() changed, and the
  // caller republishes so reconcileDirect acquires or releases.
  bool service(std::chrono::steady_clock::time_point now)
  {
    const bool asked = asked_.exchange(false, std::memory_order_relaxed);
    if (asked)
      last_ = now;
    const bool want = asked || (demanded_ && now - last_ < kDirectUnused);
    if (want == demanded_)
      return false;
    demanded_ = want;
    return true;
  }
  bool demanded() const { return demanded_; }   // under mStateMutex (writers off main read it too)

private:
  std::atomic<bool> asked_{false};
  bool demanded_{false};
  std::chrono::steady_clock::time_point last_{};
};

// What main does with its hub reference after a writer evaluated the rule (RackBridgeInput.cpp ReconcileDirect).
// `held` is the UID the instance holds a reference on; `onMain` false for a writer on another thread (AU's SetState),
// which may never open a device; `demanded` is DirectDemand::demanded() (19a-R1: no reference until a real-time block
// asked for it). `pending`: main must reconcile at its next tick (a reference to change off main, or a name to place
// again: the device list is re-read at every config poll, so a device that appears later is picked up).
struct DirectPlan {
  std::string want;        // the UID the instance should hold ("" none)
  bool acquire{false};     // main: acquire `want` (before releasing `held`)
  bool release{false};     // main: release `held` once the render pins drained
  bool pending{false};
};
inline DirectPlan planDirect(const SourceChoice& c, const std::string& held, bool onMain, bool demanded)
{
  DirectPlan p;
  if (demanded)
    p.want = directUid(c);
  const bool unplaced =   // an AC-coupled port needs no device: nothing to place again
      !c.acCoupled && (c.source == InputSource::Unresolved || (c.source == InputSource::Direct && c.deviceUid.empty()));
  if (p.want != held)
  {
    if (onMain)
    {
      p.acquire = !p.want.empty();
      p.release = !held.empty();
    }
    else
      p.pending = true;
  }
  if (unplaced)
    p.pending = true;
  return p;
}

// The published snapshot's `source`, which every writer uses (Decision 56, Step 5b): 0 host audio, 1 a direct choice
// planDirect wants, 2 every other (0 V): unresolved, not mapped, past the capture's channels, and an AC-coupled port
// whatever its device.
inline uint8_t processingSource(const SourceChoice& c)
{
  if (c.acCoupled)
    return 2;
  if (c.source == InputSource::Host)
    return 0;
  return directUid(c).empty() ? 2 : 1;
}

// The reference an instance holds and the whole transition a writer makes (RackBridgeInput.cpp ReconcileDirect, under
// mStateMutex). On main, when the wanted UID differs from the held one: the old reference is saved, the new held state
// installed (the acquired ring, or "" and nullptr when nothing is wanted), and the old UID returned in `retire` for the
// caller to release once it has published the new state and the render pins drained. Off main nothing changes but
// `pending`. Nothing is wanted until `demanded` (19a-R1). `acquire(uid)` is CaptureHub::shared().acquire (the real hub
// on a fake HAL in the tests).
template <class Ring>
struct DirectHeld {
  std::string uid;
  const Ring* ring{nullptr};
};
struct DirectStep {
  std::string retire;   // the UID to release after publishing ("" none)
  bool pending{false};  // main must reconcile at its next tick
};
template <class Ring, class Acquire>
DirectStep reconcileDirect(DirectHeld<Ring>& held, const SourceChoice& c, bool onMain, bool demanded, Acquire&& acquire)
{
  const DirectPlan p = planDirect(c, held.uid, onMain, demanded);
  DirectStep step;
  step.pending = p.pending;
  if (!onMain || p.want == held.uid)
    return step;
  step.retire = held.uid;
  held.uid = p.want;
  held.ring = p.want.empty() ? nullptr : acquire(p.want);
  return step;
}

// The writers' "Snapshots" rule (RackBridgeInput.cpp, every writer under mStateMutex): Task 19's publication of `port`
// with the direct fields of each snapshot: `source` (processingSource), the capture channel (0-based; -1 when not
// mapped) and the ring the instance holds when the snapshot's port is on the held device (else nullptr: "opening", or
// host audio). `current` is the effective port's choice (the plug-in keeps it as mSource); the four es8.in1..4
// snapshots get theirs the same way (they share module es8's device, so while automation applies they name the same
// device and ring as the current one).
inline void stampDirect(InputProcessing& p, const SourceChoice& c, const std::string& heldUid, const bridge::CaptureRing* heldRing)
{
  p.source = processingSource(c);
  p.captureChannel = int16_t(c.channel >= 1 ? c.channel - 1 : -1);
  p.ring = p.source == 1 && !heldUid.empty() && c.deviceUid == heldUid ? heldRing : nullptr;
}
inline Publication directPublication(const StudioConfig& cfg, const StudioTable& t, const std::vector<NamedDevice>& present,
                                     const std::string& port, const SourceChoice& current, const std::string& heldUid,
                                     const bridge::CaptureRing* heldRing)
{
  Publication p = publication(cfg, t, present, port);
  stampDirect(p.current, current, heldUid, heldRing);
  for (int i = 0; i < 4; ++i)
    stampDirect(p.es8[size_t(i)], sourceOf(cfg.studio, t, portOfInputParam(i), present), heldUid, heldRing);
  return p;
}

// Why a direct port plays 0 V (None: it plays). Checked in this order; render checks the ring's own state, rate and
// channels again every block (a loss reaches it before main's next tick). `deviceChannels`: the device's input
// channels as the hub opened it (0 while not open). `waiting`: the instance holds no reference and DirectDemand has
// no request (19a-R1), so a device not open yet is not "opening".
enum class DirectReason : uint8_t
{
  None, Unresolved, NotMapped, PastCapture, Opening, Disabled, Denied, Missing, Lost, Refused, PastDevice, RateDiffers,
  BlockTooLarge, Offline, AcCoupled,
  Stalled,  // 19a-R3: render's hold bound passed (kDirectStalled; the editor shows it from render's bit, which directReason
            // does not see) until the hub's watchdog turns the device Lost
  Waiting,  // 19a-R1: no reference held and no real-time block asked for one: the device opens when the track plays
  Asking    // 19a-R2: Live's microphone access not determined: macOS's prompt is up, nothing captured yet
};

inline DirectReason directReason(const SourceChoice& c, bridge::CaptureDeviceState device, uint32_t deviceChannels,
                                 double deviceRate, double hostRate, int hostBlock, bool offline, bool waiting = false)
{
  using S = bridge::CaptureDeviceState;
  if (c.acCoupled)
    return DirectReason::AcCoupled;
  if (c.source == InputSource::Unresolved || c.deviceUid.empty())
    return DirectReason::Unresolved;
  if (c.channel < 1)
    return DirectReason::NotMapped;
  if (c.channel > int(bridge::kCaptureChannels))
    return DirectReason::PastCapture;
  switch (device)
  {
    case S::Closed: return waiting ? DirectReason::Waiting : DirectReason::Opening;
    case S::Disabled: return DirectReason::Disabled;
    case S::Denied: return DirectReason::Denied;
    case S::Asking: return DirectReason::Asking;
    case S::Missing: return DirectReason::Missing;
    case S::Lost: return DirectReason::Lost;
    case S::Refused: return DirectReason::Refused;
    case S::Running: break;
  }
  if (uint32_t(c.channel) > deviceChannels)
    return DirectReason::PastDevice;
  if (hostRate > 0.0 && std::fabs(deviceRate - hostRate) > 0.5)
    return DirectReason::RateDiffers;
  if (hostBlock > int(bridge::kMaxReadBlock))   // the caller passes max(announced, largest actual block)
    return DirectReason::BlockTooLarge;
  if (offline)
    return DirectReason::Offline;
  return DirectReason::None;
}

// The editor's line for a direct port that does not play. `error` is the hub's (CaptureDeviceStatus::error).
inline std::string directReasonText(DirectReason r, const SourceChoice& c, const std::string& error, uint32_t deviceChannels,
                                    double deviceRate, double hostRate, int hostBlock = 0)
{
  const auto hz = [](double v) { return std::to_string(long(std::lround(v))) + " Hz"; };
  switch (r)
  {
    case DirectReason::None: return {};
    case DirectReason::Unresolved:
    {
      const std::string why = c.unresolvedMatches > 1 ? "' matches " + std::to_string(c.unresolvedMatches) + " devices by name"
                                                      : "' is not found by name";
      return c.liveUnresolved ? "0 V: Live's device '" + c.unresolved + why + " (retrying)"
                              : "0 V: '" + (c.unresolved.empty() ? c.deviceName : c.unresolved) + why + " (retrying)";
    }
    case DirectReason::NotMapped: return "0 V: " + c.label + " is not mapped";
    case DirectReason::PastCapture:
      return "0 V: " + c.label + " is on channel " + std::to_string(c.channel) + "; direct capture reads channels 1-" +
             std::to_string(bridge::kCaptureChannels);
    case DirectReason::Opening: return "0 V: opening " + c.deviceName + "...";
    case DirectReason::Disabled: return "0 V: direct capture is off (RACKBRIDGE_NO_DEVICE)";
    case DirectReason::Denied:
    case DirectReason::Missing:
    case DirectReason::Lost:
    case DirectReason::Refused: return "0 V: " + error + " (retrying)";
    case DirectReason::PastDevice:
      return "0 V: " + c.label + " is on channel " + std::to_string(c.channel) + "; '" + c.deviceName + "' has " +
             std::to_string(deviceChannels) + " inputs";
    case DirectReason::RateDiffers:
      return "0 V: " + c.deviceName + " runs at " + hz(deviceRate) + ", Live at " + hz(hostRate) + " (no resampling)";
    case DirectReason::BlockTooLarge:
      return "0 V: Live's buffer is " + std::to_string(hostBlock) + " frames; direct capture takes up to " +
             std::to_string(bridge::kMaxReadBlock);
    case DirectReason::Offline: return "0 V in a bounce: " + c.label + " is captured directly (real time only)";
    case DirectReason::AcCoupled: return "0 V: " + c.label + ": " + kAcCoupledReason;
    case DirectReason::Stalled: return "0 V: no input from " + c.deviceName;
    case DirectReason::Waiting: return "0 V: " + c.deviceName + " opens when Live plays this track";
    case DirectReason::Asking: return "0 V: " + std::string(bridge::kMicrophoneAsking);
  }
  return {};
}

// One host block of a direct port on the render thread. One read covers the whole block (one controller decision, one
// stream generation); the block is admitted against the stream that read used (CaptureReader's StreamView: its rate
// against the host's, the channel against the device's inputs, its state), so a reopen between any two steps cannot
// slip another stream past the check. Refused — offline, no ring, a host block (announced or actual) past kMaxReadBlock,
// a reopen that raced the read, not Running, another rate, a channel past the device's inputs, a hold with no sample of
// this stream played yet, a stream that delivered nothing past the hold bound (19a-R3) — every output is literally 0.0
// (never the trim's offset), the reader rejoins (but for a stall: it keeps its place and plays the frame after the last
// one it played once the stream delivers again) and a reason bit is returned; else the samples go through the port's trim as for
// host audio (`facts` accumulates). `lastOut` is the last value this instance emitted (0 after a refusal): a torn
// selection read falls back to it (tornBlock). `scratch` holds kMaxReadBlock doubles (the instance's). A refused
// block's frames are metered at 0 V in `facts` (gate F #8). No lock, no allocation, no HAL call.
inline constexpr uint32_t kDirectOffline = 1, kDirectNotRunning = 2, kDirectRate = 4, kDirectTorn = 8, kDirectNoChannel = 16,
                          kDirectReopened = 32, kDirectBlockTooLarge = 64, kDirectPriming = 128, kDirectStalled = 256;

// Literal 0.0 on every output, metered (gate F #8): the block's facts count its frames at 0 V, so the editor's volts
// (sum / frames) and peak follow what was emitted, never a reading from before the refusal.
inline void zeroOutputs(double* const* outs, int nOuts, int frames, double& lastOut, BlockFacts& facts) noexcept
{
  for (int c = 0; c < nOuts; ++c)
    std::fill(outs[c], outs[c] + std::max(frames, 0), 0.0);
  lastOut = 0.0;
  facts.frames += uint32_t(std::max(frames, 0));
}

template <class Ring>
inline uint32_t directBlock(bridge::CaptureReader& reader, const Ring* ring, int captureChannel, double gain, double offset,
                            double hostRate, int hostBlock, bool offline, double* scratch, double* const* outs, int nOuts,
                            int frames, BlockFacts& facts, double& lastOut) noexcept
{
  uint32_t refused = 0;
  if (offline)
    refused = kDirectOffline;
  else if (ring == nullptr)
    refused = kDirectNotRunning;
  else if (std::max(hostBlock, frames) > int(bridge::kMaxReadBlock))
    refused = kDirectBlockTooLarge;   // the same rule as the editor's (directReason): the announced or the actual size
  else if (captureChannel < 0)
    refused = kDirectNoChannel;
  if (refused == 0 && frames > 0)
  {
    const uint32_t block = uint32_t(std::max({hostBlock, frames, 1}));   // <= kMaxReadBlock: admitted above
    bridge::StreamView view;
    const auto r = reader.read(*ring, uint32_t(captureChannel), uint32_t(frames), block, scratch, view);
    if (r == bridge::CaptureReader::Result::Discarded && view.channels == 0)
      refused = kDirectReopened;
    else if (view.state != bridge::RingState::Running)
      refused = kDirectNotRunning;
    else if (std::fabs(view.rate - hostRate) > 0.5)
      refused = kDirectRate;
    else if (uint32_t(captureChannel) >= view.channels)
      refused = kDirectNoChannel;
    else if (r == bridge::CaptureReader::Result::Discarded)
      refused = kDirectReopened;   // a reopen raced the copy
    else if (r == bridge::CaptureReader::Result::Stalled)
      refused = kDirectStalled;    // nothing new past the hold bound: the device stopped delivering
    else if (!reader.hasLast())
      refused = kDirectPriming;    // nothing captured has been played on this stream yet (priming, a first-read lap or
                                   // underrun): a hold would be raw 0 through the trim, i.e. its offset
  }
  if (refused != 0)
  {
    if (refused != kDirectStalled)
      reader.rejoin();
    zeroOutputs(outs, nOuts, frames, lastOut, facts);
    return refused;
  }
  if (frames <= 0)
    return 0;
  processBlock(scratch, nullptr, outs, nOuts, frames, gain, offset, facts);
  lastOut = nOuts > 0 ? outs[0][frames - 1] : 0.0;
  return 0;
}

// A block whose selection snapshot could not be read (a torn seqlock read) while the last good one was direct: the
// last value this instance emitted (0 after a refusal), or literal 0 when the block is offline (and the reader rejoins,
// as after any offline block). Touches no ring, no scratch. `facts` meters what was emitted (gate F #8): the held
// value in volts (out x 10) for every frame.
inline uint32_t tornBlock(bridge::CaptureReader& reader, bool offline, double* const* outs, int nOuts, int frames,
                          double& lastOut, BlockFacts& facts) noexcept
{
  if (offline)
  {
    reader.rejoin();
    zeroOutputs(outs, nOuts, frames, lastOut, facts);
    return kDirectOffline | kDirectTorn;
  }
  for (int c = 0; c < nOuts; ++c)
    std::fill(outs[c], outs[c] + std::max(frames, 0), lastOut);
  const uint32_t n = uint32_t(std::max(frames, 0));
  const double volts = lastOut * 10.0;
  facts.frames += n;
  facts.sumVolts += volts * double(n);
  if (n > 0 && std::fabs(volts) > facts.peakVolts)
    facts.peakVolts = std::fabs(volts);
  return kDirectTorn;
}

// What the editor shows as the port's latency (design §9.3, not reported to the host): the device's input latency
// plus the reader's target fill, in ms. 0 when the rate is unknown.
inline double directLatencyMs(double inputLatencySeconds, uint32_t targetFrames, double rate)
{
  return rate > 0.0 ? inputLatencySeconds * 1000.0 + double(targetFrames) * 1000.0 / rate : 0.0;
}

// "from Live's input", "direct from ES-8, ~27 ms" (latency 0: not known yet, "direct from ES-8").
inline std::string sourceText(const SourceChoice& c, double latencyMs)
{
  if (c.source == InputSource::Host)
    return "from Live's input";
  std::string s = "direct from " + c.deviceName;
  if (latencyMs > 0.0)
    s += ", ~" + std::to_string(long(std::lround(latencyMs))) + " ms";
  return s;
}

// The drift controller's counts while a direct port plays, skips and repeats apart (their difference over the frames
// played is the clocks' offset, the checklist's I-D2): "CV only: 12 skips, 0 repeats, 0 underruns, 0 resyncs". A
// correction moves an edge by one sample: fine for a CV and for gates of at least 2 samples, not for audio, and the
// line says so.
inline std::string driftText(uint32_t skips, uint32_t repeats, uint32_t underruns, uint32_t resyncs)
{
  const auto n = [](uint32_t v, const char* one, const char* many) { return std::to_string(v) + " " + (v == 1 ? one : many); };
  return "CV only: " + n(skips, "skip", "skips") + ", " + n(repeats, "repeat", "repeats") + ", " +
         n(underruns, "underrun", "underruns") + ", " + n(resyncs, "resync", "resyncs");
}

// The editor's text boxes are a fixed width with no wrapping of their own (iPlug2's ITextControl draws one line and
// overflows a centred line on both sides). fitText lays a text out for one box: greedy word wrap at spaces (a word wider
// than the box is broken by characters), at `size` first; when that needs more than `maxLines` lines the size shrinks by
// 1 down to `minSize`; at `minSize` a text that still needs more lines is cut with an ellipsis on the last line
// (`truncated`). `width(text, size)` measures a string in the box's units (the editor passes IGraphics::MeasureText; the
// tests a fixed-advance stand-in), so this is pure. No line is empty unless the text is.
struct FittedText
{
  float size{0.f};
  std::vector<std::string> lines;
  bool truncated{false};
};

template <class Measure>
inline std::vector<std::string> wrapText(const std::string& text, float boxWidth, float size, Measure&& width)
{
  std::vector<std::string> lines;
  std::string line;
  const auto flush = [&] {
    if (!line.empty())
      lines.push_back(line);
    line.clear();
  };
  // The end of the code point that starts at `at` (a prefix is only ever measured on such a boundary).
  const auto codePointEnd = [](const std::string& w, size_t at) {
    size_t e = at + 1;
    while (e < w.size() && (static_cast<unsigned char>(w[e]) & 0xC0) == 0x80)
      ++e;
    return e;
  };
  size_t i = 0;
  while (i < text.size())
  {
    size_t j = text.find(' ', i);
    if (j == std::string::npos)
      j = text.size();
    std::string word = text.substr(i, j - i);
    i = j + 1;
    if (word.empty())
      continue;
    if (!line.empty() && width(line + " " + word, size) <= boxWidth)
    {
      line += " " + word;
      continue;
    }
    flush();
    // A word wider than the box (never one the editor writes; a device name could be): break it after the last whole code
    // point whose prefix was measured and fits (at least one code point per line).
    while (width(word, size) > boxWidth && codePointEnd(word, 0) < word.size())
    {
      size_t n = codePointEnd(word, 0);   // the first code point goes on this line whatever its width (progress)
      while (n < word.size())
      {
        const size_t e = codePointEnd(word, n);
        if (width(word.substr(0, e), size) > boxWidth)
          break;
        n = e;
      }
      lines.push_back(word.substr(0, n));
      word.erase(0, n);
    }
    line = word;
  }
  flush();
  return lines;
}

template <class Measure>
inline FittedText fitText(const std::string& text, float boxWidth, int maxLines, float size, float minSize, Measure&& width)
{
  FittedText out;
  maxLines = std::max(maxLines, 1);
  minSize = std::min(minSize, size);
  for (float s = size;; s -= 1.f)
  {
    s = std::max(s, minSize);
    out.size = s;
    out.lines = wrapText(text, boxWidth, s, width);
    if (int(out.lines.size()) <= maxLines)
      return out;
    if (s <= minSize)
      break;
  }
  out.truncated = true;
  out.lines.resize(size_t(maxLines));
  std::string& last = out.lines.back();
  const std::string ellipsis = "\xE2\x80\xA6";
  while (!last.empty() && width(last + ellipsis, out.size) > boxWidth)
  {
    while (!last.empty() && (static_cast<unsigned char>(last.back()) & 0xC0) == 0x80)   // a whole UTF-8 character goes
      last.pop_back();
    if (!last.empty())
      last.pop_back();
  }
  last += ellipsis;
  return out;
}

// The editor's four text rows under the meter (RackBridgeInput.cpp's FitText boxes; the editor is PLUG_WIDTH 360 wide with
// 10 of padding, so a box is 340 wide): the port and its trim, where its samples come from, the orange warning, the reason
// a port plays 0 V or the drift counts.
struct TextBox
{
  float size, minSize;
  int maxLines;
};
inline constexpr float kEditorTextWidth = 340.f;
inline constexpr TextBox kStatusBox{13.f, 9.f, 2}, kSourceBox{13.f, 9.f, 2}, kWarningBox{13.f, 9.f, 2}, kDirectBox{11.f, 8.f, 3};

// The orange warning for a bounce (the checklist's I-D4 quotes it); RackBridgeInput.cpp shows it, the tests fit it.
inline constexpr const char* kBounceWarning = "A bounce renders 0 V here: direct capture is real time only";

// The clocks' offset the checklist reads (I-D2): 1e6 x (skips - repeats) / frames played, from two readings of the
// counters taken `frames` apart (after a warm-up); positive: the capture device runs fast.
inline double driftPpm(uint32_t skips0, uint32_t repeats0, uint32_t skips1, uint32_t repeats1, double frames)
{
  return frames > 0.0 ? 1e6 * (double(int64_t(skips1) - int64_t(skips0)) - double(int64_t(repeats1) - int64_t(repeats0))) / frames
                      : 0.0;
}

// Render blocks that may touch a snapshot's ring (Decision 55). Render enter()s before it reads the selection and
// leave()s after its last ring access; main, after publishing a selection without the old ring, calls drained() before
// it gives the hub reference back. Both sides fence seq_cst, so either main sees the block inside (and waits), or the
// block reads main's new publication; leave() releases, so a block's ring reads happen before main's release.
class RenderPins
{
public:
  void enter() noexcept
  {
    n_.fetch_add(1, std::memory_order_seq_cst);
    std::atomic_thread_fence(std::memory_order_seq_cst);
  }
  void leave() noexcept { n_.fetch_sub(1, std::memory_order_release); }
  // Main (or the destructor): true once no block is inside, waiting up to `timeout`; false: keep the reference, try
  // again later (OnIdle).
  bool drained(std::chrono::milliseconds timeout) const
  {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const auto until = std::chrono::steady_clock::now() + timeout;
    while (n_.load(std::memory_order_seq_cst) != 0)
    {
      if (std::chrono::steady_clock::now() >= until)
        return false;
      std::this_thread::yield();
    }
    return true;
  }

private:
  std::atomic<uint32_t> n_{0};
};

}  // namespace rackbridge::input
