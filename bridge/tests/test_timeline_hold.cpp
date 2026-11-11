// M7 Task 12a (design §8.3, Decision 28): a timeline hold lifts as soon as the io thread has suspended. The gate's
// hold sequence and the io thread's echo of it (suspension_gate.h, io_core.h), the plug-in's sequence end to end
// (timeline_hold.h, as RackBridge.mm's ProcessBlock runs it: the frame lock, the gate, the block producer's Transports and
// a clock claim, the block assembler's held note, a real IoCore draining and rendering on a device that is not Live's),
// reclaim clearing the filter's ready flag, each loss's reason kept past the relock, and the tap's counters.
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "rackbridge/bridge/block_assembler.h"
#include "rackbridge/bridge/block_producer.h"
#include "rackbridge/bridge/live_anchor.h"
#include "rackbridge/bridge/timeline_hold.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;
using Action = SuspensionGate::Action;

namespace {
std::string name(Action a) { return suspensionActionName(a); }
}  // namespace

// ---- the gate ----

TEST_CASE("timeline hold (Task 12a): the gate: a held block opens a hold; its lift waits for the io thread's echo, owing no frames") {
  SuspensionGate g;
  const int64_t need = SuspensionGate::offlineLiftFrames(256, 48000.0);
  CHECK(g.holdSequence() == 0);
  CHECK(name(g.onBlock(false, 256, need, true, 0)) == "suspend");
  CHECK(g.holdSequence() == 1);
  CHECK(g.holdOpen());
  CHECK(name(g.onBlock(false, 256, need, true, 0)) == "suspend");   // still held: the same hold
  CHECK(g.holdSequence() == 1);
  for (int i = 0; i < 100; ++i) CHECK(name(g.onBlock(false, 256, need, false, 0)) == "none");   // relocked, no echo yet
  CHECK(g.armed());
  CHECK(name(g.onBlock(false, 256, need, false, 1)) == "lift");     // the echo: lifted at once, no 0.25 s owed
  CHECK_FALSE(g.holdOpen());
  CHECK(name(g.onBlock(false, 256, need, false, 1)) == "none");
  // A second hold takes the next sequence; the first one's echo does not lift it.
  CHECK(name(g.onBlock(false, 256, need, true, 1)) == "suspend");
  CHECK(g.holdSequence() == 2);
  CHECK(name(g.onBlock(false, 256, need, false, 1)) == "none");
  CHECK(name(g.onBlock(false, 256, need, false, 2)) == "lift");
}

TEST_CASE("timeline hold (Task 12a): the gate: an offline render's lift is unchanged; a hold after a freeze still waits out the freeze") {
  const int64_t need = SuspensionGate::offlineLiftFrames(256, 48000.0);   // 12000 frames: 47 blocks of 256
  SuspensionGate g;
  for (int i = 0; i < 5; ++i) CHECK(name(g.onBlock(true, 256, need)) == "suspend");
  for (int i = 0; i < 46; ++i) CHECK(name(g.onBlock(false, 256, need)) == "none");
  CHECK(name(g.onBlock(false, 256, need)) == "lift");   // as M6: 47 real-time blocks
  CHECK(g.holdSequence() == 0);
  // A foreign engine's freeze: offline blocks, then real-time blocks held until the lock is back (FrameLock was reset),
  // then locked ones. The held blocks re-arm the freeze's owed frames as Task 12's code did (it passed them as offline):
  // the lift comes 47 locked blocks after the relock, once the echo is in.
  for (int i = 0; i < 5; ++i) CHECK(name(g.onBlock(true, 256, need)) == "suspend");
  for (int i = 0; i < 3; ++i) CHECK(name(g.onBlock(false, 256, need, true, 0)) == "suspend");
  CHECK(g.holdSequence() == 1);
  for (int i = 0; i < 46; ++i) CHECK(name(g.onBlock(false, 256, need, false, 1)) == "none");
  CHECK(name(g.onBlock(false, 256, need, false, 1)) == "lift");
  // A hold after the freeze's lift owes nothing.
  CHECK(name(g.onBlock(false, 256, need, true, 1)) == "suspend");
  CHECK(name(g.onBlock(false, 256, need, false, 2)) == "lift");
  // Deactivated while the echo arrives: nothing lifts until the activation's first block.
  CHECK(name(g.onBlock(false, 256, need, true, 2)) == "suspend");
  CHECK(name(g.onActivate(false)) == "suspend");
  CHECK(name(g.onBlock(false, 256, need, false, 3)) == "none");
  CHECK(name(g.onActivate(true)) == "none");
  CHECK(name(g.onBlock(false, 256, need, false, 3)) == "lift");
}

// ---- the io thread's echo ----

