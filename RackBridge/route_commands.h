#pragma once

// M4's plug-in side, its pure parts (design §3, §4, §7, §8): the route commands' payloads and their rules against the
// instance state, the route bank main publishes (built from the settings the render thread holds), the inputs'
// enable decision (the microphone included), the process-wide list of which instances read which input, the clip
// lights' hold, and the input trim run's refusals and stored record. RackBridge.mm (main thread; the readers list
// from any instance's main) calls them from HandleCommand, OnIdle, PushRoutes and BuildSnapshot;
// tests/route_commands_test.cpp tests them with plain clang++ (tests/run_route_commands.sh, part of check.sh --plugin):
// the commands arrive through OnMessage, which no automated host reaches (M2 errata, Task 16).
// Header-only; no iPlug2, Foundation or AVFoundation; from the bridge only the header-only RoleSettings.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "calibration_commands.h"
#include "nlohmann/json.hpp"
#include "rackbridge/bridge/role_settings.h"
#include "rackbridge/config.h"
#include "rackbridge/input_trim.h"
#include "rackbridge/ports.h"
#include "rackbridge/routes.h"

namespace rackbridge::plugin::routes {

// ---- texts and codes -----------------------------------------------------------------------------------------

inline constexpr const char* kMicNotice = "Inputs need microphone access";   // design §9: denied; Retry asks again

// trim.error codes the plug-in adds to the trimmer's own (trimRefusalName: clipping, unstable, noSignal, checkFailed,
// inputLost, sinkFailed, cancelled). The editor maps each to its text.
inline constexpr const char* kReferenceLost = "referenceLost";   // the reference output's claim failed or moved
inline constexpr const char* kSaveFailed = "saveFailed";         // Bridge::saveInputTrim refused (errorDetail says why)

// ---- payloads ----------------------------------------------------------------------------------------------

// The route fields a command carries; on addRoute source, dest and index are required, on editRoute every field is
// optional (only what changes).
struct RouteFields
{
  std::optional<int> source;          // ES-8 input 1..4
  std::optional<RouteDest> dest;      // "pitch", "fine", "cvLevel", "mixer"
  std::optional<int> index;           // voice 0..4 (0 = all), CV slot 1..8, ES-8 out 1..8
  std::optional<PitchMode> mode;      // "calibrated", "raw"
  std::optional<bool> quantize, on;
  std::optional<double> amount, offset, slewMs;   // finite; normaliseRoute clamps them
};

namespace detail {

// Reads the optional keys into `f`; false (and `error`, prefixed with `cmd`) for a key of the wrong type.
inline bool readFields(const nlohmann::json& j, const char* cmd, RouteFields& f, std::string& error)
{
  const std::string p = std::string(cmd) + ": ";
  if (j.contains("source"))
  {
    f.source = cal::integerIn(j["source"], 1, kEs8Inputs);
    if (!f.source)
    {
      error = p + "\"source\" must be an integer 1-4";
      return false;
    }
  }
  if (j.contains("dest"))
  {
    if (j["dest"].is_string())
      f.dest = routeDestFromName(j["dest"].get<std::string>());
    if (!f.dest)
    {
      error = p + "\"dest\" must be \"pitch\", \"fine\", \"cvLevel\" or \"mixer\"";
      return false;
    }
  }
  if (j.contains("index"))
  {
    f.index = cal::integerIn(j["index"], 0, 8);
    if (!f.index)
    {
      error = p + "\"index\" must be an integer 0-8";
      return false;
    }
  }
  if (j.contains("mode"))
  {
    if (j["mode"].is_string())
      f.mode = pitchModeFromName(j["mode"].get<std::string>());
    if (!f.mode)
    {
      error = p + "\"mode\" must be \"calibrated\" or \"raw\"";
      return false;
    }
  }
  for (const auto& [key, out] : {std::pair<const char*, std::optional<bool>*>{"quantize", &f.quantize}, {"on", &f.on}})
    if (j.contains(key))
    {
      if (!j[key].is_boolean())
      {
        error = p + "\"" + key + "\" must be a boolean";
        return false;
      }
      *out = j[key].get<bool>();
    }
  for (const auto& [key, out] : {std::pair<const char*, std::optional<double>*>{"amount", &f.amount},
                                 {"offset", &f.offset},
                                 {"slewMs", &f.slewMs}})
    if (j.contains(key))
    {
      *out = cal::finiteNumber(j, key);
      if (!*out)
      {
        error = p + "\"" + key + "\" must be a finite number";
        return false;
      }
    }
  return true;
}

}  // namespace detail

// addRoute {source: 1-4, dest, index, mode?, quantize?, on?, amount?, offset?, slewMs?}
inline std::optional<RouteFields> parseAddRoute(const nlohmann::json& j, std::string& error)
{
  RouteFields f;
  if (!detail::readFields(j, "addRoute", f, error))
    return std::nullopt;
  if (!f.source || !f.dest || !f.index)
  {
    error = "addRoute: needs \"source\", \"dest\" and \"index\"";
    return std::nullopt;
  }
  return f;
}

struct EditArgs
{
  uint16_t id{0};
  RouteFields fields;
};

// editRoute {id: 1-65535, any route field}; switching a route off or on is an edit of "on".
inline std::optional<EditArgs> parseEditRoute(const nlohmann::json& j, std::string& error)
{
  const std::optional<int> id = j.contains("id") ? cal::integerIn(j["id"], 1, 65535) : std::nullopt;
  if (!id)
  {
    error = "editRoute: \"id\" must be an integer 1-65535";
    return std::nullopt;
  }
  EditArgs a;
  a.id = uint16_t(*id);
  if (!detail::readFields(j, "editRoute", a.fields, error))
    return std::nullopt;
  return a;
}

// removeRoute {id: 1-65535}
inline std::optional<uint16_t> parseRemoveRoute(const nlohmann::json& j, std::string& error)
{
  const std::optional<int> id = j.contains("id") ? cal::integerIn(j["id"], 1, 65535) : std::nullopt;
  if (!id)
    error = "removeRoute: \"id\" must be an integer 1-65535";
  return id ? std::optional<uint16_t>(uint16_t(*id)) : std::nullopt;
}

struct MixerOutputArgs
{
  int out{1};
  bool on{false};
};

// setMixerOutput {out: 1-8, on: boolean}
inline std::optional<MixerOutputArgs> parseMixerOutput(const nlohmann::json& j, std::string& error)
{
  const std::optional<int> out = j.contains("out") ? cal::integerIn(j["out"], 1, MixerSettings::kOutputs) : std::nullopt;
  if (!out || !j.contains("on") || !j["on"].is_boolean())
  {
    error = "setMixerOutput: needs \"out\" (an integer 1-8) and \"on\" (a boolean)";
    return std::nullopt;
  }
  return MixerOutputArgs{*out, j["on"].get<bool>()};
}

// setInputs {enabled: boolean} (the Device page's switch)
inline std::optional<bool> parseSetInputs(const nlohmann::json& j, std::string& error)
{
  if (!j.contains("enabled") || !j["enabled"].is_boolean())
  {
    error = "setInputs: \"enabled\" must be a boolean";
    return std::nullopt;
  }
  return j["enabled"].get<bool>();
}

struct TrimArgs
{
  int input{1};       // ES-8 input 1..4
  int reference{2};   // the trimmed ES-8 output patched into it, 1..8
};

// startInputTrim {input: 1-4, reference: 1-8}
inline std::optional<TrimArgs> parseStartTrim(const nlohmann::json& j, std::string& error)
{
  const std::optional<int> in = j.contains("input") ? cal::integerIn(j["input"], 1, kEs8Inputs) : std::nullopt;
  const std::optional<int> ref = j.contains("reference") ? cal::integerIn(j["reference"], 1, kEs8Outs) : std::nullopt;
  if (!in || !ref)
  {
    error = "startInputTrim: needs \"input\" (an integer 1-4) and \"reference\" (an integer 1-8)";
    return std::nullopt;
  }
  return TrimArgs{*in, *ref};
}

// ---- the routes against the instance state (main, under mStateMutex) -----------------------------------------

// The id a new route gets: one past the largest id of any role's routes, or, when that is 65535, the smallest unused.
inline uint16_t nextRouteId(const InstanceState& s)
{
  std::vector<uint16_t> ids;
  for (const std::vector<Route>* v : {&s.voice.routes, &s.cv.routes, &s.mixer.routes})
    for (const Route& r : *v)
      ids.push_back(r.id);
  const uint16_t top = ids.empty() ? 0 : *std::max_element(ids.begin(), ids.end());
  if (top < 65535)
    return uint16_t(top + 1);
  for (uint32_t id = 1; id <= 65535; ++id)
    if (std::find(ids.begin(), ids.end(), uint16_t(id)) == ids.end())
      return uint16_t(id);
  return 0;   // unreachable: at most 48 routes exist (8 Voice, 8 CV, 32 Mixer)
}

namespace detail {

inline void apply(Route& r, const RouteFields& f)
{
  if (f.source) r.source = uint8_t(*f.source);
  if (f.dest) r.dest = *f.dest;
  if (f.index) r.index = uint8_t(*f.index);
  if (f.mode) r.mode = *f.mode;
  if (f.quantize) r.quantize = *f.quantize;
  if (f.on) r.on = *f.on;
  if (f.amount) r.amount = routeFloat(*f.amount, kMaxRouteAmount);   // clamped in double: 1e100 is the bound, not inf
  if (f.offset) r.offset = routeFloat(*f.offset, kMaxRouteOffset);
  if (f.slewMs) r.slewMs = routeFloat(*f.slewMs, kMaxRouteSlewMs);
}

// "" when `r` (normalised in place) may stand in the role's list in place of the route with id `replacing` (0: a new
// route), else why not.
inline std::string admit(const InstanceState& s, Route& r, uint16_t replacing)
{
  if (s.role == Role::Clock)
    return "the Clock role has no routes";
  if (!routeDestAllowed(s.role, r.dest))
    return std::string("a ") + routeDestName(r.dest) + " route does not belong to the " + roleName(s.role) + " role";
  if (!normaliseRoute(r))
    return "index " + std::to_string(r.index) + " is out of range for a " + routeDestName(r.dest) + " route";
  const std::vector<Route>& list = roleRoutes(s);
  if (r.dest == RouteDest::Mixer)
  {
    if (!s.mixer.outputs[size_t(r.index - 1)])
      return "ES-8 out " + std::to_string(r.index) + " is not one of the Mixer's outputs";
    const auto n = std::count_if(list.begin(), list.end(),
                                 [&](const Route& o) { return o.id != replacing && o.index == r.index; });
    if (n >= kMaxRoutesPerMixerOutput)
      return "at most " + std::to_string(kMaxRoutesPerMixerOutput) + " routes on ES-8 out " + std::to_string(r.index);
  }
  else
  {
    const auto n = std::count_if(list.begin(), list.end(), [&](const Route& o) { return o.id != replacing; });
    if (n >= kMaxRoutesPerInstance)
      return "at most " + std::to_string(kMaxRoutesPerInstance) + " routes";
  }
  return {};
}

}  // namespace detail

// addRoute on the active role's list. "" and `id` set on success; else the refusal (the caller prefixes
// "addRoute: "), and nothing changed.
inline std::string addRoute(InstanceState& s, const RouteFields& f, uint16_t& id)
{
  Route r;   // the defaults: amount 1, offset 0, no slew, on, Calibrated, not quantized
  detail::apply(r, f);
  r.id = nextRouteId(s);
  if (std::string why = detail::admit(s, r, 0); !why.empty())
    return why;
  mutableRoleRoutes(s)->push_back(r);
  id = r.id;
  return {};
}

// editRoute on the active role's list: the fields given replace the route's; "" on success, else the refusal (the
// caller prefixes "editRoute: "), and nothing changed.
inline std::string editRoute(InstanceState& s, const EditArgs& a)
{
  std::vector<Route>* list = mutableRoleRoutes(s);
  const auto it = list ? std::find_if(list->begin(), list->end(), [&](const Route& r) { return r.id == a.id; })
                       : std::vector<Route>::iterator{};
  if (!list || it == list->end())
    return "no route " + std::to_string(a.id);
  Route r = *it;
  detail::apply(r, a.fields);
  if (std::string why = detail::admit(s, r, a.id); !why.empty())
    return why;
  *it = r;
  return {};
}

// removeRoute from the active role's list (design decision 5: a removed route's contribution leaves at once; the editor
// switches a route off first when it wants the fade).
inline std::string removeRoute(InstanceState& s, uint16_t id)
{
  std::vector<Route>* list = mutableRoleRoutes(s);
  const auto it = list ? std::find_if(list->begin(), list->end(), [&](const Route& r) { return r.id == id; })
                       : std::vector<Route>::iterator{};
  if (!list || it == list->end())
    return "no route " + std::to_string(id);
  list->erase(it);
  return {};
}

// setMixerOutput, whatever the active role (the state keeps every role's settings): on claims ES-8 out `out` for the
// Mixer (the next ports pass); off releases it and removes the routes onto it. Returns how many routes it removed.
inline int setMixerOutput(InstanceState& s, int out, bool on)
{
  s.mixer.outputs[size_t(out - 1)] = on;
  if (on)
    return 0;
  const auto before = s.mixer.routes.size();
  s.mixer.routes.erase(std::remove_if(s.mixer.routes.begin(), s.mixer.routes.end(),
                                      [&](const Route& r) { return r.index == out; }),
                       s.mixer.routes.end());
  return int(before - s.mixer.routes.size());
}

// The ES-8 inputs the active role's routes that are on read: bit i = input i+1. Design §4: the first one asks for the
// inputs; the readers list shows it.
inline uint8_t inputsRead(const InstanceState& s)
{
  uint8_t mask = 0;
  for (const Route& r : roleRoutes(s))
    if (r.on && r.source >= 1 && r.source <= kEs8Inputs)
      mask = uint8_t(mask | (1u << (r.source - 1)));
  return mask;
}

// ---- the route bank (main, PushRoutes) ------------------------------------------------------------------------

// The bank for the settings the render thread holds (`settings`: the RoleSettings last pushed, of the lease in force:
// its ports, tables and the calibrating voice), the active role's routes and the Mixer's claimed outputs (bit i: the
// instance holds "mix<i+1>"). normaliseBank() last; `dropped` is its count (a Mixer route on an output whose claim
// failed, a route past a count). A route of a voice or slot with no port stays in the bank and adds nothing.
inline RouteBank buildBank(const bridge::RoleSettings& settings, const std::vector<Route>& routes, uint8_t mixerClaims,
                           bool resetState, int& dropped)
{
  RouteBank b;
  b.generation = settings.generation;
  b.revision = settings.revision;
  b.resetState = resetState;
  const auto es8Index = [](const std::optional<PortId>& p) {
    return p && p->kind == PortKind::Es8Out ? int8_t(p->index - 1) : int8_t(-1);
  };
  if (settings.role == Role::Voice)
  {
    b.voices = settings.voices;
    for (int v = 0; v < kRouteVoices; ++v)
    {
      const bridge::RoleSettings::Voice& sv = settings.voice[size_t(v)];
      RouteBank::Voice& bv = b.voice[size_t(v)];
      bv.out = v < settings.voices ? es8Index(sv.pitchPort) : int8_t(-1);
      bv.useTable = sv.useTable;
      bv.calibrating = sv.calibrating;
      if (sv.useTable)
        bv.table = sv.table;
    }
  }
  if (settings.role == Role::Cv)
    for (int i = 0; i < kRouteCvSlots; ++i)
    {
      b.cv[size_t(i)].out = es8Index(settings.cv[size_t(i)].port);
      b.cv[size_t(i)].range = settings.cv[size_t(i)].range;
    }
  if (settings.role == Role::Mixer)
    b.mixerOutputs = mixerClaims;
  for (const Route& r : routes)
    if (b.count < kRouteBankCapacity && routeDestAllowed(settings.role, r.dest))
      b.routes[size_t(b.count++)] = r;
  dropped = int(routes.size()) - b.count;
  dropped += normaliseBank(b);
  return b;
}

// Two banks the renderer would treat alike: every field but resetState (a recall's flag rides the next publication
// whatever it holds). Field by field: the struct has padding.
inline bool sameBank(const RouteBank& a, const RouteBank& b)
{
  if (a.generation != b.generation || a.revision != b.revision || a.voices != b.voices || a.mixerOutputs != b.mixerOutputs ||
      a.count != b.count)
    return false;
  for (size_t v = 0; v < a.voice.size(); ++v)
  {
    const RouteBank::Voice &x = a.voice[v], &y = b.voice[v];
    if (x.out != y.out || x.useTable != y.useTable || x.calibrating != y.calibrating || (x.useTable && x.table != y.table))
      return false;
  }
  for (size_t i = 0; i < a.cv.size(); ++i)
    if (a.cv[i].out != b.cv[i].out || a.cv[i].range != b.cv[i].range)
      return false;
  for (int i = 0; i < a.count; ++i)
  {
    const Route &x = a.routes[size_t(i)], &y = b.routes[size_t(i)];
    if (x.id != y.id || x.source != y.source || x.dest != y.dest || x.index != y.index || x.mode != y.mode ||
        x.quantize != y.quantize || x.on != y.on || x.amount != y.amount || x.offset != y.offset || x.slewMs != y.slewMs)
      return false;
  }
  return true;
}

// The route ids behind a takeRouteClips() word: bit i is the bank's route i.
inline std::vector<uint16_t> clippedIds(const RouteBank& bank, uint32_t bits)
{
  std::vector<uint16_t> ids;
  for (int i = 0; i < bank.count && i < 32; ++i)
    if (bits & (1u << i))
      ids.push_back(bank.routes[size_t(i)].id);
  return ids;
}

// ---- a bank's recall (PushRoutes) ----------------------------------------------------------------------------

// What PushRoutes builds a bank from: the routes, the wants they are validated with and the state-load count, read in
// ONE mStateMutex scope (Codex round 1 #5). A state load replaces the state and counts itself under that mutex, so the
// count read here is exactly the load these routes came from: the bank built from them serves that count and no other
// (a load counted after the scope stays owed, and its own routes go out with resetState in the next bank).
struct RouteCapture
{
  std::vector<Route> routes;
  uint32_t recalls{0};
};
template <class Mutex, class Read>
inline RouteCapture captureRoutes(Mutex& stateMutex, const std::atomic<uint32_t>& recalls, Read&& read)
{
  std::lock_guard<Mutex> lock(stateMutex);
  RouteCapture c;
  c.recalls = recalls.load(std::memory_order_acquire);
  read(c);   // the routes and the wants, from the state the count belongs to
  return c;
}
// Main only. served: the count the last pushed bank served (its resetState was set when the count it captured was not).
struct RecallBook
{
  uint32_t served{0};
  bool owed(const RouteCapture& c) const { return c.recalls != served; }
  void pushed(const RouteCapture& c) { served = c.recalls; }
};

// ---- the inputs' enable decision (main, OnIdle) --------------------------------------------------------------

enum class InputsStep : uint8_t { None, Enable, Ask, Deny };

struct InputsFacts
{
  bool noDevice{false};           // RACKBRIDGE_NO_DEVICE: auval and the smoke test never reach AVCaptureDevice
  bool hardwareRequested{false};  // this instance rendered in real time (OnIdle asked for the hardware): never at load
  bool allowed{true};             // StudioConfig::inputsAllowed, the Device page's switch
  uint8_t wanted{0};              // inputsRead(): the routes that are on read these inputs
  bool latchOn{false};            // BridgeStatus::inputsEnabled
  bool asking{false};             // this instance's requestAccessForMediaType: is pending
  bool denied{false};             // the permission was refused; until Retry
  long micStatus{0};              // AVAuthorizationStatus as its raw value (cal::micAction)
};

// Enable: Bridge::setInputsEnabled(true) (authorised); Ask: requestAccessForMediaType:, Enable on the answer, Deny on a
// refusal; Deny: the notice and Retry (design §9). None while nothing is owed. The microphone status is read only
// when everything else asks for the inputs, so an instance without routes never touches AVCaptureDevice.
inline InputsStep inputsStep(const InputsFacts& f)
{
  if (f.noDevice || !f.hardwareRequested || !f.allowed || f.wanted == 0 || f.latchOn || f.asking || f.denied)
    return InputsStep::None;
  switch (cal::micAction(f.micStatus))
  {
    case cal::MicAction::Start: return InputsStep::Enable;
    case cal::MicAction::Ask: return InputsStep::Ask;
    case cal::MicAction::Refuse: return InputsStep::Deny;
  }
  return InputsStep::None;
}

// Whether the decision needs the microphone status at all (OnIdle reads it only then).
inline bool inputsNeedMic(const InputsFacts& f)
{
  return !(f.noDevice || !f.hardwareRequested || !f.allowed || f.wanted == 0 || f.latchOn || f.asking || f.denied);
}

// requestInputs (Retry, Turn on; Codex round 1 #8): requested is not active. With the latch on, the device running
// and no input read (a failed plan or stream-usage write started the client output-only: status().inputError), the
// press restarts once (Bridge::retryInputs); otherwise it asks for the inputs as before (ServiceInputs). Nothing
// retries by itself: one press, at most one restart.
enum class InputsRequest : uint8_t { Ask, Restart };
inline InputsRequest inputsRequest(bool latchOn, bool running, bool inputsOn)
{
  return latchOn && running && !inputsOn ? InputsRequest::Restart : InputsRequest::Ask;
}

// ---- which instances read which input (design §8: the Inputs section's readers) -------------------------------

// Process-wide (one per plug-in image, like the bridge): every instance's main thread sets its own entry (its label and
// the inputs its routes read) and erases it in its destructor, which the AUv2 may run off main (the host's disposal
// thread); any instance lists them. A small mutex, never taken on the render or io thread, so any of those may block on
// it briefly.
class InputReaders
{
public:
  void set(uint32_t id, const std::string& label, uint8_t mask)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mask == 0)
      entries_.erase(id);
    else
      entries_[id] = {label, mask};
  }
  void erase(uint32_t id) { set(id, {}, 0); }
  // Per input 1..4, the labels of the instances whose routes read it, in instance id order.
  std::array<std::vector<std::string>, kEs8Inputs> labels() const
  {
    std::lock_guard<std::mutex> lock(mutex_);
    std::array<std::vector<std::string>, kEs8Inputs> out;
    for (const auto& [id, e] : entries_)
      for (int i = 0; i < kEs8Inputs; ++i)
        if (e.second & (1u << i))
          out[size_t(i)].push_back(e.first);
    return out;
  }

