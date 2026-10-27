#pragma once
// The plug-in's per-block producer logic (the render-ring half of ProcessBlock), host-independent so it can be
// unit-tested. It owns the cycle offset (with the identity of the IO cycle it counts in) and the record of the
// ClockConfig last sent, nothing else: the caller reads the host (parameters, transport, the bridge's epoch, the
// bridge's cycle stamp, hostNanosNow()), calls process() once per block, pushes the returned commands in order on
// its render ring and reports a successful ClockConfig push with configSent().
// No callbacks, no allocation, no locks: every method is noexcept RB_NONBLOCKING and verified with
// -Werror=function-effects (bridge/CMakeLists.txt).
//
// Thread: one instance belongs to one plug-in instance's render thread (ProcessBlock); nothing here is shared.
//
// The cycle offset. cycleOffset is a block's first frame within its IO cycle, so the bridge maps
// hostNanos + cycleOffset onto the device timeline. Live renders one device buffer per IO cycle and splits it into
// sub-blocks at a loop point; the offset is the number of frames the earlier blocks of the same cycle rendered.
// Which blocks share a cycle is read from the IO cycle itself, never from buffer sizes (the epoch's bufferFrames is
// republished by the main thread after the HAL's buffer-size listener, so it lags the device for a few cycles, and
// the host's maximum block need not equal the device buffer):
//  - Live's plug-in call and our IOProc are two IOProcs of one device in one process. The HAL runs them one after
//    the other in the same cycle, with the same inOutputTime, in creation order (Bridge::status().renderOrder).
//    Our IOProc writes the client's timing snapshot (sampleTime, generation, ...) exactly once per cycle, at its
//    own entry. Read from Live's render call, the snapshot shows the previous cycle in after-host order and this
//    cycle in before-host order; in either order it changes exactly once per IO cycle, between two cycles' blocks.
//  - So a block whose cycle identity (cycleGeneration, cycleSample: one Bridge::cycleStamp() read) differs from
//    the previous block's is the first block of a new cycle: offset 0. A block with the same identity is a later
//    block of the same cycle: the frames accumulated since the cycle started. After stamping, the offset advances
//    by nFrames.
//  - A failed read (cycleValid false: the seqlock read gave up, or no valid snapshot: device stopped or not yet
//    cycled) counts as "same cycle" and keeps the stored identity; the guard bounds the damage.
//  - Overflow guard: cap = max(hostBlock, bufferFrames), hostBlock = hostBlockSize > 0 ? hostBlockSize : nFrames.
//    In a supported configuration a cycle's blocks never sum past cap (the host's maximum is at least every block,
//    the device buffer is the cycle), so a block with nFrames >= cap, or one that would end past cap, cannot
//    continue the counted cycle (an IOProc call that did not publish, a streak of failed reads): it is stamped 0
//    and the count restarts from it. The sizes serve this bound only; the lag of bufferFrames never moves an offset.
//  - Generation-0 blocks (device not running) push nothing but track the identity and advance the offset, so the
//    second half of a loop-split cycle is stamped correctly when the epoch opens between the halves. Offline
//    blocks push nothing; they and a reset (resetPending) clear the stored identity and the offset, so the next
//    real-time block starts at 0 whatever it reads.
// This also makes a host block smaller than the device buffer exact (256-frame blocks inside 512-frame cycles get
// 0, 256).
#include <cstdint>
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/command.h"

namespace rackbridge::bridge {

// Everything one block needs, read by the caller.
struct BlockInput {
  uint32_t instanceId{0};      // 0 (no slot) pushes nothing
  uint32_t generation{0};      // generation and bufferFrames come from ONE epoch() load
  uint32_t bufferFrames{0};    // the device buffer per the epoch; 0 while not running. For the overflow guard only
  int hostBlockSize{0};        // GetBlockSize(): the host's maximum block, 0 when unknown. For the overflow guard only
  // The IO cycle's identity: ONE Bridge::cycleStamp() read per block, taken right after the epoch() load.
  bool cycleValid{false};      // false: the read failed or there is no valid snapshot (counts as "same cycle")
  uint32_t cycleGeneration{0};
  int64_t cycleSample{0};
  int nFrames{0};              // this block's length
  bool offline{false};         // GetRenderingOffline()
  bool resetPending{false};    // OnReset/OnActivate(true) since the last block: re-send ClockConfig, offset and identity cleared
  bool playing{false};         // the host's transport runs
  bool active{true};           // the host has the plug-in activated (a deactivated plug-in sends a stopped Transport)
  double ppq{0.0};
  double tempo{120.0};
  ClockRate rate{ClockRate::Ppqn24};
  double pulseWidthMs{5.0};
  uint64_t hostNanos{0};       // one hostNanosNow() per block, carried into every command of the block
};

struct BlockOutput {
  static constexpr int kMaxCommands = 2;
  Command commands[kMaxCommands]{};   // push in this order: [ClockConfig], Transport
  int count{0};
  int configIndex{-1};                // index of the ClockConfig in commands, -1 when there is none
  int32_t cycleOffset{0};             // the offset this block was stamped with (0 for an offline block)
};

class BlockProducer {
public:
  static constexpr uint32_t kNoGeneration = 0xffffffffu;   // "no ClockConfig sent yet"

  // One call per block, nFrames > 0. The ClockConfig (when the generation, rate or pulse width differs from the
  // last one sent) and the Transport (every block that is not offline) are stamped with instanceId, generation,
  // hostNanos and the cycle offset. Nothing while the generation or the instance id is 0, or offline.
  BlockOutput process(const BlockInput& in) noexcept RB_NONBLOCKING;
  // The caller pushed `config` (BlockOutput::commands[configIndex]) successfully: it counts as sent for its
  // generation, rate and pulse width. Not called after a failed push, so the next block sends it again.
  void configSent(const Command& config) noexcept RB_NONBLOCKING;

  // The overflow guard's bound (see the header comment): max(hostBlock, bufferFrames); >= 1 when nFrames >= 1.
  static int capFrames(int hostBlockSize, int nFrames, uint32_t bufferFrames) noexcept RB_NONBLOCKING;
  int nextOffset() const noexcept RB_NONBLOCKING { return offset_; }   // frames counted in the current cycle so far
  bool hasCycle() const noexcept RB_NONBLOCKING { return haveCycle_; } // an identity is stored

private:
  int offset_{0};
  bool haveCycle_{false};
  uint32_t cycleGeneration_{0};
  int64_t cycleSample_{0};
  uint32_t sentGeneration_{kNoGeneration};
  ClockRate sentRate_{ClockRate::Ppqn24};
  double sentPulseWidthMs_{-1.0};
};

}  // namespace rackbridge::bridge
