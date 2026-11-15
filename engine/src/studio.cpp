#include "rackbridge/studio.h"
#include <algorithm>
#include <cctype>
#include <cmath>

namespace rackbridge {

namespace {

std::string lowered(std::string_view s) {
  std::string r(s);
  for (char& c : r) c = char(std::tolower(static_cast<unsigned char>(c)));
  return r;
}

// UTF-8 code points (bytes that are not continuation bytes).
size_t codePoints(std::string_view s) {
  size_t n = 0;
  for (unsigned char c : s) n += (c & 0xC0u) != 0x80u ? 1 : 0;
  return n;
}

bool deviceIdForm(std::string_view id) {
  if (id.size() < 4 || id.substr(0, 3) != "dev" || id[3] == '0') return false;
  for (size_t i = 3; i < id.size(); ++i)
    if (id[i] < '0' || id[i] > '9') return false;
  return id.size() <= 6;
}

std::string jackName(const StudioModule& m, const char* word, int jack) {
  return m.label + " " + word + " " + std::to_string(jack);
}

const ModuleTypeInfo& info(const StudioModule& m) { return moduleTypeInfo(m.type); }

bool isBase(const StudioModule& m) { return info(m).placement == Placement::Device; }

// A generic interface's volts (design §4.5): required (`needed`) or given (non-zero) means 1–20 V; NaN never passes.
bool genericVoltsOk(double v, bool needed) {
  if (!needed && v == 0.0) return true;
  return v >= kMinGenericVolts && v <= kMaxGenericVolts;
}

}  // namespace

const StudioModule* findModule(const Studio& s, std::string_view id) {
  for (const StudioModule& m : s.modules)
    if (m.id == id) return &m;
  return nullptr;
}

const StudioDevice* findStudioDevice(const Studio& s, std::string_view id) {
  for (const StudioDevice& d : s.devices)
    if (d.id == id) return &d;
  return nullptr;
}

std::string moduleDevice(const Studio& s, const StudioModule& m) {
  switch (info(m).placement) {
    case Placement::Device: return m.device;
    case Placement::HostPair: {
      const StudioModule* h = findModule(s, m.host);
      return h && isBase(*h) ? h->device : std::string();
    }
    case Placement::Header: {
      const StudioModule* e = findModule(s, m.host);
      if (!e || e->type != ModuleType::Es5) return {};
      const StudioModule* h = findModule(s, e->host);
      return h && isBase(*h) ? h->device : std::string();
    }
  }
  return {};
}

std::string defaultInstanceDevice(const Studio& s) {
  if (const StudioModule* es8 = findModule(s, "es8"); es8 && !moduleDevice(s, *es8).empty()) return moduleDevice(s, *es8);
  return s.devices.empty() ? std::string() : s.devices.front().id;
}

int moduleInputs(const StudioModule& m) { return m.type == ModuleType::Generic ? int(m.ins.size()) : info(m).inputs + (m.type == ModuleType::Es6 && m.es7 ? kEs7Inputs : 0); }

std::array<int, 2> es5DataChannels(const Studio& s, const StudioModule& es5) {
  if (es5.type != ModuleType::Es5) return {{0, 0}};
  const StudioModule* h = findModule(s, es5.host);
  if (!h) return {{0, 0}};
  if (h->type == ModuleType::Es9) {
    if (es5.dataChannels.size() != 2) return {{0, 0}};
    return {{std::max(0, es5.dataChannels[0]), std::max(0, es5.dataChannels[1])}};
  }
  if ((h->type != ModuleType::Es8 && h->type != ModuleType::Es3) || es5.pair < 1 || es5.pair > 4) return {{0, 0}};
  const size_t left = size_t(2 * es5.pair - 2);
  const auto ch = [&](size_t i) { return i < h->outs.size() ? std::max(0, h->outs[i]) : 0; };
  return {{ch(left), ch(left + 1)}};
}

int moduleOutputs(const StudioModule& m) { return m.type == ModuleType::Generic ? int(m.outs.size()) : info(m).outputs; }

double moduleOutVolts(const StudioModule& m) {
  if (info(m).outputKind != JackKind::Level) return 0.0;
  return m.type == ModuleType::Generic ? m.outVolts : info(m).voltsFs;
}

double moduleInVolts(const StudioModule& m) { return m.type == ModuleType::Generic ? m.inVolts : info(m).voltsFs; }

bool moduleInputsDc(const StudioModule& m) { return m.type != ModuleType::Generic || m.inDc; }

bool es5RightUsed(const Studio& s, const StudioModule& es5) {
  for (int header = 4; header <= 6; ++header)
    if (moduleOnHeader(s, es5.id, header)) return true;
  return false;
}

const StudioModule* moduleOnHeader(const Studio& s, std::string_view es5Id, int header) {
  for (const StudioModule& m : s.modules)
    if (info(m).placement == Placement::Header && m.host == es5Id && m.header == header) return &m;
  return nullptr;
}

bool validModuleId(std::string_view id, ModuleType t) {
  const std::string_view type = moduleTypeInfo(t).id;
  if (id == type) return true;
  if (id.size() < type.size() + 2 || id.substr(0, type.size()) != type || id[type.size()] != '-') return false;
  const std::string_view n = id.substr(type.size() + 1);
  if (n.empty() || n.size() > 2 || n[0] == '0') return false;
  int v = 0;
  for (char c : n) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + (c - '0');
  }
  return v >= 2 && v <= (t == ModuleType::Generic ? kMaxGenericIdNumber : 99);
}

