#include "rackbridge/cycle_anchor.h"

namespace rackbridge {

void CycleAnchor::onCycle(const CycleStamp& c) {
  newest_ = (newest_ + 1) % kHistory;
  hist_[newest_] = c;
  if (count_ < kHistory) ++count_;
}

const CycleStamp* CycleAnchor::find(uint64_t hostNanos) const {
  for (int i = 0; i < count_; ++i) {
    const CycleStamp& c = hist_[(newest_ - i + kHistory) % kHistory];
    if (c.startNanos <= hostNanos) return &c;
  }
  return nullptr;   // no cycle yet, or older than everything remembered
}

std::optional<int64_t> CycleAnchor::sampleFor(uint64_t hostNanos) const {
  const CycleStamp* c = find(hostNanos);
  if (!c) return std::nullopt;
  return c->outputSample;
}

bool CycleAnchor::hostRenderedBeforeUs(uint64_t hostNanos) const {
  const CycleStamp* c = find(hostNanos);
  return c != nullptr && hostNanos < c->entryNanos;
}

void CycleAnchor::reset() { count_ = 0; newest_ = -1; }

}  // namespace rackbridge
