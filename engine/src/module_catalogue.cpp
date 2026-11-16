#include "rackbridge/module_catalogue.h"

namespace rackbridge {

namespace {

// Verified (design §4.3): ES-8 (both links), ES-3 and ES-5 have run on the owner's rig; ESX-8GT stays unverified until
// Task 0 confirms its bit order.
constexpr ModuleTypeInfo kTypes[kModuleTypes] = {
    {ModuleType::Es8, "es8", "ES-8", Placement::Device, 8, 4, JackKind::Level, "out", true, 10.0, true},
    {ModuleType::Es3, "es3", "ES-3", Placement::Device, 8, 0, JackKind::Level, "out", false, 10.0, true},
    {ModuleType::Es9, "es9", "ES-9", Placement::Device, 8, 14, JackKind::Level, "out", true, 10.0, false},
    {ModuleType::Es6, "es6", "ES-6", Placement::Device, 0, 6, JackKind::Level, "out", false, 10.0, false},
    {ModuleType::Es5, "es5", "ES-5", Placement::HostPair, 8, 0, JackKind::Gate, "gate", false, 0.0, true},
    {ModuleType::Esx8Gt, "esx8gt", "ESX-8GT", Placement::Header, 8, 0, JackKind::Gate, "gate", false, 0.0, false},
    {ModuleType::Esx8Cv, "esx8cv", "ESX-8CV", Placement::Header, 8, 0, JackKind::Cv12, "out", false, 0.0, false},
    {ModuleType::Ntx8Cv, "ntx8cv", "NTX-8CV", Placement::Device, 8, 0, JackKind::Level, "out", true, 10.0, false},
    {ModuleType::Generic, "generic", "Interface", Placement::Device, kMaxGenericOuts, kMaxGenericIns, JackKind::Level, "out",
     true, 0.0, false},
};

}  // namespace

const ModuleTypeInfo& moduleTypeInfo(ModuleType t) noexcept {
  const auto i = size_t(t);
  return i < size_t(kModuleTypes) ? kTypes[i] : kTypes[0];
}

std::optional<ModuleType> moduleTypeFromId(std::string_view id) noexcept {
  for (const ModuleTypeInfo& t : kTypes)
    if (id == t.id) return t.type;
  return std::nullopt;
}

bool moduleRateAllowed(ModuleType t, Es8Link link, double rate) noexcept {
  if (rate == 44100.0 || rate == 48000.0) return true;
  if (rate != 88200.0 && rate != 96000.0) return false;
  if (t == ModuleType::Es8) return link == Es8Link::Usb;
  return moduleTypeInfo(t).highRates;
}

DefaultChannels defaultChannels(ModuleType t, Es8Link link) noexcept {
  DefaultChannels d;
  const auto fill = [&d](int firstOut, int nOuts, int firstIn, int nIns) {
    for (int i = 0; i < nOuts; ++i) d.outs[size_t(i)] = firstOut + i;
    for (int i = 0; i < nIns; ++i) d.ins[size_t(i)] = firstIn + i;
    d.found = true;
  };
  switch (t) {
    case ModuleType::Es8:
      if (link == Es8Link::Usb) fill(1, 8, 1, 4);
      break;
    case ModuleType::Es9: fill(9, 8, 1, 14); break;
    case ModuleType::Ntx8Cv: fill(1, 8, 1, 0); break;
    default: break;
  }
  return d;
}

}  // namespace rackbridge
