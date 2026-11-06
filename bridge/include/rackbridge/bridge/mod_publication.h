#pragma once
// M5: one slot's generator volts as the io thread last rendered them (IoCore::modulatorVolts), published as a seqlock
// whose sequence word carries the owning instance's id. A reader validates the word, id included, across its whole
// read, so a value it returns was written for that id between two loads of the same even word: never a cleared
// publication, a retired instance's values under a reused slot's liveness, or a half-written cycle.
// Writers: one at a time per publication. The io thread writes while it sees the slot Live; main clears it only while
// no consumer touches the slot (IoCore::forgetRoutes). Readers: any thread, any number, nothing consumed.
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/modulators.h"

namespace rackbridge::bridge {

struct ModPublication {
  static constexpr size_t kValues = size_t(kLfos + kEnvelopes);
  // (id << 32) | seq. seq is odd while a writer writes; id 0 is a cleared publication, which no read accepts.
  std::atomic<uint64_t> tag{0};
  std::array<std::atomic<float>, kValues> volts{};
  std::atomic<bool> live{false};
  // M6: where each generator is (Renderer::ModValues): LFO 1, LFO 2's output phase and Env 1, Env 2's linear
  // position u (0..1), then the envelopes' stages (EnvStage), then LFO 1, LFO 2's rates in cycles per second.
  std::array<std::atomic<float>, kValues> phase{};
  std::array<std::atomic<uint8_t>, size_t(kEnvelopes)> stage{};
  std::array<std::atomic<float>, size_t(kLfos)> rate{};
};

// M6: one publication's contents (IoCore::modulatorFrame): the volts, the phases and positions, the stages.
struct ModFrame {
  std::array<float, ModPublication::kValues> volts{};
  std::array<float, ModPublication::kValues> phase{};   // LFO 1, LFO 2: output phase; Env 1, Env 2: linear position u
  std::array<uint8_t, size_t(kEnvelopes)> stage{};      // Env 1, Env 2: EnvStage
  std::array<float, size_t(kLfos)> rate{};              // LFO 1, LFO 2: cycles per second (the editor's cursor speed)
  // The publication it was read from (the tag's sequence, which every write moves on; modRead sets it, a write ignores
  // it): the same frame read twice has the same seq, so the editor tells a stalled io thread from a new cycle.
  uint32_t seq{0};
};

// One write: the tag odd under `id`, then the values, then the tag even. The release fence after the odd tag orders it
// before every value store, so a reader that loads any of these values sees, past its acquire fence, this odd tag or a
// later one (Boehm's seqlock); the even tag's release store carries the values to a reader that acquires it.
inline void modPublish(ModPublication& p, uint32_t id, const ModFrame& f, bool live) noexcept RB_NONBLOCKING {
  const uint32_t odd = (uint32_t(p.tag.load(std::memory_order_relaxed)) + 1u) | 1u;   // the writer's own last word
  p.tag.store((uint64_t(id) << 32) | odd, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  for (size_t i = 0; i < f.volts.size(); ++i) p.volts[i].store(f.volts[i], std::memory_order_relaxed);
  for (size_t i = 0; i < f.phase.size(); ++i) p.phase[i].store(f.phase[i], std::memory_order_relaxed);
  for (size_t i = 0; i < f.stage.size(); ++i) p.stage[i].store(f.stage[i], std::memory_order_relaxed);
  for (size_t i = 0; i < f.rate.size(); ++i) p.rate[i].store(f.rate[i], std::memory_order_relaxed);
  p.live.store(live, std::memory_order_relaxed);
  p.tag.store((uint64_t(id) << 32) | uint32_t(odd + 1u), std::memory_order_release);
}

// M5's write: the volts alone (phases and rates 0, stages idle).
inline void modPublish(ModPublication& p, uint32_t id, const std::array<float, ModPublication::kValues>& volts,
                       bool live) noexcept RB_NONBLOCKING {
  ModFrame f;
  f.volts = volts;
  modPublish(p, id, f, live);
}

// Cleared: zeros, not live, under id 0.
inline void modClear(ModPublication& p) noexcept RB_NONBLOCKING { modPublish(p, 0, ModFrame{}, false); }

// A read for `id`: false, `out` untouched, for id 0, a tag of another id (cleared, or another instance's), a write in
// flight, a write that overlapped the read, or a publication that is not live. `between(k)` runs after the tag's first
// load (k = 0), after value k - 1's load (k = 1..kValues) and after the liveness load (k = kValues + 1): a no-op in
// IoCore, a test's interleaving point.
// M6: the frame (the phases, stages and rates are loaded after the volts, before the liveness, with no point of their own).
template <class Between>
bool modRead(const ModPublication& p, uint32_t id, ModFrame& out, Between&& between) noexcept {
  if (id == 0) return false;
  const uint64_t t = p.tag.load(std::memory_order_acquire);
  if (uint32_t(t >> 32) != id || (t & 1u) != 0) return false;
  between(size_t(0));
  ModFrame f;
  for (size_t i = 0; i < f.volts.size(); ++i) {
    f.volts[i] = p.volts[i].load(std::memory_order_relaxed);
    between(i + 1);
  }
  for (size_t i = 0; i < f.phase.size(); ++i) f.phase[i] = p.phase[i].load(std::memory_order_relaxed);
  for (size_t i = 0; i < f.stage.size(); ++i) f.stage[i] = p.stage[i].load(std::memory_order_relaxed);
  for (size_t i = 0; i < f.rate.size(); ++i) f.rate[i] = p.rate[i].load(std::memory_order_relaxed);
  const bool live = p.live.load(std::memory_order_relaxed);
  between(f.volts.size() + 1);
  std::atomic_thread_fence(std::memory_order_acquire);
  if (p.tag.load(std::memory_order_relaxed) != t || !live) return false;
  f.seq = uint32_t(t);
  out = f;
  return true;
}

// M5's read: the volts alone.
template <class Between>
bool modRead(const ModPublication& p, uint32_t id, std::array<float, ModPublication::kValues>& out, Between&& between) noexcept {
  ModFrame f;
  if (!modRead(p, id, f, std::forward<Between>(between))) return false;
  out = f.volts;
  return true;
}

}  // namespace rackbridge::bridge
