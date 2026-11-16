#pragma once
// M7 Task 18 (design §11.1, Decisions 39, 40): the Hardware page's commands, their pure parts: checkStudio's facts and
// answer, setStudio's payload and its confirmation text, draftFromMigrated's snapshot value. Header-only, main thread
// (allocates); RackBridge.mm calls them, tests/studio_commands_test.cpp tests them (run_route_commands.sh). The rules
// themselves are the engine's (studioFromJson, studioError, studioApplied): nothing here validates a studio on its own.
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "nlohmann/json.hpp"
#include "rackbridge/config.h"
#include "rackbridge/port_registry.h"
#include "rackbridge/studio.h"
#include "rackbridge/studio_apply.h"
#include "rackbridge/studio_table.h"

namespace rackbridge::plugin::studio {

// A CoreAudio device present (the bridge's DeviceInfo without its HAL object: the snapshot's `devices`).
struct Detected {
  std::string uid, name;
  uint32_t outputs{0}, inputs{0};
  double rate{0.0};
};

// The facts studioError checks a draft against: every studio device the detected devices resolve, by the bridge's rule
// (bridge.mm resolveStudioDevice: by UID; a record without one by the name rule, exactly one match). An absent device
// gives none (its channels are checked against 1-256 only, Decision 1), so a draft naming a device that is not connected
// passes and its row reads "offline".
inline std::vector<DeviceFacts> presentFacts(const Studio& s, const std::vector<Detected>& detected) {
  std::vector<DeviceFacts> out;
  std::vector<std::string> names;
  for (const Detected& d : detected) names.push_back(d.name);
  for (const StudioDevice& d : s.devices) {
    const Detected* hit = nullptr;
    if (!d.uid.empty()) {
      for (const Detected& x : detected)
        if (x.uid == d.uid) hit = &x;
    } else if (const std::vector<size_t> m = matchDeviceName(names, d.name); m.size() == 1) {
      hit = &detected[m[0]];
    }
    if (hit) out.push_back(DeviceFacts{d.id, hit->uid, hit->outputs, hit->inputs, hit->rate});
  }
  return out;
}

// The draft's studio in a payload: the page embeds it as an object; a string holding the JSON is read too.
inline std::optional<std::string> studioText(const nlohmann::json& j) {
  auto it = j.find("studio");
  if (it == j.end()) return std::nullopt;
  if (it->is_object()) return it->dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
  if (it->is_string()) return it->get<std::string>();
  return std::nullopt;
}

// checkStudio {serial, studio}: the answer the snapshot carries as studio.check {serial, error}.
struct CheckArgs {
  uint32_t serial{0};
  std::string studio;
};

inline std::optional<CheckArgs> parseCheckStudio(const nlohmann::json& j, std::string& error) {
  CheckArgs a;
  auto s = j.find("serial");
  if (s == j.end() || !s->is_number_unsigned() || s->get<uint64_t>() > UINT32_MAX) {
    error = "checkStudio: \"serial\" must be an integer 0-4294967295";
    return std::nullopt;
  }
  a.serial = uint32_t(s->get<uint64_t>());
  const std::optional<std::string> text = studioText(j);
  if (!text) {
    error = "checkStudio: \"studio\" must be an object";
    return std::nullopt;
  }
  a.studio = *text;
  return a;
}

// "" when the draft is valid against the detected devices; else the reader's error or studioError's first rule. Never
// touches the bridge.
inline std::string checkStudioError(const std::string& text, const std::vector<Detected>& detected) {
  std::string error;
  const std::optional<Studio> s = studioFromJson(text, error);
  if (!s) return error;
  return studioError(*s, presentFacts(*s, detected));
}

// setStudio {studio, deviceTrimMs?, deviceBufferFrames?, outputTrims?, confirm?}: absent maps keep the current ones
// (studioApplied); `confirm` true once the page has listed the instances that lose ports.
struct SetStudioArgs {
  std::string studio;
  std::optional<std::map<std::string, double>> deviceTrimMs;
  std::optional<std::map<std::string, uint32_t>> deviceBufferFrames;
  std::optional<OutputTrims> outputTrims;
  bool confirm{false};
};

inline std::optional<SetStudioArgs> parseSetStudio(const nlohmann::json& j, std::string& error) {
  SetStudioArgs a;
  const std::optional<std::string> text = studioText(j);
  if (!text) {
    error = "setStudio: \"studio\" must be an object";
    return std::nullopt;
  }
  a.studio = *text;
  const auto dump = [](const nlohmann::json& v) { return v.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace); };
  std::string e;
  if (auto it = j.find("deviceTrimMs"); it != j.end() && !(a.deviceTrimMs = deviceTrimMsFromJson(dump(*it), e))) {
    error = "setStudio: " + e;
    return std::nullopt;
  }
  if (auto it = j.find("deviceBufferFrames"); it != j.end() && !(a.deviceBufferFrames = deviceBufferFramesFromJson(dump(*it), e))) {
    error = "setStudio: " + e;
    return std::nullopt;
  }
  if (auto it = j.find("outputTrims"); it != j.end() && !(a.outputTrims = outputTrimsFromJson(dump(*it), e))) {
    error = "setStudio: " + e;
    return std::nullopt;
  }
  if (auto it = j.find("confirm"); it != j.end()) {
    if (!it->is_boolean()) {
      error = "setStudio: \"confirm\" must be a boolean";
      return std::nullopt;
    }
    a.confirm = it->get<bool>();
  }
  return a;
}

