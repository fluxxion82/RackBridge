#pragma once
// The plug-in's per-block producer logic (the render-ring half of ProcessBlock), host-independent so it can be
// unit-tested. It owns the cycle offset and the record of the ClockConfig last sent, nothing else: the caller reads
// the host (parameters, transport, the bridge's epoch, hostNanosNow()), calls process() once per block, pushes the
// returned commands in order on its render ring and reports a successful ClockConfig push with configSent().
// No callbacks, no allocation, no locks: every method is noexcept RB_NONBLOCKING and verified with
// -Werror=function-effects (bridge/CMakeLists.txt).
//
// Thread: one instance belongs to one plug-in instance's render thread (ProcessBlock); nothing here is shared.
//
// The cycle offset. Live renders one device buffer per IO cycle, split into sub-blocks only at a loop point or an
// automation boundary; cycleOffset is a block's first frame within its IO cycle, so the bridge maps
// hostNanos + cycleOffset onto the device timeline. The cycle length:
//     hostBlock   = hostBlockSize > 0 ? hostBlockSize : nFrames
//     cycleFrames = bufferFrames > 0 ? min(hostBlock, bufferFrames) : hostBlock
// hostBlockSize is the host's maximum block (VST3 maxSamplesPerBlock, AU MaxFramesPerSlice), which may exceed the
// device buffer, and a host need not call setupProcessing when its buffer shrinks; bufferFrames is the bridge's
// epoch, which a buffer-size change republishes a few cycles late. min() is right when the maximum exceeds the
// buffer and for both directions of a buffer-size change even while the epoch lags, and is the host block size in
// Live's matching case. A block of at least cycleFrames, or one that would overrun the cycle, starts a new cycle
// (offset 0, which re-locks the offset after any confusion); otherwise it gets the accumulated offset, and the
// offset advances by nFrames, wrapping to 0 when the cycle is full. Generation-0 blocks (device not running) push
// nothing but still advance the offset, so the second half of a loop-split cycle is stamped correctly when the
// device starts between the halves. Offline blocks push nothing and zero the offset; a reset zeroes it too.
// Out of M1 scope: a host block smaller than the device buffer (two host blocks per IO cycle) stamps both with
// offset 0: the clock is correct to within one host block, not sample-exact.
#include <cstdint>
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/command.h"

namespace rackbridge::bridge {

// Everything one block needs, read by the caller.
struct BlockInput {
  uint32_t instanceId{0};      // 0 (no slot) pushes nothing
  uint32_t generation{0};      // generation and bufferFrames come from ONE epoch() load
  uint32_t bufferFrames{0};    // the device buffer per the epoch; 0 while not running
  int hostBlockSize{0};        // GetBlockSize(): the host's maximum block, 0 when unknown
  int nFrames{0};              // this block's length
  bool offline{false};         // GetRenderingOffline()
  bool resetPending{false};    // OnReset/OnActivate(true) since the last block: re-send ClockConfig, offset to 0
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

  // The cycle length for a block (see the header comment); >= 1 when nFrames >= 1.
  static int cycleFrames(int hostBlockSize, int nFrames, uint32_t bufferFrames) noexcept RB_NONBLOCKING;
  int nextOffset() const noexcept RB_NONBLOCKING { return offset_; }

private:
  int offset_{0};
  uint32_t sentGeneration_{kNoGeneration};
  ClockRate sentRate_{ClockRate::Ppqn24};
  double sentPulseWidthMs_{-1.0};
};

}  // namespace rackbridge::bridge
