#pragma once
// Review round 3 (design §8.4): a completed-publication guard for a device's timing. The writer (a client's buffer-size
// or latency listener, on its control queue) brackets every update with begin() and end(): the sequence is odd while an
// update is in progress and even once its timing is stored. A reader takes a snapshot only between two equal even
// reads of the sequence, so it never accepts facts a running update is about to replace, and it can later ask whether
// anything was published since (unchanged()). Main thread readers, one control-queue writer; no lock on the IO path.
#include <atomic>
#include <cstdint>
#include <mutex>
#include "rackbridge/bridge/timing.h"

namespace rackbridge::bridge {

class TimingPublication {
public:
  void begin() { seq_.fetch_add(1, std::memory_order_acq_rel); }          // writer: odd from here
  void store(const DeviceTiming& t) {                                    // writer: the new timing, then even
    { std::lock_guard<std::mutex> l(m_); t_ = t; }
    seq_.fetch_add(1, std::memory_order_acq_rel);
  }
  void abort() { seq_.fetch_add(1, std::memory_order_acq_rel); }          // writer: nothing stored, even again
  void set(const DeviceTiming& t) { std::lock_guard<std::mutex> l(m_); t_ = t; }   // before any listener runs (a start)
  DeviceTiming latest() const { std::lock_guard<std::mutex> l(m_); return t_; }   // whatever is stored now
  // A coherent snapshot: false while an update is in progress or when one completed during the copy.
  bool snapshot(DeviceTiming& out, uint64_t& seq) const {
    const uint64_t a = seq_.load(std::memory_order_acquire);
    if (a & 1u) return false;
    DeviceTiming t;
    { std::lock_guard<std::mutex> l(m_); t = t_; }
    if (seq_.load(std::memory_order_acquire) != a) return false;
    out = t;
    seq = a;
    return true;
  }
  bool unchanged(uint64_t seq) const { return seq_.load(std::memory_order_acquire) == seq; }   // nothing begun since
  // Review round 4: the start's re-read once every listener is installed (on the control queue, so no listener update
  // can interleave): a completed publication of what the device reports now, replacing the pre-subscription timing a
  // change before the listeners would otherwise have left in place unannounced. False (the old timing stands, the
  // sequence still moves) when the read fails; the caller fails its start then.
  template <class Read>
  bool refreshAfterSubscribing(Read read, DeviceTiming& out) {
    begin();
    DeviceTiming t = latest();
    if (!read(t)) { abort(); return false; }
    store(t);
    out = t;
    return true;
  }
private:
  std::atomic<uint64_t> seq_{0};
  mutable std::mutex m_;
  DeviceTiming t_{};
};

}  // namespace rackbridge::bridge
