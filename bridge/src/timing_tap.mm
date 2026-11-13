#include "rackbridge/bridge/timing_tap.h"
#include "rackbridge/bridge/timing.h"

namespace rackbridge::bridge {

bool TimingTap::start(AudioDeviceID dev, std::string& error) {
  stop();
  if (++nextGeneration_ == 0) nextGeneration_ = 1;
  generation_.store(nextGeneration_, std::memory_order_relaxed);
  client_.onStateChange = [this](ClientState st) {
    if (st != ClientState::Running) lock_.invalidate();   // the client's teardown ran: no IOProc writes any more
    if (onStateChange) onStateChange(st);
  };
  const uint32_t gen = nextGeneration_;
  const bool ok = client_.start(dev, [this, gen](const CycleInfo& c, const InputBlock&, float* const*, int) {
    publisher_.publish(c, gen);   // M7 v9: filtered stamps, from the filter's ready on (live_anchor.h)
    publisher_.returned(hostNanosNow());   // M7 Task 12a: the next cycle's start is compared with it (earlyStarts)
  }, error);
  if (!ok) {
    client_.stop();
    lock_.invalidate();
  }
  return ok;
}

void TimingTap::stop() {
  client_.stop();      // after this no IOProc of ours runs: main holds the writer role
  lock_.invalidate();
}

}  // namespace rackbridge::bridge
