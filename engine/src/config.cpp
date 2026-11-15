#include "rackbridge/config.h"
#include <algorithm>
#include <cmath>
#include <iterator>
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

json portJson(const PortRef& p) { return p.empty() ? json(nullptr) : json(p); }

// Missing key: keep the default. Explicit null, or a string that is not an output port's name: no port. M7: a name of a
// port this studio does not have is kept (design §5.4: unresolved references are kept).
PortRef portFrom(const json& j, const char* key, const PortRef& def) {
  auto it = j.find(key);
  if (it == j.end()) return def;
  if (!it->is_string() || !isOutputPortName(it->get<std::string>())) return {};
  return it->get<std::string>();
}

}  // namespace

bool isOutputPortName(const std::string& name) {
  std::string module, word;
  int jack = 0;
  return splitPortName(name, module, word, jack) && word != "in";
}

bool isInputPortName(const std::string& name) {
  std::string module, word;
  int jack = 0;
  return splitPortName(name, module, word, jack) && word == "in";
}

LegacyKeys StudioConfig::legacyKeys() const {
  LegacyKeys k;
  k.deviceName = deviceName;
  k.outs = es8OutDeviceChannels;
  k.ins = es8InDeviceChannels;
  k.es5Enabled = es5Enabled;
  k.scale = es8OutScale;
  k.offset = es8OutOffset;
  return k;
}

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

// M7: the es8 jack an input port names (1..4), else 0.
int es8Input(const std::string& port) {
  std::string module, word;
  int jack = 0;
  return splitPortName(port, module, word, jack) && module == "es8" && word == "in" && jack >= 1 && jack <= 4 ? jack : 0;
}

// M7: inputPort from input when it is empty, input from an es8 inputPort (0 for any other port).
void fillTrimIdentity(InputTrim& t) {
  if (t.inputPort.empty() && t.input >= 1 && t.input <= 4) t.inputPort = "es8.in" + std::to_string(t.input);
  t.input = es8Input(t.inputPort);
}

// Decision 56 (Codex item 78): storable by the port's name alone, never by the studio, so replacing, removing or re-adding
// a module never drops another device's trim. A module id names its type: an Expert Sleepers input is always 10 V (v0.1's
// 5-20); a generic interface's within any input's bounds (its volts may change). Whether a trim applies is its port's
// (inputTrimFits with the port's volts): putInputTrim for a new trim, appliedInputTrim (Task 15 Step 3b) where it is used.
bool trimUsable(const InputTrim& t) {
  if (t.deviceUid.empty() || !isInputPortName(t.inputPort)) return false;
  std::string module, word;
  int jack = 0;
  const bool generic = splitPortName(t.inputPort, module, word, jack) && validModuleId(module, ModuleType::Generic);
  const double lo = generic ? InputTrim::kMinStoredGain : InputTrim::kMinTrimGain;
  const double hi = generic ? InputTrim::kMaxStoredGain : InputTrim::kMaxTrimGain;
  return std::isfinite(t.gain) && t.gain >= lo && t.gain <= hi && std::isfinite(t.offset) &&
         std::fabs(t.offset) <= InputTrim::kMaxTrimOffset;
}

// v3 (design §5.1): inputPort is the identity; input only for es8.in1..4 (as the reader fills it).
json inputTrimJson(const InputTrim& t) {
  json o;
  o["deviceUid"] = t.deviceUid;
  if (t.input >= 1 && t.input <= 4) o["input"] = t.input;
  o["inputPort"] = t.inputPort;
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
  readString(o, "inputPort", t.inputPort, false);   // M7: the identity when present; else input n is es8.in<n>
  fillTrimIdentity(t);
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
  if (input < 1 || input > 4) return nullptr;   // M7: entries of other input ports carry input 0
  for (const InputTrim& t : c.inputTrims)
    if (t.deviceUid == deviceUid && t.input == input) return &t;
  return nullptr;
}

const InputTrim* findInputTrim(const StudioConfig& c, const std::string& deviceUid, const std::string& inputPort) {
  for (const InputTrim& t : c.inputTrims)
    if (t.deviceUid == deviceUid && t.inputPort == inputPort) return &t;
  return nullptr;
}

bool inputTrimFits(double gain, double offset, double voltsFs) {
  return std::isfinite(gain) && std::isfinite(offset) && std::isfinite(voltsFs) && gain >= voltsFs / 2.0 &&
         gain <= voltsFs * 2.0 && std::fabs(offset) <= InputTrim::kMaxTrimOffset;
}

bool putInputTrim(StudioConfig& c, const InputTrim& in) {
  InputTrim t = in;
  fillTrimIdentity(t);
  // A new trim must fit the port it was measured on (Decision 56); the stored ones are never checked against the studio.
  if (!trimUsable(t) || !inputTrimFits(t.gain, t.offset, inputPortVolts(c.studio, t.inputPort))) return false;
  for (InputTrim& e : c.inputTrims)
    if (e.deviceUid == t.deviceUid && e.inputPort == t.inputPort) { e = t; return true; }
  c.inputTrims.push_back(t);
  return true;
}

void storeInputTrim(std::vector<InputTrim>& trims, const InputTrim& t) {
  for (InputTrim& e : trims)
    if (e.deviceUid == t.deviceUid && e.inputPort == t.inputPort) { e = t; return; }
  trims.push_back(t);
}

bool removeInputTrim(StudioConfig& c, const std::string& deviceUid, int input) {
  const auto it = std::find_if(c.inputTrims.begin(), c.inputTrims.end(), [&](const InputTrim& t) {
    return input >= 1 && input <= 4 && t.deviceUid == deviceUid && t.input == input;
  });
  if (it == c.inputTrims.end()) return false;
  c.inputTrims.erase(it);
  return true;
}

bool removeInputTrim(StudioConfig& c, const std::string& deviceUid, const std::string& inputPort) {
  const auto it = std::find_if(c.inputTrims.begin(), c.inputTrims.end(),
                               [&](const InputTrim& t) { return t.deviceUid == deviceUid && t.inputPort == inputPort; });
  if (it == c.inputTrims.end()) return false;
  c.inputTrims.erase(it);
  return true;
}

