#include "hil_case.h"
#include "rackbridge/config.h"
#include "rackbridge/ports.h"
#include "rackbridge/v01_shape.h"
#include "wants.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

namespace rackbridge::hil {

using json = nlohmann::json;

std::vector<uint8_t> buildEnvelope(const std::string& payloadJson, const std::array<double, kOwnParams>& plain) {
  std::vector<uint8_t> out;
  out.reserve(1 + 4 + payloadJson.size() + sizeof(double) * kOwnParams + 4);
  out.push_back(2);
  const int32_t len = int32_t(payloadJson.size());
  uint8_t le[4];
  std::memcpy(le, &len, 4);   // the host's byte order: little-endian on every Mac the plug-in builds for
  out.insert(out.end(), le, le + 4);
  out.insert(out.end(), payloadJson.begin(), payloadJson.end());
  for (double v : plain) {
    uint8_t b[sizeof(double)];
    std::memcpy(b, &v, sizeof v);
    out.insert(out.end(), b, b + sizeof v);
  }
  const int32_t bypass = 0;
  std::memcpy(le, &bypass, 4);
  out.insert(out.end(), le, le + 4);
  return out;
}

std::optional<std::string> labelledPayload(const json& envelope, const std::string& label, std::string& err) {
  if (!envelope.is_object()) { err = "envelope is not an object"; return std::nullopt; }
  if (!envelope.contains("role")) { err = "envelope has no \"role\""; return std::nullopt; }
  json j = envelope;
  j["label"] = label;
  j["labelFollowsTrack"] = false;
  return j.dump();
}

int64_t msToSample(double ms, double rate) { return std::llround(ms * rate / 1000.0); }

Entry midiEntry(const uint8_t* b, int n, int64_t sample) {
  Entry e;
  e.sample = sample;
  e.nbytes = n;
  e.status = b[0];
  e.d1 = n > 1 ? b[1] : 0;
  e.d2 = n > 2 ? b[2] : 0;
  switch (e.status & 0xF0) {
    case 0x90:
      if (e.d2 > 0) {
        e.kind = Kind::NoteOn;
        e.norm = std::min(1.0, (e.d2 + 0.25) / 127.0);
        break;
      }
      [[fallthrough]];
    case 0x80:
      e.kind = Kind::NoteOff;
      break;
    case 0xA0:
      e.kind = Kind::PolyPressure;
      e.norm = std::min(1.0, (e.d2 + 0.25) / 127.0);
      break;
    case 0xB0:
      e.kind = Kind::Param;
      e.paramId = kMidiCCParamStart + e.d1;
      e.norm = std::min(1.0, (e.d2 + 0.5) / 127.0);
      break;
    case 0xD0:
      e.kind = Kind::Param;
      e.paramId = kMidiCCParamStart + 128;
      e.norm = std::min(1.0, (e.d1 + 0.5) / 127.0);
      break;
    case 0xE0:
      e.kind = Kind::Param;
      e.paramId = kMidiCCParamStart + 129;
      e.norm = double((e.d2 << 7) | e.d1) / 16384.0;
      break;
    default:
      break;
  }
  return e;
}

namespace {

bool matches(const std::string& s, bool upper, const char* extra) {
  if (s.empty()) return false;
  for (char c : s) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (upper && c >= 'A' && c <= 'Z') || std::strchr(extra, c);
    if (!ok || c == 0) return false;
  }
  return true;
}

bool finiteNumber(const json& v) { return v.is_number() && std::isfinite(v.get<double>()); }

// A transport object: playing (bool, default false), tempo (finite > 0, default 120), ppq (finite, default 0).
bool readTransport(const json& t, bool& playing, double& tempo, double& ppq, std::string& why) {
  if (!t.is_object()) { why = "transport is not an object"; return false; }
  playing = false;
  tempo = 120;
  ppq = 0;
  if (t.contains("playing")) {
    if (!t["playing"].is_boolean()) { why = "transport.playing is not a bool"; return false; }
    playing = t["playing"].get<bool>();
  }
  if (t.contains("tempo")) {
    if (!finiteNumber(t["tempo"]) || t["tempo"].get<double>() <= 0) { why = "transport.tempo is not a positive number"; return false; }
    tempo = t["tempo"].get<double>();
  }
  if (t.contains("ppq")) {
    if (!finiteNumber(t["ppq"])) { why = "transport.ppq is not a number"; return false; }
    ppq = t["ppq"].get<double>();
  }
  return true;
}

// Expected byte count per status (channel 0 only), 0 when the status is not allowed.
int midiLength(int status) {
  if ((status & 0x0F) != 0) return 0;
  switch (status) {
    case 0x80: case 0x90: case 0xA0: case 0xB0: case 0xE0: return 3;
    case 0xD0: return 2;
    default: return 0;
  }
}

}  // namespace

