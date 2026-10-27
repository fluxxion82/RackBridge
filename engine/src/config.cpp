#include "rackbridge/config.h"
#include "nlohmann/json.hpp"

namespace rackbridge {

using json = nlohmann::json;

namespace {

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
  j["trimMs"] = c.trimMs;
  return j.dump();
}

std::optional<StudioConfig> studioConfigFromJson(const std::string& text, std::string& error) {
  try {
    const json j = json::parse(text);
    StudioConfig c;
    c.version = j.value("version", c.version);
    c.deviceName = j.value("deviceName", c.deviceName);
    if (j.contains("es8OutDeviceChannels") && j["es8OutDeviceChannels"].is_array() && j["es8OutDeviceChannels"].size() == 8)
      c.es8OutDeviceChannels = j["es8OutDeviceChannels"].get<std::array<int, 8>>();
    c.es5Enabled = j.value("es5Enabled", c.es5Enabled);
    c.trimMs = j.value("trimMs", c.trimMs);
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
  return j.dump();
}

std::optional<InstanceState> instanceStateFromJson(const std::string& text, std::string& error) {
  try {
    const json j = json::parse(text);
    InstanceState s;
    s.version = j.value("version", s.version);
    if (j.contains("role") && j["role"].is_string())
      if (auto r = roleFromName(j["role"].get<std::string>())) s.role = *r;
    s.label = j.value("label", s.label);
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
