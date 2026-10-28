// Allocation check for the real-time surface, as a process of its own: this translation unit replaces the
// global operator new / delete with counting versions (memory still comes from malloc/free), and the test
// measures the calls made inside the counted region. Only the operator new family is counted: direct
// malloc/calloc/realloc/strdup calls are NOT seen, so the engine's audio-thread surface must not use them
// (verified by grep in review). Nothing in the region may use doctest's assertion
// macros, which may allocate; results are tallied in plain integers and checked afterwards.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "rackbridge/clock_generator.h"
#include "rackbridge/command.h"
#include "rackbridge/cycle_anchor.h"
#include "rackbridge/es5.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/renderer.h"
#include "rackbridge/spsc_ring.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>

namespace {

std::size_t gNewCalls = 0;  // every operator new of this process; the tests are single-threaded

void* counted(std::size_t size) noexcept {
    ++gNewCalls;
    return std::malloc(size ? size : 1);
}

void* countedAligned(std::size_t size, std::align_val_t alignment) noexcept {
    ++gNewCalls;
    void* p = nullptr;
    const std::size_t align = std::max(static_cast<std::size_t>(alignment), sizeof(void*));
    return posix_memalign(&p, align, size ? size : 1) == 0 ? p : nullptr;
}

}  // namespace

void* operator new(std::size_t size) {
    if (void* p = counted(size)) {
        return p;
    }
    throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
    if (void* p = counted(size)) {
        return p;
    }
    throw std::bad_alloc();
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return counted(size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return counted(size);
}

void* operator new(std::size_t size, std::align_val_t alignment) {
    if (void* p = countedAligned(size, alignment)) {
        return p;
    }
    throw std::bad_alloc();
}

void* operator new[](std::size_t size, std::align_val_t alignment) {
    if (void* p = countedAligned(size, alignment)) {
        return p;
    }
    throw std::bad_alloc();
}

void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    return countedAligned(size, alignment);
}

void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    return countedAligned(size, alignment);
}

void operator delete(void* p) noexcept {
    std::free(p);
}

void operator delete[](void* p) noexcept {
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}

void operator delete[](void* p, std::size_t) noexcept {
    std::free(p);
}

void operator delete(void* p, std::align_val_t) noexcept {
    std::free(p);
}

void operator delete[](void* p, std::align_val_t) noexcept {
    std::free(p);
}

void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}

void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}

using namespace rackbridge;

namespace {

/// Allocations made since construction.
struct AllocationProbe {
  std::size_t start = gNewCalls;
  std::size_t count() const noexcept { return gNewCalls - start; }
};

constexpr int kChans = 20;
constexpr int kFrames = 512;
constexpr int kBuffers = 300;

Command transport(uint32_t id, double ppq, bool running, uint64_t hostNanos) {
  Command c; c.type = CommandType::Transport; c.instanceId = id; c.ppq = ppq; c.tempo = 120; c.running = running;
  c.hostNanos = hostNanos; return c;
}
Command cv(uint32_t id, int ch, float v, uint64_t hostNanos) {
  Command c; c.type = CommandType::SetCv; c.instanceId = id; c.port = {PortKind::Es8Out, static_cast<uint8_t>(ch)};
  c.value = v; c.hostNanos = hostNanos; return c;
}
Command gate(uint32_t id, int g, bool on, uint64_t hostNanos) {
  Command c; c.type = CommandType::SetGate; c.instanceId = id; c.port = {PortKind::Es5Gate, static_cast<uint8_t>(g)};
  c.value = on ? 1.f : 0.f; c.hostNanos = hostNanos; return c;
}

}  // namespace

TEST_CASE("rt alloc: the probe sees an allocation") {
  AllocationProbe probe;
  {
    auto v = std::make_unique<int[]>(64);
    v[0] = 1;
  }
  CHECK(probe.count() >= 1);
}