TEST_CASE("timeline hold (Task 12a): the io thread echoes a hold only after a cycle that saw the slot suspended") {
  Rig r;
  const uint32_t id = r.io->allocate();
  CHECK(r.io->suspendAck(id) == 0);
  CHECK(r.io->suspendAck(0) == 0);
  r.io->requestSuspendAck(0, 5);                // inert
  r.io->setSuspended(id, true);
  r.io->requestSuspendAck(id, 1);
  CHECK(r.io->suspendAck(id) == 0);             // no cycle yet
  r.run();
  CHECK(r.io->suspendAck(id) == 1);
  r.io->setSuspended(id, false);
  r.io->requestSuspendAck(id, 2);               // not suspended (never the plug-in's order): nothing echoed
  r.run();
  CHECK(r.io->suspendAck(id) == 1);
  r.io->setSuspended(id, true);
  r.run();
  CHECK(r.io->suspendAck(id) == 2);
}

TEST_CASE("timeline hold (Task 12a): an old Transport pending past the recovery's first one never stops the recovered clock") {
  // A running Transport stamped before the loss and due after the recovery's first Transport, made a stop by the
  // suspended cycle, would stop the recovered clock at its due sample. The echo drops the instance's pending Transports,
  // so it never acts.
  Rig r(1024);   // + 1024 trim: a Transport stays pending two cycles
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  r.run();
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample - 1024)));   // runs from the next cycle
  r.run();
  REQUIRE(r.at(1, 0) == 0.5f);
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample + 1024)));   // the old one: due three cycles out
  r.io->setSuspended(id, true);
  r.io->requestSuspendAck(id, 1);
  r.run();
  CHECK(r.allZero(1));                          // the suspended cycle stopped the clock
  REQUIRE(r.io->suspendAck(id) == 1);
  r.io->setSuspended(id, false);                // the lift, then the recovery's first Transport, due at once
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample - 1024)));
  for (int i = 0; i < 5; ++i) {
    r.run();
    CHECK(r.at(1, 0) == 0.5f);                  // running from the recovery on, past the old Transport's due sample
    CHECK(r.at(1, kFrames - 1) == 0.5f);
  }
}

TEST_CASE("timeline hold (Task 12a): a full render ring at the hold is drained before the echo; the recovery then finds it empty") {
  Rig r;
  const uint32_t id = r.io->allocate();
  RenderRing& ring = r.io->renderRing(id);
  size_t pushed = 0;
  while (ring.push(setCv(id, 1, 0.25f))) ++pushed;
  CHECK(pushed == IoCore::kRenderDrainPerCycle);
  r.io->setSuspended(id, true);
  r.io->requestSuspendAck(id, 1);
  r.run();
  CHECK(ring.empty());
  CHECK(r.io->suspendAck(id) == 1);
  r.io->setSuspended(id, false);
  size_t again = 0;
  while (again < IoCore::kRenderDrainPerCycle && ring.push(setCv(id, 1, 0.5f))) ++again;
  CHECK(again == IoCore::kRenderDrainPerCycle);   // every recovery command finds room
}

TEST_CASE("timeline hold (Task 12a): several instances: each slot's hold and echo are its own") {
  Rig r;
  const uint32_t a = r.io->allocate();
  const uint32_t b = r.io->allocate();
  Command ca = clockPorts(a);
  Command cb = clockPorts(b);
  cb.port = out(4);
  cb.port2 = out(5);
  cb.port3 = out(6);
  REQUIRE(r.io->controlRing(a).push(ca));
  REQUIRE(r.io->controlRing(b).push(cb));
  r.run();
  REQUIRE(r.io->clockCount() == 2);
  REQUIRE(r.io->renderRing(a).push(transport(a, true, r.sample)));
  REQUIRE(r.io->renderRing(b).push(transport(b, true, r.sample)));
  r.run();
  REQUIRE(r.at(1, 0) == 0.5f);
  REQUIRE(r.at(4, 0) == 0.5f);
  r.io->setSuspended(a, true);
  r.io->requestSuspendAck(a, 1);
  r.run();
  CHECK(r.io->suspendAck(a) == 1);
  CHECK(r.io->suspendAck(b) == 0);
  CHECK(r.allZero(1));             // a's clock stopped
  CHECK(r.at(4, 0) == 0.5f);       // b's runs on
  r.io->setSuspended(b, true);
  r.io->requestSuspendAck(b, 1);
  r.io->requestSuspendAck(a, 2);   // a held again while still suspended
  r.run();
  CHECK(r.io->suspendAck(a) == 2);
  CHECK(r.io->suspendAck(b) == 1);
  CHECK(r.allZero(4));
}

