#include "rackbridge/studio_table.h"
#include <algorithm>
#include <cmath>

namespace rackbridge {

StudioTable::StudioTable(const Studio& s) {
  for (size_t mi = 0; mi < s.modules.size(); ++mi) {
    const StudioModule& m = s.modules[mi];
    const ModuleTypeInfo& t = moduleTypeInfo(m.type);
    const std::string device = moduleDevice(s, m);
    // Where a hosted module's data goes: an ES-5's own index (its jacks are header 1), an ESX's ES-5 and its header.
    int es5 = -1, header = 0;
    bool dataMapped = true;
    if (t.placement == Placement::HostPair) {
      es5 = int(mi);
      header = 1;
      dataMapped = es5DataChannels(s, m)[0] != 0;
    } else if (t.placement == Placement::Header) {
      for (size_t k = 0; k < s.modules.size(); ++k)
        if (s.modules[k].id == m.host && s.modules[k].type == ModuleType::Es5) {
          es5 = int(k);
          dataMapped = es5DataChannels(s, s.modules[k])[0] != 0 && (m.header <= 3 || es5DataChannels(s, s.modules[k])[1] != 0);
        }
      header = m.header;
    }
    for (int j = 0; j < moduleOutputs(m); ++j) {
      TableOutput o;
      o.name = m.id + "." + t.outputWord + std::to_string(j + 1);
      o.label = m.label + " " + t.outputWord + " " + std::to_string(j + 1);
      o.kind = t.outputKind;
      o.voltsFs = moduleOutVolts(m);
      o.module = int(mi);
      o.device = device;
      if (t.placement == Placement::Device) {
        o.channel = size_t(j) < m.outs.size() ? std::max(0, m.outs[size_t(j)]) : 0;
        o.available = o.channel != 0 && !device.empty();
      } else {
        o.es5 = es5;
        o.header = header;
        o.bit = j;
        o.available = es5 >= 0 && dataMapped && !device.empty();
      }
      outputs_.push_back(o);
    }
    for (int j = 0; j < moduleInputs(m); ++j) {
      TableInput in;
      in.name = m.id + ".in" + std::to_string(j + 1);
      in.label = m.label + " in " + std::to_string(j + 1);
      in.module = int(mi);
      in.device = device;
      in.channel = size_t(j) < m.ins.size() ? std::max(0, m.ins[size_t(j)]) : 0;
      in.voltsFs = moduleInVolts(m) > 0.0 ? moduleInVolts(m) : 10.0;
      in.dc = moduleInputsDc(m);
      in.available = in.channel != 0 && !device.empty() && in.dc;
      inputs_.push_back(in);
    }
  }
  // The alias (design §4.2): an ES-5's data channels replace its host's level outputs there; the right one only while
  // a header 4-6 is in use.
  for (const StudioModule& m : s.modules) {
    if (m.type != ModuleType::Es5) continue;
    const StudioModule* h = findModule(s, m.host);
    if (!h || (h->type != ModuleType::Es8 && h->type != ModuleType::Es3) || m.pair < 1 || m.pair > 4) continue;
    const int left = 2 * m.pair - 1;   // the host's jack numbers
    for (int jack : {left, left + 1}) {
      if (jack == left + 1 && !es5RightUsed(s, m)) continue;
      const int o = outputOrdinal(h->id + ".out" + std::to_string(jack));
      if (o >= 0) outputs_[size_t(o)].reserved = kEs5DataReason;
    }
  }
  // Device-local input indices.
  for (TableInput& in : inputs_) {
    int n = 0;
    for (const TableInput& other : inputs_) {
      if (&other == &in) break;
      if (other.device == in.device) ++n;
    }
    in.index = n;
  }
}

int StudioTable::outputOrdinal(std::string_view name) const {
  for (size_t i = 0; i < outputs_.size(); ++i)
    if (outputs_[i].name == name) return int(i);
  return -1;
}

int StudioTable::inputOrdinal(std::string_view name) const {
  for (size_t i = 0; i < inputs_.size(); ++i)
    if (inputs_[i].name == name) return int(i);
  return -1;
}

const TableOutput* StudioTable::output(int ordinal) const {
  return ordinal >= 0 && size_t(ordinal) < outputs_.size() ? &outputs_[size_t(ordinal)] : nullptr;
}

const TableInput* StudioTable::input(int ordinal) const {
  return ordinal >= 0 && size_t(ordinal) < inputs_.size() ? &inputs_[size_t(ordinal)] : nullptr;
}

std::vector<int> StudioTable::deviceInputs(std::string_view device) const {
  std::vector<int> v;
  for (size_t i = 0; i < inputs_.size(); ++i)
    if (inputs_[i].device == device) v.push_back(int(i));
  return v;
}

int StudioTable::deviceInputIndex(std::string_view name, std::string_view device) const {
  const TableInput* in = input(inputOrdinal(name));
  return in && in->device == device && in->available ? in->index : -1;   // review round 1: an unmapped input does not resolve
}

StudioPortResolver::StudioPortResolver(const Studio& studio, std::string device) : table_(studio), device_(std::move(device)) {
  for (const StudioDevice& d : studio.devices) deviceNames_.emplace_back(d.id, d.name.empty() ? d.id : d.name);
}

std::optional<PortId> StudioPortResolver::output(const std::string& name, std::string* why) const {
  const int o = table_.outputOrdinal(name);
  const TableOutput* t = table_.output(o);
  std::string reason;
  if (!t) reason = "not in this studio";
  else if (t->device != device_) {
    std::string where = t->device, here = device_;
    for (const auto& [id, n] : deviceNames_) {
      if (id == t->device) where = n;
      if (id == device_) here = n;
    }
    reason = "on " + where + "; this instance plays on " + here;
  } else if (!t->available) reason = kNotMappedReason;
  else if (o >= kMaxPorts) reason = "at most " + std::to_string(kMaxPorts) + " output ports";   // review fix (Opus Task 6 #3)
  if (!reason.empty()) {
    if (why) *why = reason;
    return std::nullopt;
  }
  return PortId(o);
}

int StudioPortResolver::input(const std::string& name) const { return table_.deviceInputIndex(name, device_); }

std::string StudioPortResolver::inputReason(const std::string& name) const {
  const TableInput* t = table_.input(table_.inputOrdinal(name));
  if (!t) return "not in this studio";
  if (t->device != device_) {
    std::string where = t->device, here = device_;
    for (const auto& [id, n] : deviceNames_) {
      if (id == t->device) where = n;
      if (id == device_) here = n;
    }
    return "on " + where + "; this instance plays on " + here;
  }
  if (t->available) return {};
  return std::string(t->dc ? kNotMappedReason : kAcCoupledReason);   // Decision 56: a generic interface's AC input
}

bool StudioPortResolver::carriesLevels(PortId p) const {
  const TableOutput* t = table_.output(portOrdinal(p));
  return t && t->kind != JackKind::Gate;
}

std::string deviceOutputTable(const Studio& s, const StudioTable& table, std::string_view device, const OutputTrims& trims,
                              DeviceOutputTable& out) {
  out = DeviceOutputTable{};
  if (int(table.outputs().size()) > kMaxPorts) return "at most " + std::to_string(kMaxPorts) + " output ports";
  // The encoders whose data is on this device, in module order.
  std::vector<int> es5Modules;
  for (size_t mi = 0; mi < s.modules.size(); ++mi) {
    const StudioModule& m = s.modules[mi];
    if (m.type != ModuleType::Es5 || moduleDevice(s, m) != device) continue;
    if (out.es5Count >= kMaxModules) {   // review fix (Opus Task 6 #4): a refused studio may hold more
      out = DeviceOutputTable{};
      return "at most " + std::to_string(kMaxModules) + " modules";
    }
    const std::array<int, 2> data = es5DataChannels(s, m);
    DeviceOutputTable::Es5 e;
    e.left = int16_t(data[0] - 1);
    e.rightUsed = es5RightUsed(s, m);
    e.right = e.rightUsed ? int16_t(data[1] - 1) : int16_t(-1);
    e.header[0] = HeaderKind::Gates;   // the ES-5's own jacks
    for (int h = 2; h <= 6; ++h)        // design §7.2: an ESX-8GT's gates, an ESX-8CV's multiplexer byte
      if (const StudioModule* x = moduleOnHeader(s, m.id, h)) e.header[size_t(h - 1)] = x->type == ModuleType::Esx8Gt ? HeaderKind::Gates : HeaderKind::Cv;
    out.es5[size_t(out.es5Count++)] = e;
    es5Modules.push_back(int(mi));
  }
  out.ports = int(table.outputs().size());
  for (int o = 0; o < out.ports; ++o) {
    const TableOutput& t = table.outputs()[size_t(o)];
    DeviceOutputTable::Port& p = out.port[size_t(o)];
    p.kind = t.kind;
    p.here = t.device == device && t.available;
    if (!p.here) continue;
    if (t.kind == JackKind::Level) {
      // A host output reserved for ES-5 data is written by the encoder, never as a level.
      p.channel = t.reserved.empty() ? int16_t(t.channel - 1) : int16_t(-1);
      p.gain = t.voltsFs > 0.0 ? float(10.0 / t.voltsFs) : 1.f;   // 10 V nominal (pitch.h kFsPerVolt): 1 exactly at 10 V
    } else {
      const auto it = std::find(es5Modules.begin(), es5Modules.end(), t.es5);
      if (it == es5Modules.end()) {
        p.here = false;
        continue;
      }
      p.es5 = int8_t(it - es5Modules.begin());
      p.header = uint8_t(t.header);
      p.bit = uint8_t(t.bit);
      if (t.kind == JackKind::Cv12) p.range = uint8_t(s.modules[size_t(t.module)].range);
    }
    if (const auto tr = trims.find(t.name); tr != trims.end()) {
      p.scale = float(std::isfinite(tr->second.scale) ? std::clamp(tr->second.scale, kMinTrimScale, kMaxTrimScale) : 1.0);
      p.offset = float(std::isfinite(tr->second.offset) ? std::clamp(tr->second.offset, -kMaxTrimOffsetFs, kMaxTrimOffsetFs) : 0.0);
    }
  }
  for (int ord : table.deviceInputs(device)) {
    if (out.inputs >= kMaxDeviceInputs) {
      out = DeviceOutputTable{};   // review fix (Opus Tasks 4-5 #6): "out then holds no port"
      return "at most " + std::to_string(kMaxDeviceInputs) + " inputs on one device";
    }
    const TableInput& in = table.inputs()[size_t(ord)];
    out.inputVolts[size_t(out.inputs)] = float(in.voltsFs);
    out.inputChannel[size_t(out.inputs++)] = in.available ? int16_t(in.channel - 1) : int16_t(-1);
  }
  return {};
}

}  // namespace rackbridge