std::string freeModuleId(const Studio& s, ModuleType t) {
  const std::string type = moduleTypeInfo(t).id;
  if (!findModule(s, type)) return type;
  for (int n = 2; n <= (t == ModuleType::Generic ? kMaxGenericIdNumber : 99); ++n) {
    const std::string id = type + "-" + std::to_string(n);
    if (!findModule(s, id)) return id;
  }
  return {};
}

namespace {
int highestDeviceNumber(const Studio& s) {
  int highest = 0;
  for (const StudioDevice& d : s.devices)
    if (deviceIdForm(d.id)) highest = std::max(highest, std::stoi(d.id.substr(3)));
  return highest;
}
}  // namespace

std::string freeDeviceId(const Studio& s) {
  const int mark = deviceIdMark(s);
  return mark >= kDeviceIdsExhausted ? std::string() : "dev" + std::to_string(mark);
}

int deviceIdMark(const Studio& next, const Studio* previous) {
  int mark = std::max(next.nextDeviceId, highestDeviceNumber(next) + 1);
  if (previous) mark = std::max({mark, previous->nextDeviceId, highestDeviceNumber(*previous) + 1});
  return std::min(mark, kDeviceIdsExhausted);   // dev1..dev999 (deviceIdForm); 1000: exhausted, never wraps back
}

bool splitPortName(std::string_view name, std::string& module, std::string& word, int& jack) {
  const size_t dot = name.find('.');
  if (dot == std::string_view::npos || dot == 0 || name.find('.', dot + 1) != std::string_view::npos) return false;
  const std::string_view mod = name.substr(0, dot), rest = name.substr(dot + 1);
  for (char c : mod)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
  for (const char* w : {"out", "gate", "in"}) {
    const std::string_view wv(w);
    if (rest.size() <= wv.size() || rest.substr(0, wv.size()) != wv) continue;
    const std::string_view digits = rest.substr(wv.size());
    if (digits.size() > 2 || digits[0] == '0') return false;
    int v = 0;
    for (char c : digits) {
      if (c < '0' || c > '9') return false;
      v = v * 10 + (c - '0');
    }
    module.assign(mod);
    word.assign(wv);
    jack = v;
    return true;
  }
  return false;
}

double inputPortVolts(const Studio& s, std::string_view inputPort) {
  std::string module, word;
  int jack = 0;
  if (!splitPortName(inputPort, module, word, jack) || word != "in") return 10.0;
  const StudioModule* m = findModule(s, module);
  if (!m || jack > moduleInputs(*m)) return 10.0;
  const double v = moduleInVolts(*m);
  return v > 0.0 ? v : 10.0;
}

std::vector<size_t> matchDeviceName(const std::vector<std::string>& names, std::string_view want) {
  std::vector<size_t> exact, partial;
  const std::string w = lowered(want);
  if (w.empty()) return {};
  for (size_t i = 0; i < names.size(); ++i) {
    const std::string n = lowered(names[i]);
    if (n == w) exact.push_back(i);
    else if (n.find(w) != std::string::npos) partial.push_back(i);
  }
  return exact.empty() ? partial : exact;
}

