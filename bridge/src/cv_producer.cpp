#include "rackbridge/bridge/cv_producer.h"
#include "rackbridge/pitch.h"

namespace rackbridge::bridge {

CvBlockOutput CvProducer::process(const CvBlockInput& in) noexcept RB_NONBLOCKING {
  CvBlockOutput out;
  if (in.instanceId == 0 || in.generation == 0 || in.offline || !in.settings || in.settings->generation != in.generation) {
    pending_ = true;   // settings of another generation are no settings (see VoiceProducer)
    return out;
  }
  const RoleSettings& s = *in.settings;
  const bool all = pending_ || in.resetPending || in.generation != generation_ || s.serial != serial_;
  pending_ = false;
  generation_ = in.generation;
  serial_ = s.serial;
  if (s.role != Role::Cv) { sent_.fill(false); return out; }
  for (int i = 0; i < CvSettings::kSlots; ++i) {
    const RoleSettings::Cv& slot = s.cv[size_t(i)];
    if (!slot.port) { sent_[size_t(i)] = false; continue; }
    const double raw = in.values[size_t(i)];
    const float f = cvFraction(raw == raw ? raw : 0.0, slot.range);   // NaN (a broken host value) would differ from itself every block
    if (!all && sent_[size_t(i)] && f == last_[size_t(i)]) continue;
    Command c;
    c.type = CommandType::SetCv;
    c.instanceId = in.instanceId;
    c.generation = in.generation;
    c.revision = s.revision;
    c.hostNanos = in.hostNanos;
    c.cycleOffset = in.cycleOffset;
    c.port = *slot.port;
    c.value = f;
    c.slewMs = slot.slewMs;
    out.slotOf[size_t(out.count)] = i;
    out.commands[size_t(out.count++)] = c;
    last_[size_t(i)] = f;
    sent_[size_t(i)] = true;
  }
  return out;
}

}  // namespace rackbridge::bridge