TEST_CASE("timeline hold (Task 12a): a stop or a new epoch while a hold waits: reclaim() echoes it; an epoch change does not stop the echo") {
  Rig r;
  const uint32_t id = r.io->allocate();
  r.io->setSuspended(id, true);
  r.io->requestSuspendAck(id, 1);
  r.io->publishEpoch(kGen + 1, kFrames);   // a new generation (the producers' commands of the old one are dropped)
  r.run();
  CHECK(r.io->suspendAck(id) == 1);
  r.io->requestSuspendAck(id, 2);          // a hold whose cycle never comes: the device stops
  REQUIRE(r.io->renderRing(id).push(setCv(id, 1, 0.5f)));
  r.io->reclaim();                         // main, the consumer while stopped: rings cleared, renderer reset
  CHECK(r.io->suspendAck(id) == 2);
  CHECK(r.io->renderRing(id).empty());
  r.io->prepare(IoCore::StartParams{kRate, v01OutputTable(identityMap()), 0});
  r.io->publishEpoch(kGen, kFrames);
  r.io->requestSuspendAck(id, 3);
  r.run();                                 // restarted, still suspended: the io thread echoes as before
  CHECK(r.io->suspendAck(id) == 3);
  // A freed slot starts its next instance with no hold: a retirement no io cycle acknowledged (a zombie), freed by the
  // next stop's reclaim().
  r.io->requestSuspendAck(id, 4);
  REQUIRE_FALSE(r.io->retire(id, std::chrono::milliseconds(0)));
  r.io->reclaim();
  const uint32_t next = r.io->allocate();
  CHECK(next != id);
  CHECK((next & 15u) == (id & 15u));       // the same slot
  CHECK(r.io->suspendAck(next) == 0);
}

TEST_CASE("timeline hold (Task 12a): reclaim() clears the io core's filter ready flag (the tap waits while stopped)") {
  Rig r;
  for (int k = 0; k < 94; ++k) r.run();
  REQUIRE(r.io->timelineReadyFlag().load());
  r.io->reclaim();
  CHECK_FALSE(r.io->timelineReadyFlag().load());
}