namespace {

// Review fixes (Opus Phase A #10): a label is 1-24 code points, not blank, and carries no C0 control character or DEL
// (a NUL would cut it short wherever it crosses into a C string).
std::string labelError(const StudioModule& m) {
  const size_t chars = codePoints(m.label);
  const bool blank = std::all_of(m.label.begin(), m.label.end(), [](char c) { return c == ' '; });
  if (chars < 1 || chars > size_t(kMaxLabelChars) || blank)
    return "module " + m.id + ": the label needs 1 to " + std::to_string(kMaxLabelChars) + " characters";
  for (unsigned char c : m.label)
    if (c < 0x20 || c == 0x7F) return "module " + m.id + ": the label cannot contain control characters";
  return {};
}

// Review fixes (Codex A7, Opus Phase A #8): the rate text by the module's own rule (moduleRateAllowed).
std::string rateError(const StudioModule& m) {
  if (m.type == ModuleType::Es8 && m.link == Es8Link::Adat) return m.label + " over ADAT needs 44.1 or 48 kHz";
  if (info(m).highRates) return m.label + " needs 44.1, 48, 88.2 or 96 kHz";
  return m.label + " needs 44.1 or 48 kHz";
}

// Phase H: the ES-8 on USB a device record is: a record named exactly "ES-8" (any case, trimmed) holding one ES-8 on USB.
// Its only ADAT port is that ES-8's, so "an ADAT port of its own interface" there is the ES-8's (a name that merely
// contains "ES-8", such as "ES-8 + Clarett", may be an aggregate with other ADAT ports). nullptr for any other record.
const StudioModule* deviceEs8(const Studio& s, const std::string& deviceId) {
  const StudioDevice* d = findStudioDevice(s, deviceId);
  if (!d) return nullptr;
  std::string name = lowered(d->name);
  name.erase(0, name.find_first_not_of(' '));
  name.erase(name.find_last_not_of(' ') + 1);
  if (name != "es-8") return nullptr;
  const StudioModule* usb = nullptr;
  for (const StudioModule& o : s.modules) {
    if (o.type != ModuleType::Es8 || o.link != Es8Link::Usb || o.device != deviceId) continue;
    if (usb) return nullptr;
    usb = &o;
  }
  return usb;
}

bool adatModule(const StudioModule& m) {
  return m.type == ModuleType::Es3 || m.type == ModuleType::Es6 || (m.type == ModuleType::Es8 && m.link == Es8Link::Adat);
}

// The physical ADAT port module `m` uses: its `adatPort`, or with none the ES-8 its device is (deviceEs8); "" an ADAT
// port of its own interface (not an ES-8's).
std::string resolvedAdatPort(const Studio& s, const StudioModule& m) {
  if (!m.adatPort.empty()) return m.adatPort;
  const StudioModule* own = deviceEs8(s, m.device);
  return own ? own->id : std::string();
}

}  // namespace