namespace {

// ---- M7: the studio in config.json (design §4.1, §4.2, §5.1) -------------------------------------------------------

json intsJson(const std::vector<int>& v) {
  json a = json::array();
  for (int x : v) a.push_back(x);
  return a;
}

json studioModuleJson(const StudioModule& m) {
  json o;
  o["id"] = m.id;
  o["type"] = moduleTypeInfo(m.type).id;
  o["label"] = m.label;
  switch (moduleTypeInfo(m.type).placement) {
    case Placement::Device:
      o["device"] = m.device;
      if (m.type == ModuleType::Es8) o["link"] = m.link == Es8Link::Adat ? "adat" : "usb";
      if (m.type == ModuleType::Es6 && m.es7) o["es7"] = true;
      if (m.type == ModuleType::Es6) o["host"] = m.host;   // Phase H: the header it is on
      if (!m.adatPort.empty()) o["adatPort"] = m.adatPort;
      if (m.wiringToConfirm) o["wiringToConfirm"] = true;
      if (m.channelsToCheck) o["channelsToCheck"] = true;
      o["outs"] = intsJson(m.outs);
      o["ins"] = intsJson(m.ins);
      if (m.type == ModuleType::Generic) {   // design §4.5: volts not given are null
        o["outVolts"] = m.outVolts != 0.0 ? json(m.outVolts) : json(nullptr);
        o["inVolts"] = m.inVolts != 0.0 ? json(m.inVolts) : json(nullptr);
        o["inDc"] = m.inDc;
      }
      break;
    case Placement::HostPair:
      o["host"] = m.host;
      if (m.dataChannels.empty()) o["pair"] = m.pair;
      else o["dataChannels"] = intsJson(m.dataChannels);
      break;
    case Placement::Header:
      o["host"] = m.host;
      o["header"] = m.header;
      if (m.type == ModuleType::Esx8Cv) o["range"] = m.range == CvRange::Wide ? "wide" : "calibrated";
      break;
  }
  return o;
}

void writeStudio(json& j, const StudioConfig& c) {
  json devices = json::array();
  for (const StudioDevice& d : c.studio.devices) devices.push_back(json{{"id", d.id}, {"uid", d.uid}, {"name", d.name}});
  j["devices"] = devices;
  j["nextDeviceId"] = deviceIdMark(c.studio);   // review round 1: removed devices' ids stay burned
  j["liveDevice"] = json{{"uid", c.studio.liveDevice.uid}, {"name", c.studio.liveDevice.name}, {"channel", c.studio.liveDevice.channel}};
  json modules = json::array();
  for (const StudioModule& m : c.studio.modules) modules.push_back(studioModuleJson(m));
  j["modules"] = modules;
  json trims = json::object();
  for (const auto& [name, t] : c.outputTrims)
    trims[name] = json{{"scale", boundedOr(t.scale, kMinTrimScale, kMaxTrimScale, 1.0)},
                       {"offset", boundedOr(t.offset, -kMaxTrimOffsetFs, kMaxTrimOffsetFs, 0.0)}};
  j["outputTrims"] = trims;
  json perDevice = json::object();
  for (const auto& [id, ms] : c.deviceTrimMs) perDevice[id] = clampTrim(ms);
  j["deviceTrimMs"] = perDevice;
  if (!c.deviceBufferFrames.empty()) {   // Task 15b: only when set
    json frames = json::object();
    for (const auto& [id, n] : c.deviceBufferFrames) frames[id] = n;
    j["deviceBufferFrames"] = frames;
  }
}

// Strict where the lenient field rule would change the studio's meaning: a module or device entry that is not an
// object, lacks its id or type, names an unknown type, or carries a key of the wrong type is an error (the studio is
// refused, never repaired: design §5.2). Missing optional keys take their defaults; unknown keys are ignored.
bool readInts(const json& o, const char* key, std::vector<int>& out, std::string& error, const std::string& where) {
  auto it = o.find(key);
  if (it == o.end()) return true;
  if (!it->is_array()) { error = where + ": \"" + key + "\" is not an array"; return false; }
  out.clear();
  for (const json& v : *it) {
    int x = 0;
    if (!intInRange(v, 0, kMaxDeviceChannel, x)) { error = where + ": \"" + key + "\" holds a value that is not a channel"; return false; }
    out.push_back(x);
  }
  return true;
}

bool readStrictString(const json& o, const char* key, std::string& out, std::string& error, const std::string& where) {
  auto it = o.find(key);
  if (it == o.end()) return true;
  if (!it->is_string()) { error = where + ": \"" + key + "\" is not a string"; return false; }
  out = it->get<std::string>();
  return true;
}

bool readStrictInt(const json& o, const char* key, int lo, int hi, int& out, std::string& error, const std::string& where) {
  auto it = o.find(key);
  if (it == o.end()) return true;
  if (!intInRange(*it, lo, hi, out)) { error = where + ": \"" + key + "\" is not an integer " + std::to_string(lo) + "-" + std::to_string(hi); return false; }
  return true;
}

// Volts at full scale (design §4.5): a number, or null / absent for "not given" (0). The range is studioError's.
bool readStrictVolts(const json& o, const char* key, double& out, std::string& error, const std::string& where) {
  auto it = o.find(key);
  if (it == o.end() || it->is_null()) return true;
  if (!it->is_number()) { error = where + ": \"" + key + "\" is not a number"; return false; }
  out = it->get<double>();
  return true;
}

bool readStudio(const json& j, Studio& s, std::string& error) {
  s = Studio{};
  auto devs = j.find("devices");
  if (devs == j.end() || !devs->is_array()) { error = "\"devices\" is not an array"; return false; }
  for (size_t i = 0; i < devs->size(); ++i) {
    const json& o = (*devs)[i];
    const std::string where = "devices[" + std::to_string(i) + "]";
    if (!o.is_object()) { error = where + " is not an object"; return false; }
    StudioDevice d;
    if (!readStrictString(o, "id", d.id, error, where) || !readStrictString(o, "uid", d.uid, error, where) ||
        !readStrictString(o, "name", d.name, error, where))
      return false;
    s.devices.push_back(d);
  }
  auto mods = j.find("modules");
  if (mods == j.end() || !mods->is_array()) { error = "\"modules\" is not an array"; return false; }
  struct Defaults { bool pair, dataChannels; };   // which ES-5 keys the entry left out (applied once the hosts are known)
  std::vector<Defaults> given;
  for (size_t i = 0; i < mods->size(); ++i) {
    const json& o = (*mods)[i];
    const std::string where = "modules[" + std::to_string(i) + "]";
    if (!o.is_object()) { error = where + " is not an object"; return false; }
    StudioModule m;
    std::string type, link, range;
    if (!readStrictString(o, "id", m.id, error, where) || !readStrictString(o, "type", type, error, where))
      return false;
    const std::optional<ModuleType> t = moduleTypeFromId(type);
    if (!t) { error = where + ": unknown type '" + type + "'"; return false; }
    m.type = *t;
    // Review fix (Codex A2): a default only for a key that is absent; an explicit "" is kept for studioError to refuse.
    m.label = moduleTypeInfo(m.type).displayName;
    if (!readStrictString(o, "label", m.label, error, where) || !readStrictString(o, "device", m.device, error, where) ||
        !readStrictString(o, "host", m.host, error, where) || !readStrictString(o, "link", link, error, where) ||
        !readStrictString(o, "range", range, error, where) || !readStrictString(o, "adatPort", m.adatPort, error, where) ||
        !readInts(o, "outs", m.outs, error, where) ||
        !readInts(o, "ins", m.ins, error, where) || !readInts(o, "dataChannels", m.dataChannels, error, where) ||
        !readStrictInt(o, "pair", 0, 4, m.pair, error, where) || !readStrictInt(o, "header", 0, 6, m.header, error, where))
      return false;
    // Review fix (Codex A4): a key only some types take is refused by its presence on any other type (default-valued
    // or null included), since the typed studio cannot tell it from an absent one and the next save would drop it.
    const auto only = [&](const char* key, bool allowed, const char* whose) {
      if (allowed || !o.contains(key)) return true;
      error = where + ": \"" + key + "\" is " + whose + " only";
      return false;
    };
    if (!only("link", m.type == ModuleType::Es8, "an ES-8's") || !only("range", m.type == ModuleType::Esx8Cv, "an ESX-8CV's") ||
        !only("es7", m.type == ModuleType::Es6, "an ES-6's") || !only("outVolts", m.type == ModuleType::Generic, "an interface's") ||
        !only("inVolts", m.type == ModuleType::Generic, "an interface's") || !only("inDc", m.type == ModuleType::Generic, "an interface's"))
      return false;
    const bool wired = m.type == ModuleType::Es3 || m.type == ModuleType::Es6 || m.type == ModuleType::Es8;
    if (!only("adatPort", wired, "an ES-3's, an ES-6's or an ES-8's") || !only("wiringToConfirm", wired, "an ES-3's, an ES-6's or an ES-8's") ||
        !only("channelsToCheck", wired, "an ES-3's, an ES-6's or an ES-8's"))
      return false;
    for (const auto& [key, flag] : {std::pair<const char*, bool*>{"wiringToConfirm", &m.wiringToConfirm}, {"channelsToCheck", &m.channelsToCheck}}) {
      auto w = o.find(key);
      if (w == o.end()) continue;
      if (!w->is_boolean()) { error = where + ": \"" + key + "\" is not a boolean"; return false; }
      *flag = w->get<bool>();
    }
    if (o.contains("link")) {
      if (link != "usb" && link != "adat") { error = where + ": \"link\" must be \"usb\" or \"adat\""; return false; }
      m.link = link == "adat" ? Es8Link::Adat : Es8Link::Usb;
    }
    if (o.contains("range")) {
      if (range != "calibrated" && range != "wide") { error = where + ": \"range\" must be \"calibrated\" or \"wide\""; return false; }
      m.range = range == "wide" ? CvRange::Wide : CvRange::Calibrated;
    }
    if (auto e7 = o.find("es7"); e7 != o.end()) {
      if (!e7->is_boolean()) { error = where + ": \"es7\" is not a boolean"; return false; }
      m.es7 = e7->get<bool>();
    }
    if (!readStrictVolts(o, "outVolts", m.outVolts, error, where) || !readStrictVolts(o, "inVolts", m.inVolts, error, where))
      return false;
    if (auto dc = o.find("inDc"); dc != o.end()) {
      if (!dc->is_boolean()) { error = where + ": \"inDc\" is not a boolean"; return false; }
      m.inDc = dc->get<bool>();
    }
    s.modules.push_back(m);
    given.push_back(Defaults{o.contains("pair"), o.contains("dataChannels")});
  }
  // Review fix (Opus Phase A #2): design §4.2's ES-5 defaults for a key left out: pair 4 on an ES-8 or ES-3, data
  // channels [7, 8] on an ES-9. An explicit 0 or [] stays (studioError refuses it).
  for (size_t i = 0; i < s.modules.size(); ++i) {
    StudioModule& m = s.modules[i];
    if (m.type != ModuleType::Es5) continue;
    const StudioModule* h = findModule(s, m.host);
    if (!h) continue;
    if ((h->type == ModuleType::Es8 || h->type == ModuleType::Es3) && !given[i].pair && !given[i].dataChannels) m.pair = kDefaultEs5Pair;
    if (h->type == ModuleType::Es9 && !given[i].dataChannels && !given[i].pair) m.dataChannels.assign(kDefaultEs9Es5Channels.begin(), kDefaultEs9Es5Channels.end());
  }
  // Live's device: default the device of module es8, else the first device (design §4.1).
  if (auto lv = j.find("liveDevice"); lv != j.end()) {
    if (!lv->is_object()) { error = "\"liveDevice\" is not an object"; return false; }
    if (!readStrictString(*lv, "uid", s.liveDevice.uid, error, "liveDevice") ||
        !readStrictString(*lv, "name", s.liveDevice.name, error, "liveDevice") ||
        !readStrictInt(*lv, "channel", 1, kMaxDeviceChannel, s.liveDevice.channel, error, "liveDevice"))
      return false;
  } else {
    const StudioModule* es8 = findModule(s, "es8");
    const StudioDevice* d = es8 ? findStudioDevice(s, es8->device) : (s.devices.empty() ? nullptr : &s.devices[0]);
    if (d) s.liveDevice = LiveDevice{d->uid, d->name, 1};
  }
  // Review round 1: the device ids' high-water mark, read leniently (missing or invalid: one past the highest dev<n>).
  readInt(j, "nextDeviceId", 1, kDeviceIdsExhausted, s.nextDeviceId);
  s.nextDeviceId = deviceIdMark(s);
  return true;
}

// An integer "version" above readVersion's cap (1000): a newer file, so "version 3 or more" (Decision 4).
bool versionAboveCap(const json& j) {
  auto it = j.find("version");
  if (it == j.end() || !it->is_number_integer()) return false;
  return it->is_number_unsigned() ? it->get<std::uint64_t>() > 1000 : it->get<std::int64_t>() > 1000;
}

// Review fix (Codex A1): the studio keys of a refused file, as written.
std::string studioKeysJson(const json& j) {
  json o = json::object();
  for (const char* key : {"devices", "nextDeviceId", "modules", "liveDevice"})
    if (auto it = j.find(key); it != j.end()) o[key] = *it;
  return dumpSafe(o);
}

void readOutputTrims(const json& j, OutputTrims& out) {
  auto it = j.find("outputTrims");
  if (it == j.end() || !it->is_object()) return;
  for (const auto& [name, o] : it->items()) {
    if (!o.is_object()) continue;
    std::string module, word;
    int jack = 0;
    if (!splitPortName(name, module, word, jack) || word == "in") continue;
    OutputTrim t;
    readDouble(o, "scale", kMinTrimScale, kMaxTrimScale, t.scale);
    readDouble(o, "offset", -kMaxTrimOffsetFs, kMaxTrimOffsetFs, t.offset);
    out[name] = t;
  }
}

void readDeviceTrims(const json& j, std::map<std::string, double>& out) {
  auto it = j.find("deviceTrimMs");
  if (it == j.end() || !it->is_object()) return;
  for (const auto& [id, v] : it->items())
    if (v.is_number() && std::isfinite(v.get<double>())) out[id] = clampTrim(v.get<double>());
}

// Task 15b: after the studio is known (an entry needs a device id the studio has).
void readDeviceBufferFrames(const json& j, const Studio& studio, std::map<std::string, uint32_t>& out) {
  auto it = j.find("deviceBufferFrames");
  if (it == j.end() || !it->is_object()) return;
  for (const auto& item : it->items()) {
    const std::string& id = item.key();
    const json& v = item.value();
    int frames = 0;
    const bool known = std::any_of(studio.devices.begin(), studio.devices.end(), [&](const StudioDevice& d) { return d.id == id; });
    if (known && intInRange(v, StudioConfig::kMinDeviceBufferFrames, StudioConfig::kMaxDeviceBufferFrames, frames))
      out[id] = uint32_t(frames);
  }
}

void setLegacy(StudioConfig& c, const LegacyKeys& k) {
  c.deviceName = k.deviceName;
  c.es8OutDeviceChannels = k.outs;
  c.es8InDeviceChannels = k.ins;
  c.es5Enabled = k.es5Enabled;
  c.es8OutScale = k.scale;
  c.es8OutOffset = k.offset;
}

}  // namespace

