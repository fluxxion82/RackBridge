#include "rackbridge/studio_apply.h"
#include <algorithm>
#include <cmath>
#include "nlohmann/json.hpp"
#include "rackbridge/studio_table.h"

namespace rackbridge {

namespace {

using json = nlohmann::json;

bool hasDevice(const Studio& s, const std::string& id) {
  return std::any_of(s.devices.begin(), s.devices.end(), [&](const StudioDevice& d) { return d.id == id; });
}

// A level or Cv12 output of the studio (an output trim's port, design §10).
bool trimmable(const StudioTable& t, const std::string& name) {
  const TableOutput* o = t.output(t.outputOrdinal(name));
  return o && o->kind != JackKind::Gate;
}

template <class V>
std::map<std::string, V> keptFor(const std::map<std::string, V>& m, const Studio& s) {
  std::map<std::string, V> out;
  for (const auto& [id, v] : m)
    if (hasDevice(s, id)) out[id] = v;
  return out;
}

std::optional<json> objectFrom(const std::string& text, const char* key, std::string& error) {
  json j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) {
    error = std::string(key) + " is not an object";
    return std::nullopt;
  }
  return j;
}

}  // namespace

std::optional<StudioConfig> studioApplied(const StudioConfig& current, const std::string& studioText,
                                          const std::optional<std::map<std::string, double>>& deviceTrimMs,
                                          const std::optional<OutputTrims>& outputTrims,
                                          const std::vector<DeviceFacts>& present, std::string& error,
                                          const std::optional<std::map<std::string, uint32_t>>& deviceBufferFrames) {
  std::optional<Studio> studio = studioFromJson(studioText, error);
  if (!studio) return std::nullopt;
  if (std::string e = studioError(*studio, present); !e.empty()) {
    error = std::move(e);
    return std::nullopt;
  }
  StudioConfig next = current;
  next.studio = std::move(*studio);
  next.studio.nextDeviceId = deviceIdMark(next.studio, &current.studio);
  const Studio& s = next.studio;

  if (!deviceTrimMs) {
    next.deviceTrimMs = keptFor(current.deviceTrimMs, s);
  } else {
    next.deviceTrimMs.clear();
    for (const auto& [id, ms] : *deviceTrimMs) {
      if (!hasDevice(s, id)) { error = "deviceTrimMs: no device '" + id + "'"; return std::nullopt; }
      if (!std::isfinite(ms)) { error = "deviceTrimMs." + id + " is not a number"; return std::nullopt; }
      next.deviceTrimMs[id] = std::clamp(ms, -StudioConfig::kMaxTrimMs, StudioConfig::kMaxTrimMs);
    }
  }

  if (!deviceBufferFrames) {
    next.deviceBufferFrames = keptFor(current.deviceBufferFrames, s);
  } else {
    next.deviceBufferFrames.clear();
    for (const auto& [id, frames] : *deviceBufferFrames) {
      if (!hasDevice(s, id)) { error = "deviceBufferFrames: no device '" + id + "'"; return std::nullopt; }
      if (frames < uint32_t(StudioConfig::kMinDeviceBufferFrames) || frames > uint32_t(StudioConfig::kMaxDeviceBufferFrames)) {
        error = "deviceBufferFrames." + id + " must be " + std::to_string(StudioConfig::kMinDeviceBufferFrames) + "-" +
                std::to_string(StudioConfig::kMaxDeviceBufferFrames) + " frames";
        return std::nullopt;
      }
      next.deviceBufferFrames[id] = frames;
    }
  }

  const StudioTable table(s);
  if (!outputTrims) {
    next.outputTrims.clear();
    for (const auto& [name, t] : current.outputTrims)
      if (trimmable(table, name)) next.outputTrims[name] = t;
  } else {
    next.outputTrims.clear();
    for (const auto& [name, t] : *outputTrims) {
      if (!trimmable(table, name)) { error = "outputTrims: no output '" + name + "'"; return std::nullopt; }
      if (!std::isfinite(t.scale)) { error = "outputTrims." + name + ".scale is not a number"; return std::nullopt; }
      if (!std::isfinite(t.offset)) { error = "outputTrims." + name + ".offset is not a number"; return std::nullopt; }
      const OutputTrim c{std::clamp(t.scale, kMinTrimScale, kMaxTrimScale), std::clamp(t.offset, -kMaxTrimOffsetFs, kMaxTrimOffsetFs)};
      if (c.scale != 1.0 || c.offset != 0.0) next.outputTrims[name] = c;
    }
  }

  next.origin = StudioOrigin::Explicit;
  next.version = std::max(next.version, 3);
  next.studioRefused.clear();
  next.studioAsRead.clear();
  const LegacyKeys k = v2View(s, next.outputTrims);   // the in-memory v2 view (Decision 39), as the reader sets it
  next.deviceName = k.deviceName;
  next.es8OutDeviceChannels = k.outs;
  next.es8InDeviceChannels = k.ins;
  next.es5Enabled = k.es5Enabled;
  next.es8OutScale = k.scale;
  next.es8OutOffset = k.offset;
  return next;
}

std::optional<std::map<std::string, double>> deviceTrimMsFromJson(const std::string& text, std::string& error) {
  const std::optional<json> j = objectFrom(text, "deviceTrimMs", error);
  if (!j) return std::nullopt;
  std::map<std::string, double> out;
  for (const auto& [id, v] : j->items()) {
    if (!v.is_number()) { error = "deviceTrimMs." + id + " is not a number"; return std::nullopt; }
    out[id] = v.get<double>();
  }
  return out;
}

std::optional<std::map<std::string, uint32_t>> deviceBufferFramesFromJson(const std::string& text, std::string& error) {
  const std::optional<json> j = objectFrom(text, "deviceBufferFrames", error);
  if (!j) return std::nullopt;
  std::map<std::string, uint32_t> out;
  for (const auto& [id, v] : j->items()) {
    // An integer within uint32_t (the range itself is studioApplied's); 128.0, a string, a negative number are not.
    const bool fits = v.is_number_unsigned() ? v.get<uint64_t>() <= uint64_t(UINT32_MAX)
                                             : v.is_number_integer() && v.get<int64_t>() >= 0 && v.get<int64_t>() <= int64_t(UINT32_MAX);
    if (!fits) {
      error = "deviceBufferFrames." + id + " is not an integer";
      return std::nullopt;
    }
    out[id] = uint32_t(v.get<uint64_t>());
  }
  return out;
}

std::optional<OutputTrims> outputTrimsFromJson(const std::string& text, std::string& error) {
  const std::optional<json> j = objectFrom(text, "outputTrims", error);
  if (!j) return std::nullopt;
  OutputTrims out;
  for (const auto& [name, o] : j->items()) {
    if (!o.is_object()) { error = "outputTrims." + name + " is not an object"; return std::nullopt; }
    OutputTrim t;
    for (const auto& [key, field] : {std::pair<const char*, double*>{"scale", &t.scale}, {"offset", &t.offset}}) {
      auto it = o.find(key);
      if (it == o.end()) continue;
      if (!it->is_number()) { error = "outputTrims." + name + "." + key + " is not a number"; return std::nullopt; }
      *field = it->get<double>();
    }
    out[name] = t;
  }
  return out;
}

}  // namespace rackbridge
