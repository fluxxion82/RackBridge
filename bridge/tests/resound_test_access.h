#pragma once
// Tests only: the re-sound after a timeline hold is switched off in production (kResoundAtLift,
// voice_producer.h); the tests turn it on for the producer they drive, so its code keeps running.
#include "rackbridge/bridge/block_assembler.h"
#include "rackbridge/bridge/voice_producer.h"

namespace rackbridge::bridge {
struct VoiceProducerTestAccess {
  static void setResound(VoiceProducer& p, bool on) { p.resoundAtLift_ = on; }
};
struct BlockAssemblerTestAccess {
  static void setResound(BlockAssembler& a, bool on) { VoiceProducerTestAccess::setResound(a.voice_, on); }
};
}  // namespace rackbridge::bridge