StudioConfig withMigratedStudio(StudioConfig c) {
  c.studio = migratedStudio(c.legacyKeys());
  c.outputTrims = migratedOutputTrims(c.legacyKeys());
  c.origin = StudioOrigin::Migrated;
  c.studioRefused.clear();
  c.studioAsRead.clear();
  return c;
}

void syncMigratedStudio(StudioConfig& c) {
  if (c.origin == StudioOrigin::Explicit) return;
  const StudioDevice before = c.studio.devices.empty() ? StudioDevice{} : c.studio.devices.front();
  c.studio = migratedStudio(c.legacyKeys());
  if (before.name == c.deviceName && !c.studio.devices.empty()) c.studio.devices.front().uid = before.uid;   // a UID the bridge found stays
  c.outputTrims = migratedOutputTrims(c.legacyKeys());
}

std::string studioEditRefusal(const StudioConfig& c) {
  if (!c.studioAsRead.empty()) return c.studioRefused;
  return c.origin == StudioOrigin::Explicit ? studioError(c.studio) : std::string();
}

namespace {
void followStudio(StudioConfig& c) {
  if (c.origin == StudioOrigin::Explicit) setLegacy(c, v2View(c.studio, c.outputTrims));
  else syncMigratedStudio(c);
}
}  // namespace