std::string studioError(const Studio& s, const std::vector<DeviceFacts>& present) {
  // Decision 2 (review fix Codex A6): the rules run in ordered passes over the whole studio, so the first rule broken
  // anywhere is the one reported, whichever module breaks it.
  // 1. Devices.
  if (int(s.devices.size()) > kMaxDevices) return "at most " + std::to_string(kMaxDevices) + " devices";
  for (size_t i = 0; i < s.devices.size(); ++i) {
    const StudioDevice& d = s.devices[i];
    if (!deviceIdForm(d.id)) return "device id '" + d.id + "' is not of the form dev<n>";
    if (d.uid.empty() && d.name.empty()) return "device " + d.id + " has neither a UID nor a name";
    for (size_t j = 0; j < i; ++j) {
      if (s.devices[j].id == d.id) return "device id " + d.id + " is used twice";
      if (!d.uid.empty() && s.devices[j].uid == d.uid) return "devices " + s.devices[j].id + " and " + d.id + " have the same UID";
    }
  }
  // 2. Live's device. Phase G: a studio with no device yet (a new install's empty setup) may leave it empty too.
  if (s.liveDevice.uid.empty() && s.liveDevice.name.empty() && !s.devices.empty())
    return "Live's device has neither a UID nor a name";
  if (s.liveDevice.channel < 1 || s.liveDevice.channel > kMaxDeviceChannel) return "Live's main output channel is out of range";
  // 3. Modules: count, ids, labels, the fields only some types take.
  if (int(s.modules.size()) > kMaxModules) return "at most " + std::to_string(kMaxModules) + " modules";
  for (size_t i = 0; i < s.modules.size(); ++i) {
    const StudioModule& m = s.modules[i];
    const ModuleTypeInfo& t = info(m);
    if (!validModuleId(m.id, m.type)) return "module id '" + m.id + "' is not a " + t.displayName + " id (" + t.id + " or " + t.id + "-<n>)";
    for (size_t j = 0; j < i; ++j)
      if (s.modules[j].id == m.id) return "module id " + m.id + " is used twice";
    if (std::string e = labelError(m); !e.empty()) return e;
    if (m.type != ModuleType::Es8 && m.link != Es8Link::Usb) return m.label + ": only an ES-8 has a link";
    if (m.type != ModuleType::Esx8Cv && m.range != CvRange::Calibrated) return m.label + ": only an ESX-8CV has a range";
    if (m.type != ModuleType::Es6 && m.es7) return m.label + ": only an ES-6 takes an ES-7";
    const bool adat = m.type == ModuleType::Es3 || m.type == ModuleType::Es6 || (m.type == ModuleType::Es8 && m.link == Es8Link::Adat);
    if (!m.adatPort.empty() && !adat) return m.label + ": only an ES-3, an ES-6 or an ES-8 over ADAT takes an ADAT port";
    if (m.type != ModuleType::Generic && (m.outVolts != 0.0 || m.inVolts != 0.0 || m.inDc))
      return m.label + ": only an interface takes volts and a DC flag";
  }
  // 4. Placement fields: a base module's device, counts and channels; a hosted module carries none of them.
  for (const StudioModule& m : s.modules) {
    if (isBase(m)) {
      if ((!m.host.empty() && m.type != ModuleType::Es6) || m.pair != 0 || !m.dataChannels.empty() || m.header != 0)
        return m.label + " sits on a device, not on a host";
      if (!findStudioDevice(s, m.device)) return m.label + ": no device '" + m.device + "'";
      if (m.type == ModuleType::Generic) {   // design §4.5: its own counts and volts
        if (int(m.outs.size()) > kMaxGenericOuts) return m.label + ": at most " + std::to_string(kMaxGenericOuts) + " outputs";
        if (int(m.ins.size()) > kMaxGenericIns) return m.label + ": at most " + std::to_string(kMaxGenericIns) + " inputs";
        if (m.outs.empty() && m.ins.empty()) return m.label + " needs at least one output or input";
        if (!genericVoltsOk(m.outVolts, !m.outs.empty())) return m.label + ": its outputs need volts at full scale from 1 to 20";
        if (!genericVoltsOk(m.inVolts, !m.ins.empty())) return m.label + ": its inputs need volts at full scale from 1 to 20";
      }
      if (int(m.outs.size()) != moduleOutputs(m)) return m.label + " needs " + std::to_string(moduleOutputs(m)) + " output channels";
      if (int(m.ins.size()) != moduleInputs(m)) return m.label + " needs " + std::to_string(moduleInputs(m)) + " input channels";
      for (size_t k = 0; k < m.outs.size(); ++k)
        if (m.outs[k] < 0 || m.outs[k] > kMaxDeviceChannel) return jackName(m, "out", int(k + 1)) + " has an invalid device channel";
      for (size_t k = 0; k < m.ins.size(); ++k)
        if (m.ins[k] < 0 || m.ins[k] > kMaxDeviceChannel) return jackName(m, "in", int(k + 1)) + " has an invalid device channel";
    } else if (!m.device.empty() || !m.outs.empty() || !m.ins.empty()) {
      return m.label + " sits on a host, not on a device's channels";
    }
  }
  // 5. Hosts: an ES-5 on an ES-8, ES-3 or ES-9 (one per host, a pair or data channels), an ESX on an ES-5's header.
  for (size_t i = 0; i < s.modules.size(); ++i) {
    const StudioModule& m = s.modules[i];
    const Placement placement = info(m).placement;
    if (placement == Placement::Device) continue;
    const StudioModule* h = findModule(s, m.host);
    if (!h) return m.label + ": no host module '" + m.host + "'";
    if (placement == Placement::HostPair) {
      if (h->type != ModuleType::Es8 && h->type != ModuleType::Es3 && h->type != ModuleType::Es9)
        return m.label + " needs an ES-8, ES-3 or ES-9 as its host";
      if (m.header != 0) return m.label + " has no header of its own";
      for (size_t j = 0; j < i; ++j)
        if (s.modules[j].type == ModuleType::Es5 && s.modules[j].host == m.host) return h->label + " already hosts " + s.modules[j].label;
      if (h->type == ModuleType::Es9) {
        if (m.pair != 0) return m.label + " on an ES-9 takes data channels, not a pair";
        if (m.dataChannels.size() != 2) return m.label + " on an ES-9 needs two data channels";
        for (int ch : m.dataChannels)
          if (ch < 0 || ch > kMaxDeviceChannel) return m.label + " has an invalid data channel";
      } else {
        if (!m.dataChannels.empty()) return m.label + " on " + h->label + " takes a pair, not data channels";
        if (m.pair < 1 || m.pair > 4) return m.label + ": the pair must be 1 to 4";
      }
    } else {
      if (h->type != ModuleType::Es5) return m.label + " needs an ES-5 as its host";
      if (m.pair != 0 || !m.dataChannels.empty()) return m.label + " sits on a header, not on a pair";
      if (m.header < 2 || m.header > 6) return m.label + ": the header must be 2 to 6";
      for (size_t j = 0; j < i; ++j)
        if (info(s.modules[j]).placement == Placement::Header && s.modules[j].host == m.host && s.modules[j].header == m.header)
          return h->label + " header " + std::to_string(m.header) + " already holds " + s.modules[j].label;
    }
  }
  // 6. The ES-5's data mapped (its right channel while a header 4-6 is in use).
  for (const StudioModule& m : s.modules) {
    if (m.type != ModuleType::Es5) continue;
    const std::array<int, 2> data = es5DataChannels(s, m);
    if (data[0] == 0) {
      const StudioModule* h = findModule(s, m.host);
      if (h && h->type != ModuleType::Es9)
        return m.label + ": its data output (" + h->label + " out " + std::to_string(2 * m.pair - 1) + ") is not mapped";
      return m.label + ": its data channel is not mapped";
    }
    if (es5RightUsed(s, m) && data[1] == 0) return m.label + ": headers 4 to 6 need its right data channel mapped";
  }
  // 7. Phase H, the recorded wiring: an ES-6 on the header of an ES-8 or ES-3 on its device (its clock), one per header;
  // an ADAT port naming a module is an ES-8 on USB on the module's device, whose ADAT out feeds one ES-3 or standalone
  // ES-8 and whose ADAT in takes one ES-6 or standalone ES-8. An interface's own ADAT ports ("") are not counted: how many
  // an interface has is not known.
  for (size_t i = 0; i < s.modules.size(); ++i) {
    const StudioModule& m = s.modules[i];
    if (m.type == ModuleType::Es6) {
      if (m.host.empty()) return m.label + " needs the ES-8 or ES-3 whose header it is on";
      const StudioModule* h = findModule(s, m.host);
      if (!h) return m.label + ": no host module '" + m.host + "'";
      if (h->type != ModuleType::Es8 && h->type != ModuleType::Es3)
        return m.label + " connects to the header of an ES-8 or ES-3, not " + h->label;
      if (h->device != m.device) return m.label + " and " + h->label + ", whose header clocks it, are on different devices";
      for (size_t j = 0; j < i; ++j)
        if (s.modules[j].type == ModuleType::Es6 && s.modules[j].host == m.host)
          return h->label + "'s ES-6 header already holds " + s.modules[j].label;
    }
    if (!adatModule(m)) continue;
    if (!m.adatPort.empty()) {
      const StudioModule* p = findModule(s, m.adatPort);
      if (!p || p->type != ModuleType::Es8 || p->link != Es8Link::Usb)
        return m.label + ": its ADAT port '" + m.adatPort + "' is not an ES-8 on USB";
      if (p->device != m.device) return m.label + " and " + p->label + ", whose ADAT port it uses, are on different devices";
    }
    // Counted per physical port (resolvedAdatPort: on a record that is one ES-8, an absent port is that ES-8's) and per
    // direction: an ES-3 uses the out, an ES-6 the input, a standalone ES-8 both. An interface's own ports ("") are not
    // counted, except its ADAT input: one is assumed (how many an interface has is not known).
    const std::string port = resolvedAdatPort(s, m);
    const StudioModule* p = port.empty() ? nullptr : findModule(s, port);
    const bool out = m.type != ModuleType::Es6, in = m.type != ModuleType::Es3;
    for (size_t j = 0; j < i; ++j) {
      const StudioModule& o = s.modules[j];
      if (!adatModule(o) || o.device != m.device || resolvedAdatPort(s, o) != port) continue;
      const bool oOut = o.type != ModuleType::Es6, oIn = o.type != ModuleType::Es3;
      if (!p) {
        if (in && oIn) {
          const StudioDevice* d = findStudioDevice(s, m.device);
          return "The ADAT input of " + (d && !d->name.empty() ? d->name : m.device) + " already takes " + o.label;
        }
        continue;
      }
      if (out && oOut) return p->label + "'s ADAT out already feeds " + o.label;
      if (in && oIn) return p->label + "'s ADAT input already takes " + o.label;
    }
  }
  // 8. Channel ownership, per device.
  for (const StudioDevice& d : s.devices) {
    struct Writer { const StudioModule* module; std::string jack; };
    std::map<int, Writer> writers;   // device output channel -> the jack (or ES-5 data) that writes it
    std::map<int, Writer> readers;   // device input channel -> the jack that reads it
    const auto claimOut = [&](int ch, const StudioModule& m, const std::string& jack, const std::string& word) -> std::string {
      if (ch == 0) return {};
      const auto [it, fresh] = writers.emplace(ch, Writer{&m, jack});
      if (fresh) return {};
      // The same module twice keeps v0.1's text: "(ES-8 out 1 and out 2)".
      return "device output " + std::to_string(ch) + " is mapped twice (" + it->second.jack + " and " +
             (it->second.module == &m ? word : jack) + ")";
    };
    for (const StudioModule& m : s.modules) {
      if (moduleDevice(s, m) != d.id) continue;
      if (isBase(m)) {
        for (size_t k = 0; k < m.outs.size(); ++k) {
          const std::string word = "out " + std::to_string(k + 1);
          if (std::string e = claimOut(m.outs[k], m, m.label + " " + word, word); !e.empty()) return e;
        }
        for (size_t k = 0; k < m.ins.size(); ++k) {
          const int ch = m.ins[k];
          if (ch == 0) continue;
          const auto [it, fresh] = readers.emplace(ch, Writer{&m, jackName(m, "in", int(k + 1))});
          // Design §4.2: at most one *module* per input channel. Two jacks of one module on one channel read the same
          // signal (v0.1 accepted es8InDeviceChannels [13, 13, 15, 16]; review fix Opus Tasks 7-9 #7).
          if (!fresh && it->second.module != &m)
            return "device input " + std::to_string(ch) + " is read twice (" + it->second.jack + " and " + jackName(m, "in", int(k + 1)) + ")";
        }
      } else if (m.type == ModuleType::Es5) {
        const StudioModule* h = findModule(s, m.host);
        if (h && h->type == ModuleType::Es9) {   // an ES-9's ES-5 has channels of its own: they must be free
          const std::array<int, 2> data = es5DataChannels(s, m);
          const int used = es5RightUsed(s, m) ? 2 : 1;
          for (int k = 0; k < used; ++k)
            if (std::string e = claimOut(data[size_t(k)], m, m.label + " data", "data"); !e.empty()) return e;
        }
        // On an ES-8 or ES-3 its data channels are its host's outputs (the alias rule): nothing more to claim.
      }
    }
  }
  // 9. Limits: output ports of the studio, inputs per device.
  int outputPorts = 0;
  for (const StudioModule& m : s.modules) outputPorts += moduleOutputs(m);
  if (outputPorts > kMaxPorts) return "at most " + std::to_string(kMaxPorts) + " output ports";
  for (const StudioDevice& d : s.devices) {
    int inputs = 0;
    for (const StudioModule& m : s.modules)
      if (isBase(m) && m.device == d.id) inputs += int(m.ins.size());
    if (inputs > kMaxDeviceInputs) return "at most " + std::to_string(kMaxDeviceInputs) + " inputs on one device";
  }
  // 10. What the bridge knows about the devices present: ranges, rates, then one CoreAudio device per studio device.
  for (const DeviceFacts& f : present) {
    const StudioDevice* d = findStudioDevice(s, f.deviceId);
    if (!d) continue;
    for (const StudioModule& m : s.modules) {
      if (moduleDevice(s, m) != d->id) continue;
      if (isBase(m)) {
        // Task 18 Step 2b (v9.12, the owner's scenario of 2026-11-10): the map M6's Device page kept when the device was
        // switched to "ES-8" (an ES-8 on USB on the Clarett's ADAT channels, outs 11-18 / ins 13-16 in order) on a device
        // whose counts are a plain ES-8's over USB (16 out, 12 in; an aggregate that contains it has more) says the cause
        // and the remedy, before the range text. Nothing repairs it: the Hardware page offers the USB channels as a draft.
        if (m.type == ModuleType::Es8 && m.link == Es8Link::Usb && f.outputs == 16 && f.inputs == 12 &&
            m.outs == std::vector<int>{11, 12, 13, 14, 15, 16, 17, 18} && m.ins == std::vector<int>{13, 14, 15, 16})
          return m.label + " over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's ADAT "
                           "ones (outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels";
        for (size_t k = 0; k < m.outs.size(); ++k)
          if (m.outs[k] > 0 && uint32_t(m.outs[k]) > f.outputs)
            return jackName(m, "out", int(k + 1)) + " is mapped to device output " + std::to_string(m.outs[k]) + ", but the device has " +
                   std::to_string(f.outputs) + " outputs";
        // Review fix batch B (Codex #1): an input channel beyond the device's inputs refuses nothing, for every studio
        // (so a migrated studio keeps v0.1's start through a save and a reload): it is not delivered, and M4's input
        // decision says why ("... device input 15 does not exist"), as design §9.3 treats a channel beyond the
        // device's inputs for RackBridge Input. Outputs beyond the device refuse, as v0.1's did.
      } else if (m.type == ModuleType::Es5) {
        for (int ch : es5DataChannels(s, m))
          if (ch > 0 && uint32_t(ch) > f.outputs)
            return m.label + "'s data channel " + std::to_string(ch) + " is beyond the device's " + std::to_string(f.outputs) + " outputs";
      }
    }
  }
  for (const DeviceFacts& f : present) {
    if (!(f.rate > 0.0) || !findStudioDevice(s, f.deviceId)) continue;
    for (const StudioModule& m : s.modules)
      if (moduleDevice(s, m) == f.deviceId && !moduleRateAllowed(m.type, m.link, f.rate)) return rateError(m);
  }
  for (size_t i = 0; i < present.size(); ++i) {
    const DeviceFacts& f = present[i];
    if (!findStudioDevice(s, f.deviceId) || f.uid.empty()) continue;
    for (size_t j = 0; j < i; ++j)
      if (present[j].uid == f.uid && present[j].deviceId != f.deviceId)
        return "devices " + present[j].deviceId + " and " + f.deviceId + " are the same CoreAudio device";
    // Review fix (Opus Phase A #9): another studio device that declares this UID is that CoreAudio device too (design
    // §4.1: a known-UID device is never replaced by another of the same name).
    for (const StudioDevice& o : s.devices)
      if (o.id != f.deviceId && o.uid == f.uid)
        return "devices " + o.id + " and " + f.deviceId + " are the same CoreAudio device";
  }
  return {};
}