private:
  mutable std::mutex mutex_;
  std::map<uint32_t, std::pair<std::string, uint8_t>> entries_;
};

// The image's one list; leaked like the bridge (no static destructor runs at unload).
inline InputReaders& sharedInputReaders()
{
  static InputReaders* readers = new InputReaders;
  return *readers;
}

// ---- clip lights (design §8, decision 13) ---------------------------------------------------------------------

// The io core publishes clip counts (inputs, outputs) that restart at every device start; a light is on while a count
// moved within the last kHoldSeconds. Route clips arrive as ids (clippedIds). Main thread, one per instance.
struct ClipHold
{
  static constexpr double kHoldSeconds = 1.0;
  uint32_t generation{0};
  std::array<uint32_t, kEs8Inputs> inputCounts{};
  std::array<uint32_t, kEs8Outs> outputCounts{};
  std::array<double, kEs8Inputs> inputUntil{};
  std::array<double, kEs8Outs> outputUntil{};
  std::map<uint16_t, double> routeUntil;

  // One read of the counts (generation 0: nothing published, nothing changes). A new generation takes its counts as
  // the baseline (they restarted).
  void update(uint32_t gen, const std::array<uint32_t, kEs8Inputs>& in, const std::array<uint32_t, kEs8Outs>& outs,
              const std::vector<uint16_t>& routeIds, double now)
  {
    for (auto it = routeUntil.begin(); it != routeUntil.end();)   // an expired light is dropped (ids are not reused soon)
      it = now < it->second ? std::next(it) : routeUntil.erase(it);
    for (uint16_t id : routeIds)
      routeUntil[id] = now + kHoldSeconds;
    if (gen == 0)
      return;
    const bool baseline = gen != generation;
    for (size_t i = 0; i < in.size(); ++i)
    {
      if (!baseline && in[i] != inputCounts[i])
        inputUntil[i] = now + kHoldSeconds;
      inputCounts[i] = in[i];
    }
    for (size_t i = 0; i < outs.size(); ++i)
    {
      if (!baseline && outs[i] != outputCounts[i])
        outputUntil[i] = now + kHoldSeconds;
      outputCounts[i] = outs[i];
    }
    generation = gen;
  }
  void forgetRoute(uint16_t id) { routeUntil.erase(id); }   // removeRoute: the light goes with the route
  bool input(int i, double now) const { return now < inputUntil[size_t(i)]; }
  bool output(int i, double now) const { return now < outputUntil[size_t(i)]; }
  std::vector<uint16_t> routes(double now) const
  {
    std::vector<uint16_t> ids;
    for (const auto& [id, until] : routeUntil)
      if (now < until)
        ids.push_back(id);
    return ids;
  }
};

