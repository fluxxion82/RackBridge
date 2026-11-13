#pragma once
// M7 phase D (design §8.3, "Live anchor"): when Live's device is not the device RackBridge renders on, the bridge opens
// a timing tap on Live's device: an output IOProc (a CoreAudioClient whose render callback writes nothing, so its
// scratch stays zero and the HAL's sum leaves Live's audio alone; input streams off) that publishes each valid cycle's
// stamps to a LiveAnchorLock. It is the only writer of that lock while it runs; stop() invalidates it (generation 0).
// Threads: start(), stop(), timing(), state() on main (Bridge holds its mutex); the render callback on the tap's io
// thread (lock-free: one seqlock write). onStateChange runs on the client's control queue (a lost device, an audio
// error, a buffer-size change: Running): the bridge posts it to main like the engine's own events.
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include "rackbridge/bridge/coreaudio_client.h"
#include "rackbridge/bridge/live_anchor.h"

namespace rackbridge::bridge {

class TimingTap {
public:
  explicit TimingTap(LiveAnchorLock& lock) : lock_(lock) {}
  TimingTap(const TimingTap&) = delete;
  TimingTap& operator=(const TimingTap&) = delete;
  ~TimingTap() { stop(); }
  // M7 v9: the tap's timeline filter, cumulative over the tap's life (any thread; live_anchor.h's TapPublisher).
  uint32_t filterReanchors() const noexcept { return publisher_.reanchors(); }
  uint32_t filterOutliers() const noexcept { return publisher_.outliers(); }
  // M7 Task 15a (v9.7): the filter's outliers more than 1 ms off the line, and the cycles that started before the tap's
  // previous IOProc returned (live_anchor.h TapPublisher; cumulative over the tap's life, any thread).
  uint32_t filterLargeOutliers() const noexcept { return publisher_.largeOutliers(); }
  uint32_t earlyStarts() const noexcept { return publisher_.earlyStarts(); }
  // Gate D rerun (2026-11-11): the filter's period in ppm from nominal and the rule of its newest line (TapPublisher's).
  double filterPeriodPpm() const noexcept { return publisher_.periodPpm(); }
  TimelineFilter::Restart filterLastRestart() const noexcept { return publisher_.lastRestart(); }
  // M7 v9.2: publish only once the engine's timeline is ready too (TapPublisher::holdUntil); call before any start.
  void holdUntil(const std::atomic<bool>& engineReady) noexcept { publisher_.holdUntil(&engineReady); }

  // Starts the IOProc on `dev` (any sample rate the client accepts) with a new tap generation. False with `error`.
  bool start(AudioDeviceID dev, std::string& error);
  void stop();   // idempotent; the lock reads generation 0 afterwards
  ClientState state() const { return client_.state(); }
  std::string lastError() const { return client_.lastError(); }
  DeviceTiming timing() const { return client_.deviceTiming(); }
  bool timingSnapshot(DeviceTiming& out, uint64_t& seq) const { return client_.timingSnapshot(out, seq); }   // round 3
  bool timingUnchanged(uint64_t seq) const { return client_.timingUnchanged(seq); }
  uint32_t generation() const { return generation_.load(std::memory_order_relaxed); }
  std::function<void(ClientState)> onStateChange;

private:
  LiveAnchorLock& lock_;
  CoreAudioClient client_;
  std::atomic<uint32_t> generation_{0};   // the tap's own count: each start publishes under a new one (never 0)
  uint32_t nextGeneration_{0};
  TapPublisher publisher_{lock_};          // M7 v9: the IOProc's filter and publication (its io thread only)
};

}  // namespace rackbridge::bridge
