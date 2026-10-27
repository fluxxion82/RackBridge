#include "rackbridge/bridge/block_producer.h"

namespace rackbridge::bridge {

int BlockProducer::cycleFrames(int hostBlockSize, int nFrames, uint32_t bufferFrames) noexcept RB_NONBLOCKING {
  const int hostBlock = hostBlockSize > 0 ? hostBlockSize : nFrames;
  // VST3 maxSamplesPerBlock may exceed the device buffer, and a host need not call setupProcessing when its buffer
  // shrinks: the smaller of the two is the IO cycle in both cases, and either buffer-size direction stays right
  // while the epoch lags; in Live's matching case both are equal.
  if (bufferFrames > 0 && hostBlock > 0 && bufferFrames < uint32_t(hostBlock)) return int(bufferFrames);
  return hostBlock;
}

BlockOutput BlockProducer::process(const BlockInput& in) noexcept RB_NONBLOCKING {
  BlockOutput out;
  if (in.resetPending) {   // block size, sample rate or activation changed: re-send the config, re-lock the offset
    sentGeneration_ = kNoGeneration;
    offset_ = 0;
  }
  if (in.nFrames <= 0) return out;
  if (in.offline) {        // an export never touches the rack (the caller suspends the instance)
    offset_ = 0;
    return out;
  }

  const int cycle = cycleFrames(in.hostBlockSize, in.nFrames, in.bufferFrames);
  if (in.nFrames >= cycle || offset_ + in.nFrames > cycle) offset_ = 0;   // a whole cycle, or a new one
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
  }

  offset_ += in.nFrames;   // generation-0 blocks advance too: a device start between two halves keeps the second right
  if (offset_ >= cycle) offset_ = 0;
  return out;
}

void BlockProducer::configSent(const Command& config) noexcept RB_NONBLOCKING {
  sentGeneration_ = config.generation;
  sentRate_ = config.rate;
  sentPulseWidthMs_ = config.pulseWidthMs;
}

}  // namespace rackbridge::bridge
