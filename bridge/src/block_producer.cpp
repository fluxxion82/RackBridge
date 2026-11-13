#include "rackbridge/bridge/block_producer.h"
#include <climits>

namespace rackbridge::bridge {

int BlockProducer::capFrames(int hostBlockSize, int nFrames, uint32_t deviceMaxFrames) noexcept RB_NONBLOCKING {
  const int hostBlock = hostBlockSize > 0 ? hostBlockSize : nFrames;
  const int device = deviceMaxFrames == 0 ? kFallbackMaxFrames
                     : deviceMaxFrames > uint32_t(INT_MAX) ? INT_MAX : int(deviceMaxFrames);
  return hostBlock > device ? hostBlock : device;
}

BlockOutput BlockProducer::process(const BlockInput& in) noexcept RB_NONBLOCKING {
  BlockOutput out;
  if (in.resetPending) {   // block size, sample rate or activation changed: re-send the config, forget the cycle
    sentGeneration_ = kNoGeneration;
    offset_ = 0;
    haveCycle_ = false;
  }
  if (in.nFrames <= 0) return out;
  if (in.offline) {        // an export never touches the rack (the caller suspends the instance)
    offset_ = 0;
    haveCycle_ = false;
    return out;
  }

  // The IO cycle's identity changes exactly once per cycle (our IOProc publishes it once, at its entry, and runs
  // before or after Live's render call in the same cycle): a new identity is a new cycle. A failed read keeps the
  // stored identity and counts as the same cycle. A successful read of an invalid snapshot (stopped, not cycled
  // yet) is no cycle at all: stamp 0 and forget the identity and the count.
  if (in.foreign) {   // M7: the caller places the block on Live's timeline (FrameLock); no cycle identity here
    offset_ = 0;
    haveCycle_ = false;
  } else if (in.cycleReadOk && !in.cycleValid) {
    offset_ = 0;
    haveCycle_ = false;
  } else if (in.cycleReadOk) {
    const bool sameCycle = haveCycle_ && in.cycleGeneration == cycleGeneration_ && in.cycleSample == cycleSample_;
    if (!sameCycle) {
      offset_ = 0;
      haveCycle_ = true;
      cycleGeneration_ = in.cycleGeneration;
      cycleSample_ = in.cycleSample;
    }
  }
  // Overflow guard: no cycle is longer than the device's maximum buffer (nor a block than the host's maximum), so an
  // offset that would end past the cap cannot be this cycle's. A bound that cannot lag: it never splits a cycle.
  const int cap = capFrames(in.hostBlockSize, in.nFrames, in.deviceMaxFrames);
  if (in.foreign || in.nFrames >= cap || int64_t(offset_) + in.nFrames > int64_t(cap)) offset_ = 0;
  out.cycleOffset = offset_;

  if (in.generation != 0 && in.instanceId != 0) {   // generation 0: the io thread would drop anything we push
    if (in.generation != sentGeneration_ || in.rate != sentRate_ || in.pulseWidthMs != sentPulseWidthMs_) {
      Command& c = out.commands[out.count];
      c.type = CommandType::ClockConfig;
      c.instanceId = in.instanceId;
      c.generation = in.generation;
      c.hostNanos = in.hostNanos;
      c.cycleOffset = offset_;
      c.rate = in.rate;
      c.pulseWidthMs = in.pulseWidthMs;
      out.configIndex = out.count++;
    }
    Command& t = out.commands[out.count++];
    t.type = CommandType::Transport;
    t.instanceId = in.instanceId;
    t.generation = in.generation;
    t.hostNanos = in.hostNanos;
    t.cycleOffset = offset_;
    t.ppq = in.ppq;
    t.tempo = in.tempo;
    t.running = (in.playing && in.active) ? 1 : 0;
    if (in.playing && !in.active) t.flags = kTransportHold;   // M5: a deactivation's stop, Live plays on: the generators keep their hold
  }

  // Generation-0 blocks advance too: an epoch opening between two halves of a cycle keeps the second right. No
  // wrap: the next block's identity (or the guard) decides where the next cycle starts. offset_ <= max(cap, nFrames).
  offset_ = in.foreign ? 0 : offset_ + in.nFrames;
  return out;
}

void BlockProducer::configSent(const Command& config) noexcept RB_NONBLOCKING {
  sentGeneration_ = config.generation;
  sentRate_ = config.rate;
  sentPulseWidthMs_ = config.pulseWidthMs;
}

}  // namespace rackbridge::bridge
