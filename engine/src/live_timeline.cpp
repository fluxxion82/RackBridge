#include "rackbridge/live_timeline.h"
#include <cmath>
#include <cstdint>

namespace rackbridge {

namespace {
constexpr double kMaxDue = 9007199254740992.0;   // 2^53: the renderer's range for a due sample

int64_t floorDiv(int64_t a, int64_t b) noexcept RB_NONBLOCKING {   // b > 0
  const int64_t q = a / b;
  return (a % b != 0 && a < 0) ? q - 1 : q;
}
}  // namespace

double nanosPerFrame(double rate, double rateScalar) noexcept RB_NONBLOCKING {
  if (!(std::isfinite(rate) && rate > 0.0)) return 0.0;
  const double s = std::isfinite(rateScalar) && rateScalar > 0.0 ? rateScalar : 1.0;
  return 1e9 * s / rate;
}

uint64_t liveSampleToHost(const LiveCycle& c, int64_t sample) noexcept RB_NONBLOCKING {
  const double npf = nanosPerFrame(c.rate, c.rateScalar);
  if (npf == 0.0) return c.outputHostNanos;
  // M7 Task 12a: the base stays an integer and only the rounded delta is added (llround of the sum was
  // undefined at or above 2^63); saturated at 0 and UINT64_MAX.
  const double d = std::round(double(sample - c.outputSample) * npf);
  const uint64_t base = c.outputHostNanos;
  if (d >= 0.0) {
    if (d >= 18446744073709549568.0 || uint64_t(d) > UINT64_MAX - base) return UINT64_MAX;   // the largest double below 2^64
    return base + uint64_t(d);
  }
  if (-d >= 18446744073709549568.0 || uint64_t(-d) >= base) return 0;
  return base - uint64_t(-d);
}

bool hostToDeviceSample(int64_t sample, uint64_t sampleHostNanos, double rate, double rateScalar, uint64_t hostNanos,
                        int64_t& out) noexcept RB_NONBLOCKING {
  const double npf = nanosPerFrame(rate, rateScalar);
  if (npf == 0.0) return false;
  // Signed difference without overflow: both are below 2^64, the double carries the magnitude.
  const double dNanos = hostNanos >= sampleHostNanos ? double(hostNanos - sampleHostNanos) : -double(sampleHostNanos - hostNanos);
  const double s = double(sample) + std::round(dNanos / npf);
  if (!(std::fabs(s) < kMaxDue)) return false;
  out = int64_t(s);
  return true;
}

void FrameLock::reset() noexcept RB_NONBLOCKING {
  head_ = 0;
  count_ = 0;
  lostAny_ = false;
  lostNewestH_ = 0;
  r_ = 0;
  prev_ = LiveCycle{};
  havePrev_ = false;
  locked_ = false;
  offset_ = 0;
  lastUnlock_ = Unlock::NoRecord;
  haveCycle_ = false;   // maxBlocksPerCycle_ is cumulative: kept
  lastCycleBlocks_ = 0;
}

void FrameLock::unlock(Unlock why) noexcept RB_NONBLOCKING {
  haveCycle_ = false;   // Task 15a: a cycle is never continued across a loss of any kind (Codex item 94: no record too)
  lastCycleBlocks_ = 0;
  if (locked_) ++losses_;
  if (locked_ || lastUnlock_ == Unlock::None) lastUnlock_ = why;
  locked_ = false;
}

bool FrameLock::staleAgainst(const LiveCycle& c, uint64_t hostNanos) noexcept RB_NONBLOCKING {
  const double cycle = double(c.frames) * nanosPerFrame(c.rate, c.rateScalar);
  return hostNanos > c.startNanos && double(hostNanos - c.startNanos) > double(kStaleCycles) * cycle + double(kStaleAllowanceNanos);
}

bool FrameLock::stale(uint64_t hostNanos) const noexcept RB_NONBLOCKING { return staleAgainst(prev_, hostNanos); }

void FrameLock::confirm(const LiveCycle& next) noexcept RB_NONBLOCKING {
  // A full history dropped a block of this window: it cannot be judged (nothing changes; the next window decides).
  if (lostAny_ && lostNewestH_ >= prev_.startNanos) return;
  const int64_t span = next.outputSample - prev_.outputSample;
  int64_t sum = 0;
  int64_t firstR = 0;
  bool any = false;
  for (int i = 0; i < count_; ++i) {
    const Block& b = hist_[size_t((head_ + i) % kHistory)];
    if (b.h < prev_.startNanos || b.h >= next.startNanos) continue;
    if (!any) firstR = b.r;
    any = true;
    sum += b.frames;
  }
  if (!any) return;   // Live did not call us in this window: no evidence either way (a gap shows in the next window)
  if (sum != span) { unlock(Unlock::Dropout); return; }
  const int64_t off = prev_.outputSample - firstR;
  if (!locked_) {
    locked_ = true;
    offset_ = off;
    lastUnlock_ = Unlock::None;
    ++locks_;
  } else if (off != offset_) {
    unlock(Unlock::Mismatch);   // re-locked by the next good window
  }
  countCycles(next.startNanos, off);
}

void FrameLock::countCycles(uint64_t endNanos, int64_t off) noexcept RB_NONBLOCKING {
  // Task 15a: a good window's blocks start at prev_.outputSample and add up to its span, so they cover whole cycles. Each
  // block start's Live sample S = r + off (the window's own offset) names its cycle by the absolute Live sample at which
  // that cycle begins: the same identity whichever record the window starts from. Block starts per cycle, in order, the
  // last cycle's carried over from the previous window (cleared by unlock()).
  const int64_t frames = int64_t(prev_.frames);
  if (frames <= 0) return;
  for (int i = 0; i < count_; ++i) {
    const Block& b = hist_[size_t((head_ + i) % kHistory)];
    if (b.h < prev_.startNanos || b.h >= endNanos) continue;
    const int64_t s = b.r + off;
    const int64_t cycleStart = prev_.outputSample + floorDiv(s - prev_.outputSample, frames) * frames;
    if (haveCycle_ && cycleStart == lastCycleStart_) {
      ++lastCycleBlocks_;
    } else {
      haveCycle_ = true;
      lastCycleStart_ = cycleStart;
      lastCycleBlocks_ = 1;
    }
    if (lastCycleBlocks_ > maxBlocksPerCycle_) maxBlocksPerCycle_ = lastCycleBlocks_;
  }
}

FrameLock::Result FrameLock::onBlock(uint64_t hostNanos, int frames, const LiveCycle* newest) noexcept RB_NONBLOCKING {
  // Remember this block first (review round 1): a record published after `hostNanos` was taken (between the caller's
  // host-time read and its anchor read) starts after this block, and the window it closes is this block's own; judging
  // that window without the block would read a false dropout. A block at or after a record's start is simply not in the
  // window that record closes (confirm() filters by host time).
  if (count_ == kHistory) {
    lostAny_ = true;
    lostNewestH_ = hist_[size_t(head_)].h;
    head_ = (head_ + 1) % kHistory;
    --count_;
  }
  hist_[size_t((head_ + count_) % kHistory)] = Block{hostNanos, r_, frames};
  ++count_;
  if (newest && (newest->generation == 0 || newest->frames == 0 || nanosPerFrame(newest->rate, 1.0) == 0.0)) {
    unlock(Unlock::NoRecord);   // the publisher stopped or failed
    havePrev_ = false;
  } else if (newest) {
    const LiveCycle& c = *newest;
    if (!havePrev_ || c.generation != prev_.generation || c.frames != prev_.frames || c.rate != prev_.rate) {
      unlock(havePrev_ ? Unlock::NewTimeline : Unlock::NoRecord);
      prev_ = c;
      havePrev_ = true;
    } else if (c.startNanos != prev_.startNanos || c.outputSample != prev_.outputSample) {
      if (c.startNanos < prev_.startNanos || c.outputSample <= prev_.outputSample) {
        unlock(Unlock::Rewind);
      } else if (!locked_ && staleAgainst(c, hostNanos)) {
        // Task 15c (S12-A; Codex round 1 on v9.14): only while already unlocked, a block stale against the record that
        // closes the window does not confirm it: the record is adopted and the stale check below leaves the lock lost
        // (no relock that holds no block, no second loss for one stall). While locked, confirm() runs first as before,
        // so its diagnostics stand (a Dropout, a Mismatch), and the stale check applies only if the lock survived.
      } else {
        confirm(c);
      }
      prev_ = c;
    }
  }
  if (!havePrev_) unlock(Unlock::NoRecord);
  else if (stale(hostNanos)) unlock(Unlock::Stale);

  // Blocks older than the newest record's start can never fall in a later window: drop them.
  while (havePrev_ && count_ > 1 && hist_[size_t(head_)].h < prev_.startNanos) {
    head_ = (head_ + 1) % kHistory;
    --count_;
  }
  Result res;
  res.locked = locked_;
  res.liveSample = locked_ ? r_ + offset_ : 0;
  if (locked_) res.cycle = prev_;   // the record the lock stands on: this block's read, or the last accepted one
  r_ += frames > 0 ? frames : 0;
  return res;
}

void stampAtHost(Command& c, const LiveCycle& live, int64_t blockLiveSample, int64_t deltaNanos) noexcept RB_NONBLOCKING {
  if (c.hostNanos == 0) return;
  const uint64_t at = liveSampleToHost(live, blockLiveSample + c.cycleOffset);
  // Host times stay far below 2^63 (mach time since boot): an int64 sum, saturated, is exact.
  const int64_t base = at > uint64_t(INT64_MAX) ? INT64_MAX : int64_t(at);
  int64_t due = 0;
  if (__builtin_add_overflow(base, deltaNanos, &due)) due = deltaNanos > 0 ? INT64_MAX : 0;
  c.hostNanos = due <= 0 ? 1 : uint64_t(due);   // 0 means "untimed"
  c.cycleOffset = 0;
  c.timeBase = TimeBase::DueHost;
}

const char* frameLockUnlockName(FrameLock::Unlock u) noexcept {
  switch (u) {
    case FrameLock::Unlock::None: return "none";
    case FrameLock::Unlock::NoRecord: return "no record";
    case FrameLock::Unlock::NewTimeline: return "new timeline";
    case FrameLock::Unlock::Rewind: return "rewind";
    case FrameLock::Unlock::Stale: return "stale";
    case FrameLock::Unlock::Dropout: return "dropout";
    case FrameLock::Unlock::Mismatch: return "mismatch";
  }
  return "?";
}

}  // namespace rackbridge
