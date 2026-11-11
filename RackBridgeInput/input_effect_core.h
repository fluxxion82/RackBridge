#pragma once

// RackBridge Input's pure parts (M4 design §6; M7 design §9.2, Decisions 41, 52, 56): where config.json is, the input
// port the effect reads (the state chunk, the "Input" parameter, the picker) and the device its trims belong to, the trim
// a port gets at its own volts, the processing snapshot the render thread reads through a seqlock, one block of audio to
// volts / 10 with the facts that say whether the signal fits the trim, and the editor's texts. RackBridgeInput.cpp
// (iPlug2: main for the config and the editor, any host thread for the state, render for the block) calls them;
// tests/input_effect_test.cpp tests them with plain clang++ (tests/run_input_effect.sh, part of check.sh --plugin).
// Header-only; no iPlug2, CoreAudio or bridge: the effect never opens a device and never talks to the bridge.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "nlohmann/json.hpp"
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
  // Task 19a appends here: source, captureChannel, ring (its Step 2).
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
// (silence) and says why; the name is kept (Decision 13). An input that is not mapped stays valid: Live hands the track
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
    v.reason = "not in this studio";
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

}  // namespace rackbridge::input