TEST_CASE("timeline hold (Task 12a): each loss's reason is kept past the relock, the last one and a count per reason") {
  FrameLock lock;
  TimelineLossTally tally;
  LiveCycle c;
  c.generation = 1;
  c.frames = 256;
  c.rate = 48000.0;
  const int64_t P = 5'333'333;
  int64_t sample = 1000;
  uint64_t t = 1'000'000'000;
  const auto cycle = [&](int64_t skip = 0) {   // record first, then one 256-frame block 0.2 ms into the cycle
    sample += skip;
    c.startNanos = t;
    c.outputSample = sample;
    c.outputHostNanos = t + 2 * uint64_t(P);
    lock.onBlock(t + 200'000, 256, &c);
    tally.note(lock);
    sample += 256;
    t += uint64_t(P);
  };
  for (int k = 0; k < 4; ++k) cycle();
  REQUIRE(lock.locked());
  CHECK(tally.last == FrameLock::Unlock::None);
  c.generation = 2;              // a new timeline
  cycle();
  for (int k = 0; k < 3; ++k) cycle();
  REQUIRE(lock.locked());        // relocked: lastUnlock() reads none again, the tally keeps the reason
  CHECK(lock.lastUnlock() == FrameLock::Unlock::None);
  CHECK(tally.last == FrameLock::Unlock::NewTimeline);
  cycle(90);                     // a sample-time break (an overload's skip)
  cycle();
  for (int k = 0; k < 3; ++k) cycle();
  REQUIRE(lock.locked());
  CHECK(tally.last == FrameLock::Unlock::Dropout);
  CHECK(tally.byReason[size_t(FrameLock::Unlock::NewTimeline)] == 1);
  CHECK(tally.byReason[size_t(FrameLock::Unlock::Dropout)] == 1);
  CHECK(tally.byReason[size_t(FrameLock::Unlock::None)] == 0);
  CHECK(tally.seen == lock.losses());
  CHECK(lock.losses() == 2);
}

TEST_CASE("timeline hold (Task 12a): the tap's side of Live's IOProc, from cycle ownership, catch-up cycles included") {
  // Live at 64 frames; cycle k starts at start(k), its block 20 µs later (done within 93.5 µs). A late period of
  // D = 1.432 ms ends in a catch-up cycle that starts 93.5 µs after the last late one; its block, 100 µs later, reads the
  // previous record when the tap runs after Live: by age (193.5 µs < P) it would look like "before"; by ownership it is
  // "after".
  const uint64_t P = 1'333'333;
  for (bool tapFirst : {true, false}) {
    CAPTURE(tapFirst);
    TapOrderTally order;
    LiveCycle prev, cur;
    prev.generation = cur.generation = 1;
    prev.frames = cur.frames = 64;
    prev.rate = cur.rate = 48000.0;
    uint64_t start = 1'000'000'000;
    bool havePrev = false;
    for (int k = 0; k < 40; ++k) {
      uint64_t s = start;
      if (k >= 10 && k < 20) s += 1'432'000;          // late
      if (k == 20) s = start - P + 1'432'000 + 93'500;   // the catch-up cycle, back to back
      cur.startNanos = s;
      cur.outputSample = 1000 + k * 64;
      const LiveCycle* read = tapFirst ? &cur : (havePrev ? &prev : nullptr);
      order.note(s + (k == 20 ? 100'000 : 20'000), read);
      prev = cur;
      havePrev = true;
      start += P;
    }
    CHECK(order.before + order.after >= 37);
    if (tapFirst) CHECK(order.after == 0);
    else CHECK(order.before == 0);
  }
  TapOrderTally none;
  none.note(1'000, nullptr);   // a failed read: nothing
  CHECK(none.before + none.after == 0);
}

TEST_CASE("timeline hold (Task 12a): the tap counts starts before its own previous return, outliers more than 1 ms off, sample-time breaks and timestamp gaps") {
  LiveAnchorLock anchor;
  TapPublisher pub(anchor);
  CycleInfo c;
  c.frames = 64;
  c.sampleRate = 48000.0;
  c.timestampValid = true;
  c.outputSample = 1000;
  const uint64_t P = 1'333'333;
  uint64_t t = 5'000'000'000;
  uint64_t ret = 0;
  // The cycle `late` after the line; its start the actual wake (never before the previous return) unless `scheduled`;
  // the tap returns `callback` after it.
  const auto cycle = [&](uint64_t late, uint64_t callback, bool scheduled = false) {
    c.cycleStartNanos = scheduled ? t + late : std::max(t + late, ret);
    c.entryNanos = c.cycleStartNanos + 10'000;
    c.outputHostNanos = t + late + 2 * P;
    pub.publish(c, 1);
    ret = c.cycleStartNanos + callback;
    pub.returned(ret);
    c.outputSample += 64;
    t += P;
  };
  for (int k = 0; k < 900; ++k) cycle(0, 20'000);       // past the filter's warm-up
  CHECK(pub.earlyStarts() == 0);
  CHECK(pub.largeOutliers() == 0);
  for (int k = 0; k < 128; ++k) cycle(1'432'000, 20'000);   // a late period of 1.43 ms (8192 frames), the actual wake
  CHECK(pub.earlyStarts() == 0);                             // each start after the previous return
  CHECK(pub.largeOutliers() == 128);
  for (int k = 0; k < 4; ++k) cycle(0, 20'000);
  CHECK(pub.earlyStarts() == 0);   // the period's end: the next cycle starts at the late return, back to back
  cycle(0, 1'500'000);             // the tap's callback returns after the next scheduled start ...
  cycle(0, 20'000, true);          // ... and the next record reports that start: a driver reporting the scheduled start
  CHECK(pub.earlyStarts() == 1);
  CHECK(pub.breaks() == 0);
  c.outputSample += 90;          // a sample-time break (an overload's skip)
  cycle(0, 20'000);
  CHECK(pub.breaks() == 1);
  c.timestampValid = false;      // cycles with synthesised stamps: timestamp gaps, not breaks
  cycle(0, 20'000);
  cycle(0, 20'000);
  c.timestampValid = true;
  cycle(0, 20'000);              // continuing the synthesised samples: no break
  CHECK(pub.breaks() == 1);
  CHECK(pub.gaps() == 2);
  c.outputSample -= 32;          // a break right after a gap is still seen
  cycle(0, 20'000);
  CHECK(pub.breaks() == 2);
  LiveCycle rec;
  REQUIRE(anchor.tryRead(rec));
  CHECK(rec.breaks == 2);        // published with the record
  CHECK(rec.gaps == 2);
  anchor.invalidate();
  REQUIRE(anchor.tryRead(rec));
  CHECK(rec.breaks == 2);        // kept through invalidate(), like the rest
  CHECK(rec.gaps == 2);
  pub.returned(t + 10 * P);   // a new generation forgets the previous return
  c.cycleStartNanos = t;
  c.outputHostNanos = t + 2 * P;
  pub.publish(c, 2);
  CHECK(pub.earlyStarts() == 1);
}

TEST_CASE("timeline hold (Task 12a): only an observed sample discontinuity is a break; the origin comes from a valid cycle") {
  // The tap's first cycle, and the first after a tap restart, may come without valid timestamps (the client synthesises
  // their samples from nothing: 0). The origin is taken from the first valid cycle, so a continuous device counts no
  // break; gaps then advance it by their frames, whatever sample was synthesised.
  LiveAnchorLock anchor;
  TapPublisher pub(anchor);
  CycleInfo c;
  c.frames = 64;
  c.sampleRate = 48000.0;
  uint64_t t = 5'000'000'000;
  int64_t device = 936;   // the device's real sample time
  const auto cycle = [&](bool valid, uint32_t gen, int64_t synthesised = 0) {
    c.timestampValid = valid;
    c.outputSample = valid ? device : synthesised;
    c.cycleStartNanos = t;
    c.entryNanos = t + 10'000;
    c.outputHostNanos = t + 2'666'667;
    pub.publish(c, gen);
    device += 64;
    t += 1'333'333;
  };
  cycle(false, 1);                                   // startup: an invalid first cycle (synthesised 0)
  for (int k = 0; k < 10; ++k) cycle(true, 1);       // continuous from 1000 on
  CHECK(pub.breaks() == 0);
  CHECK(pub.gaps() == 1);
  for (int k = 0; k < 3; ++k) cycle(false, 1, 12345);   // a run of gaps with an unrelated synthesised sample
  cycle(true, 1);                                    // continuous with the expected advance: no break
  CHECK(pub.breaks() == 0);
  cycle(false, 1);
  device += 90;                                      // the device skipped 90 frames behind the gap
  cycle(true, 1);
  CHECK(pub.breaks() == 1);                          // seen across the gap, once
  cycle(true, 1);
  CHECK(pub.breaks() == 1);
  cycle(false, 2);                                   // a tap restart whose first cycle is invalid
  device += 5000;                                    // (the device ran on meanwhile)
  for (int k = 0; k < 10; ++k) cycle(true, 2);
  CHECK(pub.breaks() == 1);                          // a new generation starts afresh: no break
  device -= 32;                                      // a real break afterwards counts exactly once
  for (int k = 0; k < 5; ++k) cycle(true, 2);
  CHECK(pub.breaks() == 2);
  c.sampleRate = 44100.0;                            // a rate change within a generation with continuous samples: none
  for (int k = 0; k < 5; ++k) cycle(true, 2);
  CHECK(pub.breaks() == 2);
  CHECK(pub.gaps() == 6);
}

TEST_CASE("timeline hold (Task 12a): a timestamp gap and an omitted Live block: a Dropout the tap does not corroborate") {
  // Live's device runs on with continuous samples; one cycle comes without valid timestamps (the tap publishes nothing for
  // it) and Live skips our block in one cycle: FrameLock's window over the two cycles holds one block, a Dropout. The tap
  // saw no sample-time break (its gap count moves instead), so Gate D does not exempt this loss.
  LiveAnchorLock anchor;
  TapPublisher pub(anchor);
  FrameLock lock;
  TimelineLossTally tally;
  CycleInfo c;
  c.frames = 64;
  c.sampleRate = 48000.0;
  c.outputSample = 1000;
  const uint64_t P = 1'333'333;
  uint64_t t = 5'000'000'000;
  for (int k = 0; k < 1200; ++k) {
    c.timestampValid = k != 1100;
    c.cycleStartNanos = t;
    c.entryNanos = t + 10'000;
    c.outputHostNanos = t + 2 * P;
    pub.publish(c, 1);
    pub.returned(t + 20'000);
    LiveCycle read;
    const bool ok = anchor.tryRead(read);
    if (k != 1101) lock.onBlock(t + 100'000, 64, ok && read.generation != 0 ? &read : nullptr);   // Live skipped block 1101
    tally.note(lock);
    c.outputSample += 64;
    t += P;
  }
  CHECK(lock.losses() == 1);
  CHECK(tally.byReason[size_t(FrameLock::Unlock::Dropout)] == 1);
  CHECK(lock.locked());   // relocked since
  CHECK(pub.breaks() == 0);
  CHECK(pub.gaps() == 1);
}

// ---- the plug-in's sequence ----

namespace {

RoleSettings voice(uint32_t generation) {
  RoleSettings s;
  s.serial = 1;
  s.generation = generation;
  s.role = Role::Voice;
  s.voice[0].pitchPort = out(4);
  s.voice[0].gatePort = out(5);
  return s;
}

// Live's device: F-frame cycles at 48 kHz on the rig's host clock (the rig's device, not Live's, runs 512-frame cycles);
// one Live block per cycle, rendered x after the IO thread's actual wake (the record's start, `inNow`, as the Clarett
// reports it). Live plays (120 BPM): the producer sends a Transport every block; the instance's clock runs on ES-8 outs
// 1-3 (run on out 2, channel 1), its voice's gate on out 5 (channel 4). Each block runs ProcessBlock's sequence: the echo
// read first, timelineBlock(), performTimelineAction(), the producer's commands stamped and pushed, then the assembler's.
// The device renders after every 512 / F Live cycles.
struct Plugin {
  Rig r;
  uint32_t id{0};
  FrameLock lock;
  SuspensionGate gate;
  BlockProducer producer;
  BlockAssembler assembler;
  SettingsRing settings;
  MidiRing midi;
  uint32_t F{256};
  uint64_t base{0};
  uint32_t generation{3};
  int64_t x{300'000};
  int64_t deltaNanos{30'000'000};   // commands due 30 ms after their Live sample: ahead of the device's buffers
  bool ignoreEcho{false};           // a lift that does not wait for the io thread (shows what the echo prevents)
  int suspends{0}, lifts{0}, waits{0};
  int64_t lastSuspend{-1}, lastLift{-1};
  uint64_t liftTransportDue{0};     // the first Transport after the newest lift: its due host time
  int64_t phase{0};                 // the device renders after Live cycle k when (k + 1 + phase) % (512 / F) == 0
  std::vector<int> pushes;          // per Live block: the commands this instance tried to push (producer and assembler)
  std::vector<int64_t> ioAfter;     // per device buffer: the Live block it rendered after
  std::vector<uint32_t> echoAfter;  // per device buffer: the slot's echo right after it
  struct Buffer { uint64_t start, end; bool runStart, runEnd; };
  std::vector<Buffer> buffers;      // every device buffer rendered: its output span in host time and the clock's run line

  explicit Plugin(uint32_t frames = 256) : F(frames) {
    id = r.io->allocate();
    base = r.nanos;
    REQUIRE(settings.push(voice(kGen)));
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  }
  double P() const { return double(F) * 1e9 / 48000.0; }
  uint64_t start(int64_t k) const { return base + uint64_t(std::llround(double(k) * P())); }
  void cycle(int64_t k, std::vector<MidiEvent> events = {}, bool renderedOffline = false) {
    LiveCycle c;
    c.generation = generation;
    c.startNanos = start(k);
    c.outputSample = 1000 + k * int64_t(F);
    c.outputHostNanos = start(k + 2);
    c.frames = F;
    c.rate = 48000.0;
    const uint64_t h = start(k) + uint64_t(x);
    const uint32_t ackSeen = r.io->suspendAck(id);
    const TimelineBlock tb = timelineBlock(lock, gate, true, renderedOffline, false, h, int(F), &c,
                                           SuspensionGate::offlineLiftFrames(int(F), 48000.0),
                                           ignoreEcho ? gate.holdSequence() : ackSeen);
    const bool lifted = performTimelineAction(*r.io, id, gate, tb);
    if (tb.action == Action::Suspend) { ++suspends; lastSuspend = k; }
    if (lifted) { ++lifts; lastLift = k; liftTransportDue = 0; }
    if (tb.action == Action::None && r.io->suspended(id)) ++waits;
    RenderRing& ring = r.io->renderRing(id);
    BlockInput in;
    in.instanceId = id;
    in.generation = kGen;
    in.hostBlockSize = int(F);
    in.cycleReadOk = true;
    in.cycleValid = true;
    in.cycleGeneration = kGen;
    in.cycleSample = r.sample;
    in.deviceMaxFrames = kMaxFrames;
    in.nFrames = int(F);
    in.offline = tb.offline;
    in.playing = true;
    in.active = true;
    in.ppq = double(k) * double(F) / 48000.0 * 2.0;
    in.tempo = 120.0;
    in.rate = ClockRate::Quarter;
    in.hostNanos = h;
    in.foreign = true;
    BlockOutput out = producer.process(in);
    if (tb.lock.locked)
      for (int i = 0; i < out.count; ++i) stampAtHost(out.commands[i], tb.lock.cycle, tb.lock.liveSample, deltaNanos);
    if (int64_t(pushes.size()) <= k) pushes.resize(size_t(k + 1), 0);
    pushes[size_t(k)] += out.count;
    for (int i = 0; i < out.count; ++i) {
      if (out.commands[i].type == CommandType::Transport && lastLift >= 0 && liftTransportDue == 0)
        liftTransportDue = out.commands[i].hostNanos;
      if (ring.push(out.commands[i]) && i == out.configIndex) producer.configSent(out.commands[i]);
    }
    for (const MidiEvent& e : events) REQUIRE(midi.push(e));
    BlockAssembler::Input ain;
    ain.instanceId = id;
    ain.generation = kGen;
    ain.hostNanos = h;
    ain.offline = tb.offline;
    ain.lifted = lifted;
    if (tb.lock.locked) {
      ain.live = &tb.lock.cycle;
      ain.liveSample = tb.lock.liveSample;
      ain.deltaNanos = deltaNanos;
    }
    const BlockAssembler::Result ar = assembler.process(ain, settings, midi, ring);
    pushes[size_t(k)] += ar.pushed + ar.failed;
    if ((k + 1 + phase) % int64_t(512 / F) == 0) {
      const CycleInfo ci = r.run();
      buffers.push_back(Buffer{ci.outputHostNanos, ci.outputHostNanos + kCycleNanos, r.at(1, 0) != 0.f, r.at(1, kFrames - 1) != 0.f});
      ioAfter.push_back(k);
      echoAfter.push_back(r.io->suspendAck(id));
    }
  }
  bool high(int ch) const { return r.at(ch, 0) != 0.f && r.at(ch, kFrames - 1) != 0.f; }
  bool gateHigh() const { return high(4); }
  bool running() const { return high(1); }
};

}  // namespace

TEST_CASE("timeline hold (Task 12a): a hold and its relock between two io cycles: the lift waits for the io thread, which stops the clock") {
  // Live at 64 frames against a 512-frame destination: a genuine loss (a new Live timeline) held for one Live block and
  // relocked before the io thread's next cycle. A lift at the relock would skip the io thread's suspended cycle, so the
  // clock would never stop and the Transports stamped before the loss would survive (ignoreEcho shows it). Here the lift waits for the echo: the io cycle after the loss sees the slot suspended (the stop, the
  // silence, the routes' fade, the old Transports dropped), the first Live block after it lifts, and the clock runs again
  // only from the recovery's first Transport.
  for (bool ignoreEcho : {false, true}) {
    CAPTURE(ignoreEcho);
    Plugin p(64);
    p.x = 100'000;
    p.ignoreEcho = ignoreEcho;
    int64_t k = 0;
    for (; k < 64; ++k) p.cycle(k);   // eight device buffers: locked, playing, Transports pending 30 ms ahead
    REQUIRE(p.lock.locked());
    REQUIRE(p.running());
    REQUIRE(p.lifts == 1);            // the start: held until the first lock, lifted once the io thread had seen it
    // Live cycles 64..71 make up the next device buffer: the loss at 65 (held), relocked at 66 (the record of 66 confirms 65).
    p.cycle(k++);
    p.generation = 4;
    p.waits = 0;
    p.cycle(k++);
    CHECK(p.lock.losses() == 1);
    CHECK(p.lock.lastUnlock() == FrameLock::Unlock::NewTimeline);
    for (; k < 72; ++k) p.cycle(k);   // the device renders after cycle 71
    const size_t handled = p.buffers.size() - 1;   // the device buffer rendered after cycle 71
    if (ignoreEcho) {
      CHECK(p.lifts == 2);                         // lifted at 66, before the io thread looked
      CHECK(p.lastLift == 66);
      CHECK(p.buffers[handled].runStart);          // the clock never stopped
      continue;
    }
    CHECK(p.lifts == 1);
    CHECK(p.waits == 6);                           // 66..71: relocked, waiting for the echo ...
    for (int64_t j = 65; j < 72; ++j) CHECK(p.pushes[size_t(j)] == 0);   // ... and pushing nothing
    CHECK_FALSE(p.buffers[handled].runStart);      // the io thread stopped the clock in that buffer
    CHECK_FALSE(p.buffers[handled].runEnd);
    p.cycle(k++);                                  // 72: the echo is in
    CHECK(p.lifts == 2);
    CHECK(p.lastLift == 72);
    REQUIRE(p.liftTransportDue != 0);
    for (; k < 72 + 8 * 8; ++k) p.cycle(k);
    for (size_t i = handled; i < p.buffers.size(); ++i) {
      CAPTURE(i);
      if (p.buffers[i].end <= p.liftTransportDue) CHECK_FALSE(p.buffers[i].runEnd);   // stopped until the recovery's Transport
      if (p.buffers[i].start >= p.liftTransportDue) CHECK(p.buffers[i].runStart);    // running from it on
    }
    CHECK(p.running());
    // The added silence: the lift came one Live block after the io cycle that echoed (at most one destination cycle plus
    // one Live block after the hold's request).
    CHECK(p.lastLift - 66 <= 512 / 64);
  }
}

TEST_CASE("timeline hold (Task 12a): from the hold's opening to its lift the instance pushes nothing, wherever the io cycle falls") {
  // Relocked but waiting for the echo, the instance stays offline: nothing of it enters the ring, so the io thread's
  // empty check cannot be defeated and no push can fall between the check and the echo. Live 64 / destination 512, the
  // loss at block 65 (its request), the relock at 66; the destination's cycle falls after each of the eight positions in
  // turn. The first io cycle after the request echoes it, the next Live block lifts and pushes the recovery: at most one
  // destination cycle plus one Live block after the request.
  for (int64_t phase = 0; phase < 8; ++phase) {
    CAPTURE(phase);
    Plugin p(64);
    p.x = 100'000;
    p.phase = phase;
    int64_t k = 0;
    for (; k < 65; ++k) p.cycle(k);
    REQUIRE(p.lock.locked());
    REQUIRE(p.pushes[64] > 0);   // playing: a Transport every block
    p.generation = 4;
    const size_t ioBefore = p.ioAfter.size();
    for (; k < 65 + 24; ++k) p.cycle(k);
    CHECK(p.lastSuspend == 65);
    REQUIRE(p.lastLift > 65);
    for (int64_t j = 65; j < p.lastLift; ++j) {
      CAPTURE(j);
      CHECK(p.pushes[size_t(j)] == 0);   // held, then relocked and waiting: nothing of this instance enters the ring
    }
    CHECK(p.pushes[size_t(p.lastLift)] > 0);   // the lift block's own recovery commands come first
    REQUIRE(p.ioAfter.size() > ioBefore);
    const int64_t echoIo = p.ioAfter[ioBefore];   // the first destination cycle after the request
    CHECK(p.echoAfter[ioBefore] == p.gate.holdSequence());
    CHECK(p.lastLift == echoIo + 1);
    CHECK(p.lastLift - 65 <= 512 / 64);          // one destination cycle (8 Live blocks here) at most, then one block
    int64_t expectIo = 65;
    while ((expectIo + 1 + phase) % 8 != 0) ++expectIo;
    CHECK(echoIo == expectIo);                    // the io cycle right after the request's block, or the next one
  }
}

TEST_CASE("timeline hold (Task 12a): a genuine loss with a note held: the note is cut, the lift comes with the relock and the echo") {
  Plugin p;   // Live 256 frames, two blocks per device buffer
  int64_t k = 0;
  for (; k < 20; ++k) p.cycle(k);
  REQUIRE(p.lock.locked());
  p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
  for (; k < 30; ++k) p.cycle(k);
  REQUIRE(p.gateHigh());
  REQUIRE(p.assembler.activeVoices() == 1);
  const int lifts = p.lifts;
  p.generation = 4;   // a new Live timeline (a tap restart)
  p.cycle(k++);
  CHECK(p.lock.losses() == 1);
  CHECK(p.r.io->suspended(p.id));
  for (; k < 40; ++k) p.cycle(k);
  CHECK(p.lifts == lifts + 1);
  CHECK(p.lastLift - 30 <= 4);            // the relock's records and the io cycle's echo (Task 12 as committed: 47 blocks later)
  CHECK(p.r.at(4, kFrames - 1) == 0.f);   // the held note was cut by the suspension and is not re-sounded (Decision 28)
  CHECK(p.assembler.activeVoices() == 0);
  p.cycle(k++, {MidiEvent{0, 0x90, 62, 100}});   // a new note after the lift sounds
  for (int i = 0; i < 9; ++i) p.cycle(k++);
  CHECK(p.gateHigh());
  CHECK(p.running());
  CHECK_FALSE(p.r.io->suspended(p.id));
}

TEST_CASE("timeline hold (Task 12a): Live's freeze on a foreign engine still waits 0.25 s of real time after the relock") {
  Plugin p;
  int64_t k = 0;
  for (; k < 20; ++k) p.cycle(k);
  REQUIRE(p.lock.locked());
  const int lifts = p.lifts;
  for (int i = 0; i < 6; ++i) p.cycle(k++, {}, true);   // the freeze's offline render
  int64_t firstLocked = -1;
  for (; k < 120 && p.lifts == lifts; ++k) {
    p.cycle(k);
    if (firstLocked < 0 && p.lock.locked()) firstLocked = k;
  }
  REQUIRE(firstLocked > 0);
  CHECK(p.lifts == lifts + 1);
  CHECK(p.lastLift - firstLocked == 46);   // 47 locked blocks of 256 frames: offlineLiftFrames (12000), as Task 12's code
}

TEST_CASE("timeline hold (Task 12a): the same-device path never opens a hold or asks for an echo") {
  Rig r;
  const uint32_t id = r.io->allocate();
  FrameLock lock;
  SuspensionGate g;
  const int64_t need = SuspensionGate::offlineLiftFrames(256, 48000.0);
  int lifts = 0;
  for (int k = 0; k < 60; ++k) {
    const bool offline = k >= 5 && k < 10;
    const TimelineBlock tb = timelineBlock(lock, g, false, offline, false, r.nanos + uint64_t(k) * 5'333'333, 256, nullptr, need,
                                           r.io->suspendAck(id));
    CHECK_FALSE(tb.held);
    CHECK(tb.offline == offline);
    CHECK_FALSE(tb.lock.locked);
    if (performTimelineAction(*r.io, id, g, tb)) {
      ++lifts;
      CHECK(k == 10 + 46);   // the offline render's 0.25 s, as M6
    }
  }
  CHECK(lifts == 1);
  CHECK(g.holdSequence() == 0);
  CHECK(r.io->suspendAck(id) == 0);
}