std::optional<Case> parseCase(const std::string& text, double rate, std::string& err) {
  const json j = json::parse(text, nullptr, false);
  if (!j.is_object()) { err = "the case is not a JSON object"; return std::nullopt; }
  Case c;
  if (!j.contains("name") || !j["name"].is_string() || !matches(j["name"].get<std::string>(), false, "-")) {
    err = "name must match [a-z0-9-]+";
    return std::nullopt;
  }
  c.name = j["name"].get<std::string>();
  if (!j.contains("envelope") || !j["envelope"].is_object() || !j["envelope"].contains("role")) {
    err = "envelope must be an object with a role";
    return std::nullopt;
  }
  c.envelope = j["envelope"];
  if (j.contains("params")) {
    if (!j["params"].is_object()) { err = "params is not an object"; return std::nullopt; }
    for (const auto& [k, v] : j["params"].items()) {
      int id = -1;
      for (int i = 0; i < kOwnParams; ++i)
        if (k == std::to_string(i)) id = i;
      if (id < 0) { err = "params key \"" + k + "\" is not \"0\"..\"12\""; return std::nullopt; }
      if (!finiteNumber(v)) { err = "params \"" + k + "\" is not a finite number"; return std::nullopt; }
      c.params[id] = v.get<double>();
    }
  }
  if (j.contains("transport")) {
    std::string why;
    if (!readTransport(j["transport"], c.playing, c.tempo, c.ppq, why)) { err = why; return std::nullopt; }
  }
  if (!j.contains("duration_ms") || !finiteNumber(j["duration_ms"]) || j["duration_ms"].get<double>() < 0) {
    err = "duration_ms must be a finite number >= 0";
    return std::nullopt;
  }
  c.durationMs = j["duration_ms"].get<double>();
  c.durationSamples = msToSample(c.durationMs, rate);
  if (j.contains("timeline") && !j["timeline"].is_array()) { err = "timeline is not an array"; return std::nullopt; }
  const json timeline = j.contains("timeline") ? j["timeline"] : json::array();
  double lastMs = 0;
  std::set<std::string> labels;
  for (size_t i = 0; i < timeline.size(); ++i) {
    const json& e = timeline[i];
    const std::string at = "entry " + std::to_string(i) + ": ";
    auto refuse = [&](const std::string& why) { err = at + why; return std::nullopt; };
    if (!e.is_object()) return refuse("not an object");
    if (!e.contains("t_ms") || !finiteNumber(e["t_ms"])) return refuse("t_ms must be a finite number");
    const double t = e["t_ms"].get<double>();
    if (t < 0) return refuse("t_ms is negative");
    if (t < lastMs) return refuse("t_ms decreases");
    if (t > c.durationMs) return refuse("t_ms is past duration_ms");
    lastMs = t;
    int kinds = 0;
    for (const char* k : {"midi", "param", "transport", "state", "mark"}) kinds += e.contains(k) ? 1 : 0;
    if (kinds != 1) return refuse("needs exactly one of midi, param, transport, state, mark");
    if (e.contains("wait") && !e.contains("mark")) return refuse("wait is for marks only");
    Entry out;
    const int64_t sample = msToSample(t, rate);
    if (e.contains("midi")) {
      const json& m = e["midi"];
      if (!m.is_array() || m.size() < 2 || m.size() > 3) return refuse("midi must be 2 or 3 bytes");
      uint8_t bytes[3] = {0, 0, 0};
      for (size_t k = 0; k < m.size(); ++k) {
        if (!m[k].is_number_integer() || m[k].get<int64_t>() < 0 || m[k].get<int64_t>() > (k == 0 ? 255 : 127))
          return refuse("midi bytes must be integers (status 0..255, data 0..127)");
        bytes[k] = uint8_t(m[k].get<int64_t>());
      }
      const int len = midiLength(bytes[0]);
      if (len == 0) return refuse("midi status must be 0x80, 0x90, 0xA0, 0xB0, 0xD0 or 0xE0 on channel 0");
      if (int(m.size()) != len) return refuse("midi status " + std::to_string(bytes[0]) + " takes " + std::to_string(len) + " bytes");
      out = midiEntry(bytes, len, sample);
    } else if (e.contains("param")) {
      const json& p = e["param"];
      if (!p.is_object() || !p.contains("id") || !p["id"].is_number_integer()) return refuse("param needs an integer id");
      const int64_t id = p["id"].get<int64_t>();
      if (id < 0 || id >= kOwnParams) return refuse("param.id must be 0..12 (CC, bend and aftertouch go through midi)");
      if (!p.contains("value") || !finiteNumber(p["value"])) return refuse("param.value must be a finite number");
      out.kind = Kind::Param;
      out.paramId = int(id);
      out.plain = p["value"].get<double>();
      out.norm = out.plain;
    } else if (e.contains("transport")) {
      out.kind = Kind::Transport;
      std::string why;
      if (!readTransport(e["transport"], out.playing, out.tempo, out.ppq, why)) return refuse(why);
    } else if (e.contains("state")) {
      const json& s = e["state"];
      if (!s.is_object() || !s.contains("role")) return refuse("state must be an object with a role");
      out.kind = Kind::State;
      out.payload = s.dump();
    } else {
      const json& m = e["mark"];
      if (!m.is_string() || !matches(m.get<std::string>(), true, "_.-")) return refuse("mark label must match [A-Za-z0-9_.-]+");
      out.kind = Kind::Mark;
      out.label = m.get<std::string>();
      if (!labels.insert(out.label).second) return refuse("mark label \"" + out.label + "\" is not unique");
      if (e.contains("wait")) {
        if (!e["wait"].is_boolean()) return refuse("wait must be a bool");
        out.wait = e["wait"].get<bool>();
      }
    }
    out.sample = sample;
    out.index = int(i);
    out.tMs = t;
    c.timeline.push_back(std::move(out));
  }
  return c;
}

