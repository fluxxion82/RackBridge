#include "rackbridge/config.h"
#include <algorithm>
#include <cmath>
#include <limits>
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

// An integer is clamped into [lo, hi]; a missing or non-integer value leaves `out` untouched.
void readClampedInt(const json& j, const char* key, int lo, int hi, int& out) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer()) return;
  const auto n = it->is_number_unsigned() ? static_cast<std::int64_t>(std::min<std::uint64_t>(it->get<std::uint64_t>(), 1000000))
                                          : it->get<std::int64_t>();
  out = static_cast<int>(std::clamp<std::int64_t>(n, lo, hi));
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

// A finite number is clamped to [lo, hi]; anything else leaves `out` untouched.
void readDouble(const json& j, const char* key, double lo, double hi, double& out) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number()) return;
  const double v = it->get<double>();
  if (std::isfinite(v)) out = std::clamp(v, lo, hi);
}

// The file's "version" (1 when absent, not an integer, or outside 0..1000); below 2 is normalised to 2.
void readVersion(const json& j, int& version, int* fileVersion) {
  int fv = 1;
  readInt(j, "version", 0, 1000, fv);
  if (fileVersion) *fileVersion = fv;
  version = fv < 2 ? 2 : fv;
}

template <size_t N>
void readTrimArray(const json& j, const char* key, double lo, double hi, std::array<double, N>& out) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_array()) return;
  for (size_t i = 0; i < N && i < it->size(); ++i) {
    const json& v = (*it)[i];
    if (!v.is_number()) continue;
    const double d = v.get<double>();
    if (std::isfinite(d)) out[i] = std::clamp(d, lo, hi);
  }
}

// A finite value clamped to [lo, hi]; NaN and infinities give `def`.
double boundedOr(double v, double lo, double hi, double def) { return std::isfinite(v) ? std::clamp(v, lo, hi) : def; }

template <size_t N>
json trimArrayJson(const std::array<double, N>& a, double lo, double hi, double def) {
  json r = json::array();
  for (double v : a) r.push_back(boundedOr(v, lo, hi, def));
  return r;
}

template <typename E>
void readEnum(const json& j, const char* key, std::optional<E> (*fromName)(const std::string&), E& out) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_string()) return;
  if (auto e = fromName(it->get<std::string>())) out = *e;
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
  for (size_t i = 0; i < 8; ++i) {
    m.es8OutScale[i] = static_cast<float>(boundedOr(es8OutScale[i], kMinScale, kMaxScale, 1.0));
    m.es8OutOffset[i] = static_cast<float>(boundedOr(es8OutOffset[i], -kMaxOffset, kMaxOffset, 0.0));
  }
  m.es5Enabled = es5Enabled;
  for (size_t i = 0; i < es8InDeviceChannels.size(); ++i)
    m.es8InChannel[i] = es8InDeviceChannels[i] >= 1 && es8InDeviceChannels[i] <= 64 ? es8InDeviceChannels[i] - 1 : -1;
  return m;
}

