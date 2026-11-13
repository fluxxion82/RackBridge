#pragma once

// M4's plug-in side, its pure parts (design §3, §4, §7, §8): the route commands' payloads and their rules against the
// instance state, the route bank main publishes (built from the settings the render thread holds), the inputs'
// enable decision (the microphone included), the process-wide list of which instances read which input, the clip
// lights' hold, and the input trim run's refusals and stored record. M5 (its design §4, §5, §7, §8): the generator
// sources and the Voice aux destination in the route commands, setModulator, and the generators, gates and Aux ports
// in the bank. RackBridge.mm (main thread; the readers list
// from any instance's main) calls them from HandleCommand, OnIdle, PushRoutes and BuildSnapshot;
// tests/route_commands_test.cpp tests them with plain clang++ (tests/run_route_commands.sh, part of check.sh --plugin):
// the commands arrive through OnMessage, which no automated host reaches (M2 errata, Task 16).
// Header-only; no iPlug2, Foundation or AVFoundation; from the bridge only the header-only RoleSettings.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <initializer_list>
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
#include "rackbridge/modulators.h"
#include "rackbridge/ports.h"
#include "rackbridge/routes.h"
#include "rackbridge/studio_table.h"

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
  std::optional<int> source;          // a RouteSource 1..8: ES-8 input 1..4, LFO 1..2 (5, 6), Env 1..2 (7, 8); M7: or a name
  std::string input;                  // M7: the input port a string `source` names ("" for a wire number: 1..4 are es8.in1..4)
  std::optional<RouteDest> dest;      // "pitch", "fine", "aux" (M5), "cvLevel", "mixer"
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
    // M7: the editor's wire numbers keep their v0.1 meaning (1..4: ES-8 in 1..4, the migrated module's inputs); a
    // string names a generator ("lfo1") or any input port ("es9.in11"), resolved when the bank is built.
    if (j["source"].is_string())
    {
      const std::string name = j["source"].get<std::string>();
      if (const int g = routeSourceFromName(name); g > kEs8Inputs)
        f.source = g;
      else if ((isInputPortName(name) && !PortName::from(name).empty()) || g != 0)   // review fix (Opus Tasks 4-5 #1):
      {                                                                              // a name too long to keep names no port
        f.source = int(RouteSource::In1);
        f.input = name;
      }
    }
    else
      f.source = cal::integerIn(j["source"], 1, int(RouteSource::Env2));
    if (!f.source)
    {
      error = p + "\"source\" must be an integer 1-8";
      return false;
    }
  }
  if (j.contains("dest"))
  {
    if (j["dest"].is_string())
      f.dest = routeDestFromName(j["dest"].get<std::string>());
    if (!f.dest)
    {
      error = p + "\"dest\" must be \"pitch\", \"fine\", \"aux\", \"cvLevel\" or \"mixer\"";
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

// addRoute {source: 1-8, dest, index, mode?, quantize?, on?, amount?, offset?, slewMs?}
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

namespace detail {
// M7 Task 17a: a string naming an output (input) port that a PortName can hold.
inline std::optional<std::string> outputPortName(const nlohmann::json& v)
{
  if (!v.is_string() || !isOutputPortName(v.get<std::string>()) || PortName::from(v.get<std::string>()).empty())
    return std::nullopt;
  return v.get<std::string>();
}
inline std::optional<std::string> inputPortName(const nlohmann::json& v)
{
  if (!v.is_string() || !isInputPortName(v.get<std::string>()) || PortName::from(v.get<std::string>()).empty())
    return std::nullopt;
  return v.get<std::string>();
}
inline std::string es8Out(int n) { return "es8.out" + std::to_string(n); }
}  // namespace detail

struct MixerOutputArgs
{
  int slot{1};        // 1..8
  std::string port;   // the slot's port; "" empties it
  bool numeric{false};   // v0.1's {out, on} form (T17a-3: mixerOutputRefusal)
};

// setMixerOutput {slot: 1-8, port: name or null} (M7 Task 17a, Decision 38); v0.1's {out: 1-8, on: boolean} is still
// accepted: slot n, es8.out<n> on, empty off.
inline std::optional<MixerOutputArgs> parseMixerOutput(const nlohmann::json& j, std::string& error)
{
  if (j.contains("slot"))
  {
    const std::optional<int> slot = cal::integerIn(j["slot"], 1, MixerSettings::kOutputs);
    const std::optional<std::string> port =
        !j.contains("port") ? std::nullopt : j["port"].is_null() ? std::optional<std::string>("") : detail::outputPortName(j["port"]);
    if (!slot || !port)
    {
      error = "setMixerOutput: needs \"slot\" (an integer 1-8) and \"port\" (an output port name or null)";
      return std::nullopt;
    }
    return MixerOutputArgs{*slot, *port};
  }
  const std::optional<int> out = j.contains("out") ? cal::integerIn(j["out"], 1, MixerSettings::kOutputs) : std::nullopt;
  if (!out || !j.contains("on") || !j["on"].is_boolean())
  {
    error = "setMixerOutput: needs \"out\" (an integer 1-8) and \"on\" (a boolean)";
    return std::nullopt;
  }
  return MixerOutputArgs{*out, j["on"].get<bool>() ? detail::es8Out(*out) : std::string(), true};
}

struct TestLevelArgs
{
  std::string port;              // the output to arm
  std::optional<double> volts;   // nullopt: disarm; finite, not yet clamped (testLevelVolts)
};

// testLevel {port: name, volts: number or null} (M7 Task 17a, Decision 38); {out: 1-8} is es8.out<n>.
inline std::optional<TestLevelArgs> parseTestLevel(const nlohmann::json& j, std::string& error)
{
  TestLevelArgs a;
  if (j.contains("port"))
  {
    const std::optional<std::string> port = detail::outputPortName(j["port"]);
    if (!port)
    {
      error = "testLevel: \"port\" must be an output port name";
      return std::nullopt;
    }
    a.port = *port;
  }
  else
  {
    const std::optional<int> out = j.contains("out") ? cal::integerIn(j["out"], 1, kEs8Outs) : std::nullopt;
    if (!out)
    {
      error = "testLevel: \"out\" must be an integer 1-8";
      return std::nullopt;
    }
    a.port = detail::es8Out(*out);
  }
  if (!j.contains("volts") || (!j["volts"].is_null() && !j["volts"].is_number()))
  {
    error = "testLevel: \"volts\" must be a number or null";
    return std::nullopt;
  }
  if (j["volts"].is_number())
  {
    const double v = j["volts"].get<double>();
    if (!std::isfinite(v))
    {
      error = "testLevel: \"volts\" must be finite";
      return std::nullopt;
    }
    a.volts = v;
  }
  return a;
}

// Decision 56 (Task 17a): a test level clamps to +-min(10, the port's volts at full scale); a port without volts (a Cv12
// or gate port: 0) keeps the nominal +-10 V. The level sent stays nominal (volts x kFsPerVolt: the port's gain makes it
// volts at the jack).
inline double testLevelVolts(double volts, double portVoltsFs)
{
  const double top = std::min(10.0, portVoltsFs > 0.0 ? portVoltsFs : 10.0);
  return std::clamp(volts, -top, top);
}

// T17a-1: testLevel's arming on the instance's resolver: a port of this instance's device that carries a level (never a
// gate: the renderer drops a SetCv on one, and the page would show it armed), clamped by testLevelVolts to its volts at
// full scale, an ESX-8CV output (Cv12) to its range (cv12RangeVolts: +-5.33 V calibrated, +-9.3 V wide). `studio` is the
// one the resolver's table was built from (its modules by index).
struct TestLevelArm
{
  double volts{0.0};
  std::string error;   // "" when armed
};
inline TestLevelArm armTestLevel(const StudioPortResolver& ports, const Studio& studio, const std::string& name, double volts)
{
  const std::optional<PortId> p = ports.output(name);
  if (!p)
    return {0.0, "testLevel: unknown port \"" + name + "\""};
  const TableOutput* t = ports.table().output(portOrdinal(*p));
  if (!ports.carriesLevels(*p))
    return {0.0, "testLevel: " + (t ? t->label : name) + " cannot carry a level"};
  double fs = t ? t->voltsFs : 0.0;
  if (t && t->kind == JackKind::Cv12 && t->module >= 0 && size_t(t->module) < studio.modules.size())
    fs = cv12RangeVolts(studio.modules[size_t(t->module)].range);
  return {testLevelVolts(volts, fs), {}};
}

struct OutputTrimArgs
{
  std::string port;
  double scale{1.0}, offset{0.0};   // finite; setStudioOutputTrim clamps them
};

// setOutputTrim {port: name, scale, offset} (M7 Task 17a, Decision 38; Task 18: the numeric {out: 1-8} form went).
inline std::optional<OutputTrimArgs> parseSetOutputTrim(const nlohmann::json& j, std::string& error)
{
  // M7 Task 18: v0.1's numeric form ({out: n}) went with setDevice and setEs5 (Decision 39): the port by name only.
  OutputTrimArgs a;
  const std::optional<std::string> port = j.contains("port") ? detail::outputPortName(j["port"]) : std::nullopt;
  if (!port)
  {
    error = "setOutputTrim: \"port\" must be an output port name";
    return std::nullopt;
  }
  a.port = *port;
  if (!j.contains("scale") || !j["scale"].is_number() || !j.contains("offset") || !j["offset"].is_number())
  {
    error = "setOutputTrim: \"scale\" and \"offset\" must be numbers";
    return std::nullopt;
  }
  a.scale = j["scale"].get<double>();
  a.offset = j["offset"].get<double>();
  if (!std::isfinite(a.scale) || !std::isfinite(a.offset))
  {
    error = "setOutputTrim: \"scale\" and \"offset\" must be finite";
    return std::nullopt;
  }
  return a;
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
  std::string inputPort;       // the input port to trim (M7 Task 17a: by name)
  std::string referencePort;   // the trimmed output patched into it
};

// startInputTrim {inputPort: name, referencePort: name} (M7 Task 17a, Decision 38). v0.1's {input: 1-4, reference: 1-8}
// is still accepted: the instance's device's input n (`ports`; es8.in<n> on the migrated studio, and when the device has
// no input n) and es8.out<n>.
inline std::optional<TrimArgs> parseStartTrim(const nlohmann::json& j, std::string& error, const StudioPortResolver& ports)
{
  if (j.contains("inputPort") || j.contains("referencePort"))
  {
    const std::optional<std::string> in = j.contains("inputPort") ? detail::inputPortName(j["inputPort"]) : std::nullopt;
    const std::optional<std::string> ref = j.contains("referencePort") ? detail::outputPortName(j["referencePort"]) : std::nullopt;
    if (!in || !ref)
    {
      error = "startInputTrim: needs \"inputPort\" (an input port name) and \"referencePort\" (an output port name)";
      return std::nullopt;
    }
    return TrimArgs{*in, *ref};
  }
  const std::optional<int> in = j.contains("input") ? cal::integerIn(j["input"], 1, kEs8Inputs) : std::nullopt;
  const std::optional<int> ref = j.contains("reference") ? cal::integerIn(j["reference"], 1, kEs8Outs) : std::nullopt;
  if (!in || !ref)
  {
    error = "startInputTrim: needs \"input\" (an integer 1-4) and \"reference\" (an integer 1-8)";
    return std::nullopt;
  }
  std::string input = "es8.in" + std::to_string(*in);
  const std::vector<int> ins = ports.table().deviceInputs(ports.device());
  if (size_t(*in) <= ins.size())
    if (const TableInput* t = ports.table().input(ins[size_t(*in - 1)]))
      input = t->name;
  return TrimArgs{input, detail::es8Out(*ref)};
}

// ---- the routes against the instance state (main, under mStateMutex) -----------------------------------------

// The id a new route gets: one past the largest id of any role's routes and of `reserved` (M6: the routes still fading
// out, FadingRoutes::ids, whose ids must not come back while the renderer fades them), or, when that is 65535, the
// smallest unused.
inline uint16_t nextRouteId(const InstanceState& s, const std::vector<uint16_t>& reserved = {})
{
  std::vector<uint16_t> ids = reserved;
  for (const std::vector<Route>* v : {&s.voice.routes, &s.cv.routes, &s.mixer.routes})
    for (const Route& r : *v)
      ids.push_back(r.id);
  const uint16_t top = ids.empty() ? 0 : *std::max_element(ids.begin(), ids.end());
  if (top < 65535)
    return uint16_t(top + 1);
  for (uint32_t id = 1; id <= 65535; ++id)
    if (std::find(ids.begin(), ids.end(), uint16_t(id)) == ids.end())
      return uint16_t(id);
  return 0;   // unreachable: at most 48 routes exist (8 Voice, 8 CV, 32 Mixer) and a few fading
}

namespace detail {

inline void apply(Route& r, const RouteFields& f)
{
  if (f.source)
  {
    // M7: an input route keeps its input's name (the wire's ES-8 in n is es8.in<n>); a generator route names none.
    const bool input = isInputSource(uint8_t(*f.source));
    r.source = input ? uint8_t(RouteSource::In1) : uint8_t(*f.source);
    r.input = !input ? PortName{} : PortName::from(f.input.empty() ? "es8.in" + std::to_string(*f.source) : f.input);
  }
  if (f.dest) r.dest = *f.dest;
  if (f.index) r.index = uint8_t(*f.index);
  if (f.mode) r.mode = *f.mode;
  if (f.quantize) r.quantize = *f.quantize;
  if (f.on) r.on = *f.on;
  if (f.amount) r.amount = routeFloat(*f.amount, kMaxRouteAmount);   // clamped in double: 1e100 is the bound, not inf
  if (f.offset) r.offset = routeFloat(*f.offset, kMaxRouteOffset);
  if (f.slewMs) r.slewMs = routeFloat(*f.slewMs, kMaxRouteSlewMs);
}

// "a pitch route", "an aux route".
inline std::string routeNoun(RouteDest d)
{
  const std::string name = routeDestName(d);
  return (name.front() == 'a' ? "an " : "a ") + name + " route";
}

// "" when `r` (normalised in place) may stand in the role's list in place of the route with id `replacing` (0: a new
// route; `previousSource` is that route's source before the edit), else why not. M5: a Voice's destinations are all
// per voice (pitch, fine, aux), so a Gate envelope's per-voice copies always have a voice to give (part 1 decision 12);
// outside a Voice a Gate envelope reads 0 V, and only a hand-edited state can hold one (setModulator refuses it), so a
// new route reading it, or an edit that moves a route onto it, is refused. A route already reading it stays (it reads
// 0 V) and its other fields can still be edited: switched off, adjusted (decision 21).
inline std::string admit(const InstanceState& s, Route& r, uint16_t replacing, int previousSource = -1)
{
  if (s.role == Role::Clock)
    return "the Clock role has no routes";
  if (!routeDestAllowed(s.role, r.dest))
    return routeNoun(r.dest) + " does not belong to the " + roleName(s.role) + " role";
  if (!normaliseRoute(r))
    return "index " + std::to_string(r.index) + " is out of range for " + routeNoun(r.dest);
  if (const int e = envOfSource(r.source); e >= 0 && (replacing == 0 || int(r.source) != previousSource) &&
                                           s.role != Role::Voice && roleMod(s).env[size_t(e)].trigger == EnvTrigger::Gate)
    return "Env " + std::to_string(e + 1) + " is a Gate envelope: only a Voice instance has gates";
  const std::vector<Route>& list = roleRoutes(s);
  if (r.dest == RouteDest::Mixer)
  {
    if (s.mixer.outputPorts[size_t(r.index - 1)].empty())   // M7: index is the slot (the editor's ES-8 out n is slot n)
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
// "addRoute: "), and nothing changed. `reserved`: ids not to hand out (M6: FadingRoutes::ids).
inline std::string addRoute(InstanceState& s, const RouteFields& f, uint16_t& id, const std::vector<uint16_t>& reserved = {})
{
  Route r;   // the defaults: offset 0, no slew, Calibrated, not quantized (M6: off and at amount 0, below)
  r.on = false;   // M6 (owner decision 5): born off: it reads no input and moves nothing until the editor switches it on
  r.amount = 0.f;   // M6 (fable round 1 #6): and at depth 0, so switching it on moves nothing until the depth is raised
  detail::apply(r, f);
  r.id = nextRouteId(s, reserved);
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
  if (std::string why = detail::admit(s, r, a.id, int(it->source)); !why.empty())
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

// M6 (owner decision 5, review B4): a removed route fades out before it leaves the rack. removeRoute takes it out of the
// state at once (the snapshot, the saved state and the eight-route count never see it again); PushRoutes keeps it in
// the bank, switched off, so the renderer fades it over 10 ms on the same route key (id, source, destination, index,
// mode), and drops it once the io thread has rendered the first bank that carried it for a whole fade (Codex gate 2 #2:
// counted in rendered frames by the io core, Bridge::routeFadeSettled, never in wall-clock time from the push, so a late
// io thread or a bank following at once cannot cut it). Codex plan round 1 #7: its id is not handed
// out again meanwhile (addRoute's `reserved`), and it keeps its place in the bank when the role's count is full again:
// a route the last bank did not carry on the same key (a new one, born off, an undone removal, or, Codex plan round 2
// #3, one moved onto another output or source) waits for the fade instead. A state load or a role change drops them
// (clear). Main only.
struct FadingRoutes
{
  // A route a bank carried, removed from the state: it fades.
  void add(Route r)
  {
    r.on = false;
    entries.push_back(Entry{r, std::nullopt});
  }
  // A route removed from the state (removeRoute, a restore): it fades only when the last pushed bank (`published`:
  // bankRoutes) carried it; one no bank carried (deferred, or added and removed between banks) has nothing to fade and
  // would only take an audible route's place (Codex plan round 3 #2). Matched by id (review 6-12 #2): what fades is the
  // version that bank carried, which the renderer plays, so a route edited (another key) and removed before the next
  // bank still fades rather than stepping out.
  void retire(const Route& r, const std::vector<Route>& published)
  {
    const auto it = std::find_if(published.begin(), published.end(), [&](const Route& p) { return p.id == r.id; });
    if (it != published.end())
      add(*it);
  }
  // M7: an input route's source is its input's name (the state keeps "an input" and the name; a bank the resolved index).
  static bool sameKey(const Route& a, const Route& b)
  {
    const bool sameSource = isInputSource(a.source) && isInputSource(b.source) ? routeInputName(a) == routeInputName(b)
                                                                               : a.source == b.source;
    return a.id == b.id && sameSource && a.dest == b.dest && a.index == b.index && a.mode == b.mode;
  }
  // The routes the next bank carries, within the role's count (Voice, CV: eight in all; Mixer: four per output): the
  // state's routes the last bank carried on the same route key (`published`: its routes, bankRoutes; the renderer's key
  // is id, source, destination, index and mode), then the fading routes, then the state's other routes, each only while
  // there is room (Codex plan round 3 #2: the selection itself keeps the count, so the bank's normalisation never drops
  // a route), in the state's order; one there is no room for waits for the next bank (`expire` asks for it once a fade
  // is done). The fading routes go last in the list.
  std::vector<Route> withFading(const std::vector<Route>& routes, Role role, const std::vector<Route>& published = {}) const
  {
    const auto carried = [&](const Route& r) {
      return std::any_of(published.begin(), published.end(), [&](const Route& p) { return sameKey(p, r); });
    };
    const auto inState = [&](const Route& f) { return std::any_of(routes.begin(), routes.end(), [&](const Route& r) { return r.id == f.id; }); };
    const auto room = [&](const std::vector<Route>& in, const Route& r) {
      const auto n = role == Role::Mixer ? std::count_if(in.begin(), in.end(), [&](const Route& o) { return o.index == r.index; })
                                         : std::ptrdiff_t(in.size());
      return n < (role == Role::Mixer ? kMaxRoutesPerMixerOutput : kMaxRoutesPerInstance);
    };
    std::vector<Route> taken;   // what the count already holds: the carried routes, then the fading ones
    std::vector<uint16_t> kept;
    for (const Route& r : routes)
      if (carried(r) && room(taken, r))
      {
        taken.push_back(r);
        kept.push_back(r.id);
      }
    std::vector<Route> fading;
    for (const Entry& e : entries)
      if (!inState(e.route) && room(taken, e.route))
      {
        taken.push_back(e.route);
        fading.push_back(e.route);
      }
    std::vector<Route> out;
    for (const Route& r : routes)
      if (std::find(kept.begin(), kept.end(), r.id) != kept.end())
        out.push_back(r);
      else if (!carried(r) && room(taken, r))
      {
        taken.push_back(r);
        out.push_back(r);
      }
    out.insert(out.end(), fading.begin(), fading.end());
    return out;
  }
  // The fading routes' ids (addRoute's `reserved`).
  std::vector<uint16_t> ids() const
  {
    std::vector<uint16_t> v;
    for (const Entry& e : entries)
      v.push_back(e.route.id);
    return v;
  }
  // The bank of sequence `seq` (Bridge::publishRoutes) carries them: pushed now, or already published and unchanged
  // (bankOwed). Each route not yet published waits on that bank.
  void published(uint32_t seq)
  {
    for (Entry& e : entries)
      if (!e.seq)
        e.seq = seq;
  }
  // Drops the routes whose bank the io thread has rendered for a whole fade (`settled(seq)`: Bridge::routeFadeSettled);
  // true when any went (republish the bank).
  template <class Settled>
  bool expire(Settled settled)
  {
    const size_t before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const Entry& e) { return e.seq && settled(*e.seq); }),
                  entries.end());
    return entries.size() != before;
  }
  void clear() { entries.clear(); }   // a state load, a role change: nothing of the old list fades on
  bool empty() const { return entries.empty(); }

private:
  struct Entry
  {
    Route route;
    std::optional<uint32_t> seq;   // the first bank that carried it (published())
  };
  std::vector<Entry> entries;
};

// M6 (owner decision 9, review C1): the saved instance state as SerializeState writes it (the label-follows flag rides
// in it). The plug-in compares it before and after each editor command and tells the host the state changed
// (RackBridge::MarkStateDirty) when it moved, so the host asks to save a set changed only in the editor. Every path that
// edits the state counts, whatever the command (Codex plan round 1 #5: saveCalibration's "Save and use" assigns the
// voice's table with no setTable); a refused or unchanged edit does not, nor the studio config (device, trims, ES-5,
// inputs), the calibration library, test levels and the Trigger button, which are not the set's state.
inline std::string savedState(const InstanceState& s, bool labelFollowsTrack)
{
  return toJson(s) + (labelFollowsTrack ? "\nlabelFollowsTrack" : "");
}
// Codex plan round 2 #6: the saved state with the state-load count, read in one mStateMutex scope.
struct SavedStamp
{
  std::string state;
  uint32_t recalls{0};
};
// Whether a command moved the saved state, from its stamps before and after. A state load that landed between the two
// (the AU's state thread) is not the command's: the state after is compared with what the last load left (`lastLoad`,
// read with `after` under the mutex), so a command that changed nothing, or was refused, never marks the set changed.
inline bool commandMovedState(const SavedStamp& before, const SavedStamp& after, const std::string& lastLoad)
{
  return after.state != (after.recalls == before.recalls ? before.state : lastLoad);
}

// M6 (owner decision 8): the Trigger button of an envelope. {index: 1-2, on: bool}.
struct TriggerArgs
{
  int index{1};
  bool on{false};
};
inline std::optional<TriggerArgs> parseTriggerEnvelope(const nlohmann::json& j, std::string& error)
{
  const std::optional<int> index = j.contains("index") ? cal::integerIn(j["index"], 1, kEnvelopes) : std::nullopt;
  if (!index)
  {
    error = "triggerEnvelope: \"index\" must be an integer 1-2";
    return std::nullopt;
  }
  if (!j.contains("on") || !j["on"].is_boolean())
  {
    error = "triggerEnvelope: \"on\" must be a boolean";
    return std::nullopt;
  }
  return TriggerArgs{*index, j["on"].get<bool>()};
}
// Codex plan round 1 #4: the Trigger buttons main holds (bit n: envelope n+1) and the state-load count they were pressed
// under (RackBridge mRoutesRecalls, read in the press's mStateMutex scope). A state load lets them go: the recall's bank
// releases them in the renderer (resetState), and a press still owed to the control ring (a refused push OnIdle
// retries) must not hold the loaded state's envelopes after that bank. A release is always taken. Main only.
struct TriggerButtons
{
  uint8_t held{0};
  uint32_t recalls{0};
  // The mask to push (or to press onto) at load count `recallsNow`: a load counted since the presses lets them all go.
  uint8_t mask(uint32_t recallsNow)
  {
    if (recallsNow != recalls)
    {
      held = 0;
      recalls = recallsNow;
    }
    return held;
  }
};
// The buttons held (bit n: envelope n+1) after a press or a release on the active role. A press needs a Gate envelope in
// a Voice or an Input envelope; a release is always taken (the trigger may have changed while the button was held). ""
// on success, else the refusal (the caller prefixes "triggerEnvelope: "), and `held` unchanged. The caller pushes the
// whole mask (CommandType::ModTrigger).
inline std::string triggerEnvelope(const InstanceState& s, const TriggerArgs& a, uint8_t& held)
{
  const uint8_t bit = uint8_t(1u << (a.index - 1));
  if (!a.on)
  {
    held = uint8_t(held & ~bit);
    return {};
  }
  if (s.role == Role::Clock)
    return "the Clock role has no modulators";
  const EnvTrigger t = roleMod(s).env[size_t(a.index - 1)].trigger;
  const std::string name = "Env " + std::to_string(a.index);
  if (t == EnvTrigger::Gate && s.role != Role::Voice)
    return name + " is a Gate envelope: only a Voice instance has gates";
  if (t != EnvTrigger::Gate && t != EnvTrigger::Input)
    return name + " is a " + (t == EnvTrigger::Loop ? "Loop" : "Grid") + " envelope: the Trigger button is for Gate and Input";
  held = uint8_t(held | bit);
  return {};
}

// setMixerOutput, whatever the active role (the state keeps every role's settings): a port puts it in Mixer slot `slot`
// (1..8; the next ports pass claims it as "mix<slot>"), another port replaces it (the slot's routes stay: they name the
// slot), "" empties the slot and removes the routes onto it. Returns how many routes it removed. M7 Task 17a: any port.
inline int setMixerSlot(InstanceState& s, int slot, const std::string& port)
{
  s.mixer.outputPorts[size_t(slot - 1)] = port;
  if (!port.empty())
    return 0;
  const auto before = s.mixer.routes.size();
  s.mixer.routes.erase(std::remove_if(s.mixer.routes.begin(), s.mixer.routes.end(),
                                      [&](const Route& r) { return r.index == slot; }),
                       s.mixer.routes.end());
  return int(before - s.mixer.routes.size());
}
// T17a-3: v0.1's numeric form means ES-8 out n in slot n: it acts only while slot n is empty or holds es8.out<n> (in a
// state edited by name slot n may hold another port, whose routes "off" would drop). "" when setMixerSlot may go ahead.
inline std::string mixerOutputRefusal(const InstanceState& s, const MixerOutputArgs& a)
{
  if (!a.numeric || a.slot < 1 || a.slot > MixerSettings::kOutputs)
    return {};
  const std::string held = s.mixer.outputPorts[size_t(a.slot - 1)];
  if (held.empty() || held == detail::es8Out(a.slot))
    return {};
  return "setMixerOutput: slot " + std::to_string(a.slot) + " holds " + held;
}
// v0.1's form (the tests, Decision 38's numeric wire): ES-8 out n in slot n, on or off.
inline int setMixerOutput(InstanceState& s, int out, bool on)
{
  return setMixerSlot(s, out, on ? detail::es8Out(out) : std::string());
}

// The inputs the active role's routes that are on read: bit i = device-local input i. Design §4: the first one asks for
// the inputs; the readers list shows it. M5 (design §5): a route that reads an Input envelope reads that envelope's input
// (config.h inputsReadBy), so it turns the inputs on through the same latch and permission flow. M7: resolved by `ports`.
inline uint32_t inputsRead(const InstanceState& s, const PortResolver& ports)
{
  return inputsReadBy(roleRoutes(s), roleMod(s), ports);
}

// ---- the modulators (M5 design §4, §5, §8; main, under mStateMutex) ------------------------------------------

// setModulator's LFO fields, each optional (only what changes); the numbers already clamped to their ranges (in double:
// a finite 1e300 lands on the bound, never on the float's inf and from there on the default).
struct LfoFields
{
  std::optional<LfoShape> shape;
  std::optional<LfoRateMode> rateMode;
  std::optional<double> rateHz;                 // kLfoMinHz..kLfoMaxHz
  std::optional<DivisionBase> division;
  std::optional<DivisionKind> divisionKind;
  std::optional<double> phase;                  // degrees 0..360
  std::optional<LfoPolarity> polarity;
  std::optional<double> width;                  // percent kLfoMinWidth..kLfoMaxWidth
  std::optional<bool> resetOnTransport, resetOnNote;
};
struct EnvFields
{
  std::optional<EnvTrigger> trigger;
  std::optional<double> attackMs, decayMs, releaseMs;   // kEnvMinMs..kEnvMaxMs
  std::optional<double> sustain;                         // percent 0..100
  std::optional<double> curve;                           // -1..+1
  std::optional<int> input;                              // ES-8 in 1..4 (Decision 38's numeric form: es8.in<n>)
  std::optional<std::string> inputPort;                  // M7 Task 17a: any input port by name
  std::optional<double> thresholdV;                      // +-kEnvMaxThresholdV
  std::optional<DivisionBase> division;
  std::optional<DivisionKind> divisionKind;
  std::optional<bool> resetOnTransport;
};
struct ModulatorArgs
{
  bool env{false};   // kind "env" (else "lfo")
  int index{1};      // 1..2
  LfoFields lfo;     // kind "lfo"
  EnvFields envelope;   // kind "env"
};

namespace detail {

// A key of `j` read into `out` by `fromName` (config.h's *FromName); false and `error` for anything but one of the
// names, which the text lists in order.
template <class E, class FromName>
inline bool readName(const nlohmann::json& j, const char* key, FromName fromName, std::initializer_list<const char*> names,
                     std::optional<E>& out, std::string& error)
{
  if (!j.contains(key))
    return true;
  if (j[key].is_string())
    out = fromName(j[key].get<std::string>());
  if (out)
    return true;
  std::string list;
  size_t i = 0;
  for (const char* n : names)
  {
    list += std::string(i == 0 ? "" : (i + 1 == names.size() ? " or " : ", ")) + "\"" + n + "\"";
    ++i;
  }
  error = std::string("setModulator: \"") + key + "\" must be " + list;
  return false;
}
// A finite number clamped to [lo, hi] in double.
inline bool readClamped(const nlohmann::json& j, const char* key, double lo, double hi, std::optional<double>& out,
                        std::string& error)
{
  if (!j.contains(key))
    return true;
  const std::optional<double> v = cal::finiteNumber(j, key);
  if (!v)
  {
    error = std::string("setModulator: \"") + key + "\" must be a finite number";
    return false;
  }
  out = std::clamp(*v, lo, hi);
  return true;
}
inline bool readFlag(const nlohmann::json& j, const char* key, std::optional<bool>& out, std::string& error)
{
  if (!j.contains(key))
    return true;
  if (!j[key].is_boolean())
  {
    error = std::string("setModulator: \"") + key + "\" must be a boolean";
    return false;
  }
  out = j[key].get<bool>();
  return true;
}
inline bool readDivision(const nlohmann::json& j, std::optional<DivisionBase>& base, std::optional<DivisionKind>& kind,
                         std::string& error)
{
  return readName(j, "division", divisionBaseFromName, {"8bars", "4bars", "2bars", "1bar", "1/2", "1/4", "1/8", "1/16", "1/32"},
                  base, error) &&
         readName(j, "divisionKind", divisionKindFromName, {"straight", "dotted", "triplet"}, kind, error);
}

}  // namespace detail

// setModulator {kind: "lfo"|"env", index: 1-2, and at least one of the kind's settings, named as the saved state names
// them (config.cpp modJson): LFO shape, rateMode, rateHz, division, divisionKind, phase, polarity, width,
// resetOnTransport, resetOnNote; envelope trigger, attackMs, decayMs, releaseMs, sustain, curve, input, thresholdV,
// division, divisionKind, resetOnTransport}. Numbers are clamped to their ranges, not refused; other keys are ignored.
inline std::optional<ModulatorArgs> parseSetModulator(const nlohmann::json& j, std::string& error)
{
  ModulatorArgs a;
  const std::string kind = j.contains("kind") && j["kind"].is_string() ? j["kind"].get<std::string>() : std::string();
  if (kind != "lfo" && kind != "env")
  {
    error = "setModulator: \"kind\" must be \"lfo\" or \"env\"";
    return std::nullopt;
  }
  a.env = kind == "env";
  const std::optional<int> index = j.contains("index") ? cal::integerIn(j["index"], 1, 2) : std::nullopt;
  if (!index)
  {
    error = "setModulator: \"index\" must be an integer 1-2";
    return std::nullopt;
  }
  a.index = *index;
  using detail::readClamped;
  using detail::readFlag;
  using detail::readName;
  bool ok = true;
  if (!a.env)
  {
    LfoFields& l = a.lfo;
    ok = readName(j, "shape", lfoShapeFromName, {"sine", "triangle", "sawUp", "sawDown", "square", "random", "smoothRandom"},
                  l.shape, error) &&
         readName(j, "rateMode", lfoRateModeFromName, {"free", "sync"}, l.rateMode, error) &&
         readClamped(j, "rateHz", kLfoMinHz, kLfoMaxHz, l.rateHz, error) &&
         detail::readDivision(j, l.division, l.divisionKind, error) &&
         readClamped(j, "phase", 0.0, 360.0, l.phase, error) &&
         readName(j, "polarity", lfoPolarityFromName, {"bipolar", "unipolar"}, l.polarity, error) &&
         readClamped(j, "width", kLfoMinWidth, kLfoMaxWidth, l.width, error) &&
         readFlag(j, "resetOnTransport", l.resetOnTransport, error) && readFlag(j, "resetOnNote", l.resetOnNote, error);
    if (ok && !l.shape && !l.rateMode && !l.rateHz && !l.division && !l.divisionKind && !l.phase && !l.polarity && !l.width &&
        !l.resetOnTransport && !l.resetOnNote)
    {
      error = "setModulator: no LFO setting given";
      ok = false;
    }
  }
  else
  {
    EnvFields& e = a.envelope;
    ok = readName(j, "trigger", envTriggerFromName, {"loop", "gate", "input", "grid"}, e.trigger, error) &&
         readClamped(j, "attackMs", kEnvMinMs, kEnvMaxMs, e.attackMs, error) &&
         readClamped(j, "decayMs", kEnvMinMs, kEnvMaxMs, e.decayMs, error) &&
         readClamped(j, "releaseMs", kEnvMinMs, kEnvMaxMs, e.releaseMs, error) &&
         readClamped(j, "sustain", 0.0, 100.0, e.sustain, error) && readClamped(j, "curve", -1.0, 1.0, e.curve, error) &&
         readClamped(j, "thresholdV", -kEnvMaxThresholdV, kEnvMaxThresholdV, e.thresholdV, error) &&
         detail::readDivision(j, e.division, e.divisionKind, error) &&
         readFlag(j, "resetOnTransport", e.resetOnTransport, error);
    if (ok && j.contains("input"))
    {
      e.input = cal::integerIn(j["input"], 1, kEs8Inputs);
      if (!e.input)
      {
        error = "setModulator: \"input\" must be an integer 1-4";
        ok = false;
      }
    }
    if (ok && j.contains("inputPort"))
    {
      e.inputPort = detail::inputPortName(j["inputPort"]);
      if (!e.inputPort)
      {
        error = "setModulator: \"inputPort\" must be an input port name";
        ok = false;
      }
    }
    if (ok && !e.trigger && !e.attackMs && !e.decayMs && !e.releaseMs && !e.sustain && !e.curve && !e.input && !e.inputPort &&
        !e.thresholdV && !e.division && !e.divisionKind && !e.resetOnTransport)
    {
      error = "setModulator: no envelope setting given";
      ok = false;
    }
  }
  return ok ? std::optional<ModulatorArgs>(a) : std::nullopt;
}

// setModulator on the active role's generators (design §8: an edit never resets a phase or a stage; the bank that
// carries it keeps the generator's state). "" on success, else the refusal (the caller prefixes "setModulator: "), and
// nothing changed. Design §5: the Gate trigger is offered in a Voice only.
inline std::string setModulator(InstanceState& s, const ModulatorArgs& a)
{
  ModSettings* m = mutableRoleMod(s);
  if (!m)
    return "the Clock role has no modulators";
  if (a.env && a.envelope.trigger == EnvTrigger::Gate && s.role != Role::Voice)
    return "the Gate trigger needs a Voice instance (its voices' gates)";
  if (!a.env)
  {
    const LfoFields& f = a.lfo;
    LfoSettings& l = m->lfo[size_t(a.index - 1)];
    if (f.shape) l.shape = *f.shape;
    if (f.rateMode) l.rateMode = *f.rateMode;
    if (f.rateHz) l.rateHz = float(*f.rateHz);
    if (f.division) l.division.base = *f.division;
    if (f.divisionKind) l.division.kind = *f.divisionKind;
    if (f.phase) l.phaseDeg = float(*f.phase);
    if (f.polarity) l.polarity = *f.polarity;
    if (f.width) l.widthPct = float(*f.width);
    if (f.resetOnTransport) l.resetOnTransport = *f.resetOnTransport;
    if (f.resetOnNote) l.resetOnNote = *f.resetOnNote;
    normaliseLfo(l);
  }
  else
  {
    const EnvFields& f = a.envelope;
    EnvSettings& e = m->env[size_t(a.index - 1)];
    if (f.trigger) e.trigger = *f.trigger;
    if (f.attackMs) e.attackMs = float(*f.attackMs);
    if (f.decayMs) e.decayMs = float(*f.decayMs);
    if (f.releaseMs) e.releaseMs = float(*f.releaseMs);
    if (f.sustain) e.sustainPct = float(*f.sustain);
    if (f.curve) e.curve = float(*f.curve);
    if (f.input)
    {
      e.input = uint8_t(*f.input);
      e.inputPort = PortName::from("es8.in" + std::to_string(*f.input));   // M7: the wire's ES-8 in n, by name
    }
    if (f.inputPort)   // M7 Task 17a: by name; `input` is the ES-8 number for es8.in1..4, else 0 (the bank resolves the name)
    {
      std::string module, word;
      int jack = 0;
      splitPortName(*f.inputPort, module, word, jack);
      e.inputPort = PortName::from(*f.inputPort);
      e.input = uint8_t(module == "es8" && jack >= 1 && jack <= kEs8Inputs ? jack : 0);
    }
    if (f.thresholdV) e.thresholdV = float(*f.thresholdV);
    if (f.division) e.division.base = *f.division;
    if (f.divisionKind) e.division.kind = *f.divisionKind;
    if (f.resetOnTransport) e.resetOnTransport = *f.resetOnTransport;
    normaliseEnv(e);
  }
  return {};
}

// Review fix batch B (Codex #3): the stored trim of the instances' device's input `index` (0-based, device-local, the
// meters' order): by the port that input carries in the table, as Bridge::applyInputTrimsLocked applies it (design §9.1:
// trims by input port name). nullptr: no device, no such input, no trim. On the migrated studio input i is es8.in<i+1>.
inline const InputTrim* deviceInputTrim(const StudioConfig& c, const std::string& deviceUid, const StudioPortResolver& ports, int index)
{
  if (deviceUid.empty() || index < 0)
    return nullptr;
  const std::vector<int> ins = ports.table().deviceInputs(ports.device());
  if (size_t(index) >= ins.size())
    return nullptr;
  const TableInput* in = ports.table().input(ins[size_t(index)]);
  return in ? findInputTrim(c, deviceUid, in->name) : nullptr;
}

// Phase D fixes (T15-3, Task 15's review): the trim the device input `index` is read with: its stored trim only while it
// fits the port's volts (inputTrimFits; the io core's appliedInputTrim, Bridge::applyInputTrimsLocked), else nullptr (the
// input reads untrimmed with its own volts). The snapshot shows this one, so the Device page never shows a trim that is
// not applied (generic ports only: an ES-8's stored trims always fit).
inline const InputTrim* appliedDeviceInputTrim(const StudioConfig& c, const std::string& deviceUid, const StudioPortResolver& ports, int index)
{
  const InputTrim* t = deviceInputTrim(c, deviceUid, ports, index);
  if (!t)
    return nullptr;
  const TableInput* in = ports.table().input(ports.table().deviceInputs(ports.device())[size_t(index)]);
  return in && inputTrimFits(t->gain, t->offset, in->voltsFs) ? t : nullptr;
}

// ---- the route bank (main, PushRoutes) ------------------------------------------------------------------------

// The bank for the settings the render thread holds (`settings`: the RoleSettings last pushed, of the lease in force:
// its ports, tables and the calibrating voice), the active role's routes and generators (M5: `mod`, read with the
// routes) and the Mixer's claimed outputs (M7: per slot, the port the instance holds as "mix<slot>", -1 none).
// normaliseBank() last; `dropped` is its count (a Mixer route on a slot whose claim failed, a route past a count). A
// route of a voice or slot with no port stays in the bank and adds nothing. M5: each active voice's gate port (a port
// ordinal: the renderer reads that port's gate for the voice's envelopes) and Aux port (an ES-8 out index), both as held.
// M7 (design §6.3, §9.1): every input name resolves through `ports` to its device-local index (the route's source, the
// envelope's input); a route whose input does not resolve stays in the state and is left out of the bank (inactive,
// not counted in `dropped`), an envelope's unresolved input reads low (input 0). Review fix (Opus Tasks 4-5 #4): a
// Mixer slot whose output name does not resolve (kUnresolvedMixerSlot in `mixerClaims`: kept, not claimed, shown red,
// Decision 13) is unresolved too: its routes are left out and not counted in `dropped`; only a slot whose claim failed
// on a port that resolves (held by another instance) drops them.
inline constexpr int16_t kUnresolvedMixerSlot = -2;
inline RouteBank buildBank(const bridge::RoleSettings& settings, const std::vector<Route>& routes, const ModSettings& mod,
                           const std::array<int16_t, kMixerOutputs>& mixerClaims, bool resetState, const PortResolver& ports,
                           int& dropped)
{
  RouteBank b;
  b.generation = settings.generation;
  b.revision = settings.revision;
  b.resetState = resetState;
  b.mod = mod;
  for (EnvSettings& e : b.mod.env)
  {
    const int i = ports.input(envInputName(e));
    e.input = uint8_t(i >= 0 && i < kRouteInputs ? i + 1 : 0);
  }
  // M7: a level port's ordinal (a gate never carries a pitch, a CV or an Aux level), -1 none.
  const auto levelPort = [&ports](const std::optional<PortId>& p) {
    return p && ports.carriesLevels(*p) ? int16_t(portOrdinal(*p)) : int16_t(-1);
  };
  if (settings.role == Role::Voice)
  {
    b.voices = settings.voices;
    for (int v = 0; v < kRouteVoices; ++v)
    {
      const bridge::RoleSettings::Voice& sv = settings.voice[size_t(v)];
      RouteBank::Voice& bv = b.voice[size_t(v)];
      bv.out = v < settings.voices ? levelPort(sv.pitchPort) : int16_t(-1);
      bv.gate = v < settings.voices && sv.gatePort ? int16_t(portOrdinal(*sv.gatePort)) : int16_t(-1);
      bv.aux = v < settings.voices ? levelPort(sv.auxPort) : int16_t(-1);
      bv.useTable = sv.useTable;
      bv.calibrating = sv.calibrating;
      if (sv.useTable)
        bv.table = sv.table;
    }
  }
  if (settings.role == Role::Cv)
    for (int i = 0; i < kRouteCvSlots; ++i)
    {
      b.cv[size_t(i)].out = levelPort(settings.cv[size_t(i)].port);
      b.cv[size_t(i)].range = settings.cv[size_t(i)].range;
    }
  if (settings.role == Role::Mixer)
    for (int k = 0; k < kMixerOutputs; ++k)
      b.mixerOutput[size_t(k)] = mixerClaims[size_t(k)] < 0 ? int16_t(-1) : mixerClaims[size_t(k)];
  int unresolved = 0;
  for (Route r : routes)
  {
    if (settings.role == Role::Mixer && r.dest == RouteDest::Mixer && r.index >= 1 && r.index <= kMixerOutputs &&
        mixerClaims[size_t(r.index - 1)] == kUnresolvedMixerSlot)
    {
      ++unresolved;
      continue;
    }
    if (isInputSource(r.source))
    {
      const int i = ports.input(routeInputName(r));
      if (i < 0 || i >= kRouteInputs)
      {
        ++unresolved;
        continue;
      }
      r.input = PortName::from(routeInputName(r));
      r.source = sourceOfInput(i);
    }
    if (b.count < kRouteBankCapacity && routeDestAllowed(settings.role, r.dest))
      b.routes[size_t(b.count++)] = r;
  }
  dropped = int(routes.size()) - unresolved - b.count;
  dropped += normaliseBank(b);
  return b;
}

// Two banks the renderer would treat alike: every field but resetState (a recall's flag rides the next publication
// whatever it holds). Field by field: the struct has padding. M5: the voices' gate and Aux ports and the generators
// (sameModSettings), so a setModulator edit republishes the bank.
inline bool sameBank(const RouteBank& a, const RouteBank& b)
{
  if (a.generation != b.generation || a.revision != b.revision || a.voices != b.voices || a.mixerOutput != b.mixerOutput ||
      a.count != b.count || !sameModSettings(a.mod, b.mod))
    return false;
  for (size_t v = 0; v < a.voice.size(); ++v)
  {
    const RouteBank::Voice &x = a.voice[v], &y = b.voice[v];
    if (x.out != y.out || x.useTable != y.useTable || x.calibrating != y.calibrating || (x.useTable && x.table != y.table) ||
        x.gate != y.gate || x.aux != y.aux)
      return false;
  }
  for (size_t i = 0; i < a.cv.size(); ++i)
    if (a.cv[i].out != b.cv[i].out || a.cv[i].range != b.cv[i].range)
      return false;
  for (int i = 0; i < a.count; ++i)
  {
    const Route &x = a.routes[size_t(i)], &y = b.routes[size_t(i)];
    if (x.id != y.id || x.source != y.source || x.input != y.input || x.dest != y.dest || x.index != y.index || x.mode != y.mode ||
        x.quantize != y.quantize || x.on != y.on || x.amount != y.amount || x.offset != y.offset || x.slewMs != y.slewMs)
      return false;
  }
  return true;
}

// M6 (Codex gate 2 #1, review 6-12 #1): PushRoutes' compare. True: publish `bank` (it differs from the bank last
// published, `published`, nullptr for none, or serves a recall), then FadingRoutes::published(its sequence) on Pushed.
// False: it is the published bank (sequence `publishedSeq`), fading routes included, as when the removed route was
// already off and last in the list; the routes retired since then wait on that bank, or they would never expire.
inline bool bankOwed(FadingRoutes& fading, const RouteBank& bank, const RouteBank* published, uint32_t publishedSeq, bool recall)
{
  if (!published || recall || !sameBank(bank, *published))
    return true;
  fading.published(publishedSeq);
  return false;
}

// M6: a bank's routes (FadingRoutes::withFading's `published`: what the last pushed bank carried, on which keys).
inline std::vector<Route> bankRoutes(const RouteBank& bank)
{
  std::vector<Route> v;
  for (int i = 0; i < bank.count && i < kRouteBankCapacity; ++i)
    v.push_back(bank.routes[size_t(i)]);
  return v;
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
  ModSettings mod;   // M5: the role's generators, from the same state as the routes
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
// M6 (Codex plan round 1 #2): what BuildSnapshot reads of the instance state (`read`) and the state-load count (the
// snapshot's "stateLoads": the editor ends its undo history and its drafts at a change), in ONE mStateMutex scope, as
// captureRoutes: the count returned is exactly the load the state `read` saw came from.
template <class Mutex, class Read>
inline uint32_t readWithRecalls(Mutex& stateMutex, const std::atomic<uint32_t>& recalls, Read&& read)
{
  std::lock_guard<Mutex> lock(stateMutex);
  read();
  return recalls.load(std::memory_order_acquire);
}
// M6 (Codex plan round 2 #1): an editor edit made against a state the instance no longer has (a state load whose
// snapshot had not reached the editor when it sent the edit, or an undo sent then) is refused, so it never edits the
// loaded state: the payload's "expectRole" and "expectStateLoads" (EditStamp; a command without them is not checked)
// against the role and the load count, read under mStateMutex in the scope that then edits. "" when it may go.
inline constexpr const char* kStaleEdit = "the instance state was loaded since this edit was made: discarded";
inline std::string staleEdit(const nlohmann::json& j, Role role, uint32_t recalls)
{
  if (j.contains("expectStateLoads"))
  {
    const nlohmann::json& n = j["expectStateLoads"];
    if (!n.is_number_integer() || n.get<int64_t>() != int64_t(recalls))
      return kStaleEdit;
  }
  if (j.contains("expectRole") && (!j["expectRole"].is_string() || j["expectRole"].get<std::string>() != roleName(role)))
    return kStaleEdit;
  return {};
}
// M6 (fable round 1 #3, round 3): the editor's undo and redo restore the active role's modulation state as a whole: the
// four generators (each as setModulator takes it, every field) and the routes (each with its id and every field), as the
// editor's history captured them from a snapshot.
struct RestoreArgs
{
  std::vector<ModulatorArgs> generators;
  std::vector<std::pair<uint16_t, RouteFields>> routes;
  uint32_t serial{0};   // Codex plan round 3 #1: the editor's correlation id, which the snapshot gives back (restoreSerial)
};
// restoreModulation {serial?, generators: [{kind, index, fields} ...], routes: [{id, source, dest, index, fields} ...]}.
inline std::optional<RestoreArgs> parseRestoreModulation(const nlohmann::json& j, std::string& error)
{
  const auto prefixed = [&](const std::string& why) {
    const std::string p = "setModulator: ";
    error = "restoreModulation: " + (why.rfind(p, 0) == 0 ? why.substr(p.size()) : why);
  };
  if (!j.contains("generators") || !j["generators"].is_array() || !j.contains("routes") || !j["routes"].is_array())
  {
    error = "restoreModulation: needs \"generators\" and \"routes\" (arrays)";
    return std::nullopt;
  }
  RestoreArgs a;
  if (j.contains("serial"))
  {
    const std::optional<int> serial = cal::integerIn(j["serial"], 0, 2147483647);
    if (!serial)
    {
      error = "restoreModulation: \"serial\" must be an integer 0-2147483647";
      return std::nullopt;
    }
    a.serial = uint32_t(*serial);
  }
  for (const nlohmann::json& g : j["generators"])
  {
    std::string why;
    const std::optional<ModulatorArgs> m = g.is_object() ? parseSetModulator(g, why) : std::nullopt;
    if (!m)
    {
      prefixed(why.empty() ? "a generator must be an object" : why);
      return std::nullopt;
    }
    a.generators.push_back(*m);
  }
  for (const nlohmann::json& r : j["routes"])
  {
    const std::optional<int> id = r.is_object() && r.contains("id") ? cal::integerIn(r["id"], 1, 65535) : std::nullopt;
    RouteFields f;
    if (!id || !detail::readFields(r, "restoreModulation", f, error))
    {
      if (!id)
        error = "restoreModulation: a route needs \"id\" (an integer 1-65535)";
      return std::nullopt;
    }
    if (!f.source || !f.dest || !f.index)
    {
      error = "restoreModulation: a route needs \"source\", \"dest\" and \"index\"";
      return std::nullopt;
    }
    a.routes.emplace_back(uint16_t(*id), f);
  }
  return a;
}
// Restores `a` on the active role. The generators are all or nothing (setModulator's rules; a refusal changes nothing).
// The routes replace the role's list in their order: a route keeps its id (a route the state has keeps its running
// state through the bank's route key when its source, destination, index and mode are the same) unless that id is
// fading out (`reserved`: FadingRoutes::ids) or already taken in the list: then a new one (nextRouteId, never a fading
// or a replaced route's id). A route admit() refuses (its Mixer output released, the count full) is left out and named
// in `note`; the rest still apply. `removed`: the state's routes whose ids are no longer in the list (the caller retires
// them: only one a bank carried fades). "" on success (`note` may still name routes left out), else the refusal, and
// nothing changed. Codex plan round 3 #5: what the state already holds, as the loader allows it, is kept: a Gate envelope
// outside a Voice that is Gate now stays (its trigger is not reapplied), and a route the state has under the same id and
// source passes as an edit of it (admit's `replacing`); a Gate or a route reading one that the restore brings in is still
// refused.
inline std::string restoreModulation(InstanceState& s, const RestoreArgs& a, const std::vector<uint16_t>& reserved,
                                     std::vector<Route>& removed, std::string& note)
{
  if (s.role == Role::Clock)
    return "the Clock role has no modulators";
  InstanceState c = s;
  for (ModulatorArgs g : a.generators)
  {
    if (g.env && g.envelope.trigger == EnvTrigger::Gate && roleMod(c).env[size_t(g.index - 1)].trigger == EnvTrigger::Gate)
      g.envelope.trigger.reset();   // Gate already: kept as loaded, even outside a Voice
    if (std::string why = setModulator(c, g); !why.empty())
      return (g.env ? "Env " : "LFO ") + std::to_string(g.index) + ": " + why;
  }
  std::vector<Route>* list = mutableRoleRoutes(c);
  const std::vector<Route> before = *list;
  std::vector<uint16_t> taken = reserved;   // no new id is a fading route's or one the restore keeps
  for (const Route& r : before)
    taken.push_back(r.id);
  for (const auto& entry : a.routes)
    taken.push_back(entry.first);
  list->clear();
  for (const auto& entry : a.routes)
  {
    const uint16_t id = entry.first;
    Route r;
    detail::apply(r, entry.second);
    const bool fading = std::find(reserved.begin(), reserved.end(), id) != reserved.end();
    const bool used = std::any_of(list->begin(), list->end(), [&](const Route& o) { return o.id == id; });
    r.id = fading || used ? nextRouteId(c, taken) : id;
    taken.push_back(r.id);
    const auto was = std::find_if(before.begin(), before.end(), [&](const Route& o) { return o.id == r.id; });
    const std::string why = was != before.end() ? detail::admit(c, r, r.id, int(was->source)) : detail::admit(c, r, 0);
    if (!why.empty())
    {
      note += (note.empty() ? "" : "; ") + ("route " + std::to_string(id) + " left out: " + why);
      continue;
    }
    list->push_back(r);
  }
  removed.clear();
  for (const Route& r : before)
    if (std::none_of(list->begin(), list->end(), [&](const Route& o) { return o.id == r.id; }))
      removed.push_back(r);
  s = std::move(c);
  return {};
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
  uint32_t wanted{0};             // inputsRead(): the routes that are on read these inputs (M7: device-local)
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
// Gate F #9: kept by input port name (every device-local input, es9.in11 as much as es8.in1), so an instance on any
// device lists its readers by the port the snapshot names.
class InputReaders
{
public:
  // The instance's label and the input ports its routes read (none: the entry goes).
  void set(uint32_t id, const std::string& label, std::vector<std::string> ports)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ports.empty())
      entries_.erase(id);
    else
      entries_[id] = {label, std::move(ports)};
  }
  void erase(uint32_t id) { set(id, {}, {}); }
  // Per input port read by any instance, the labels of the instances whose routes read it, in instance id order.
  std::map<std::string, std::vector<std::string>> byPort() const
  {
    std::lock_guard<std::mutex> lock(mutex_);
    std::map<std::string, std::vector<std::string>> out;
    for (const auto& [id, e] : entries_)
      for (const std::string& port : e.second)
        out[port].push_back(e.first);
    return out;
  }

private:
  mutable std::mutex mutex_;
  std::map<uint32_t, std::pair<std::string, std::vector<std::string>>> entries_;
};

// A route mask (inputsRead: bit i = the device's input i, 0-based) as the device's input port names (`deviceInputs`:
// the table's names in device-local order); a bit past them names nothing.
inline std::vector<std::string> inputPortNames(uint32_t mask, const std::vector<std::string>& deviceInputs)
{
  std::vector<std::string> out;
  for (size_t i = 0; i < deviceInputs.size() && i < 32; ++i)
    if ((mask & (1u << i)) && !deviceInputs[i].empty())
      out.push_back(deviceInputs[i]);
  return out;
}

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
  // M7 (schema 7): per device-local input and per output ordinal (InputsSnapshot's own indices), so the snapshot names
  // every input and level output of the instance's device.
  std::array<uint32_t, kMaxDeviceInputs> inputCounts{};
  std::array<uint32_t, kMaxPorts> outputCounts{};
  std::array<double, kMaxDeviceInputs> inputUntil{};
  std::array<double, kMaxPorts> outputUntil{};
  std::map<uint16_t, double> routeUntil;

  // One read of the counts (generation 0: nothing published, nothing changes). A new generation takes its counts as
  // the baseline (they restarted).
  void update(uint32_t gen, const std::array<uint32_t, kMaxDeviceInputs>& in, const std::array<uint32_t, kMaxPorts>& outs,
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
  // M7 Task 17a: the ports by name (trimPortFacts fills these from the studio table and the output trims).
  std::string inputLabel;            // the input port's label ("ES-8 in 1", "MOTU in 3"), for the texts
  bool inputMapped{true};            // the input port is available on the instance's device (StudioPortResolver::input)
  bool inputAc{false};               // its reservation is kAcCoupledReason (a generic interface's AC-coupled input)
  bool inputDelivered{true};         // it is one of the inputs the trimmer measures (device-local 1..4)
  std::string referenceLabel;        // the reference output's label, for the texts
  bool referenceIsEs5Data{false};    // its reservation is "ES-5 data" (an ES-5's data output)
  bool referenceUntrimmed{false};    // no outputTrims entry: never measured with the DMM
  std::string referenceWhy;          // T17a-2: "" when the reference resolves on the instance's device and carries a level,
                                     // else the refusal ("<label>: <the resolver's reason>", "<label> cannot carry a level")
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
  if (f.inputAc)   // Decision 56: an AC-coupled input is unavailable everywhere, the trim included
    return f.inputLabel + " is AC-coupled: it cannot carry CV";
  if (!f.inputMapped)
    return "the input has no device channel";
  if (!f.inputDelivered)
    return f.inputLabel + ": the input trim measures inputs 1-4 only";
  if (!f.referenceWhy.empty())   // T17a-2: before the hold is taken, whatever trim entry the name has
    return f.referenceWhy;
  if (f.referenceIsEs5Data)
    return f.referenceLabel + " carries the ES-5's data";
  // Design §7: the reference is a DMM-trimmed output; its accuracy is the trim's limit (fable review, v7). An untrimmed
  // one would pass its own checks (measured through the same output) and store its error in every route.
  if (f.referenceUntrimmed)
    return f.referenceLabel + " has no DMM trim (docs/testing/m2-output-trim.md)";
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

// M7 Task 17a: the facts about the two ports, by name, on the instance's studio (`ports`) and the output trims in force
// (StudioConfig::outputTrims). A name the studio does not have reads as itself in the texts.
inline void trimPortFacts(TrimFacts& f, const StudioPortResolver& ports, const OutputTrims& trims, const std::string& inputPort,
                          const std::string& referencePort)
{
  const StudioTable& table = ports.table();
  const TableInput* in = table.input(table.inputOrdinal(inputPort));
  f.inputLabel = in ? in->label : inputPort;
  const std::string why = ports.inputReason(inputPort);
  f.inputMapped = why.empty();
  f.inputAc = why == kAcCoupledReason;
  const int index = ports.input(inputPort);
  f.inputDelivered = index < kEs8Inputs;   // InputTrimmer's 1..4 (an input that does not resolve is refused above)
  const TableOutput* out = table.output(table.outputOrdinal(referencePort));
  f.referenceLabel = out ? out->label : referencePort;
  f.referenceIsEs5Data = out && out->reserved == kEs5DataReason;
  f.referenceUntrimmed = trims.find(referencePort) == trims.end();
  std::string refWhy;
  const std::optional<PortId> ref = ports.output(referencePort, &refWhy);
  f.referenceWhy = !ref ? f.referenceLabel + ": " + refWhy : !ports.carriesLevels(*ref) ? f.referenceLabel + " cannot carry a level" : "";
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
// it had when the run measured (M7 Task 17a: by name, from the output trims; absent = identity), the check residuals and
// the date. `input` is the device's input n (1-based): saveInputTrim stores it by the port that input carries.
inline InputTrim makeInputTrim(const std::string& deviceUid, int input, const InputTrimFit& fit, const std::string& referencePort,
                               const OutputTrims& trims, const std::array<double, 2>& checkMv, const std::tm& local)
{
  InputTrim t;
  t.deviceUid = deviceUid;
  t.input = input;
  t.gain = fit.gain;
  t.offset = fit.offset;
  t.reference = referencePort;
  const auto it = trims.find(referencePort);
  t.referenceScale = it != trims.end() ? it->second.scale : 1.0;
  t.referenceOffset = it != trims.end() ? it->second.offset : 0.0;
  t.checkMv = checkMv;
  t.date = cal::sidecarDate(local);
  return t;
}

// ---- the editor's size (fix H3: kept with the set) -------------------------------------------------------------
// The size rides in the state's JSON as "editorSize":[w,h] (SerializeState). It is written on main (OnParentWindowResize)
// and by a state load on any thread, read by SerializeState on any thread: one atomic word holds both halves, so a save
// never pairs a new width with an old height. The limits are iPlug2's (config.h's PLUG_MIN/MAX, SetSizeConstraints), the
// same the VST3 view's checkSizeConstraint clamps to.

struct EditorSize {
  int width = 0;
  int height = 0;
  bool operator==(const EditorSize& o) const { return width == o.width && height == o.height; }
  bool operator!=(const EditorSize& o) const { return !(*this == o); }
};

struct EditorLimits {
  int minWidth, maxWidth, minHeight, maxHeight;
  bool admits(EditorSize s) const {
    return s.width >= minWidth && s.width <= maxWidth && s.height >= minHeight && s.height <= maxHeight;
  }
  EditorSize clamped(EditorSize s) const {
    return {std::clamp(s.width, minWidth, maxWidth), std::clamp(s.height, minHeight, maxHeight)};
  }
};

inline uint64_t packEditorSize(EditorSize s)
{
  return (uint64_t(uint32_t(s.width)) << 32) | uint64_t(uint32_t(s.height));
}

inline EditorSize unpackEditorSize(uint64_t v) { return {int(int32_t(uint32_t(v >> 32))), int(int32_t(uint32_t(v)))}; }

// The size a state's JSON object carries: two integers within the limits; nullopt for a legacy state (no key) or junk
// (not an array of two integers, negative, past the limits, strings, floats).
inline std::optional<EditorSize> editorSizeFromJson(const nlohmann::json& j, const EditorLimits& limits)
{
  if (!j.is_object())
    return std::nullopt;
  const auto it = j.find("editorSize");
  if (it == j.end() || !it->is_array() || it->size() != 2)
    return std::nullopt;
  const nlohmann::json& w = (*it)[0];
  const nlohmann::json& h = (*it)[1];
  if (!w.is_number_integer() || !h.is_number_integer())
    return std::nullopt;
  const int64_t wv = w.get<int64_t>();
  const int64_t hv = h.get<int64_t>();
  if (wv < limits.minWidth || wv > limits.maxWidth || hv < limits.minHeight || hv > limits.maxHeight)
    return std::nullopt;
  return EditorSize{int(wv), int(hv)};
}

}  // namespace rackbridge::plugin::routes
