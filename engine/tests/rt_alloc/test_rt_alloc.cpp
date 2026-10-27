// Allocation check for the real-time surface, as a process of its own: this translation unit replaces the
// global operator new / delete with counting versions (memory still comes from malloc/free), and the test
// measures the calls made inside the counted region. Nothing in the region may use doctest's assertion
// macros, which may allocate; results are tallied in plain integers and checked afterwards.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "rackbridge/clock_generator.h"
#include "rackbridge/command.h"
#include "rackbridge/cycle_anchor.h"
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
  auto ring = std::make_unique<SpscRing<Command, 1024>>();
  auto anchor = std::make_unique<CycleAnchor>();
  auto gen = std::make_unique<ClockGenerator>();
  auto data = std::make_unique<std::array<std::array<float, kFrames>, kChans>>();
  std::array<float*, kChans> chans{};
  for (int i = 0; i < kChans; ++i) chans[i] = (*data)[i].data();

  HardwareMap map;
  for (int i = 0; i < 8; ++i) map.es8OutChannel[i] = 10 + i;
  renderer->setSampleRate(48000.0);
  renderer->setHardwareMap(map);

  std::size_t pushed = 0, popped = 0, refused = 0, unanchored = 0, silentBuffers = 0;
  int64_t sampleSum = 0;
  int clockEdges = 0;
  bool outputChanged = false;

  AllocationProbe probe;
  {
    // Claim the clock (control command), then a Transport for instance 1.
    Command claim; claim.type = CommandType::ClockPorts; claim.instanceId = 1; claim.flags = 0x7; claim.rate = ClockRate::Ppqn24;
    claim.pulseWidthMs = 5.0; claim.port = {PortKind::Es5Gate, 1}; claim.port2 = {PortKind::Es5Gate, 2}; claim.port3 = {PortKind::Es5Gate, 3};
    renderer->applyNow(claim);

    constexpr uint64_t kCycleNanos = 10666667;   // 512 frames at 48 kHz
    gen->setConfig(ClockConfig{ClockRate::Ppqn24, 240});
    gen->onTransport(TransportState{0.0, 120.0, true, 0, 48000.0});

    for (int b = 0; b < kBuffers; ++b) {
      const int64_t startSample = static_cast<int64_t>(b) * kFrames;
      const uint64_t startNanos = 1000000000ull + static_cast<uint64_t>(b) * kCycleNanos;
      anchor->onCycle(CycleStamp{startNanos, startNanos + 5000, startSample, kFrames});

      const uint64_t hostNanos = startNanos + 1000;   // rendered by the host inside the cycle, before our IOProc entered
      if (b == 0) {
        pushed += ring->push(transport(1, 0.0, true, hostNanos)) ? 1 : 0;
      } else {
        pushed += ring->push(cv(1, 1 + b % 8, static_cast<float>(b % 10) / 10.f, hostNanos)) ? 1 : 0;
        pushed += ring->push(gate(1, 4 + b % 4, (b & 1) != 0, hostNanos)) ? 1 : 0;
        pushed += ring->push(cv(2, 2, 0.25f, hostNanos)) ? 1 : 0;   // a second instance, dropped below
        if (b % 5 == 0) {
          Command cfg; cfg.type = CommandType::ClockConfig; cfg.instanceId = 1;
          cfg.rate = (b % 10 == 0) ? ClockRate::Ppqn48 : ClockRate::Sixteenth; cfg.pulseWidthMs = 2.0 + b % 4;
          cfg.hostNanos = hostNanos;
          pushed += ring->push(cfg) ? 1 : 0;
        }
        if (b % 7 == 0) pushed += ring->push(transport(1, b * 0.5, true, hostNanos)) ? 1 : 0;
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
        if (!renderer->queueCommand(c)) ++refused;
      }

      if (b == 100) renderer->dropInstance(2);
      if (b % 50 == 25) renderer->holdTransports(1);
      renderer->setSilenced(b >= 200 && b < 210);   // a silenced render resets the renderer (by design)
      if (b == 210) renderer->applyNow(claim);        // so the clock is claimed again
      if (b == 150) {
        gen->setConfig(ClockConfig{ClockRate::Ppqn48, 120});   // clock generator rate change
        gen->onTransport(TransportState{static_cast<double>(b), 120.0, true, startSample, 48000.0});
      }
      for (int f = 0; f < kFrames; f += 16) {
        const ClockOutputs o = gen->at(startSample + f);
        clockEdges += o.clock ? 1 : 0;
      }

      if (renderer->render(startSample, kFrames, chans.data(), kChans)) ++silentBuffers;
      outputChanged = outputChanged || chans[10][kFrames - 1] != 0.f || chans[16][0] != 0.f;
    }
  }
  const std::size_t allocations = probe.count();
  CHECK(allocations == 0);
  CHECK(pushed >= 200);
  CHECK(popped == pushed);
  CHECK(unanchored == 0);
  CHECK(refused == 0);
  CHECK(silentBuffers == 10);
  CHECK(renderer->clockOwner() == 1);
  CHECK(clockEdges > 0);
  CHECK(outputChanged);
  CHECK(sampleSum > 0);
}
