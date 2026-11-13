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
//  - A failed read (cycleReadOk false: the seqlock read gave up while a write was in flight) counts as "same
//    cycle" and keeps the stored identity; the guard bounds the damage.
//  - An invalid snapshot (cycleReadOk && !cycleValid: device stopped, no IOProc cycle yet since the start, or the
//    snapshot invalidated at a stop) is "no cycle": the block is stamped 0 and the stored identity and the count
//    are cleared, so nothing builds up while the device is stopped. Generation-0 blocks before our first IOProc
//    cycle, and a block that sees a new generation before our first publish (after-host order), are stamped 0.
//  - Overflow guard: approximate fault recovery, nothing more. It catches a count that has run on because the
//    identity did not change when it should have (an IOProc call that published nothing: invalid timestamps, a
//    stalled or missed cycle) or could not be read (a streak of failed reads). It must never override a split the
//    identity proves (blocks with equal identities belong to one cycle), so its bound is one no cycle can exceed:
//      cap = max(hostBlock, deviceMax), hostBlock = hostBlockSize > 0 ? hostBlockSize : nFrames,
//      deviceMax = deviceMaxFrames > 0 ? deviceMaxFrames : kFallbackMaxFrames.
//    deviceMaxFrames is the device's maximum buffer size (kAudioDevicePropertyBufferFrameSizeRange, read by the
//    client at start and carried in the same cycleStamp() read as the identity): the device buffer never exceeds
//    it, so, unlike the epoch's bufferFrames (republished a few cycles after a buffer-size change), it cannot lag
//    the device. A block with nFrames >= cap, or one that would end past cap, cannot continue the counted cycle: it
//    is stamped 0 and the count restarts from it. Neither size ever moves an offset inside the bound.
//  - Generation-0 blocks (epoch not open) push nothing but follow the same rules (a valid identity is tracked and
//    the offset advances), so the second half of a loop-split cycle is stamped correctly when the epoch opens
//    between the halves (our IOProc already publishes then). Offline
//    blocks push nothing; they and a reset (resetPending) clear the stored identity and the offset, so the next
//    real-time block starts at 0 whatever it reads.
// This also makes a host block smaller than the device buffer exact (256-frame blocks inside 512-frame cycles get
// 0, 256).
// M7 phase D (design §8.3, "block identity"): for an engine on another device than Live's (foreign), the cycle identity
// is not Live's: offsets come from Live's sample S (FrameLock), not from the cycle. The producer then stamps every
// command with cycleOffset 0 and forgets the identity; the caller converts each command with stampAtHost()
// (live_timeline.h) before it pushes it.
#include <cstdint>
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/command.h"

namespace rackbridge::bridge {

// Everything one block needs, read by the caller.
struct BlockInput {
  uint32_t instanceId{0};      // 0 (no slot) pushes nothing
  uint32_t generation{0};      // from ONE epoch() load per block
  int hostBlockSize{0};        // GetBlockSize(): the host's maximum block, 0 when unknown. For the overflow guard only
  // The IO cycle's identity and the device maximum: ONE Bridge::cycleStamp() read per block, right after the epoch() load.
  bool cycleReadOk{false};     // false: the seqlock read gave up (counts as "same cycle")
  bool cycleValid{false};      // read ok but false: no valid snapshot ("no cycle": stamp 0, identity and count cleared)
  uint32_t cycleGeneration{0};
  int64_t cycleSample{0};
  uint32_t deviceMaxFrames{0}; // the device's maximum buffer size, 0 when unknown (kFallbackMaxFrames). For the guard only
  int nFrames{0};              // this block's length
  bool offline{false};         // GetRenderingOffline()
  bool resetPending{false};    // OnReset/OnActivate(true) since the last block: re-send ClockConfig, offset and identity cleared
  bool playing{false};         // the host's transport runs
  bool active{true};           // the host has the plug-in activated (a deactivated plug-in sends a stopped Transport,
                               // M5: marked kTransportHold while Live plays)
  double ppq{0.0};
  double tempo{120.0};
  ClockRate rate{ClockRate::Ppqn24};
  double pulseWidthMs{5.0};
  uint64_t hostNanos{0};       // one hostNanosNow() per block, carried into every command of the block
  bool foreign{false};         // M7: the engine is not on Live's device (Bridge::timeline()): offsets are the caller's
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
  // The guard's device bound when the device maximum is unknown (deviceMaxFrames == 0): larger than any CoreAudio
  // buffer size this bridge supports (the --probe-buffer-size CLI refuses larger).
  static constexpr int kFallbackMaxFrames = 16384;

  // One call per block, nFrames > 0. The ClockConfig (when the generation, rate or pulse width differs from the
  // last one sent) and the Transport (every block that is not offline) are stamped with instanceId, generation,
  // hostNanos and the cycle offset (the io core anchors the Transport; it applies a ClockConfig when it drains it,
  // io_core.h). Nothing while the generation or the instance id is 0, or offline.
  BlockOutput process(const BlockInput& in) noexcept RB_NONBLOCKING;
  // The caller pushed `config` (BlockOutput::commands[configIndex]) successfully: it counts as sent for its
  // generation, rate and pulse width. Not called after a failed push, so the next block sends it again.
  // Once sent it is never re-sent for the same values, so the render ring's ClockConfig is authoritative and a
  // ClockPorts (the claim, built on the main thread from the parameters it read then) only bootstraps: the io core
  // replaces a ClockPorts' rate and pulse width with the latest ClockConfig drained from this instance's render
  // ring, whichever ring the io thread drained first (io_core.h). Without that, a claim drained after a newer
  // ClockConfig would restore stale values for good.
  void configSent(const Command& config) noexcept RB_NONBLOCKING;

  // The overflow guard's bound (see the header comment): max(hostBlock, deviceMaxFrames or kFallbackMaxFrames).
  static int capFrames(int hostBlockSize, int nFrames, uint32_t deviceMaxFrames) noexcept RB_NONBLOCKING;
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