namespace {

bool trimUsable(const InputTrim& t) {
  return !t.deviceUid.empty() && t.input >= 1 && t.input <= 4 && std::isfinite(t.gain) && t.gain >= InputTrim::kMinTrimGain &&
         t.gain <= InputTrim::kMaxTrimGain && std::isfinite(t.offset) && std::fabs(t.offset) <= InputTrim::kMaxTrimOffset;
}

json inputTrimJson(const InputTrim& t) {
  json o;
  o["deviceUid"] = t.deviceUid;
  o["input"] = t.input;
  o["gain"] = t.gain;
  o["offset"] = t.offset;
  o["reference"] = t.reference;
  o["referenceScale"] = boundedOr(t.referenceScale, StudioConfig::kMinScale, StudioConfig::kMaxScale, 1.0);
  o["referenceOffset"] = boundedOr(t.referenceOffset, -StudioConfig::kMaxOffset, StudioConfig::kMaxOffset, 0.0);
  o["checkMv"] = json::array({boundedOr(t.checkMv[0], -1e6, 1e6, 0.0), boundedOr(t.checkMv[1], -1e6, 1e6, 0.0)});
  o["date"] = t.date;
  return o;
}

// One stored trim: every field read individually; nullopt when the identity (uid, input) or the fit (gain, offset)
// is missing or out of bounds: such an entry is skipped, never repaired.
std::optional<InputTrim> inputTrimFrom(const json& o) {
  if (!o.is_object()) return std::nullopt;
  InputTrim t;
  t.gain = std::numeric_limits<double>::quiet_NaN();
  t.offset = std::numeric_limits<double>::quiet_NaN();
  t.input = 0;
  readString(o, "deviceUid", t.deviceUid, false);
  readInt(o, "input", 1, 4, t.input);
  if (auto it = o.find("gain"); it != o.end() && it->is_number()) t.gain = it->get<double>();
  if (auto it = o.find("offset"); it != o.end() && it->is_number()) t.offset = it->get<double>();
  if (!trimUsable(t)) return std::nullopt;
  readString(o, "reference", t.reference, true);
  readDouble(o, "referenceScale", StudioConfig::kMinScale, StudioConfig::kMaxScale, t.referenceScale);
  readDouble(o, "referenceOffset", -StudioConfig::kMaxOffset, StudioConfig::kMaxOffset, t.referenceOffset);
  if (auto it = o.find("checkMv"); it != o.end() && it->is_array() && it->size() == 2)
    for (size_t i = 0; i < 2; ++i)
      if ((*it)[i].is_number() && std::isfinite((*it)[i].get<double>()))
        t.checkMv[i] = std::clamp((*it)[i].get<double>(), -1e6, 1e6);   // the writer's bound
  readString(o, "date", t.date, true);
  return t;
}

}  // namespace

const InputTrim* findInputTrim(const StudioConfig& c, const std::string& deviceUid, int input) {
  for (const InputTrim& t : c.inputTrims)
    if (t.deviceUid == deviceUid && t.input == input) return &t;
  return nullptr;
}

bool putInputTrim(StudioConfig& c, const InputTrim& t) {
  if (!trimUsable(t)) return false;
  for (InputTrim& e : c.inputTrims)
    if (e.deviceUid == t.deviceUid && e.input == t.input) { e = t; return true; }
  c.inputTrims.push_back(t);
  return true;
}

bool removeInputTrim(StudioConfig& c, const std::string& deviceUid, int input) {
  const auto it = std::find_if(c.inputTrims.begin(), c.inputTrims.end(),
                               [&](const InputTrim& t) { return t.deviceUid == deviceUid && t.input == input; });
  if (it == c.inputTrims.end()) return false;
  c.inputTrims.erase(it);
  return true;
}

std::string toJson(const StudioConfig& c) {
  json j;
  j["version"] = c.version;
  j["deviceName"] = c.deviceName;
  j["es8OutDeviceChannels"] = c.es8OutDeviceChannels;
  j["es5Enabled"] = c.es5Enabled;
  j["trimMs"] = clampTrim(c.trimMs);
  j["es8OutScale"] = trimArrayJson(c.es8OutScale, StudioConfig::kMinScale, StudioConfig::kMaxScale, 1.0);
  j["es8OutOffset"] = trimArrayJson(c.es8OutOffset, -StudioConfig::kMaxOffset, StudioConfig::kMaxOffset, 0.0);
  json inputs = json::array();   // anything but a device input 1..64 is written 0, "not mapped", as the map reads it
  for (int ch : c.es8InDeviceChannels) inputs.push_back(ch >= 1 && ch <= 64 ? ch : 0);
  j["es8InDeviceChannels"] = inputs;
  json trims = json::array();
  for (const InputTrim& t : c.inputTrims)
    if (trimUsable(t)) trims.push_back(inputTrimJson(t));   // what a reader would skip is never written
  j["inputTrims"] = trims;
  return dumpSafe(j);
}

