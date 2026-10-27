#include "rackbridge/config.h"
#include <algorithm>
#include <cmath>
#include "nlohmann/json.hpp"

namespace rackbridge {

using json = nlohmann::json;

namespace {

// Typed field readers: a missing key or a wrong type leaves `out` untouched.
void readString(const json& j, const char* key, std::string& out, bool allowEmpty) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_string()) return;
  auto v = it->get<std::string>();
  if (v.empty() && !allowEmpty) return;
  out = std::move(v);
}

void readBool(const json& j, const char* key, bool& out) {
  auto it = j.find(key);
  if (it != j.end() && it->is_boolean()) out = it->get<bool>();
}

// Integers only (1e10 and 1.5 are floats in nlohmann), within [lo, hi].
bool intInRange(const json& v, int lo, int hi, int& out) {
  if (!v.is_number_integer()) return false;
  if (v.is_number_unsigned()) {
    const auto u = v.get<std::uint64_t>();
    if (u > static_cast<std::uint64_t>(hi)) return false;
    out = static_cast<int>(u);
    return out >= lo;
  }
  const auto i = v.get<std::int64_t>();
  if (i < lo || i > hi) return false;
  out = static_cast<int>(i);
  return true;
}

void readInt(const json& j, const char* key, int lo, int hi, int& out) {
  auto it = j.find(key);
  if (it == j.end()) return;
  int v;
  if (intInRange(*it, lo, hi, v)) out = v;
}

double clampTrim(double v) {
  if (!std::isfinite(v)) return 0.0;
  return std::clamp(v, -StudioConfig::kMaxTrimMs, StudioConfig::kMaxTrimMs);
}

void readTrim(const json& j, const char* key, double& out) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number()) return;
  const double v = it->get<double>();
  if (std::isfinite(v)) out = clampTrim(v);
}

std::string dumpSafe(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

json portJson(const std::optional<PortId>& p) { return p ? json(portName(*p)) : json(nullptr); }

// Missing key: keep the default. Explicit null or an unknown name: no port.
std::optional<PortId> portFrom(const json& j, const char* key, std::optional<PortId> def) {
  auto it = j.find(key);
  if (it == j.end()) return def;
  if (!it->is_string()) return std::nullopt;
  return parsePort(it->get<std::string>());
}

}  // namespace

HardwareMap StudioConfig::hardwareMap() const {
  HardwareMap m;
  for (size_t i = 0; i < es8OutDeviceChannels.size(); ++i)
    m.es8OutChannel[i] = es8OutDeviceChannels[i] >= 1 ? es8OutDeviceChannels[i] - 1 : -1;
  m.es5Enabled = es5Enabled;
  return m;
}

std::string toJson(const StudioConfig& c) {
  json j;
  j["version"] = c.version;
  j["deviceName"] = c.deviceName;
  j["es8OutDeviceChannels"] = c.es8OutDeviceChannels;
  j["es5Enabled"] = c.es5Enabled;
  j["trimMs"] = clampTrim(c.trimMs);
  return dumpSafe(j);
}

std::optional<StudioConfig> studioConfigFromJson(const std::string& text, std::string& error) {
  try {
    const json j = json::parse(text);
    if (!j.is_object()) { error = "root is not a JSON object"; return std::nullopt; }
    StudioConfig c;
    readInt(j, "version", 0, 1000, c.version);
    readString(j, "deviceName", c.deviceName, false);
    auto it = j.find("es8OutDeviceChannels");
    if (it != j.end() && it->is_array() && it->size() == c.es8OutDeviceChannels.size())
      for (size_t i = 0; i < c.es8OutDeviceChannels.size(); ++i) {
        int v;
        if (intInRange((*it)[i], 1, 64, v)) c.es8OutDeviceChannels[i] = v;
      }
    readBool(j, "es5Enabled", c.es5Enabled);
    readTrim(j, "trimMs", c.trimMs);
    return c;
  } catch (const std::exception& e) {
    error = e.what();
    return std::nullopt;
  }
}

const char* roleName(Role r) {
  switch (r) { case Role::Clock: return "clock"; }
  return "clock";
}

std::optional<Role> roleFromName(const std::string& name) {
  if (name == "clock") return Role::Clock;
  return std::nullopt;
}

std::string toJson(const InstanceState& s) {
  json c;
  c["clockPort"] = portJson(s.clock.clockPort);
  c["runPort"] = portJson(s.clock.runPort);
  c["resetPort"] = portJson(s.clock.resetPort);
  json j;
  j["version"] = s.version;
  j["role"] = roleName(s.role);
  j["label"] = s.label;
  j["clock"] = c;
  return dumpSafe(j);
}

std::optional<InstanceState> instanceStateFromJson(const std::string& text, std::string& error) {
  try {
    const json j = json::parse(text);
    if (!j.is_object()) { error = "root is not a JSON object"; return std::nullopt; }
    InstanceState s;
    readInt(j, "version", 0, 1000, s.version);
    if (j.contains("role") && j["role"].is_string())
      if (auto r = roleFromName(j["role"].get<std::string>())) s.role = *r;
    readString(j, "label", s.label, true);
    if (j.contains("clock") && j["clock"].is_object()) {
      const json& c = j["clock"];
      s.clock.clockPort = portFrom(c, "clockPort", s.clock.clockPort);
      s.clock.runPort = portFrom(c, "runPort", s.clock.runPort);
      s.clock.resetPort = portFrom(c, "resetPort", s.clock.resetPort);
    }
    return s;
  } catch (const std::exception& e) {
    error = e.what();
    return std::nullopt;
  }
}

}  // namespace rackbridge