std::vector<Claim> expectedClaims(const std::string& payload, const StudioPortResolver& ports, std::vector<Claim>& refused,
                                  std::string& err) {
  refused.clear();
  std::vector<Claim> out;
  const auto st = instanceStateFromJson(payload, err);
  if (!st) {
    if (err.empty()) err = "not an instance state";
    return out;
  }
  // M7 Task 22: the case's studio (the plug-in resolves the same names on it, design §6.3).
  const plugin::Wants w = plugin::wantedPorts(*st, ports, 0);
  for (const auto& [signal, port] : w.ports) out.push_back({signal, ports.table().output(portOrdinal(port))->name});
  for (const auto& [signal, reason] : w.errors) refused.push_back({signal, reason});
  return out;
}

std::vector<Claim> expectedClaims(const std::string& payload, std::vector<Claim>& refused, std::string& err) {
  return expectedClaims(payload, v01Ports(), refused, err);
}

std::optional<json> snapshotLine(const std::string& line, const std::string& label) {
  const size_t sp = line.find(' ');
  if (sp == std::string::npos || sp + 1 >= line.size() || line[sp + 1] != '{') return std::nullopt;
  json j = json::parse(line.begin() + long(sp + 1), line.end(), nullptr, false);
  if (!j.is_object()) return std::nullopt;
  const auto inst = j.find("instance");
  if (inst == j.end() || !inst->is_object()) return std::nullopt;
  const auto l = inst->find("label");
  if (l == inst->end() || !l->is_string() || l->get<std::string>() != label) return std::nullopt;
  return j;
}

namespace {

std::string str(const json& o, const char* key) {
  const auto it = o.find(key);
  return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
}

double num(const json& o, const char* key, double fallback = -1) {
  const auto it = o.find(key);
  return it != o.end() && it->is_number() ? it->get<double>() : fallback;
}

}  // namespace

bool readsInputs(const std::string& payload, const StudioPortResolver& ports) {
  std::string err;
  const auto st = instanceStateFromJson(payload, err);
  if (!st) return false;
  // Review fix (Opus Tasks 4-5 #5): as the plug-in decides (inputsRead): through the studio's resolver, so an
  // unresolved input reads nothing, and an Input envelope reads its input like a route.
  return inputsReadBy(roleRoutes(*st), roleMod(*st), ports) != 0;
}