std::vector<double> deviceRates(const Studio& s, std::string_view deviceId) {
  std::vector<double> out;
  for (double r : {44100.0, 48000.0, 88200.0, 96000.0}) {
    bool ok = true;
    for (const StudioModule& m : s.modules)
      if (moduleDevice(s, m) == deviceId && !moduleRateAllowed(m.type, m.link, r)) ok = false;
    if (ok) out.push_back(r);
  }
  return out;
}

void migrateWiring(Studio& s) {
  const auto taken = [&](const std::string& port, bool out) {
    return std::any_of(s.modules.begin(), s.modules.end(), [&](const StudioModule& o) {
      return o.adatPort == port && (out ? o.type != ModuleType::Es6 : o.type != ModuleType::Es3);
    });
  };
  for (const StudioDevice& d : s.devices) {
    // ES-6 headers: the free ES-8s and ES-3s of the device in the setup's order; a choice among two or more marks every
    // ES-6 matched, and an ES-6 left without one too.
    std::vector<StudioModule*> six;
    std::vector<std::string> hosts;
    for (StudioModule& m : s.modules)
      if (m.type == ModuleType::Es6 && m.device == d.id && m.host.empty()) six.push_back(&m);
    for (const StudioModule& o : s.modules) {
      const bool held = std::any_of(s.modules.begin(), s.modules.end(),
                                    [&](const StudioModule& e) { return e.type == ModuleType::Es6 && e.host == o.id; });
      if ((o.type == ModuleType::Es8 || o.type == ModuleType::Es3) && o.device == d.id && !held) hosts.push_back(o.id);
    }
    for (size_t k = 0; k < six.size(); ++k) {
      if (k < hosts.size()) six[k]->host = hosts[k];
      if (hosts.size() > 1 || k >= hosts.size()) six[k]->wiringToConfirm = true;
    }
    // ADAT ports: an ES-8 on USB here lends its out to an ES-3, its in to an ES-6 (its header's ES-8 first).
    std::vector<const StudioModule*> usb;
    for (const StudioModule& o : s.modules)
      if (o.type == ModuleType::Es8 && o.link == Es8Link::Usb && o.device == d.id) usb.push_back(&o);
    if (usb.empty()) continue;   // the interface's own ADAT port: the only kind there is
    // A record that is one ES-8 (deviceEs8): its own ADAT port is that ES-8's, so a standalone ES-8 keeping its
    // interface's own holds the ES-8's out and input, and nothing else is given them (one socket, never booked twice).
    const StudioModule* own = deviceEs8(s, d.id);
    const bool plainEs8 = own != nullptr;
    std::vector<StudioModule*> consumers;
    for (StudioModule& m : s.modules)
      if (adatModule(m) && m.device == d.id && m.adatPort.empty()) consumers.push_back(&m);
    const bool ownHeld = own && std::any_of(consumers.begin(), consumers.end(), [](const StudioModule* m) { return m->type == ModuleType::Es8; });
    const auto available = [&](const StudioModule* u, bool out, bool in) {
      return !(u == own && ownHeld) && !(out && taken(u->id, true)) && !(in && taken(u->id, false));
    };
    bool outShort = false, inShort = false;
    for (StudioModule* m : consumers) {
      if (m->type == ModuleType::Es8) continue;   // a standalone ES-8 beside a USB one: its interface's port, to confirm
      const bool out = m->type == ModuleType::Es3, in = m->type == ModuleType::Es6;
      const StudioModule* pick = nullptr;
      if (in) {
        const StudioModule* h = findModule(s, m->host);
        if (h && h->type == ModuleType::Es8 && h->link == Es8Link::Usb && h->device == d.id && available(h, false, true)) pick = h;
      }
      for (const StudioModule* u : usb)
        if (!pick && available(u, out, in)) pick = u;
      if (pick) m->adatPort = pick->id;
      else (out ? outShort : inShort) = true;
    }
    for (StudioModule* m : consumers)
      if (!plainEs8 || m->type == ModuleType::Es8 || (m->type == ModuleType::Es3 ? outShort : inShort)) m->wiringToConfirm = true;
  }
}

