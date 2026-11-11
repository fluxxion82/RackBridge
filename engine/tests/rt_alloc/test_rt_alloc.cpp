// Allocation check for the real-time surface, as a process of its own: this translation unit replaces the
// global operator new / delete with counting versions (memory still comes from malloc/free), and the test
// measures the calls made inside the counted region. Only the operator new family is counted: direct
// malloc/calloc/realloc/strdup calls are NOT seen, so the engine's audio-thread surface must not use them
// (verified by grep in review). Nothing in the region may use doctest's assertion
// macros, which may allocate; results are tallied in plain integers and checked afterwards.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"

#include "rackbridge/clock_generator.h"
#include "rackbridge/command.h"
#include "rackbridge/cycle_anchor.h"
#include "rackbridge/es5.h"
#include "rackbridge/hardware_map.h"
#include "rackbridge/live_timeline.h"
#include "rackbridge/pitch.h"
#include "rackbridge/role_types.h"
#include "rackbridge/renderer.h"
#include "rackbridge/spsc_ring.h"
#include "rackbridge/timeline_filter.h"
#include "rackbridge/voice_allocator.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cmath>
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
Command cv(uint32_t id, int ch, float v, uint64_t hostNanos, uint32_t revision = 0) {
  Command c; c.type = CommandType::SetCv; c.instanceId = id; c.port = {V01Port::Es8Out, static_cast<uint8_t>(ch)};
  c.value = v; c.hostNanos = hostNanos; c.revision = revision; return c;
}
Command gate(uint32_t id, int g, bool on, uint64_t hostNanos, uint32_t revision = 0) {
  Command c; c.type = CommandType::SetGate; c.instanceId = id; c.port = {V01Port::Es5Gate, static_cast<uint8_t>(g)};
  c.value = on ? 1.f : 0.f; c.hostNanos = hostNanos; c.revision = revision; return c;
}
uint8_t gatesOf(float v) { return uint8_t((int32_t(std::lround(double(v) * es5::kScale)) >> 16) & 0xff); }   // the ES-5 byte of an out-7 sample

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
  uint32_t refusedBeforeSteal = 0, refusedAfterSteal = 0, fencedBeforeSteal = 0, fencedAfterSteal = 0;
  int ringPeekOk = 0, ringEmptyFalse = 0, ringEmptyTrue = 0;
  uint32_t lastLate = 0, lastDropped = 0, lastLateAnchors = 0, ownerReads = 0;
  unsigned packedSum = 0;
  int es5Off = 0;                // frames of the ES-5-disabled renderer that carry plain CV on channel 16
  int es5OffBuffers = 0;

  auto voices = std::make_unique<VoiceAllocator>();
  auto table = std::make_unique<std::array<float, kTableNotes>>();
  {
    CalibrationTable t;
    t.cv[36] = -0.2f; t.present[36] = true; t.cv[84] = 0.2f; t.present[84] = true;
    *table = t.filled().cv;
  }
  VoiceEvent events[VoiceAllocator::kMaxEvents];
  int voiceEvents = 0, gateOns = 0, retriggers = 0;
  float pitchSum = 0.f, cvSum = 0.f;
  int rises = 0, fenced = 0;
  uint32_t grant = 0;            // instance 1's lease revision in force (the SetLease block below): every command it builds carries it
  bool prevGate4 = false;
  map.es8OutScale[1] = 1.02f; map.es8OutOffset[1] = 0.01f;   // a trim on one output so writeFrame()'s trimmed path runs
  r.setHardwareMap(map);

  AllocationProbe probe;
  {
    // Claim the clock (control command), then a Transport for instance 1.
    Command claim; claim.type = CommandType::ClockPorts; claim.instanceId = 1; claim.flags = 0x7; claim.rate = ClockRate::Ppqn24;
    claim.pulseWidthMs = 5.0; claim.port = {V01Port::Es5Gate, 1}; claim.port2 = {V01Port::Es5Gate, 2}; claim.port3 = {V01Port::Es5Gate, 3};
    r.applyNow(claim);

    constexpr uint64_t kCycleNanos = 10666667;   // 512 frames at 48 kHz
    gen->setConfig(ClockConfig{ClockRate::Ppqn24, 240});
    gen->onTransport(TransportState{0.0, 120.0, true, 0, 48000.0});

    for (int b = 0; b < kBuffers; ++b) {
      const int64_t startSample = static_cast<int64_t>(b) * kFrames;
      const uint64_t startNanos = 1000000000ull + static_cast<uint64_t>(b) * kCycleNanos;

      // Instance 1 holds a lease over everything it drives: outs 1..6 and 8, ES-5 gates 1..7 (0x7fbf; out 7 is instance 2's,
      // gate 8 instance 3's clock port, neither leased). Every 13 buffers the grant changes: outs 1..6 are withdrawn (their
      // levels zeroed, the pending commands of the old grant dropped), a straggler of the old grant is refused, then they
      // are granted again. A silenced render resets the renderer, leases included: from the silenced renders at b == 200 to the
      // grant at 221 instance 1 has no lease and its commands pass as M1's.
      if (b == 1) {   // instance 2 leases its out 7 (ordinal 6), disjoint from instance 1's lease; dropInstance(2) at b == 100 clears it
        Command lease2; lease2.type = CommandType::SetLease; lease2.instanceId = 2; lease2.ports = maskPorts(0x0040); lease2.revision = 7;
        r.applyNow(lease2);
      }
      if (b % 13 == 0) {
        Command lease; lease.type = CommandType::SetLease; lease.instanceId = 1;
        lease.ports = maskPorts(0x7f80); lease.revision = grant + 1; r.applyNow(lease);
        Command straggler = cv(1, 1, 0.9f, 0, grant); straggler.dueSample = startSample + 1;
        if (!r.queueCommand(straggler)) ++fenced;
        lease.ports = maskPorts(0x7fbf); lease.revision = grant + 2; r.applyNow(lease);
        grant += 2;
      }

      if (b == 200) {   // a bridge restart: drop what the ring holds and forget the cycle history
        ring->push(cv(1, 1, 0.9f, startNanos, grant));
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
        pushed += ring->push(cv(1, 1 + b % 6, static_cast<float>(b % 10) / 10.f, hostNanos, grant)) ? 1 : 0;   // outs 1..6; out 7 is instance 2's, out 8 the sentinel's
        pushed += ring->push(gate(1, 4 + b % 4, (b & 1) != 0, hostNanos, grant)) ? 1 : 0;
        pushed += ring->push(cv(2, 7, 0.25f, hostNanos, 7)) ? 1 : 0;   // a second instance, dropped below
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

      // Pending cap: kMaxPending + 76 SetCv commands at once overflow the list (M7: 16384 entries).
      if (b == 50) {
        for (int i = 0; i < Renderer::kMaxPending + 76; ++i) {
          if (r.queueCommand(cv(1, 1 + i % 6, 0.1f, 0, grant))) ++burstAccepted; else ++burstRefused;
        }
      }
      // Late (one buffer behind) and next-buffer (carried over, out of order so the merge sort reorders them).
      if (b >= 10 && b % 10 == 3) {
        Command late = cv(1, 3, 0.4f, 0, grant); late.dueSample = startSample - 100; r.queueCommand(late);
        Command late2 = cv(1, 4, 0.6f, 0, grant); late2.dueSample = startSample - kFrames; r.queueCommand(late2);
      }
      if (b >= 10 && b % 10 == 4) {
        Command n1 = cv(1, 5, 0.3f, 0, grant); n1.dueSample = startSample + kFrames + 200; r.queueCommand(n1);
        Command n2 = cv(1, 6, 0.2f, 0, grant); n2.dueSample = startSample + kFrames + 5; r.queueCommand(n2);
        Command n3 = gate(1, 5, true, 0, grant); n3.dueSample = startSample + kFrames; r.queueCommand(n3);
      }
      // A CV due three buffers ahead stays pending for three renders, and shows up only in the fourth.
      if (b == 60) { Command s = cv(1, 8, 0.75f, 0, grant); s.dueSample = startSample + 3 * kFrames; r.queueCommand(s); }

      // Clock entries: a colliding claim is refused, the entry is freed, and claimed again.
      if (b == 120) {
        Command steal = claim; steal.instanceId = 2; steal.revision = 0;   // the same gates as instance 1's live entry
        refusedBeforeSteal = r.stats().refused; fencedBeforeSteal = r.stats().fenced;
        r.applyNow(steal);
        refusedAfterSteal = r.stats().refused; fencedAfterSteal = r.stats().fenced;
        countAfterSteal = r.clockCount();
        Command stealRel = claim; stealRel.instanceId = 2; stealRel.flags = 0;   // instance 2 has no entry: a no-op
        r.applyNow(stealRel);
        countAfterNonOwnerRelease = r.clockCount();
        Command rel = claim; rel.flags = 0; rel.revision = grant;
        r.applyNow(rel);
        countAfterRelease = r.clockCount();
        claim.revision = grant; r.applyNow(claim);
        countAfterReclaim = r.clockCount();
      }

      if (b == 100) r.dropInstance(2);
      if (b % 50 == 25) r.holdTransports(1);
      r.setSilenced(b >= 200 && b < 210);   // a silenced render resets the renderer (by design)
      if (b == 210) { claim.revision = grant; r.applyNow(claim); }       // so the clock is claimed again
      if (b == 150) {
        gen->setConfig(ClockConfig{ClockRate::Ppqn48, 120});   // clock generator rate change
        gen->onTransport(TransportState{static_cast<double>(b), 120.0, true, startSample, 48000.0});
      }
      for (int f = 0; f < kFrames; f += 16) {
        const ClockOutputs o = gen->at(startSample + f);
        clockEdges += o.clock ? 1 : 0;
      }

      // Voice allocator and pitch math, as the VoiceProducer drives them per block.
      if (b % 3 == 0) {
        voiceEvents += voices->configure(1 + b % 4, (b % 2) ? VoiceMode::Poly : VoiceMode::Mono, (b % 5) == 0, events);
      }
      for (int k = 0; k < 6; ++k) {
        const int n = voices->noteOn(uint8_t(48 + (b * 7 + k * 5) % 36), uint8_t(60 + k), events);
        for (int i = 0; i < n; ++i) {
          gateOns += events[i].kind == VoiceEvent::Kind::GateOn ? 1 : 0;
          retriggers += events[i].kind == VoiceEvent::Kind::Retrigger ? 1 : 0;
          const double note = pitchNote(events[i].note, (b % 9) - 4, double(b % 200) - 100.0, double(b % 5) - 2.0);
          pitchSum += (b & 1) ? tableAt(*table, note) : linearPitch(note);
        }
        voiceEvents += n;
      }
      for (int k = 0; k < 3; ++k) voiceEvents += voices->noteOff(uint8_t(48 + (b * 7 + k * 5) % 36), events);
      if (b % 11 == 0) voiceEvents += voices->allOff(events);
      cvSum += cvFraction(double(b % 100) / 100.0, CvRangeMode(b % 4)) + velocityCv(b % 128, VelocityRange(b % 2)) + modCv(b % 128);
      // Slew, retrigger, raw, silenceInstance and a second clock through the renderer (the lease is above).
      // Ports: slews on outs 1..6, the raw level on out 5, retriggers on ES-5 gates 4..6 (instance 1's M1 gates are
      // 4..7); out 8 stays the sentinel's and gates 1..3 instance 1's clock ports.
      {
        Command slew = cv(1, 1 + b % 6, 0.5f, 0, grant); slew.dueSample = startSample; slew.slewMs = 5.0 + b % 20; r.queueCommand(slew);
        Command raw = cv(1, 5, 0.25f, 0, grant); raw.dueSample = startSample + 3; raw.flags = kSetCvRaw; r.queueCommand(raw);
        Command rt = gate(1, 4 + b % 3, true, 0, grant); rt.dueSample = startSample + 7; rt.flags = kSetGateRetrigger; r.queueCommand(rt);
        if (b % 17 == 0) r.silenceInstance(1);
        Command c2 = claim; c2.instanceId = 3; c2.flags = 0b001; c2.port = {V01Port::Es5Gate, 8}; c2.rate = ClockRate::Eighth;
        if (b == 30 || b == 210) r.applyNow(c2);   // the second clock, on gate 8 only; claimed again after the silenced renders
        if (b >= 30 && b % 7 == 1) pushed += ring->push(transport(3, b * 0.5, true, hostNanos)) ? 1 : 0;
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
      for (int f = 0; f < kFrames; ++f) {
        const bool g4 = (gatesOf(chans[16][f]) & 0x08) != 0;
        if (g4 && !prevGate4) ++rises;
        prevGate4 = g4;
      }
      const Renderer::Stats st = r.stats();
      lastLate = st.late; lastDropped = st.dropped; lastLateAnchors = st.lateAnchors;
      ownerReads += uint32_t(r.clockCount()) + r.leaseRevision(1) + r.clockRevision(1) + uint32_t(voices->activeVoices())
                  + (voices->sounding(0) ? 1u : 0u) + voices->noteOf(0);
    }
  }
  const std::size_t allocations = probe.count();
  CHECK(allocations == 0);
  CHECK(pushed >= 200);
  CHECK(popped == pushed);
  CHECK(unanchored == 0);
  CHECK(refused == 0);
  CHECK(silentBuffers == 10);
  CHECK(r.clockCount() == 2);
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
  CHECK(voiceEvents > 0);
  CHECK(gateOns > 0);
  CHECK(retriggers > 0);
  CHECK(pitchSum != 0.f);
  CHECK(cvSum > 0.f);
  CHECK(rises > 0);
  CHECK(fenced == 24);                       // one straggler per grant change: b == 0, 13, ..., 299
  CHECK(r.stats().fenced == uint32_t(fenced) + 1);   // the stragglers, plus the steal at b == 120 (a lease fence: gates 1..3 are leased)
  CHECK(r.stats().refused == 0);
  CHECK(refusedAfterSteal == refusedBeforeSteal);   // under the lease the steal is fenced, not refused as a collision
  CHECK(fencedAfterSteal == fencedBeforeSteal + 1);
  CHECK(countAfterSteal == 2);              // instance 3's entry is live from b == 30 (Task 5 had 1, 1, 0, 1)
  CHECK(countAfterNonOwnerRelease == 2);
  CHECK(countAfterRelease == 1);
  CHECK(countAfterReclaim == 2);
  CHECK(runFalls > 0);
  CHECK(ringPeekOk == 1);
  CHECK(ringEmptyFalse == 1);
  CHECK(ringEmptyTrue == 1);
  CHECK(ownerReads > 0);
  CHECK(packedSum > 0);
  CHECK(es5OffBuffers == 5);
  CHECK(es5Off > 0);
}

TEST_CASE("rt alloc: the timeline filter (M7 v9) allocates nothing: tracking, late periods, steps, breaks, reset") {
  TimelineFilter f;
  uint64_t sum = 0;
  int ready = 0;
  AllocationProbe probe;
  {
    const double npf = 1e9 * 1.00001 / 48000.0;
    for (int k = 0; k < 4 * kBuffers; ++k) {
      const int64_t sample = 4096 + int64_t(k) * 256 + (k >= 900 ? 48 : 0);   // a sample-time break at cycle 900
      double host = 1e12 + double(sample - 4096) * npf;
      if (k >= 300 && k < 332) host += 2'000'000.0;                          // a late anchor period
      if (k >= 500) host += 1'000'000.0;                                     // a true step (re-anchors after 1 s)
      const double scalar = k >= 301 && k <= 332 ? 1.00057 : 1.00001;
      if (k == 1100) f.reset();
      if (k == 310 || k == 1100) { f.gap(256); continue; }   // phase D fixes: a cycle without timestamps (none after reset)
      const TimelineOutput o = f.update(TimelineInput{sample, uint64_t(std::llround(host)), 256, 48000.0, scalar});
      const TimelineOutput bad = f.update(TimelineInput{sample, 1, 256, k % 2 ? 0.0 : -1.0, 1.0});   // passed through
      sum += o.hostNanos + bad.hostNanos;
      if (o.ready) ++ready;
    }
  }
  CHECK(probe.count() == 0);
  CHECK(sum != 0);
  CHECK(ready > 0);
  CHECK(f.reanchors() == 2);   // the step and the break (reset() keeps the count; its first cycle is no re-anchor)
}

TEST_CASE("rt alloc: routes (M4) allocate nothing: banks, inputs, fades, the algebra and the clip flags") {
  auto renderer = std::make_unique<Renderer>();
  auto banks = std::make_unique<std::array<RouteBank, 4>>();
  auto data = std::make_unique<std::array<std::array<float, kFrames>, kChans>>();
  auto inputs = std::make_unique<std::array<std::array<float, kFrames>, 4>>();
  std::array<float*, kChans> chans{};
  for (int i = 0; i < kChans; ++i) chans[i] = (*data)[i].data();
  Renderer& r = *renderer;
  HardwareMap map;
  for (int i = 0; i < 8; ++i) map.es8OutChannel[i] = 10 + i;
  r.setSampleRate(48000.0);
  r.setHardwareMap(map);
  // Bank 0: a Voice (two voices, a table on voice 1, every pitch kind); bank 1: a CV slot; bank 2: a Mixer on outs 5, 6.
  RouteBank& v = (*banks)[0];
  v.voices = 2;
  v.voice[0].out = 0;
  v.voice[0].useTable = true;
  for (int n = 0; n < kTableNotes; ++n) v.voice[0].table[size_t(n)] = float((n - 60) / 120.0);
  v.voice[1].out = 1;
  auto add = [](RouteBank& b, uint16_t id, RouteDest d, uint8_t index, uint8_t source) {
    Route x; x.id = id; x.dest = d; x.index = index; x.source = source; x.slewMs = 20.f;
    b.routes[size_t(b.count++)] = x;
    return &b.routes[size_t(b.count - 1)];
  };
  add(v, 1, RouteDest::VoicePitch, 0, 1)->quantize = true;
  add(v, 2, RouteDest::VoicePitch, 2, 2)->mode = PitchMode::Raw;
  add(v, 3, RouteDest::VoiceFine, 1, 3);
  RouteBank& c = (*banks)[1];
  c.cv[0].out = 3;
  add(c, 1, RouteDest::CvLevel, 1, 4)->amount = 2.f;
  RouteBank& m = (*banks)[2];
  mixWith(m, 0b11'0000);
  for (uint16_t k = 0; k < 8; ++k) add(m, uint16_t(k + 1), RouteDest::Mixer, uint8_t(5 + k % 2), uint8_t(1 + k % 4));
  RouteBank& x = (*banks)[3];   // bank 3: another Mixer naming out 6, from b == 100 to 130: neither drives it
  mixWith(x, 0b10'0000);
  add(x, 1, RouteDest::Mixer, 6, 1);
  REQUIRE(normaliseBank(v) == 0);
  REQUIRE(normaliseBank(c) == 0);
  REQUIRE(normaliseBank(m) == 0);
  REQUIRE(normaliseBank(x) == 0);
  Command grant; grant.type = CommandType::SetLease; grant.instanceId = 1; grant.ports = maskPorts(0b11);   // outs 1, 2
  Command p; p.type = CommandType::SetCv; p.instanceId = 1; p.port = {V01Port::Es8Out, 1}; p.flags = kSetCvPitch | kSetCvRaw;
  Command q = p; q.port = {V01Port::Es8Out, 2}; q.flags = kSetCvPitch;
  Command level; level.type = CommandType::SetCv; level.instanceId = 2; level.port = {V01Port::Es8Out, 4}; level.value = 0.25f;

  uint32_t clips = 0;
  PortSet outClips;
  float sum = 0.f;
  int conflictZero = 0;
  AllocationProbe probe;
  {
    for (int b = 0; b < kBuffers; ++b) {
      const int64_t start = int64_t(b) * kFrames;
      for (int i = 0; i < 4; ++i)
        for (int f = 0; f < kFrames; ++f) (*inputs)[size_t(i)][size_t(f)] = float(std::sin(0.001 * double(start + f) * (i + 1)) * (2.0 + b % 7));
      if (b == 0) { r.setRoutes(1, &v); r.setRoutes(2, &c); r.setRoutes(3, &m); }
      if (b % 50 == 25) { v.voice[0].calibrating = !v.voice[0].calibrating; r.setRoutes(1, &v); }   // republished in place (test only)
      if (b == 120) { m.resetState = true; r.setRoutes(3, &m); }
      if (b == 200) r.dropInstance(2);
      if (b == 210) r.setRoutes(2, &c);
      r.holdRoutes(3, b % 40 >= 30);
      // Grants for instance 1 that keep its ports: its bank of the old revision is fenced (it fades out) until republished.
      if (b == 60 || b == 150) {
        grant.revision = b == 60 ? 2 : 3;
        r.applyNow(grant);
        p.revision = q.revision = grant.revision;
      }
      if (b == 62 || b == 152) { v.revision = grant.revision; r.setRoutes(1, &v); }
      if (b == 100) r.setRoutes(4, &x);
      if (b == 130) r.setRoutes(4, nullptr);
      p.ppq = 48.0 + b % 24; p.value = float((p.ppq - 60) / 120.0); p.dueSample = start; r.queueCommand(p);
      q.ppq = 60.0 + b % 12; q.value = linearPitch(q.ppq); q.dueSample = start + 5; r.queueCommand(q);
      level.dueSample = start; r.queueCommand(level);
      RouteInputs in;
      for (int i = 0; i < 4; ++i) in.volts[size_t(i)] = (*inputs)[size_t(i)].data();
      in.valid = b % 13 == 7 ? uint8_t(0b1010) : uint8_t(0x0f);
      in.held = b % 17 == 3 ? uint8_t(0b0100) : uint8_t(0);
      in.heldOutputs = maskPorts(b % 23 >= 18 ? 0b1001u : 0u);   // voice 1's pitch and the CV slot
      r.render(start, kFrames, chans.data(), kChans, in);
      if (b >= 100 && b < 130) conflictZero += std::all_of(chans[15], chans[15] + kFrames, [](float s) { return s == 0.f; }) ? 1 : 0;
      clips |= r.routeClips(1) | r.routeClips(2) | r.routeClips(3);
      outClips |= r.outputClips();
      for (int f = 0; f < kFrames; f += 64) sum += std::fabs(chans[10][f]) + std::fabs(chans[14][f]);
    }
  }
  CHECK(probe.count() == 0);
  CHECK(sum > 0.f);
  CHECK(clips != 0);      // the CV slot at amount 2 runs past its range
  CHECK(outClips.any());
  CHECK(conflictZero == 30);   // two banks on out 6: neither drives it
  CHECK(r.leaseRevision(1) == 3);
}

TEST_CASE("rt alloc: generators (M5) allocate nothing: transports, every LFO shape and trigger, gates, the Aux outputs") {
  auto renderer = std::make_unique<Renderer>();
  auto banks = std::make_unique<std::array<RouteBank, 2>>();
  auto data = std::make_unique<std::array<std::array<float, kFrames>, kChans>>();
  auto inputs = std::make_unique<std::array<std::array<float, kFrames>, 4>>();
  std::array<float*, kChans> chans{};
  for (int i = 0; i < kChans; ++i) chans[i] = (*data)[i].data();
  Renderer& r = *renderer;
  HardwareMap map;
  for (int i = 0; i < 8; ++i) map.es8OutChannel[i] = 10 + i;
  r.setSampleRate(48000.0);
  r.setHardwareMap(map);
  r.setLivenessFrames(12000);
  // Bank 0: a Voice, two voices (gates on ES-8 out 3 and ES-5 gate 1, Aux on outs 5 and 6, pitch on outs 1 and 2), a
  // Gate envelope onto every voice's Aux and a synced LFO onto the pitch; bank 1: a Mixer on outs 7, 8 with the rest.
  RouteBank& v = (*banks)[0];
  v.voices = 2;
  v.voice[0].out = 0;
  v.voice[0].gate = 2;
  v.voice[0].aux = 4;
  v.voice[1].out = 1;
  v.voice[1].gate = 8;
  v.voice[1].aux = 5;
  v.mod.env[0].trigger = EnvTrigger::Gate;
  v.mod.env[0].attackMs = 2.f;
  v.mod.env[0].releaseMs = 20.f;
  v.mod.env[0].curve = 0.7f;
  v.mod.lfo[0].rateMode = LfoRateMode::Sync;
  v.mod.lfo[0].resetOnNote = true;
  auto add = [](RouteBank& b, uint16_t id, RouteDest d, uint8_t index, RouteSource source) {
    Route x; x.id = id; x.dest = d; x.index = index; x.source = uint8_t(source); x.slewMs = 5.f; x.amount = 0.5f;
    b.routes[size_t(b.count++)] = x;
  };
  add(v, 1, RouteDest::VoiceAux, 0, RouteSource::Env1);
  add(v, 2, RouteDest::VoicePitch, 0, RouteSource::Lfo1);
  add(v, 3, RouteDest::VoiceFine, 2, RouteSource::Env1);
  RouteBank& m = (*banks)[1];
  mixWith(m, 0b1100'0000);
  m.mod.lfo[1].shape = LfoShape::SmoothRandom;
  m.mod.env[0].trigger = EnvTrigger::Input;
  m.mod.env[0].input = 2;
  m.mod.env[1].trigger = EnvTrigger::Grid;
  m.mod.env[1].division = NoteDivision{DivisionBase::Sixteenth, DivisionKind::Triplet};
  add(m, 1, RouteDest::Mixer, 7, RouteSource::Lfo1);
  add(m, 2, RouteDest::Mixer, 7, RouteSource::Lfo2);
  add(m, 3, RouteDest::Mixer, 8, RouteSource::Env1);
  add(m, 4, RouteDest::Mixer, 8, RouteSource::Env2);
  add(m, 5, RouteDest::Mixer, 8, RouteSource::In3);
  REQUIRE(normaliseBank(v) == 0);
  REQUIRE(normaliseBank(m) == 0);
  Command p; p.type = CommandType::SetCv; p.instanceId = 1; p.port = {V01Port::Es8Out, 1}; p.flags = kSetCvPitch;
  Command q = p; q.port = {V01Port::Es8Out, 2};
  Command g1; g1.type = CommandType::SetGate; g1.instanceId = 1; g1.port = {V01Port::Es8Out, 3};
  Command g2 = g1; g2.port = {V01Port::Es5Gate, 1};

  float sum = 0.f;
  AllocationProbe probe;
  {
    for (int b = 0; b < kBuffers; ++b) {
      const int64_t start = int64_t(b) * kFrames;
      for (int i = 0; i < 4; ++i)
        for (int f = 0; f < kFrames; ++f) (*inputs)[size_t(i)][size_t(f)] = float(3.0 * std::sin(0.0007 * double(start + f) * (i + 1)));
      if (b == 0) { r.setRoutes(1, &v); r.setRoutes(2, &m); }
      if (b % 40 == 20) {   // every shape and trigger in turn, republished in place (test only)
        m.mod.lfo[0].shape = LfoShape((b / 40) % 7);
        v.mod.lfo[0].rateMode = (b / 40) % 2 ? LfoRateMode::Free : LfoRateMode::Sync;
        r.setRoutes(1, &v);
        r.setRoutes(2, &m);
      }
      if (b == 150) { v.resetState = true; r.setRoutes(1, &v); v.resetState = false; }
      if (b < 200 || b > 260) {   // the transports go quiet for a while: the liveness timeout stops them
        Command t1 = transport(1, 0.25 * b, b % 100 < 80, 0); t1.dueSample = start;
        Command t2 = t1; t2.instanceId = 2;
        r.queueCommand(t1);
        r.queueCommand(t2);
      }
      p.ppq = 60.0; p.value = linearPitch(p.ppq); p.dueSample = start; r.queueCommand(p);
      q.ppq = 64.0; q.value = linearPitch(q.ppq); q.dueSample = start; r.queueCommand(q);
      g1.value = b % 6 < 3 ? 1.f : 0.f; g1.flags = b % 12 == 1 ? kSetGateRetrigger : 0; g1.dueSample = start + 7; r.queueCommand(g1);
      g2.value = b % 10 < 4 ? 1.f : 0.f; g2.dueSample = start + 100; r.queueCommand(g2);
      RouteInputs in;
      for (int i = 0; i < 4; ++i) in.volts[size_t(i)] = (*inputs)[size_t(i)].data();
      in.valid = b % 13 == 7 ? uint8_t(0b1101) : uint8_t(0x0f);
      in.held = b % 17 == 3 ? uint8_t(0b0010) : uint8_t(0);
      r.render(start, kFrames, chans.data(), kChans, in);
      for (int f = 0; f < kFrames; f += 32) sum += std::fabs(chans[14][f]) + std::fabs(chans[16][f]) + std::fabs(chans[17][f]);
    }
  }
  CHECK(probe.count() == 0);
  CHECK(sum > 0.f);
}

TEST_CASE("rt alloc: the frame lock (M7) allocates nothing: locking, splits, dropouts, conversions") {
  auto lock = std::make_unique<FrameLock>();
  int64_t sum = 0;
  int locked = 0;
  AllocationProbe probe;
  {
    LiveCycle c;
    c.generation = 3; c.frames = 256; c.rate = 48000.0; c.rateScalar = 1.0001;
    const double npf = 1e9 * 1.0001 / 48000.0;
    for (int k = 0; k < kBuffers; ++k) {
      c.startNanos = 1'000'000'000 + uint64_t(double(k) * 256.0 * npf);
      c.outputSample = 7000 + int64_t(k) * 256 + (k > 150 ? 256 : 0);   // an overload at cycle 151
      c.outputHostNanos = c.startNanos + 10'000'000;
      if (k == 100) c.generation = 4;
      const int split = k % 3 == 0 ? 100 : 256;
      for (int f = 0, n = 0; f < 256; f += n) {
        n = f == 0 ? split : 256 - split;
        const FrameLock::Result r = lock->onBlock(c.startNanos + 100'000 + uint64_t(f) * 1000, n, k % 7 == 3 ? nullptr : &c);
        if (r.locked) {
          ++locked;
          int64_t d = 0;
          if (hostToDeviceSample(500, c.outputHostNanos, 44100.0, 0.9999, liveSampleToHost(c, r.liveSample) + 1'000'000, d)) sum += d;
        }
      }
    }
  }
  CHECK(probe.count() == 0);
  CHECK(locked > 0);
  CHECK(sum != 0);
}
