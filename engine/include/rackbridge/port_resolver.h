#pragma once
// M7 (design §6.1, §6.3): how main resolves the instance state's port names for one instance on the current studio
// (the wants, the route bank, the inputs a route reads). Main thread. The studio table's implementation is
// StudioPortResolver (studio_table.h).
#include <optional>
#include <string>
#include "rackbridge/ports.h"

namespace rackbridge {

class PortResolver {
public:
  virtual ~PortResolver() = default;
  // The claimable output port `name` resolves to on the instance's device; nullopt (and `why`: "not in this studio",
  // "on ES-9; this instance plays on ES-8", design §6.3) otherwise.
  virtual std::optional<PortId> output(const std::string& name, std::string* why = nullptr) const = 0;
  // The device-local input index (0-based) `name` resolves to on the instance's device, or -1.
  virtual int input(const std::string& name) const = 0;
  // The port carries any level (a level or Cv12 output); false for a gate bit (0 or 5 V only).
  virtual bool carriesLevels(PortId p) const = 0;
};

}  // namespace rackbridge
