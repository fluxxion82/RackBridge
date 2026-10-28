#pragma once
// The CV role's per-block producer (design §5): for every slot with a port whose mapped fraction
// (cvFraction(value, range)) differs from the last one sent, one SetCv stamped at the block start (hostNanos +
// cycleOffset), carrying the slot's slew. A NaN host value sends nothing and holds the last level; +-inf clamp
// through cvFraction. Everything is re-sent after a new generation, a reset, a new settings serial, or the first
// real-time block after an offline one or after no settings. Offline, generation 0, instance 0, no settings, or a
// role other than CV: nothing. Pure, noexcept RB_NONBLOCKING, one per render thread.
#include <array>
#include <cstdint>
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/bridge/role_settings.h"
#include "rackbridge/command.h"

namespace rackbridge::bridge {

struct CvBlockInput {
  uint32_t instanceId{0};
  uint32_t generation{0};
  uint64_t hostNanos{0};
  int32_t cycleOffset{0};
  bool offline{false};
  bool resetPending{false};
  const RoleSettings* settings{nullptr};
  std::array<double, CvSettings::kSlots> values{};   // the CV 1..8 parameters as 0..1
};

struct CvBlockOutput {
  static constexpr int kMaxCommands = CvSettings::kSlots;
  std::array<Command, kMaxCommands> commands{};
  std::array<int, kMaxCommands> slotOf{};   // commands[i] carries slot slotOf[i] (0-based): for markUnsent()
  int count{0};
};

class CvProducer {
public:
  CvBlockOutput process(const CvBlockInput& in) noexcept RB_NONBLOCKING;
  // The caller could not push the command for this slot (render ring full): send it again next block.
  void markUnsent(int slot) noexcept RB_NONBLOCKING { if (slot >= 0 && slot < CvSettings::kSlots) sent_[size_t(slot)] = false; }

private:
  bool pending_{true};
  uint32_t serial_{0};
  uint32_t generation_{0};
  std::array<float, CvSettings::kSlots> last_{};
  std::array<bool, CvSettings::kSlots> sent_{};
};

}  // namespace rackbridge::bridge