std::optional<StudioConfig> studioConfigFromJson(const std::string& text, std::string& error, int* fileVersion) {
  try {
    const json j = json::parse(text);
    if (!j.is_object()) { error = "root is not a JSON object"; return std::nullopt; }
    StudioConfig c;
    readVersion(j, c.version, fileVersion);
    readString(j, "deviceName", c.deviceName, false);
    auto it = j.find("es8OutDeviceChannels");
    if (it != j.end() && it->is_array() && it->size() == c.es8OutDeviceChannels.size())
      for (size_t i = 0; i < c.es8OutDeviceChannels.size(); ++i) {
        int v;
        if (intInRange((*it)[i], 1, 64, v)) c.es8OutDeviceChannels[i] = v;
      }
    readBool(j, "es5Enabled", c.es5Enabled);
    readTrim(j, "trimMs", c.trimMs);
    readTrimArray(j, "es8OutScale", StudioConfig::kMinScale, StudioConfig::kMaxScale, c.es8OutScale);
    readTrimArray(j, "es8OutOffset", -StudioConfig::kMaxOffset, StudioConfig::kMaxOffset, c.es8OutOffset);
    if (auto in = j.find("es8InDeviceChannels"); in != j.end() && in->is_array() && in->size() == c.es8InDeviceChannels.size())
      for (size_t i = 0; i < c.es8InDeviceChannels.size(); ++i) {
        int v;
        if (intInRange((*in)[i], 0, 64, v)) c.es8InDeviceChannels[i] = v;   // 0: not mapped
      }
    if (auto tr = j.find("inputTrims"); tr != j.end() && tr->is_array())
      for (const json& o : *tr)
        if (const std::optional<InputTrim> t = inputTrimFrom(o); t && !findInputTrim(c, t->deviceUid, t->input))
          c.inputTrims.push_back(*t);   // the first entry for a (device, input) wins
    return c;
  } catch (const std::exception& e) {
    error = e.what();
    return std::nullopt;
  }
}

const char* roleName(Role r) {
  switch (r) { case Role::Clock: return "clock"; case Role::Voice: return "voice"; case Role::Cv: return "cv"; }
  return "clock";
}
std::optional<Role> roleFromName(const std::string& n) {
  if (n == "clock") return Role::Clock;
  if (n == "voice") return Role::Voice;
  if (n == "cv") return Role::Cv;
  return std::nullopt;
}

const char* voiceModeName(VoiceMode m) { return m == VoiceMode::Poly ? "poly" : "mono"; }
std::optional<VoiceMode> voiceModeFromName(const std::string& n) {
  if (n == "mono") return VoiceMode::Mono;
  if (n == "poly") return VoiceMode::Poly;
  return std::nullopt;
}
const char* velocityRangeName(VelocityRange r) { return r == VelocityRange::V8 ? "8v" : "5v"; }
std::optional<VelocityRange> velocityRangeFromName(const std::string& n) {
  if (n == "5v") return VelocityRange::V5;
  if (n == "8v") return VelocityRange::V8;
  return std::nullopt;
}
const char* modSourceName(ModSource s) { return s == ModSource::Aftertouch ? "aftertouch" : "modwheel"; }
std::optional<ModSource> modSourceFromName(const std::string& n) {
  if (n == "modwheel") return ModSource::ModWheel;
  if (n == "aftertouch") return ModSource::Aftertouch;
  return std::nullopt;
}
const char* cvRangeName(CvRangeMode m) {
  switch (m) {
    case CvRangeMode::Pm5: return "pm5";
    case CvRangeMode::Zero5: return "0to5";
    case CvRangeMode::Zero10: return "0to10";
    case CvRangeMode::Pm10: return "pm10";
  }
  return "0to5";
}
std::optional<CvRangeMode> cvRangeFromName(const std::string& n) {
  if (n == "pm5") return CvRangeMode::Pm5;
  if (n == "0to5") return CvRangeMode::Zero5;
  if (n == "0to10") return CvRangeMode::Zero10;
  if (n == "pm10") return CvRangeMode::Pm10;
  return std::nullopt;
}