bool readsInputs(const std::string& payload) { return readsInputs(payload, v01Ports()); }

bool micAsking(const json& snap) {
  const auto in = snap.find("inputs");
  if (in == snap.end() || !in->is_object()) return false;
  const auto a = in->find("asking");
  return a != in->end() && a->is_boolean() && a->get<bool>();
}

std::string micRefused(const json& snap) {
  const auto in = snap.find("inputs");
  return in != snap.end() && in->is_object() ? str(*in, "notice") : std::string();
}

Readiness readiness(const json& snap, const std::vector<Claim>& want, bool hardware, bool inputs) {
  if (!snap.is_object() || !snap.contains("bridge") || !snap["bridge"].is_object()) return {false, "no bridge in the snapshot"};
  const json& b = snap["bridge"];
  const std::string state = str(b, "state"), error = str(b, "error"), order = str(b, "renderOrder");
  const double gen = num(b, "generation");
  if (hardware) {
    if (state != "running") return {false, "bridge.state is " + (state.empty() ? std::string("missing") : state)};
    if (!error.empty()) return {false, "bridge.error: " + error};
    if (!(gen > 0)) return {false, "bridge.generation is 0"};
    const auto fo = b.find("foreign");
    if (fo != b.end() && fo->is_boolean() && fo->get<bool>()) {
      // M7 Task 15a: a foreign engine has no render order; the instance's FrameLock must be locked instead.
      const auto tl = snap.find("timeline");
      if (tl == snap.end() || !tl->is_object()) return {false, std::string(kTimelineHeld) + "no timeline in the snapshot"};
      const auto held = tl->find("held");
      if (held == tl->end() || !held->is_boolean() || held->get<bool>())
        return {false, std::string(kTimelineHeld) + str(*tl, "reason")};
    } else if (order.empty() || order == "unknown") {
      return {false, "bridge.renderOrder is unknown"};
    }
  } else {
    if (error.find("RACKBRIDGE_NO_DEVICE") == std::string::npos) return {false, "bridge.error lacks RACKBRIDGE_NO_DEVICE: " + error};
    if (gen != 0) return {false, "bridge.generation is not 0"};
  }
  if (snap.contains("portErrors") && snap["portErrors"].is_object() && !snap["portErrors"].empty()) {
    const auto first = snap["portErrors"].begin();
    return {false, "portErrors." + first.key() + ": " + (first->is_string() ? first->get<std::string>() : first->dump())};
  }
  const double me = num(snap, "instanceId");
  // Task 16 (schema 7): the claims are in studio.ports, by name (schema 6's top-level ports is gone).
  const auto studio = snap.find("studio");
  if (studio == snap.end() || !studio->is_object()) return {false, "no studio in the snapshot"};
  const json ports = studio->contains("ports") && (*studio)["ports"].is_array() ? (*studio)["ports"] : json::array();
  for (const auto& c : want) {
    bool held = false;
    for (const auto& p : ports) {
      if (!p.is_object() || str(p, "name") != c.port) continue;
      const auto o = p.find("owner");
      held = o != p.end() && o->is_object() && num(*o, "instanceId", -2) == me && str(*o, "signal") == c.signal;
      break;
    }
    if (!held) return {false, "claim " + c.signal + " on " + c.port + " not held"};
  }
  if (hardware && inputs) {
    // The duplex restart comes after the microphone answer: until inputs.on the generation is the output-only one.
    const json in = snap.contains("inputs") && snap["inputs"].is_object() ? snap["inputs"] : json::object();
    const std::string notice = str(in, "notice"), inError = str(in, "error");
    if (!notice.empty()) return {false, "the microphone permission was refused: " + notice};
    if (micAsking(snap)) return {false, "waiting for the microphone permission"};
    const auto on = in.find("on");
    if (on == in.end() || !on->is_boolean() || !on->get<bool>())
      return {false, "inputs.on is false" + (inError.empty() ? std::string() : ": " + inError)};
  }
  return {true, ""};
}