// ---- the input trim run (design §7) --------------------------------------------------------------------------

// What startInputTrim checks, gathered by the plug-in on main.
struct TrimFacts
{
  bool noDevice{false};
  uint32_t instanceId{0};
  bool bridgeRunning{false};
  bool inputsOn{false};              // BridgeStatus::inputsOn: the running client reads the ES-8 inputs
  bool inputMapped{true};            // the input has a device channel (StudioConfig::es8InDeviceChannels)
  bool referenceIsEs5Data{false};    // the reference is ES-8 out 7 while the ES-5 is enabled
  int reference{0};                  // ES-8 out 1..8, for the texts
  bool referenceUntrimmed{false};    // its output trim is the identity (scale 1, offset 0): never measured with the DMM
  bool active{true};                 // activated and not suspended (no bypass, no offline render in force)
  bool panelOpen{false};             // this instance's calibration panel is open (M3)
  bool trimming{false};              // this instance runs a trim already
  std::optional<cal::Hold> holder;   // Bridge::status().calibration: any run in this process
  bool settled{true};                // no ports pass pending, the generation handled (openRefusal's rule)
};

// "" when startInputTrim may go ahead, else the reason (HandleCommand prefixes "startInputTrim: "); the first that
// fails is the one shown.
inline std::string trimRefusal(const TrimFacts& f)
{
  if (f.noDevice)
    return "device disabled";
  if (f.instanceId == 0)
    return "no instance slot";
  if (!f.bridgeRunning)
    return "bridge stopped";
  if (!f.inputsOn)
    return "the inputs are off";
  if (!f.inputMapped)
    return "the input has no device channel";
  if (f.referenceIsEs5Data)
    return "ES-8 out 7 carries the ES-5's data";
  // Design §7: the reference is a DMM-trimmed output; its accuracy is the trim's limit (fable review, v7). An untrimmed
  // one would pass its own checks (measured through the same output) and store its error in every route.
  if (f.referenceUntrimmed)
    return "ES-8 out " + std::to_string(f.reference) + " has no DMM trim (docs/testing/m2-output-trim.md)";
  if (!f.active)
    return "the instance is deactivated, bypassed or rendering offline";
  if (f.panelOpen)
    return "close the calibration panel first";
  if (f.trimming)
    return "an input trim is running";
  if (f.holder)
    return cal::holderText(f.holder->voice, f.holder->label);
  if (!f.settled)
    return "the ports are being updated; try again";
  return {};
}

