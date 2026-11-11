#pragma once
// M7 phase D (design §8.3): Live's timeline for an engine that runs on another device than Live's. Pure, no
// allocation, no locks: every function and FrameLock's methods are noexcept RB_NONBLOCKING (the render thread calls
// FrameLock once per block, the io thread hostToDeviceSample once per command).
//
// The pieces:
//  - LiveCycle: the newest IO cycle of Live's device as its publisher (the timing tap, bridge/timing_tap.h) recorded
//    it. Only that newest record is shared between threads (a seqlock in the bridge).
//  - FrameLock (render thread, one per instance): a block's Live sample, S = R + offset, where R counts the frames the
//    instance rendered in real time. Live renders exactly its device's frames in real time, so offset is constant
//    until a discontinuity. Cycle ownership is never guessed from wall clock: when a record K is followed by a newer
//    record K', the blocks whose host time h lies in [K.start, K'.start) are K's (Live renders a cycle's blocks
//    inside that cycle's IOProc call, after the HAL's "now" for it and before the next cycle can start). They must
//    add up to K'.outputSample − K.outputSample frames (one cycle's frames when no record was missed), and the
//    first of them gives offset = K.outputSample − R_first. The first such confirmation locks; every later one
//    re-checks the offset. A window whose blocks do not add up (a dropout, a cycle Live did not call us in, an
//    offline stretch) or whose offset differs unlocks until the next good window re-locks. A record of another
//    generation, rate or buffer size, or one going backwards (a rewind), unlocks and starts over from it. A record
//    whose start is more than kStaleCycles cycles plus kStaleAllowanceNanos older than the block unlocks (the publisher
//    stopped). Task 15c: while already unlocked, a block stale against the record that closes a window does not confirm
//    it (the record is adopted; one long stall is one loss, never a relock that holds no block and a second loss);
//    while locked the window is confirmed first, so a Dropout or Mismatch is reported as such. While
//    unlocked the caller suspends the instance (design §8.3, "loss and recovery").
//  - liveSampleToHost / hostToDeviceSample: the two conversions through host time (exact for one clock; drift
//    between the two devices never accumulates because each block maps through the newest cycles of both).
#include <array>
#include <cstdint>
#include "rackbridge/command.h"
#include "rackbridge/nonblocking.h"

namespace rackbridge {

// One IO cycle of a device, as its IOProc saw it.
struct LiveCycle {
  uint32_t generation{0};       // the publisher's timeline generation; 0 = nothing published (stopped, failed)
  uint64_t startNanos{0};       // inNow.mHostTime in nanoseconds: the HAL's "now" for the cycle
  int64_t outputSample{0};      // inOutputTime.mSampleTime: the device sample at which the cycle's first frame plays
  uint64_t outputHostNanos{0};  // inOutputTime.mHostTime in nanoseconds
  uint32_t frames{0};           // the cycle's frames
  double rate{0.0};             // the device's nominal rate
  double rateScalar{1.0};       // inOutputTime.mRateScalar (actual host ticks per frame / nominal); invalid reads as 1
  uint32_t breaks{0};           // M7 Task 12a: the publisher's cumulative counts (diagnostics for the status and Gate D;
  uint32_t gaps{0};             // FrameLock reads neither): observed sample-time breaks of the device, and cycles whose
                                // timestamps the HAL did not deliver (a gap is never a break: its samples are unknown)
};

// Nanoseconds one device frame lasts: 1e9 x scalar / rate (a scalar that is not finite and positive counts as 1);
// 0 for a rate that is not finite and positive.
double nanosPerFrame(double rate, double rateScalar) noexcept RB_NONBLOCKING;

// The host time at which Live sample `sample` plays, from record c: c.outputHostNanos + (sample − c.outputSample) x
// nanosPerFrame(c). Rounded to the nearest nanosecond; saturates at 0 and UINT64_MAX; c.outputHostNanos for a record
// whose rate is unusable.
uint64_t liveSampleToHost(const LiveCycle& c, int64_t sample) noexcept RB_NONBLOCKING;

// The device sample that plays at `hostNanos`, from the device's own newest cycle (its output sample, the host time of
// that sample, its rate and rate scalar): sample + round((hostNanos − host) / nanosPerFrame), signed. False (out
// untouched) when the rate is unusable or the result would leave ±2^53 (the renderer's range for a due sample).
bool hostToDeviceSample(int64_t sample, uint64_t sampleHostNanos, double rate, double rateScalar, uint64_t hostNanos,
                        int64_t& out) noexcept RB_NONBLOCKING;

class FrameLock {
public:
  static constexpr int kHistory = 64;      // blocks remembered (render-thread private)
  static constexpr int kStaleCycles = 4;   // a newest record older than this many of its cycles ...
  // ... plus this is stale (M7 Task 12a): a late anchor period's onset delays the next record by up to its size, so at
  // small buffers four cycles alone would read a late period as a stopped publisher. The same value as Task 13 Step 3d's
  // kLateAnchorAllowanceNanos (alignment.h), the largest late anchor allowed for.
  static constexpr int64_t kStaleAllowanceNanos = 2'500'000;