json snapshotEvent(const json& snap, uint64_t tNs) {
  static const char* kBridge[] = {"state",        "error",        "warning",  "device",     "sampleRate", "bufferFrames",
                                  "generation",   "renderOrder",  "late",     "lateAnchors", "dropped",   "fenced",
                                  "refused",      "rejected",     "pushFailures", "overloads", "rewinds",
                                  // M7 Task 15a: the timing fields and (v9.12) the cut counters
                                  "foreign",      "commonDelayMs", "deltaMs", "liveBlocksHeld", "cuts",    "cutFenced",
                                  // M7 Task 15c: the evaluator's instances, the cut record and the commands counted
                                  // unanchored (review fix 3: every field it requires), the restarts with their causes
                                  // (GD-3), and overloads and badCycles for the report
                                  "instances",    "unanchored",   "cutRecord", "restarts",  "badCycles"};
  json b = json::object();
  const json bridge = snap.value("bridge", json::object());
  for (const char* k : kBridge)
    if (bridge.contains(k)) b[k] = bridge[k];
  json mine = json::array();
  const double me = snap.value("instanceId", -1.0);
  const json studio = snap.value("studio", json::object());   // Task 16 (schema 7): studio.ports by name
  for (const auto& port : studio.is_object() ? studio.value("ports", json::array()) : json::array()) {
    if (!port.is_object()) continue;
    const json owner = port.value("owner", json());
    if (owner.is_object() && owner.value("instanceId", -2.0) == me) mine.push_back(json{{"signal", owner.value("signal", "")}, {"port", port.value("name", "")}});
  }
  const json timeline = snap.value("timeline", json::object());
  return json{{"ev", "snapshot"}, {"t_ns", tNs}, {"instanceId", snap.value("instanceId", json())}, {"bridge", b}, {"producer", snap.value("producer", json::object())},
              {"portErrors", snap.value("portErrors", json::object())}, {"mine", mine},
              {"hostSampleRate", snap.value("hostSampleRate", json())}, {"hostBlockSize", snap.value("hostBlockSize", json())},
              // M4: the inputs (the latch, on, meters, trims, the microphone notice): the loopback cases' report
              // says whether the inputs came on and what the input read.
              {"inputs", snap.value("inputs", json::object())},
              // M7 Task 15a: this instance's place on Live's timeline and the filters' counters (the timing case).
              {"timeline", timeline.is_object() ? timeline : json::object()}};
}

json restartAttemptOf(const json& snap) {
  const json bridge = snap.value("bridge", json::object());
  const json rs = bridge.is_object() ? bridge.value("restarts", json::array()) : json::array();
  if (!rs.is_array() || rs.empty()) return json();
  const double gen = bridge.value("generation", -1.0);
  // Codex confirmation of 4870de7 #2: searched back only to the latest successful start (an older refused attempt cannot
  // explain a later stop to 0).
  for (auto it = rs.rbegin(); it != rs.rend(); ++it) {
    if (!it->is_object()) continue;
    if (it->value("toGeneration", -2.0) == gen) return *it;
    if (it->value("result", std::string()) == "started") break;
  }
  return json();   // Codex review of 43aee1c #5: none reached this generation: never an unrelated older attempt
}

std::string restartText(const json& snap) {
  const json a = restartAttemptOf(snap);
  if (!a.is_object()) return "no attempt recorded";
  std::string s = "attempt " + std::to_string(a.value("attempt", 0)) + ": " + a.value("cause", std::string("?"));
  for (const char* k : {"device", "detail"}) {
    const std::string v = a.value(k, std::string());
    if (!v.empty()) s += ", " + v;
  }
  const std::string result = a.value("result", std::string());
  return result.empty() ? s : s + "; " + result;
}

json restartEvent(const json& prev, const json& snap, uint64_t tNs) {
  const json pb = prev.is_object() ? prev.value("bridge", json::object()) : json::object();
  const json b = snap.is_object() ? snap.value("bridge", json::object()) : json::object();
  if (!pb.is_object() || !b.is_object() || !pb.contains("generation") || !b.contains("generation")) return json();
  if (pb["generation"] == b["generation"]) return json();
  json ev = {{"ev", "restart"}, {"t_ns", tNs}, {"observed", {{"from", pb["generation"]}, {"to", b["generation"]}}}};
  const json a = restartAttemptOf(snap);
  if (!a.is_object()) {
    ev["attempt"] = 0;
    ev["cause"] = "no attempt recorded";
    return ev;
  }
  for (const char* k : {"attempt", "cause", "device", "detail", "fromGeneration", "toGeneration", "result"})
    if (a.contains(k)) ev[k] = a[k];
  return ev;
}