// The tokens a trim run takes at its start and its result's commit compares (M3's save protocol, Codex round 1 #3):
// mCalEpoch (read inside mStateMutex with the state), the bridge generation and the output client's invalidation token
// (Bridge::clientInvalidations, read before the facts). The commit, under mStateMutex, reads them again.
struct TrimTokens
{
  uint64_t epoch{0};
  uint32_t generation{0};
  uint32_t device{0};
};
// nullptr: the result may be stored; else why not (epochCause: mCalEpochCause, nullptr = a state load). The device
// token reads as the bridge stopped: a teardown began whose event main has not run yet.
inline const char* trimCommitStale(const TrimTokens& taken, const TrimTokens& now, const char* epochCause)
{
  if (now.generation != taken.generation)
    return cal::kDeviceRestarted;
  if (now.epoch != taken.epoch)
    return epochCause ? epochCause : cal::kStateLoaded;
  if (now.device != taken.device)
    return cal::kBridgeStopped;
  return nullptr;
}

// The plug-in's side of the input hold (design §7 step 6; Codex rounds 1 and 2, #7, #1, #3). The hold belongs to the
// run (Bridge::holdInput: instance, run token, generation, input) and its release is the bridge's (releaseInputWhenClear:
// the measurement hold stays taken until it completes; nothing releases on a timeout). Entry: the run starts only once
// the io thread acknowledged the hold's fade (every route reading the input at zero) and the reference is claimed.
// Exit: the reference is dropped first (its shrink zeroes the output); once the grant without it is reported the
// plug-in says so once (Bridge::inputSourceGone), and the bridge then fences one round trip before it lifts the hold.
// The AUv2's disposal cannot wait for OnIdle: the destructor detaches (the retirement's acknowledgement is the source
// gone) and waits, bounded, for the bridge (waitInputRelease); an unfinished release stays the bridge's.
enum class TrimHoldStep : uint8_t { Wait, Start, SourceGone };
struct TrimHoldFacts
{
  bool releasing{false};       // the run ended; the plug-in has not yet reported its reference gone
  bool entrySettled{false};    // Bridge::holdSettled(the take's ticket)
  bool referenceClaimed{false};   // Claimed("reference") is the run's output (exit: any "reference" claim)
  bool leaseCurrent{false};    // LeaseCurrent(wants): the grant for these wants is reported
};
inline TrimHoldStep trimHoldStep(const TrimHoldFacts& f)
{
  if (!f.releasing)
    return f.entrySettled && f.referenceClaimed && f.leaseCurrent ? TrimHoldStep::Start : TrimHoldStep::Wait;
  if (f.referenceClaimed || !f.leaseCurrent)
    return TrimHoldStep::Wait;   // the reference still drives its output, or its shrink is not reported yet
  return TrimHoldStep::SourceGone;
}

