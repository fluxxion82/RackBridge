#pragma once
// Phase D fixes B, tests only: the io core's drain probe (IoCore::drainProbe_), called on the io thread at the render
// drain's race point: after a ring was inspected, before anything is taken from it.
#include "rackbridge/bridge/io_core.h"

namespace rackbridge::bridge {
struct IoCoreTestAccess {
  static void setDrainProbe(IoCore& io, void (*probe)(void*), void* ctx) {
    io.drainProbe_ = probe;
    io.drainProbeCtx_ = ctx;
  }
};
}  // namespace rackbridge::bridge