TEST_CASE("rt alloc: renderer, ring, cycle anchor and clock generator allocate nothing on the render path") {
  // Everything that allocates is prepared first: the objects, the output buffers.
  auto renderer = std::make_unique<Renderer>();
  auto renderer2 = std::make_unique<Renderer>();   // ES-5 disabled
  auto ring = std::make_unique<SpscRing<Command, 1024>>();
  auto anchor = std::make_unique<CycleAnchor>();
  auto gen = std::make_unique<ClockGenerator>();
  auto data = std::make_unique<std::array<std::array<float, kFrames>, kChans>>();
  std::array<float*, kChans> chans{};
  for (int i = 0; i < kChans; ++i) chans[i] = (*data)[i].data();
  Renderer& r = *renderer;
  Renderer& r2 = *renderer2;

  HardwareMap map;
  for (int i = 0; i < 8; ++i) map.es8OutChannel[i] = 10 + i;   // ES-8 out 7 (ES-5 word) -> channel 16, out 8 -> channel 17
  r.setSampleRate(48000.0);
  r.setHardwareMap(map);
  r.setLivenessFrames(2000);   // about 4 buffers: the Transport gap below must trip it
  HardwareMap map2 = map;
  map2.es5Enabled = false;
  r2.setSampleRate(48000.0);
  r2.setHardwareMap(map2);

  std::size_t pushed = 0, popped = 0, refused = 0, unanchored = 0, silentBuffers = 0;
  int64_t sampleSum = 0;
  int clockEdges = 0;
  int clockHigh = 0;             // frames where the renderer's own clock (ES-5 gate 1) is high
  int runFalls = 0;              // run line (gate 2) falling edges in the Transport gap: the liveness timeout
  bool prevRun = false;
  int burstAccepted = 0, burstRefused = 0;
  int sentinelHeld = 0;          // renders where a CV due 3 buffers ahead had not yet appeared (carried over)
  int sentinelArrived = 0;       // ... and then appeared on time
  int countAfterSteal = -1, countAfterRelease = -1, countAfterNonOwnerRelease = -1, countAfterReclaim = -1;
  uint32_t refusedBeforeSteal = 0, refusedAfterSteal = 0;
  int ringPeekOk = 0, ringEmptyFalse = 0, ringEmptyTrue = 0;
  uint32_t lastLate = 0, lastDropped = 0, lastLateAnchors = 0, ownerReads = 0;
  unsigned packedSum = 0;
  int es5Off = 0;                // frames of the ES-5-disabled renderer that carry plain CV on channel 16
  int es5OffBuffers = 0;

  AllocationProbe probe;
  {
    // Claim the clock (control command), then a Transport for instance 1.
    Command claim; claim.type = CommandType::ClockPorts; claim.instanceId = 1; claim.flags = 0x7; claim.rate = ClockRate::Ppqn24;
    claim.pulseWidthMs = 5.0; claim.port = {PortKind::Es5Gate, 1}; claim.port2 = {PortKind::Es5Gate, 2}; claim.port3 = {PortKind::Es5Gate, 3};
    r.applyNow(claim);

    constexpr uint64_t kCycleNanos = 10666667;   // 512 frames at 48 kHz
    gen->setConfig(ClockConfig{ClockRate::Ppqn24, 240});
    gen->onTransport(TransportState{0.0, 120.0, true, 0, 48000.0});

    for (int b = 0; b < kBuffers; ++b) {
      const int64_t startSample = static_cast<int64_t>(b) * kFrames;
      const uint64_t startNanos = 1000000000ull + static_cast<uint64_t>(b) * kCycleNanos;

      if (b == 200) {   // a bridge restart: drop what the ring holds and forget the cycle history
        ring->push(cv(1, 1, 0.9f, startNanos));
        Command seen;
        if (ring->peek(seen) && seen.type == CommandType::SetCv) ++ringPeekOk;
        if (!ring->empty()) ++ringEmptyFalse;
        ring->clear();
        if (ring->empty()) ++ringEmptyTrue;
        anchor->reset();
      }
      anchor->onCycle(CycleStamp{startNanos, startNanos + 5000, startSample, kFrames});

      const uint64_t hostNanos = startNanos + 1000;   // rendered by the host inside the cycle, before our IOProc entered
      const bool transportGap = b > 210 && b < 240;   // more than 5 buffers without a Transport: the liveness timeout
      if (b == 0) {
        pushed += ring->push(transport(1, 0.0, true, hostNanos)) ? 1 : 0;
      } else {
        pushed += ring->push(cv(1, 1 + b % 7, static_cast<float>(b % 10) / 10.f, hostNanos)) ? 1 : 0;   // ports 1..7; port 8 is the sentinel's
        pushed += ring->push(gate(1, 4 + b % 4, (b & 1) != 0, hostNanos)) ? 1 : 0;
        pushed += ring->push(cv(2, 2, 0.25f, hostNanos)) ? 1 : 0;   // a second instance, dropped below
        if (b % 5 == 0) {
          Command cfg; cfg.type = CommandType::ClockConfig; cfg.instanceId = 1;
          cfg.rate = (b % 10 == 0) ? ClockRate::Ppqn48 : ClockRate::Sixteenth; cfg.pulseWidthMs = 2.0 + b % 4;
          cfg.hostNanos = hostNanos;
          pushed += ring->push(cfg) ? 1 : 0;
        }
        if (b % 7 == 0 && !transportGap) pushed += ring->push(transport(1, b * 0.5, true, hostNanos)) ? 1 : 0;
        if (b == 240) pushed += ring->push(transport(1, 120.0, true, hostNanos)) ? 1 : 0;   // restart with reset after the gap
      }

      Command c;
      while (ring->pop(c)) {
        ++popped;
        if (c.hostNanos != 0) {
          if (auto s = anchor->sampleFor(c.hostNanos)) {
            c.dueSample = *s + c.cycleOffset;
            sampleSum += *s;
          } else {
            ++unanchored;
            continue;
          }
          if (!anchor->hostRenderedBeforeUs(c.hostNanos)) ++unanchored;
          c.hostNanos = 0;
        }
        if (!r.queueCommand(c)) ++refused;
      }

      // Pending cap: 1100 SetCv commands at once overflow the 1024-entry list.
      if (b == 50) {
        for (int i = 0; i < 1100; ++i) {
          if (r.queueCommand(cv(1, 1 + i % 7, 0.1f, 0))) ++burstAccepted; else ++burstRefused;
        }
      }
      // Late (one buffer behind) and next-buffer (carried over, out of order so the insertion sort shifts them).
      if (b >= 10 && b % 10 == 3) {
        Command late = cv(1, 3, 0.4f, 0); late.dueSample = startSample - 100; r.queueCommand(late);
        Command late2 = cv(1, 4, 0.6f, 0); late2.dueSample = startSample - kFrames; r.queueCommand(late2);
      }
      if (b >= 10 && b % 10 == 4) {
        Command n1 = cv(1, 5, 0.3f, 0); n1.dueSample = startSample + kFrames + 200; r.queueCommand(n1);
        Command n2 = cv(1, 6, 0.2f, 0); n2.dueSample = startSample + kFrames + 5; r.queueCommand(n2);
        Command n3 = gate(1, 5, true, 0); n3.dueSample = startSample + kFrames; r.queueCommand(n3);
      }
      // A CV due three buffers ahead stays pending for three renders, and shows up only in the fourth.
      if (b == 60) { Command s = cv(1, 8, 0.75f, 0); s.dueSample = startSample + 3 * kFrames; r.queueCommand(s); }

      // Clock entries: a colliding claim is refused, the entry is freed, and claimed again.
      if (b == 120) {
        Command steal = claim; steal.instanceId = 2;   // the same gates as instance 1's live entry
        refusedBeforeSteal = r.stats().refused;
        r.applyNow(steal);
        refusedAfterSteal = r.stats().refused;
        countAfterSteal = r.clockCount();
        Command stealRel = claim; stealRel.instanceId = 2; stealRel.flags = 0;   // instance 2 has no entry: a no-op
        r.applyNow(stealRel);
        countAfterNonOwnerRelease = r.clockCount();
        Command rel = claim; rel.flags = 0;
        r.applyNow(rel);
        countAfterRelease = r.clockCount();
        r.applyNow(claim);
        countAfterReclaim = r.clockCount();
      }

      if (b == 100) r.dropInstance(2);
      if (b % 50 == 25) r.holdTransports(1);
      r.setSilenced(b >= 200 && b < 210);   // a silenced render resets the renderer (by design)
      if (b == 210) r.applyNow(claim);        // so the clock is claimed again
      if (b == 150) {
        gen->setConfig(ClockConfig{ClockRate::Ppqn48, 120});   // clock generator rate change
        gen->onTransport(TransportState{static_cast<double>(b), 120.0, true, startSample, 48000.0});
      }
      for (int f = 0; f < kFrames; f += 16) {
        const ClockOutputs o = gen->at(startSample + f);
        clockEdges += o.clock ? 1 : 0;
      }

      // ES-5 packing helper.
      bool gbits[8];
      for (int i = 0; i < 8; ++i) gbits[i] = ((b >> i) & 1) != 0;
      packedSum += es5::packGates(gbits);

      // A renderer with the ES-5 off: out 7 carries plain CV.
      if (b >= 250 && b < 255) {
        Command q = cv(1, 7, 0.5f, 0); q.dueSample = startSample; r2.queueCommand(q);
        r2.render(startSample, kFrames, chans.data(), kChans);
        ++es5OffBuffers;
        for (int f = 0; f < kFrames; ++f) es5Off += chans[16][f] == 0.5f ? 1 : 0;
      }

      if (r.render(startSample, kFrames, chans.data(), kChans)) ++silentBuffers;

      if (b >= 60 && b < 63 && chans[17][kFrames - 1] == 0.f) ++sentinelHeld;
      if (b == 63 && chans[17][0] == 0.75f) ++sentinelArrived;
      for (int f = 0; f < kFrames; ++f) {
        const int word = static_cast<int>(chans[16][f] * 8388608.f);
        clockHigh += (word >> 16) & 1;
        if (b > 210 && b < 240) {
          const bool run = ((word >> 16) & 2) != 0;
          if (prevRun && !run) ++runFalls;
          prevRun = run;
        }
      }
      const Renderer::Stats st = r.stats();
      lastLate = st.late; lastDropped = st.dropped; lastLateAnchors = st.lateAnchors;
      ownerReads += uint32_t(r.clockCount());
    }
  }
  const std::size_t allocations = probe.count();
  CHECK(allocations == 0);
  CHECK(pushed >= 200);
  CHECK(popped == pushed);
  CHECK(unanchored == 0);
  CHECK(refused == 0);
  CHECK(silentBuffers == 10);
  CHECK(r.clockCount() == 1);
  CHECK(clockEdges > 0);
  CHECK(clockHigh > 0);
  CHECK(sampleSum > 0);
  // Guards: every branch above was actually reached.
  CHECK(burstRefused > 0);
  CHECK(burstAccepted > 0);
  CHECK(r.stats().dropped > 0);
  CHECK(r.stats().late > 0);
  CHECK(lastDropped == r.stats().dropped);
  CHECK(lastLate == r.stats().late);
  CHECK(lastLateAnchors == r.stats().lateAnchors);
  CHECK(sentinelHeld == 3);
  CHECK(sentinelArrived == 1);
  CHECK(countAfterSteal == 1);
  CHECK(refusedAfterSteal == refusedBeforeSteal + 1);   // no leases here: the steal is a clock-port collision
  CHECK(r.stats().refused == 1);
  CHECK(r.stats().fenced == 0);
  CHECK(countAfterNonOwnerRelease == 1);
  CHECK(countAfterRelease == 0);
  CHECK(countAfterReclaim == 1);
  CHECK(runFalls > 0);
  CHECK(ringPeekOk == 1);
  CHECK(ringEmptyFalse == 1);
  CHECK(ringEmptyTrue == 1);
  CHECK(ownerReads > 0);
  CHECK(packedSum > 0);
  CHECK(es5OffBuffers == 5);
  CHECK(es5Off > 0);
}