// The run's hold identity on the plug-in side (Codex round 3 #1): the run token is fixed at the take and kept apart
// from the panel's callback session, which EndTrim advances before it releases anything. Every bridge call about the
// hold carries that token; a repeated end (Cancel then close, close twice) calls nothing again. B is Bridge, or a test
// fake: uint32_t holdInput(id, run, input), void releaseInputWhenClear(id, run), void inputSourceGone(id, run).
template <class B>
class TrimHold
{
public:
  // TakeTrim: the hold for this run (its ticket; 0: refused, nothing kept). While a run holds it or its release is
  // pending, 0 and nothing changes (the bridge is not asked): that run's end and release keep their token.
  uint32_t take(B& b, uint32_t id, uint64_t run, int input, uint32_t generation)
  {
    if (held_ || releasing_)
      return 0;
    const uint32_t ticket = b.holdInput(id, run, input);
    if (ticket == 0)
      return 0;
    run_ = run;
    generation_ = generation;
    held_ = true;
    return ticket;
  }
  // EndTrim, every end: the release is the bridge's from here (once).
  void end(B& b, uint32_t id)
  {
    if (!held_)
      return;
    held_ = false;
    releasing_ = true;
    b.releaseInputWhenClear(id, run_);
  }
  // ServiceTrimRelease: the grant without the reference is reported (once); then the bridge fences and releases.
  void sourceGone(B& b, uint32_t id)
  {
    if (!releasing_)
      return;
    b.inputSourceGone(id, run_);
    *this = TrimHold{};
  }
  // Another generation (the bridge discarded the release) or a disposal (the detach is the reference gone). A run still
  // held ends first, so its release reaches the bridge (keyed by its token: an obsolete one is discarded there).
  void forget(B& b, uint32_t id)
  {
    end(b, id);
    *this = TrimHold{};
  }
  bool held() const { return held_; }
  bool releasing() const { return releasing_; }
  uint64_t run() const { return run_; }
  uint32_t generation() const { return generation_; }

private:
  uint64_t run_{0};
  uint32_t generation_{0};
  bool held_{false};
  bool releasing_{false};
};

// The record Bridge::saveInputTrim stores (design §7 step 5): the fit, the device, the reference output with the trim
// it had when the run measured (StudioConfig::es8OutScale/es8OutOffset), the check residuals and the date.
inline InputTrim makeInputTrim(const std::string& deviceUid, int input, const InputTrimFit& fit, int reference,
                               const StudioConfig& c, const std::array<double, 2>& checkMv, const std::tm& local)
{
  InputTrim t;
  t.deviceUid = deviceUid;
  t.input = input;
  t.gain = fit.gain;
  t.offset = fit.offset;
  t.reference = "es8.out" + std::to_string(reference);
  t.referenceScale = c.es8OutScale[size_t(reference - 1)];
  t.referenceOffset = c.es8OutOffset[size_t(reference - 1)];
  t.checkMv = checkMv;
  t.date = cal::sidecarDate(local);
  return t;
}

}  // namespace rackbridge::plugin::routes