// A port an instance holds, by name, with its claim (the registry's snapshot over the table's outputs).
struct Held {
  std::string port;
  Claim claim;
};

// The ports `held` that `after` no longer has, or no longer lets them hold: "" when none; else the confirmation setStudio
// needs, "removes es3: Bass (pitch 1), Lead (cv 2) lose their ports" (a dropped module by its id; a port gone from a module
// that stays, a generic interface with fewer jacks, by its name; Phase G review round 1: a port `after` reserves, an
// ES-5's data on its host's output or an output on channel 0, by its name and why: "removes es8.out7 (ES-5 data): …").
inline std::string lossText(const Studio& after, const std::vector<Held>& held) {
  const StudioTable table(after);
  std::vector<std::string> gone, holders;
  for (const Held& h : held) {
    const TableOutput* kept = table.output(table.outputOrdinal(h.port));
    // A port on another interface than the one the instance plays on after the change is dropped by the bridge too (an
    // ES-5 and its expanders moved to a host on another interface record).
    const bool elsewhere = kept && kept->device != defaultInstanceDevice(after);
    if (kept && kept->reserved.empty() && kept->available && !elsewhere) continue;
    std::string module, word;
    int jack = 0;
    const std::string what = kept ? h.port + " (" + (!kept->reserved.empty() ? kept->reserved : !kept->available ? std::string(kNotMappedReason) : std::string("on another interface")) + ")"
                             : splitPortName(h.port, module, word, jack) && !findModule(after, module) ? module : h.port;
    if (std::find(gone.begin(), gone.end(), what) == gone.end()) gone.push_back(what);
    const std::string who = h.claim.label + " (" + h.claim.signal + ")";
    if (std::find(holders.begin(), holders.end(), who) == holders.end()) holders.push_back(who);
  }
  if (holders.empty()) return {};
  std::string text = "removes ";
  for (size_t i = 0; i < gone.size(); ++i) text += (i ? ", " : "") + gone[i];
  text += ": ";
  for (size_t i = 0; i < holders.size(); ++i) text += (i ? ", " : "") + holders[i];
  return text + (holders.size() == 1 ? " loses its port" : " lose their ports");
}

// draftFromMigrated's value for the snapshot's studio.recovery (v8, F4; Codex item 87): the draft's studio and the output
// trims withMigratedStudio made from the backup's v2 arrays (not the refused config's), which the page's Apply sends back.
inline std::string recoveryJson(const StudioConfig& draft) {
  nlohmann::json o;
  o["studio"] = nlohmann::json::parse(studioJson(draft.studio), nullptr, false);
  nlohmann::json trims = nlohmann::json::object();
  for (const auto& [name, t] : draft.outputTrims) trims[name] = nlohmann::json{{"scale", t.scale}, {"offset", t.offset}};
  o["outputTrims"] = std::move(trims);
  return o.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// Gate F fixes (H6, Note 6): the input trims the refused studio's recovery saves on Apply: the current config's own (the
// refused file's, as setConfig keeps them) with the recovery draft's (`recovered`: ConfigStore::migratedDraft's, the
// backup's trims as the migration keeps them, by input port and device UID) put over them, each only while `applied` has
// its input port (T18-2's rule for the recovered output trims: nothing the edited draft cannot hold). The defaults-only
// recovery has no file, so its draft adds nothing to the current trims.
inline std::vector<InputTrim> recoveredInputTrims(const StudioConfig& current, const std::vector<InputTrim>& recovered,
                                                  const Studio& applied) {
  std::vector<InputTrim> out = current.inputTrims;
  const StudioTable table(applied);
  for (const InputTrim& t : recovered)   // review #1: by (device UID, input port), never judged against another studio
    if (table.inputOrdinal(t.inputPort) >= 0) storeInputTrim(out, t);
  return out;
}

// The studio the snapshot shows as `studio.json` (Task 16: studioJson(config.studio)). Task 18: a studio the reader
// refused for a reason other than studioError keeps its keys as written in studioAsRead (Codex A1): the page shows that,
// as read (a text that is not a JSON object, a config.json that does not parse, shows an empty studio, never the
// defaults the refused config holds in `studio`).
inline std::string shownStudioJson(const StudioConfig& c) {
  if (c.studioAsRead.empty()) return studioJson(c.studio);
  const nlohmann::json j = nlohmann::json::parse(c.studioAsRead, nullptr, false);
  if (!j.is_discarded() && j.is_object()) return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
  return studioJson(Studio{});
}

}  // namespace rackbridge::plugin::studio