Studio migratedStudio(const LegacyKeys& k) {
  Studio s;
  s.devices.push_back(StudioDevice{"dev1", "", k.deviceName});
  s.liveDevice = LiveDevice{"", k.deviceName, 1};
  s.nextDeviceId = 2;
  StudioModule es8;
  es8.id = "es8";
  es8.type = ModuleType::Es8;
  es8.label = "ES-8";
  es8.device = "dev1";
  es8.link = lowered(k.deviceName).find("es-8") != std::string::npos ? Es8Link::Usb : Es8Link::Adat;   // F7
  es8.outs.assign(k.outs.begin(), k.outs.end());
  for (int ch : k.ins) es8.ins.push_back(ch >= 1 && ch <= 64 ? ch : 0);   // v2: anything but a device input 1..64 is "not mapped"
  s.modules.push_back(es8);
  if (k.es5Enabled) {
    StudioModule es5;
    es5.id = "es5";
    es5.type = ModuleType::Es5;
    es5.label = "ES-5";
    es5.host = "es8";
    es5.pair = kDefaultEs5Pair;
    s.modules.push_back(es5);
  }
  return s;
}

OutputTrims migratedOutputTrims(const LegacyKeys& k) {
  OutputTrims t;
  for (size_t i = 0; i < 8; ++i)
    if (k.scale[i] != 1.0 || k.offset[i] != 0.0) t["es8.out" + std::to_string(i + 1)] = OutputTrim{k.scale[i], k.offset[i]};
  return t;
}