std::string toJson(const InstanceState& s) {
  json c;
  c["clockPort"] = portJson(s.clock.clockPort);
  c["runPort"] = portJson(s.clock.runPort);
  c["resetPort"] = portJson(s.clock.resetPort);

  json vslots = json::array();
  for (const VoiceSlot& sl : s.voice.slots) {
    json o;
    o["pitchPort"] = portJson(sl.pitchPort);
    o["gatePort"] = portJson(sl.gatePort);
    o["table"] = sl.table;
    vslots.push_back(o);
  }
  json v;
  v["voices"] = std::clamp(s.voice.voices, 1, VoiceSettings::kMaxVoices);
  v["mode"] = voiceModeName(s.voice.mode);
  v["legato"] = s.voice.legato;
  v["slots"] = vslots;
  v["velocityPort"] = portJson(s.voice.velocityPort);
  v["velocityRange"] = velocityRangeName(s.voice.velocityRange);
  v["modPort"] = portJson(s.voice.modPort);
  v["modSource"] = modSourceName(s.voice.modSource);

  json cslots = json::array();
  for (const CvSlot& sl : s.cv.slots) {
    json o;
    o["port"] = portJson(sl.port);
    o["range"] = cvRangeName(sl.range);
    o["slewMs"] = std::isfinite(sl.slewMs) ? std::clamp(sl.slewMs, 0.0, CvSettings::kMaxSlewMs) : 0.0;
    cslots.push_back(o);
  }
  json cv;
  cv["slots"] = cslots;

  json j;
  j["version"] = s.version;
  j["role"] = roleName(s.role);
  j["label"] = s.label;
  j["clock"] = c;
  j["voice"] = v;
  j["cv"] = cv;
  return dumpSafe(j);
}

std::optional<InstanceState> instanceStateFromJson(const std::string& text, std::string& error, int* fileVersion) {
  try {
    const json j = json::parse(text);
    if (!j.is_object()) { error = "root is not a JSON object"; return std::nullopt; }
    InstanceState s;
    readVersion(j, s.version, fileVersion);
    readEnum(j, "role", roleFromName, s.role);
    readString(j, "label", s.label, true);
    if (j.contains("clock") && j["clock"].is_object()) {
      const json& c = j["clock"];
      s.clock.clockPort = portFrom(c, "clockPort", s.clock.clockPort);
      s.clock.runPort = portFrom(c, "runPort", s.clock.runPort);
      s.clock.resetPort = portFrom(c, "resetPort", s.clock.resetPort);
    }
    if (j.contains("voice") && j["voice"].is_object()) {
      const json& v = j["voice"];
      VoiceSettings& vs = s.voice;
      readClampedInt(v, "voices", 1, VoiceSettings::kMaxVoices, vs.voices);
      readEnum(v, "mode", voiceModeFromName, vs.mode);
      readBool(v, "legato", vs.legato);
      vs.velocityPort = portFrom(v, "velocityPort", vs.velocityPort);
      readEnum(v, "velocityRange", velocityRangeFromName, vs.velocityRange);
      vs.modPort = portFrom(v, "modPort", vs.modPort);
      readEnum(v, "modSource", modSourceFromName, vs.modSource);
      if (auto it = v.find("slots"); it != v.end() && it->is_array())
        for (size_t i = 0; i < vs.slots.size() && i < it->size(); ++i) {
          const json& o = (*it)[i];
          if (!o.is_object()) continue;
          vs.slots[i].pitchPort = portFrom(o, "pitchPort", vs.slots[i].pitchPort);
          vs.slots[i].gatePort = portFrom(o, "gatePort", vs.slots[i].gatePort);
          readString(o, "table", vs.slots[i].table, true);
        }
    }
    if (j.contains("cv") && j["cv"].is_object())
      if (auto it = j["cv"].find("slots"); it != j["cv"].end() && it->is_array())
        for (size_t i = 0; i < s.cv.slots.size() && i < it->size(); ++i) {
          const json& o = (*it)[i];
          if (!o.is_object()) continue;
          s.cv.slots[i].port = portFrom(o, "port", s.cv.slots[i].port);
          readEnum(o, "range", cvRangeFromName, s.cv.slots[i].range);
          readDouble(o, "slewMs", 0.0, CvSettings::kMaxSlewMs, s.cv.slots[i].slewMs);
        }
    return s;
  } catch (const std::exception& e) {
    error = e.what();
    return std::nullopt;
  }
}

}  // namespace rackbridge