StudioConfig withEmptyStudio(StudioConfig c) {
  c.version = std::max(c.version, 3);
  c.origin = StudioOrigin::Explicit;
  c.studio = Studio{};
  c.studioRefused.clear();
  c.studioAsRead.clear();
  c.outputTrims.clear();
  c.deviceTrimMs.clear();
  c.deviceBufferFrames.clear();
  followStudio(c);   // the v2 view of no device: no device name, no ES-5
  return c;
}

StudioConfig firstRunConfig() { return withEmptyStudio(StudioConfig{}); }

void setStudioOutputTrim(StudioConfig& c, const std::string& port, double scale, double offset) {
  const OutputTrim t{std::isfinite(scale) ? std::clamp(scale, kMinTrimScale, kMaxTrimScale) : 1.0,
                     std::isfinite(offset) ? std::clamp(offset, -kMaxTrimOffsetFs, kMaxTrimOffsetFs) : 0.0};
  std::string module, word;
  int jack = 0;
  if (c.origin != StudioOrigin::Explicit && splitPortName(port, module, word, jack) && module == "es8" && word == "out" &&
      jack >= 1 && jack <= 8) {
    c.es8OutScale[size_t(jack - 1)] = t.scale;
    c.es8OutOffset[size_t(jack - 1)] = t.offset;
    syncMigratedStudio(c);
    return;
  }
  if (t.scale == 1.0 && t.offset == 0.0) c.outputTrims.erase(port);
  else c.outputTrims[port] = t;
  followStudio(c);
}