int liveDeviceIndex(const Studio& s, const std::vector<NamedDevice>& present, std::string& err) {
  std::string uid = s.liveDevice.uid, name = s.liveDevice.name;
  if (uid.empty() && name.empty()) {   // the engine's device (v0.1): module es8's
    const StudioDevice* d = findStudioDevice(s, defaultInstanceDevice(s));
    if (!d) { err = "no Live device and no studio device"; return -1; }
    uid = d->uid;
    name = d->name;
  }
  if (!uid.empty()) {
    for (size_t i = 0; i < present.size(); ++i)
      if (present[i].uid == uid) return int(i);
    err = "Live's device '" + name + "' is not connected";
    return -1;
  }
  std::vector<std::string> names;
  for (const auto& d : present) names.push_back(d.name);
  const std::vector<size_t> hits = matchDeviceName(names, name);
  if (hits.size() != 1) { err = "Live's device '" + name + "' not found"; return -1; }
  return int(hits[0]);
}

bool outputChannelSlot(const uint32_t* channelsPerBuffer, size_t buffers, int channel, int& buffer, int& index) noexcept {
  if (channel < 1) return false;
  int first = 1;
  for (size_t i = 0; i < buffers; ++i) {
    const int n = int(channelsPerBuffer[i]);
    if (channel < first + n) {
      buffer = int(i);
      index = channel - first;
      return true;
    }
    first += n;
  }
  return false;
}

std::string clickChannelError(int clickOut, const Studio& s) {
  const int ref = s.liveDevice.channel;
  if (clickOut <= 0 || clickOut == ref) return {};
  return "--click-out " + std::to_string(clickOut) + " differs from liveDevice.channel " + std::to_string(ref) +
         ", the channel the alignment measures Live against: set liveDevice.channel to " + std::to_string(clickOut) +
         " in the scratch config, or click on channel " + std::to_string(ref);
}

std::vector<std::string> SettingsRestore::restoreAll() {
  std::vector<std::string> failed;
  std::vector<Item> items;
  items.swap(items_);
  for (auto it = items.rbegin(); it != items.rend(); ++it)
    if (const std::string e = it->restore(); !e.empty()) failed.push_back(it->what + ": " + e);
  return failed;
}

void Click::prepare(double rate) noexcept {
  pulse_ = std::max(1, int(std::llround(rate * kClickMs / 1000.0)));
  remaining_ = 0;
  haveBeat_ = false;
}

void Click::render(float* out, int frames, double ppq, double tempo, double rate, bool playing) noexcept {
  for (int i = 0; i < frames; ++i) out[i] = 0.0f;
  if (!playing || !(tempo > 0) || !(rate > 0) || !std::isfinite(ppq)) {
    remaining_ = 0;
    haveBeat_ = false;
    return;
  }
  if (haveBeat_ && ppq < lastPpq_) haveBeat_ = false;   // the transport moved back: beats count afresh
  lastPpq_ = ppq;
  const double framesPerBeat = rate * 60.0 / tempo;
  const int pulse = std::max(1, std::min(pulse_, int(framesPerBeat / 2.0)));   // every beat its own rise
  remaining_ = std::min(remaining_, pulse);
  const int high = std::min(remaining_, frames);   // the pulse in flight from the previous block
  for (int i = 0; i < high; ++i) out[i] = 1.0f;
  remaining_ -= high;
  // The first beat whose first frame is at or after this block's start: ceil((n - 1e-9 - ppq) x fpb) >= 0, i.e.
  // n > ppq + 1e-9 - 1 / fpb (a beat just before the block's start whose first frame is the block's first is this
  // block's). The last beat started is never started again (rounding at a block boundary).
  double n = std::floor(ppq + 1e-9 - 1.0 / framesPerBeat) + 1.0;
  if (haveBeat_ && n <= lastBeat_) n = lastBeat_ + 1.0;
  for (;; n += 1.0) {
    const double at = std::ceil((n - 1e-9 - ppq) * framesPerBeat);
    if (!(at < double(frames))) break;
    const int start = std::max(0, int(at));
    const int end = std::min(frames, start + pulse);
    for (int i = start; i < end; ++i) out[i] = 1.0f;
    remaining_ = start + pulse - end;
    lastBeat_ = n;
    haveBeat_ = true;
  }
}

}  // namespace rackbridge::hil