  struct Result {
    bool locked{false};
    int64_t liveSample{0};   // when locked: the Live sample at which this block's first frame plays
    // When locked: the newest record the lock accepted (this block's read, or the last good one when the read failed).
    // The caller converts with it (stampAtHost), never with a record of its own read, which may be empty.
    LiveCycle cycle{};
  };
  enum class Unlock : uint8_t { None = 0, NoRecord, NewTimeline, Rewind, Stale, Dropout, Mismatch };

  // One call per real-time block, render thread, in rendering order: `hostNanos` the block's host time (the one
  // hostNanosNow() of the block), `frames` its length (> 0), `newest` the newest record read this block (nullptr when
  // the read failed: nothing new is learnt, but staleness is still judged from the last record). Offline blocks are
  // never passed (they are not real time); the caller calls reset() after one. The block joins the history before
  // `newest` is judged (review round 1): a record published between the caller's host-time read and its anchor read
  // starts after this block, and the window it closes must still count this block.
  Result onBlock(uint64_t hostNanos, int frames, const LiveCycle* newest) noexcept RB_NONBLOCKING;
  // Forget the history, the record and the lock (an offline render, the plug-in's reset). R restarts at 0.
  void reset() noexcept RB_NONBLOCKING;

  bool locked() const noexcept RB_NONBLOCKING { return locked_; }
  int64_t offset() const noexcept RB_NONBLOCKING { return offset_; }
  uint32_t locks() const noexcept RB_NONBLOCKING { return locks_; }         // times it locked (1 after a clean start)
  // Review round 2: times a held lock was lost (cumulative, like locks(); reset() keeps both): a loss and a relock between
  // two snapshots still shows as an increment.
  uint32_t losses() const noexcept RB_NONBLOCKING { return losses_; }
  Unlock lastUnlock() const noexcept RB_NONBLOCKING { return lastUnlock_; } // why it last lost (or never got) the lock
  // M7 Task 15a (v8, review F10, Decision 33; Codex items 85, 92, 94): the most real-time blocks a single Live cycle held,
  // counted per cycle (never averaged) in every good window by an anchor-independent identity: a block's Live sample
  // S = R + the window's offset, its cycle cycleStart = K.outputSample + floorDiv(S - K.outputSample, K.frames) x
  // K.frames. The last cycle's identity and count carry into the next window (a cycle is counted once); they are forgotten
  // at every unlock (no record, new timeline, rewind, stale, dropout, mismatch) and at reset(). Cumulative like locks()
  // (reset() keeps it). Gate D reads it: more than 2 in real Live means the budget's factor 2 is too small.
  uint32_t maxBlocksPerCycle() const noexcept RB_NONBLOCKING { return maxBlocksPerCycle_; }

private:
  struct Block {
    uint64_t h;
    int64_t r;
    int frames;
  };
  void unlock(Unlock why) noexcept RB_NONBLOCKING;
  void confirm(const LiveCycle& next) noexcept RB_NONBLOCKING;   // the window [prev_.startNanos, next.startNanos)
  void countCycles(uint64_t endNanos, int64_t off) noexcept RB_NONBLOCKING;   // Task 15a: a good window's blocks per cycle
  bool stale(uint64_t hostNanos) const noexcept RB_NONBLOCKING;   // against prev_
  // Task 15c: `hostNanos` past record c's stale limit (kStaleCycles of its cycles plus kStaleAllowanceNanos after its start).
  static bool staleAgainst(const LiveCycle& c, uint64_t hostNanos) noexcept RB_NONBLOCKING;

  std::array<Block, kHistory> hist_{};
  int head_{0};                    // index of the oldest block
  int count_{0};
  bool lostAny_{false};            // a block was dropped from a full history ...
  uint64_t lostNewestH_{0};        // ... the newest such block's host time
  int64_t r_{0};                   // real-time frames rendered so far
  LiveCycle prev_{};
  bool havePrev_{false};
  bool locked_{false};
  int64_t offset_{0};
  uint32_t locks_{0};
  uint32_t losses_{0};
  Unlock lastUnlock_{Unlock::NoRecord};
  // Task 15a: maxBlocksPerCycle()'s carried cycle (lastCycleStart_ is valid while haveCycle_).
  bool haveCycle_{false};
  int64_t lastCycleStart_{0};
  uint32_t lastCycleBlocks_{0};
  uint32_t maxBlocksPerCycle_{0};
};

const char* frameLockUnlockName(FrameLock::Unlock u) noexcept;   // "none", "no record", "new timeline", ...

// The render thread's stamp for a foreign engine (design §8.3): a timed command (hostNanos != 0) at frame cycleOffset of
// a block whose first frame plays at Live sample blockLiveSample becomes DueHost at liveSampleToHost(live,
// blockLiveSample + cycleOffset) + deltaNanos (saturating; never 0), cycleOffset 0. An untimed command (hostNanos 0:
// Silence, a device-sample stamp) is left alone.
void stampAtHost(Command& c, const LiveCycle& live, int64_t blockLiveSample, int64_t deltaNanos) noexcept RB_NONBLOCKING;

}  // namespace rackbridge
