// SuspensionGate is header-only apart from the action names; this translation unit also makes the render-thread
// method (onBlock) compile with -Werror=function-effects (bridge/CMakeLists.txt) like the rest of the render path.
#include "rackbridge/bridge/suspension_gate.h"

namespace rackbridge::bridge {

const char* suspensionActionName(SuspensionGate::Action a) noexcept {
  switch (a) {
    case SuspensionGate::Action::None: return "none";
    case SuspensionGate::Action::Suspend: return "suspend";
    case SuspensionGate::Action::Lift: return "lift";
  }
  return "?";
}

}  // namespace rackbridge::bridge