std::string studioJson(const Studio& s) {
  json j = json::object();
  json devices = json::array();
  for (const StudioDevice& d : s.devices) devices.push_back(json{{"id", d.id}, {"uid", d.uid}, {"name", d.name}});
  j["devices"] = devices;
  j["nextDeviceId"] = deviceIdMark(s);   // review round 1
  j["liveDevice"] = json{{"uid", s.liveDevice.uid}, {"name", s.liveDevice.name}, {"channel", s.liveDevice.channel}};
  json modules = json::array();
  for (const StudioModule& m : s.modules) modules.push_back(studioModuleJson(m));
  j["modules"] = modules;
  return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::optional<Studio> studioFromJson(const std::string& text, std::string& error) {
  const json j = json::parse(text, nullptr, false);
  if (j.is_discarded()) { error = "not JSON"; return std::nullopt; }
  if (!j.is_object()) { error = "not an object"; return std::nullopt; }
  Studio s;
  if (!readStudio(j, s, error)) return std::nullopt;
  return s;
}

std::string toJson(const StudioConfig& in) {
  // M7, phase B: every studio is written as v3: its keys and none of v2's device keys (design §5.3). A studio that is
  // not explicit is the one its v2 fields migrate to (the editor still edits those), so a caller's edit of them is what
  // gets written.
  StudioConfig c = in;
  syncMigratedStudio(c);
  json j;
  j["version"] = std::max(c.version, kConfigVersion);   // Phase H: the wiring is recorded
  j["trimMs"] = clampTrim(c.trimMs);
  json trims = json::array();
  for (InputTrim t : c.inputTrims) {
    fillTrimIdentity(t);
    if (trimUsable(t)) trims.push_back(inputTrimJson(t));   // what a reader would skip is never written
  }
  j["inputTrims"] = trims;
  j["inputsAllowed"] = c.inputsAllowed;
  writeStudio(j, c);
  return dumpSafe(j);
}

std::optional<StudioConfig> studioConfigFromJson(const std::string& text, std::string& error, int* fileVersion) {
  try {
    const json j = json::parse(text);
    if (!j.is_object()) { error = "root is not a JSON object"; return std::nullopt; }
    StudioConfig c;
    int fv = 1;
    readVersion(j, c.version, &fv);
    if (fileVersion) *fileVersion = fv;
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
        if (const std::optional<InputTrim> t = inputTrimFrom(o); t && !findInputTrim(c, t->deviceUid, t->inputPort))
          c.inputTrims.push_back(*t);   // the first entry for a (device, input port) wins
    readBool(j, "inputsAllowed", c.inputsAllowed);
    // M7 (design §5.2): the studio. A file of version 3 or later with "modules" is explicit; without, it is synthesised
    // from the v2 keys (a version 3 or later without "modules" too: an older build rewrote it; no special recovery).
    readDeviceTrims(j, c.deviceTrimMs);
    if (j.contains("modules")) {
      // Decision 4: "modules" in a file of version 3 or more (an integer above the reader's cap counts) is explicit.
      // Review fix (Opus Phase A #1): under any other version it is refused, never migrated over (the next save would
      // replace the studio with the v2 defaults').
      c.origin = StudioOrigin::Explicit;
      c.version = std::max(c.version, 3);
      readOutputTrims(j, c.outputTrims);
      std::string why;
      const bool read = readStudio(j, c.studio, why);
      if (fv < 3 && !versionAboveCap(j)) why = "\"modules\" needs \"version\" 3 or later";
      // Phase H: a file before version 4 records no wiring: filled in once from what the editor used to infer.
      if (why.empty() && read && fv < kConfigVersion && !versionAboveCap(j)) migrateWiring(c.studio);
      if (!why.empty()) {
        c.studioRefused = why;
        c.studioAsRead = studioKeysJson(j);
      } else if (read) {
        c.studioRefused = studioError(c.studio);
      }
      // The v2 view follows the studio (the M1-M6 code reads it until phase B); a refused studio keeps the defaults.
      if (c.studioRefused.empty()) setLegacy(c, v2View(c.studio, c.outputTrims));
    } else {
      c.origin = StudioOrigin::Migrated;
      c.studio = migratedStudio(c.legacyKeys());
      c.outputTrims = migratedOutputTrims(c.legacyKeys());
    }
    readDeviceBufferFrames(j, c.studio, c.deviceBufferFrames);
    return c;
  } catch (const std::exception& e) {
    error = e.what();
    return std::nullopt;
  }
}

const char* roleName(Role r) {
  switch (r) {
    case Role::Clock: return "clock";
    case Role::Voice: return "voice";
    case Role::Cv: return "cv";
    case Role::Mixer: return "mixer";
  }
  return "clock";
}
std::optional<Role> roleFromName(const std::string& n) {
  if (n == "clock") return Role::Clock;
  if (n == "voice") return Role::Voice;
  if (n == "cv") return Role::Cv;
  if (n == "mixer") return Role::Mixer;
  return std::nullopt;
}

bool routeDestAllowed(Role r, RouteDest d) {
  switch (r) {
    case Role::Voice: return d == RouteDest::VoicePitch || d == RouteDest::VoiceFine || d == RouteDest::VoiceAux;
    case Role::Cv: return d == RouteDest::CvLevel;
    case Role::Mixer: return d == RouteDest::Mixer;
    case Role::Clock: return false;
  }
  return false;
}

int normaliseRoutes(Role r, std::vector<Route>& routes) {
  std::vector<Route> kept;
  int perOutput[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  for (Route x : routes) {
    if (!normaliseRoute(x) || !routeDestAllowed(r, x.dest)) continue;
    if (isInputSource(x.source) && routeInputName(x).empty()) continue;   // M7: an input route with no input to name
    if (std::any_of(kept.begin(), kept.end(), [&](const Route& k) { return k.id == x.id; })) continue;
    if (x.dest == RouteDest::Mixer) {
      if (perOutput[x.index - 1] >= kMaxRoutesPerMixerOutput) continue;
      ++perOutput[x.index - 1];
    } else if (int(kept.size()) >= kMaxRoutesPerInstance) {
      continue;
    }
    kept.push_back(x);
  }
  const int dropped = int(routes.size() - kept.size());
  routes = std::move(kept);
  return dropped;
}

// Route ids are unique across the instance (decision 17): a role's own normaliseRoutes() keeps them unique in its
// list, this drops an id another role already holds, the active role's routes first, then voice, CV and Mixer.
static void dropCrossRoleDuplicateIds(Role active, std::vector<Route>& voice, std::vector<Route>& cv,
                                      std::vector<Route>& mixer) {
  std::vector<uint16_t> seen;
  auto keep = [&](std::vector<Route>& routes) {
    std::vector<Route> kept;
    for (const Route& r : routes)
      if (std::find(seen.begin(), seen.end(), r.id) == seen.end()) kept.push_back(r);
    for (const Route& r : kept) seen.push_back(r.id);
    routes = std::move(kept);
  };
  std::vector<Route>* order[3] = {&voice, &cv, &mixer};
  const int first = active == Role::Cv ? 1 : active == Role::Mixer ? 2 : 0;
  keep(*order[first]);
  for (int i = 0; i < 3; ++i)
    if (i != first) keep(*order[i]);
}

const std::vector<Route>& roleRoutes(const InstanceState& s) {
  static const std::vector<Route> kNone;
  switch (s.role) {
    case Role::Voice: return s.voice.routes;
    case Role::Cv: return s.cv.routes;
    case Role::Mixer: return s.mixer.routes;
    case Role::Clock: break;
  }
  return kNone;
}

std::vector<Route>* mutableRoleRoutes(InstanceState& s) {
  switch (s.role) {
    case Role::Voice: return &s.voice.routes;
    case Role::Cv: return &s.cv.routes;
    case Role::Mixer: return &s.mixer.routes;
    case Role::Clock: break;
  }
  return nullptr;
}

const ModSettings& roleMod(const InstanceState& s) {
  static const ModSettings kNone;
  switch (s.role) {
    case Role::Voice: return s.voice.mod;
    case Role::Cv: return s.cv.mod;
    case Role::Mixer: return s.mixer.mod;
    case Role::Clock: break;
  }
  return kNone;
}

ModSettings* mutableRoleMod(InstanceState& s) {
  switch (s.role) {
    case Role::Voice: return &s.voice.mod;
    case Role::Cv: return &s.cv.mod;
    case Role::Mixer: return &s.mixer.mod;
    case Role::Clock: break;
  }
  return nullptr;
}

std::string routeInputName(const Route& r) {
  if (!isInputSource(r.source)) return {};
  if (!r.input.empty()) return r.input.str();
  return r.source <= kEs8Inputs ? "es8.in" + std::to_string(int(r.source)) : std::string();
}

std::string envInputName(const EnvSettings& e) {
  if (!e.inputPort.empty()) return e.inputPort.str();
  return e.input >= 1 && e.input <= kEs8Inputs ? "es8.in" + std::to_string(int(e.input)) : std::string();
}

uint32_t inputsReadBy(const std::vector<Route>& routes, const ModSettings& mod, const PortResolver& ports) {
  uint32_t mask = 0;
  const auto add = [&](const std::string& name) {
    const int i = name.empty() ? -1 : ports.input(name);
    if (i >= 0 && i < kRouteInputs) mask |= 1u << i;
  };
  for (const Route& r : routes) {
    if (!r.on) continue;
    if (isInputSource(r.source)) add(routeInputName(r));
    const int n = envOfSource(r.source);
    if (n >= 0 && mod.env[size_t(n)].trigger == EnvTrigger::Input) add(envInputName(mod.env[size_t(n)]));
  }
  return mask;
}

bool sameModSettings(const ModSettings& a, const ModSettings& b) {
  const auto sameDiv = [](NoteDivision x, NoteDivision y) { return x.base == y.base && x.kind == y.kind; };
  for (size_t i = 0; i < a.lfo.size(); ++i) {
    const LfoSettings &x = a.lfo[i], &y = b.lfo[i];
    if (x.shape != y.shape || x.rateMode != y.rateMode || x.rateHz != y.rateHz || !sameDiv(x.division, y.division) ||
        x.phaseDeg != y.phaseDeg || x.polarity != y.polarity || x.widthPct != y.widthPct ||
        x.resetOnTransport != y.resetOnTransport || x.resetOnNote != y.resetOnNote)
      return false;
  }
  for (size_t i = 0; i < a.env.size(); ++i) {
    const EnvSettings &x = a.env[i], &y = b.env[i];
    if (x.trigger != y.trigger || x.attackMs != y.attackMs || x.decayMs != y.decayMs || x.releaseMs != y.releaseMs ||
        x.sustainPct != y.sustainPct || x.curve != y.curve || x.input != y.input || envInputName(x) != envInputName(y) ||
        x.thresholdV != y.thresholdV ||
        !sameDiv(x.division, y.division) || x.resetOnTransport != y.resetOnTransport)
      return false;
  }
  return true;
}

std::string routeSourceName(int source) {
  if (source >= 1 && source <= kEs8Inputs) return "es8.in" + std::to_string(source);
  switch (RouteSource(source)) {
    case RouteSource::Lfo1: return "lfo1";
    case RouteSource::Lfo2: return "lfo2";
    case RouteSource::Env1: return "env1";
    case RouteSource::Env2: return "env2";
    default: break;
  }
  return "";
}
int routeSourceFromName(const std::string& n) {
  for (int i = 1; i <= int(RouteSource::Env2); ++i)   // M7: the named values; inputs 5..24 are named by their ports
    if (n == routeSourceName(i)) return i;
  return 0;
}
const char* routeDestName(RouteDest d) {
  switch (d) {
    case RouteDest::VoicePitch: return "pitch";
    case RouteDest::VoiceFine: return "fine";
    case RouteDest::CvLevel: return "cvLevel";
    case RouteDest::Mixer: return "mixer";
    case RouteDest::VoiceAux: return "aux";
    case RouteDest::None: break;
  }
  return "";
}
std::optional<RouteDest> routeDestFromName(const std::string& n) {
  if (n == "pitch") return RouteDest::VoicePitch;
  if (n == "fine") return RouteDest::VoiceFine;
  if (n == "cvLevel") return RouteDest::CvLevel;
  if (n == "mixer") return RouteDest::Mixer;
  if (n == "aux") return RouteDest::VoiceAux;
  return std::nullopt;
}
const char* pitchModeName(PitchMode m) { return m == PitchMode::Raw ? "raw" : "calibrated"; }
std::optional<PitchMode> pitchModeFromName(const std::string& n) {
  if (n == "calibrated") return PitchMode::Calibrated;
  if (n == "raw") return PitchMode::Raw;
  return std::nullopt;
}

namespace {

// M7 (design §5.4): an input route writes its input port's name as "source"; a Mixer route its slot ("slot"), its
// output's name ("output") and, for v0.1 readers, "index" as the ES-8 output number when that output is es8.out<n> (0
// otherwise, which v0.1 drops).
json routeJson(const Route& r, const MixerSettings* mixer) {
  json o;
  o["id"] = r.id;
  o["source"] = isInputSource(r.source) ? routeInputName(r) : routeSourceName(r.source);
  o["dest"] = routeDestName(r.dest);
  o["index"] = r.index;
  if (r.dest == RouteDest::Mixer && mixer) {
    const PortRef& out = mixer->outputPorts[size_t(r.index - 1)];
    std::string module, word;
    int jack = 0;
    o["index"] = splitPortName(out, module, word, jack) && module == "es8" && word == "out" && jack >= 1 && jack <= 8 ? jack : 0;
    o["slot"] = r.index;
    o["output"] = out;
  }
  o["mode"] = pitchModeName(r.mode);
  o["quantize"] = r.quantize;
  o["on"] = r.on;
  o["amount"] = double(r.amount);
  o["offset"] = double(r.offset);
  o["slewMs"] = double(r.slewMs);
  return o;
}

json routesJson(Role role, std::vector<Route> routes, const MixerSettings* mixer = nullptr) {
  normaliseRoutes(role, routes);   // what a reader would drop is never written
  json a = json::array();
  for (const Route& r : routes) a.push_back(routeJson(r, mixer));
  return a;
}

// One route: the identity (id 1..65535, source, destination, index) must be there and valid, or the route is skipped;
// the other fields fall back to their defaults one by one. normaliseRoutes() then applies the role's rules. M7: a source
// that names an input port keeps the name, resolved or not; a Mixer route takes its "slot", else the slot holding its
// "output", else its "index" (a v0.1 state: slot n holds es8.out<n>).
std::optional<Route> routeFrom(const json& o, const MixerSettings* mixer) {
  if (!o.is_object()) return std::nullopt;
  Route r;
  int id = 0, index = -1;
  readInt(o, "id", 1, 65535, id);
  readInt(o, "index", 0, 8, index);
  std::string source, dest;
  readString(o, "source", source, false);
  readString(o, "dest", dest, false);
  const std::optional<RouteDest> d = routeDestFromName(dest);
  r.source = uint8_t(routeSourceFromName(source));
  if (isInputSource(r.source) || (r.source == 0 && isInputPortName(source))) {
    r.source = uint8_t(RouteSource::In1);   // "an input": buildBank resolves the name to the device's index
    r.input = PortName::from(source);
  }
  if (d == RouteDest::Mixer && mixer) {
    int slot = 0;
    readInt(o, "slot", 1, MixerSettings::kOutputs, slot);
    std::string output;
    readString(o, "output", output, false);
    for (int k = 0; slot == 0 && !output.empty() && k < MixerSettings::kOutputs; ++k)
      if (mixer->outputPorts[size_t(k)] == output) slot = k + 1;
    if (slot != 0) index = slot;
  }
  if (id == 0 || index < 0 || r.source == 0 || !d || (isInputSource(r.source) && r.input.empty())) return std::nullopt;
  r.id = uint16_t(id);
  r.index = uint8_t(index);
  r.dest = *d;
  readEnum(o, "mode", pitchModeFromName, r.mode);
  readBool(o, "quantize", r.quantize);
  readBool(o, "on", r.on);
  // Clamped in double before the float (routeFloat): a finite 1e100 is the field's bound, never infinity and its default.
  const auto number = [&o](const char* key, double bound, float& out) {
    auto it = o.find(key);
    if (it != o.end() && it->is_number() && std::isfinite(it->get<double>())) out = routeFloat(it->get<double>(), bound);
  };
  number("amount", kMaxRouteAmount, r.amount);
  number("offset", kMaxRouteOffset, r.offset);
  number("slewMs", kMaxRouteSlewMs, r.slewMs);
  return r;
}

// M5: the generators. Written normalised; read field by field (a missing or wrongly typed field keeps its default, a
// number is clamped), then normalised. Arrays shorter than two leave the rest at their defaults.
void readFloat(const json& j, const char* key, double lo, double hi, float& out) {
  double v = double(out);
  readDouble(j, key, lo, hi, v);
  out = float(v);
}

json lfoJson(const LfoSettings& l) {
  json o;
  o["shape"] = lfoShapeName(l.shape);
  o["rateMode"] = lfoRateModeName(l.rateMode);
  o["rateHz"] = double(l.rateHz);
  o["division"] = divisionBaseName(l.division.base);
  o["divisionKind"] = divisionKindName(l.division.kind);
  o["phase"] = double(l.phaseDeg);
  o["polarity"] = lfoPolarityName(l.polarity);
  o["width"] = double(l.widthPct);
  o["resetOnTransport"] = l.resetOnTransport;
  o["resetOnNote"] = l.resetOnNote;
  return o;
}

json envJson(const EnvSettings& e) {
  json o;
  o["trigger"] = envTriggerName(e.trigger);
  o["attackMs"] = double(e.attackMs);
  o["decayMs"] = double(e.decayMs);
  o["releaseMs"] = double(e.releaseMs);
  o["sustain"] = double(e.sustainPct);
  o["curve"] = double(e.curve);
  // M7: the input's name; the number too while it is es8.in1..4 (an older reader keeps its default, input 1, otherwise).
  const std::string in = envInputName(e);
  std::string module, word;
  int jack = 0;
  if (splitPortName(in, module, word, jack) && module == "es8" && jack >= 1 && jack <= kEs8Inputs) o["input"] = jack;
  o["inputPort"] = in.empty() ? json(nullptr) : json(in);   // review fix (Opus Tasks 4-5 #2): no input is null, not es8.in1
  o["thresholdV"] = double(e.thresholdV);
  o["division"] = divisionBaseName(e.division.base);
  o["divisionKind"] = divisionKindName(e.division.kind);
  o["resetOnTransport"] = e.resetOnTransport;
  return o;
}

json modJson(ModSettings m) {
  normaliseMod(m);   // what a reader would clamp is never written
  json lfo = json::array(), env = json::array();
  for (const LfoSettings& l : m.lfo) lfo.push_back(lfoJson(l));
  for (const EnvSettings& e : m.env) env.push_back(envJson(e));
  json o;
  o["lfo"] = lfo;
  o["env"] = env;
  return o;
}

void readDivision(const json& o, NoteDivision& d) {
  readEnum(o, "division", divisionBaseFromName, d.base);
  readEnum(o, "divisionKind", divisionKindFromName, d.kind);
}

// A missing "mod", object or key keeps `m`'s value: the role's defaults (M6).
ModSettings modFrom(const json& parent, ModSettings m) {
  auto it = parent.find("mod");
  if (it == parent.end() || !it->is_object()) return m;
  if (auto a = it->find("lfo"); a != it->end() && a->is_array())
    for (size_t i = 0; i < m.lfo.size() && i < a->size(); ++i) {
      const json& o = (*a)[i];
      if (!o.is_object()) continue;
      LfoSettings& l = m.lfo[i];
      readEnum(o, "shape", lfoShapeFromName, l.shape);
      readEnum(o, "rateMode", lfoRateModeFromName, l.rateMode);
      readFloat(o, "rateHz", kLfoMinHz, kLfoMaxHz, l.rateHz);
      readDivision(o, l.division);
      readFloat(o, "phase", 0.0, 360.0, l.phaseDeg);
      readEnum(o, "polarity", lfoPolarityFromName, l.polarity);
      readFloat(o, "width", kLfoMinWidth, kLfoMaxWidth, l.widthPct);
      readBool(o, "resetOnTransport", l.resetOnTransport);
      readBool(o, "resetOnNote", l.resetOnNote);
    }
  if (auto a = it->find("env"); a != it->end() && a->is_array())
    for (size_t i = 0; i < m.env.size() && i < a->size(); ++i) {
      const json& o = (*a)[i];
      if (!o.is_object()) continue;
      EnvSettings& e = m.env[i];
      readEnum(o, "trigger", envTriggerFromName, e.trigger);
      readFloat(o, "attackMs", kEnvMinMs, kEnvMaxMs, e.attackMs);
      readFloat(o, "decayMs", kEnvMinMs, kEnvMaxMs, e.decayMs);
      readFloat(o, "releaseMs", kEnvMinMs, kEnvMaxMs, e.releaseMs);
      readFloat(o, "sustain", 0.0, 100.0, e.sustainPct);
      readFloat(o, "curve", -1.0, 1.0, e.curve);
      int input = e.input;
      readInt(o, "input", 1, kEs8Inputs, input);
      e.input = uint8_t(input);
      e.inputPort = PortName::from("es8.in" + std::to_string(input));   // M7: a v2 state's number is es8.in<n>
      std::string port;
      readString(o, "inputPort", port, true);
      // Review fix (Opus Tasks 4-5 #2): "inputPort" null or "" (no input), or a name too long to keep, reads low
      // (input 0) as it did when it was written, never as the default es8.in1.
      const auto ip = o.find("inputPort");
      if (ip != o.end() && (ip->is_null() || (ip->is_string() && (port.empty() || (isInputPortName(port) && PortName::from(port).empty()))))) {
        e.input = 0;
        e.inputPort = PortName{};
      } else if (isInputPortName(port)) {
        e.inputPort = PortName::from(port);
        std::string module, word;
        int jack = 0;
        splitPortName(port, module, word, jack);
        e.input = uint8_t(module == "es8" && jack >= 1 && jack <= kEs8Inputs ? jack : 0);
      }
      readFloat(o, "thresholdV", -kEnvMaxThresholdV, kEnvMaxThresholdV, e.thresholdV);
      readDivision(o, e.division);
      readBool(o, "resetOnTransport", e.resetOnTransport);
    }
  normaliseMod(m);
  return m;
}

std::vector<Route> routesFrom(const json& parent, Role role, const MixerSettings* mixer = nullptr) {
  std::vector<Route> routes;
  auto it = parent.find("routes");
  if (it == parent.end() || !it->is_array()) return routes;
  for (const json& o : *it)
    if (const std::optional<Route> r = routeFrom(o, mixer)) routes.push_back(*r);
  normaliseRoutes(role, routes);
  return routes;
}

}  // namespace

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

namespace {
// An enum's names in value order: the name of a byte outside the table is the first (the default's).
template <typename E, size_t N>
const char* enumName(E e, const char* const (&names)[N]) {
  const size_t i = size_t(e);
  return i < N ? names[i] : names[0];
}
template <typename E, size_t N>
std::optional<E> enumFromName(const std::string& n, const char* const (&names)[N]) {
  for (size_t i = 0; i < N; ++i)
    if (n == names[i]) return E(i);
  return std::nullopt;
}
constexpr const char* kLfoShapeNames[] = {"sine", "triangle", "sawUp", "sawDown", "square", "random", "smoothRandom"};
constexpr const char* kLfoRateModeNames[] = {"free", "sync"};
constexpr const char* kLfoPolarityNames[] = {"bipolar", "unipolar"};
constexpr const char* kEnvTriggerNames[] = {"loop", "gate", "input", "grid"};
constexpr const char* kDivisionBaseNames[] = {"8bars", "4bars", "2bars", "1bar", "1/2", "1/4", "1/8", "1/16", "1/32"};
constexpr const char* kDivisionKindNames[] = {"straight", "dotted", "triplet"};
}  // namespace

const char* lfoShapeName(LfoShape s) { return enumName(s, kLfoShapeNames); }
std::optional<LfoShape> lfoShapeFromName(const std::string& n) { return enumFromName<LfoShape>(n, kLfoShapeNames); }
const char* lfoRateModeName(LfoRateMode m) { return enumName(m, kLfoRateModeNames); }
std::optional<LfoRateMode> lfoRateModeFromName(const std::string& n) { return enumFromName<LfoRateMode>(n, kLfoRateModeNames); }
const char* lfoPolarityName(LfoPolarity p) { return enumName(p, kLfoPolarityNames); }
std::optional<LfoPolarity> lfoPolarityFromName(const std::string& n) { return enumFromName<LfoPolarity>(n, kLfoPolarityNames); }
const char* envTriggerName(EnvTrigger t) { return enumName(t, kEnvTriggerNames); }
std::optional<EnvTrigger> envTriggerFromName(const std::string& n) { return enumFromName<EnvTrigger>(n, kEnvTriggerNames); }
// The default division is a quarter: its name stands in for an unknown byte.
const char* divisionBaseName(DivisionBase b) {
  return size_t(b) < std::size(kDivisionBaseNames) ? kDivisionBaseNames[size_t(b)] : "1/4";
}
std::optional<DivisionBase> divisionBaseFromName(const std::string& n) { return enumFromName<DivisionBase>(n, kDivisionBaseNames); }
const char* divisionKindName(DivisionKind k) { return enumName(k, kDivisionKindNames); }
std::optional<DivisionKind> divisionKindFromName(const std::string& n) { return enumFromName<DivisionKind>(n, kDivisionKindNames); }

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
    o["auxPort"] = portJson(sl.auxPort);   // M5: an additive key, the version stays 2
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
  std::vector<Route> voiceRoutes = s.voice.routes, cvRoutes = s.cv.routes, mixerRoutes = s.mixer.routes;
  normaliseRoutes(Role::Voice, voiceRoutes);
  normaliseRoutes(Role::Cv, cvRoutes);
  normaliseRoutes(Role::Mixer, mixerRoutes);
  dropCrossRoleDuplicateIds(s.role, voiceRoutes, cvRoutes, mixerRoutes);   // what a reader would drop is never written
  v["routes"] = routesJson(Role::Voice, voiceRoutes);
  cv["routes"] = routesJson(Role::Cv, cvRoutes);
  v["mod"] = modJson(s.voice.mod);   // M5: additive keys, the version stays 2 (design §7)
  cv["mod"] = modJson(s.cv.mod);

  // M7 (design §5.4): the slots' names ("outputPorts", null for an empty slot, trailing ones left out) and, for v0.1
  // readers, "outputs" as the ES-8 output numbers of the slots that hold es8.out<n>.
  json mixOuts = json::array(), mixPorts = json::array();
  int lastSlot = -1;
  for (int i = 0; i < MixerSettings::kOutputs; ++i)
    if (!s.mixer.outputPorts[size_t(i)].empty()) lastSlot = i;
  std::vector<int> jacks;
  for (int i = 0; i <= lastSlot; ++i) {
    const PortRef& p = s.mixer.outputPorts[size_t(i)];
    mixPorts.push_back(portJson(p));
    std::string module, word;
    int jack = 0;
    if (splitPortName(p, module, word, jack) && module == "es8" && word == "out" && jack >= 1 && jack <= 8) jacks.push_back(jack);
  }
  std::sort(jacks.begin(), jacks.end());
  for (int j : jacks) mixOuts.push_back(j);
  json mixer;
  mixer["outputs"] = mixOuts;
  mixer["outputPorts"] = mixPorts;
  mixer["routes"] = routesJson(Role::Mixer, mixerRoutes, &s.mixer);
  mixer["mod"] = modJson(s.mixer.mod);

  json j;
  j["version"] = s.version;
  j["role"] = roleName(s.role);
  j["label"] = s.label;
  j["clock"] = c;
  j["voice"] = v;
  j["cv"] = cv;
  j["mixer"] = mixer;
  return dumpSafe(j);
}

std::optional<InstanceState> instanceStateFromJson(const std::string& text, std::string& error, int* fileVersion) {
  try {
    const json j = json::parse(text);
    if (!j.is_object()) { error = "root is not a JSON object"; return std::nullopt; }
    InstanceState s;
    readVersion(j, s.version, fileVersion);
    s.version = std::max(s.version, 3);   // M7: the next save writes the names (and the numbers older readers take)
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
          vs.slots[i].auxPort = portFrom(o, "auxPort", vs.slots[i].auxPort);
        }
      vs.routes = routesFrom(v, Role::Voice);
      vs.mod = modFrom(v, defaultModSettings(Role::Voice));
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
    if (j.contains("cv") && j["cv"].is_object()) {
      s.cv.routes = routesFrom(j["cv"], Role::Cv);
      s.cv.mod = modFrom(j["cv"], defaultModSettings(Role::Cv));
    }
    if (j.contains("mixer") && j["mixer"].is_object()) {
      const json& m = j["mixer"];
      if (auto it = m.find("outputPorts"); it != m.end() && it->is_array()) {   // M7: the slots by name
        for (size_t i = 0; i < size_t(MixerSettings::kOutputs) && i < it->size(); ++i)
          if ((*it)[i].is_string() && isOutputPortName((*it)[i].get<std::string>())) {
            const std::string p = (*it)[i].get<std::string>();
            bool dup = false;   // one output in one slot: a repeat stays empty
            for (const PortRef& q : s.mixer.outputPorts) dup = dup || q == p;
            if (!dup) s.mixer.outputPorts[i] = p;
          }
      } else if (auto o2 = m.find("outputs"); o2 != m.end() && o2->is_array()) {   // a v2 state: ES-8 out n in slot n
        for (const json& o : *o2) {
          int n = 0;
          if (intInRange(o, 1, MixerSettings::kOutputs, n)) s.mixer.outputPorts[size_t(n - 1)] = "es8.out" + std::to_string(n);
        }
      }
      s.mixer.routes = routesFrom(m, Role::Mixer, &s.mixer);
      s.mixer.mod = modFrom(m, defaultModSettings(Role::Mixer));
    }
    dropCrossRoleDuplicateIds(s.role, s.voice.routes, s.cv.routes, s.mixer.routes);
    return s;
  } catch (const std::exception& e) {
    error = e.what();
    return std::nullopt;
  }
}

}  // namespace rackbridge
