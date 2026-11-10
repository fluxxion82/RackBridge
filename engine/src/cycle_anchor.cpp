#include "rackbridge/cycle_anchor.h"
#include "rackbridge/live_timeline.h"

namespace rackbridge {

void CycleAnchor::onCycle(const CycleStamp& c) noexcept RB_NONBLOCKING {
  if (count_ > 0 && c.outputSample < hist_[(next_ + kHistory - 1) % kHistory].outputSample)
    count_ = 0;   // the sample timeline restarted: older stamps no longer map onto it
  hist_[next_] = c;
  next_ = (next_ + 1) % kHistory;
  if (count_ < kHistory) ++count_;
}

const CycleStamp* CycleAnchor::find(uint64_t hostNanos) const noexcept RB_NONBLOCKING {
  for (size_t i = 0; i < count_; ++i) {
    const CycleStamp& c = hist_[(next_ + kHistory - 1 - i) % kHistory];
    if (c.startNanos <= hostNanos) return &c;
  }
  return nullptr;   // no cycle yet, or older than everything remembered
}

std::optional<int64_t> CycleAnchor::sampleFor(uint64_t hostNanos) const noexcept RB_NONBLOCKING {
  const CycleStamp* c = find(hostNanos);
  if (!c) return std::nullopt;
  return c->outputSample;
}

bool CycleAnchor::hostRenderedBeforeUs(uint64_t hostNanos) const noexcept RB_NONBLOCKING {
  const CycleStamp* c = find(hostNanos);
  return c != nullptr && hostNanos < c->entryNanos;
}

std::optional<int64_t> CycleAnchor::sampleAtHost(uint64_t hostNanos) const noexcept RB_NONBLOCKING {
  if (count_ == 0) return std::nullopt;
  const CycleStamp& c = hist_[(next_ + kHistory - 1) % kHistory];
  if (c.outputHostNanos == 0) return std::nullopt;
  int64_t s = 0;
  if (!hostToDeviceSample(c.outputSample, c.outputHostNanos, c.rate, c.rateScalar, hostNanos, s)) return std::nullopt;
  return s;
}

void CycleAnchor::reset() noexcept RB_NONBLOCKING { count_ = 0; next_ = 0; }

}  // namespace rackbridge