LegacyKeys v2View(const Studio& s, const OutputTrims& trims) {
  LegacyKeys k;
  for (size_t i = 0; i < 8; ++i) {
    const auto it = trims.find("es8.out" + std::to_string(i + 1));
    if (it == trims.end()) continue;
    const OutputTrim& t = it->second;
    k.scale[i] = std::isfinite(t.scale) ? std::clamp(t.scale, kMinTrimScale, kMaxTrimScale) : 1.0;
    k.offset[i] = std::isfinite(t.offset) ? std::clamp(t.offset, -kMaxTrimOffsetFs, kMaxTrimOffsetFs) : 0.0;
  }
  const StudioModule* es8 = findModule(s, "es8");
  if (es8 && es8->type != ModuleType::Es8) es8 = nullptr;
  const StudioDevice* d = es8 ? findStudioDevice(s, es8->device) : (s.devices.empty() ? nullptr : &s.devices[0]);
  k.deviceName = d ? d->name : "";
  if (es8 && es8->outs.size() == 8) std::copy(es8->outs.begin(), es8->outs.end(), k.outs.begin());
  if (es8 && es8->ins.size() == 4) std::copy(es8->ins.begin(), es8->ins.end(), k.ins.begin());
  // v0.1's es5Enabled is "ES-5 data on ES-8 out 7": an ES-5 on es8's pair 4 only (review fix Opus Phase A #4).
  k.es5Enabled = es8 && std::any_of(s.modules.begin(), s.modules.end(), [](const StudioModule& m) {
                   return m.type == ModuleType::Es5 && m.host == "es8" && m.pair == kDefaultEs5Pair;
                 });
  return k;
}

}  // namespace rackbridge
