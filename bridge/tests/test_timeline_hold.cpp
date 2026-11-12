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
#include "resound_test_access.h"
#include "test_scale.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>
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
  CHECK(pub.periodPpm() == 0.0);                         // Gate D rerun: nothing filtered yet
  CHECK(pub.lastRestart() == TimelineFilter::Restart::None);
  for (int k = 0; k < 900; ++k) cycle(0, 20'000);       // past the filter's warm-up
  CHECK(pub.earlyStarts() == 0);
  CHECK(pub.largeOutliers() == 0);
  // Gate D rerun: the filter's period (1'333'333 ns per 64 frames at 48 kHz: -0.25 ppm) and the rule of its newest line.
  CHECK(pub.periodPpm() == doctest::Approx(-0.25).epsilon(0.02));
  CHECK(pub.lastRestart() == TimelineFilter::Restart::Start);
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
  BlockGap blockGap;                // Task 12b: a gap in the instance's blocks
  uint64_t midiEpoch{0};            // Task 12b: ProcessMidiMsg's epoch, bumped by each dropped event
  // ProcessMidiMsg: an event while bypassed, or one the full ring refuses, is dropped (a new epoch); otherwise it is
  // queued under the current epoch. Returns whether it was queued.
  bool midiIn(MidiEvent e, bool bypassed = false) {
    e.epoch = midiEpoch;
    if (!bypassed && midi.push(e)) return true;
    ++midiEpoch;
    return false;
  }
  void drop() { midiIn(MidiEvent{0, 0xb0, 7, 0}, true); }   // an event dropped while bypassed
  // Task 12b: runs after the block's epoch load, before its drain (MIDI arriving on the host's MIDI thread meanwhile).
  std::function<void()> duringDrain;
  // Task 12c: the clock's outputs over every rendered frame: clock rises (ES-8 out 1), reset rises (out 3), and frames with
  // the run line (out 2) low after it first rose; the clock rate the producer sends; a sample-time break of Live's device
  // from cycle skipFrom on (the device skipped skipFrames: host time and sample time both jump, Live's rendering does not).
  ClockRate rate{ClockRate::Quarter};
  int clockRises{0}, resetRises{0}, runLowFrames{0};
  bool lastClock{false}, lastReset{false}, runStarted{false};
  int64_t skipFrom{INT64_MAX}, skipFrames{0};
  int suspends{0}, lifts{0}, waits{0};
  int64_t lastSuspend{-1}, lastLift{-1};
  uint64_t liftTransportDue{0};     // the first Transport after the newest lift: its due host time
  int64_t phase{0};                 // the device renders after Live cycle k when (k + 1 + phase) % (512 / F) == 0
  std::vector<int> pushes;          // per Live block: the commands this instance tried to push (producer and assembler)
  std::vector<int64_t> ioAfter;     // per device buffer: the Live block it rendered after
  std::vector<uint32_t> echoAfter;  // per device buffer: the slot's echo right after it
  struct Buffer { uint64_t start, end; bool runStart, runEnd, gateEnd, gateStart; };
  std::vector<Buffer> buffers;      // every device buffer rendered: its output span in host time and the clock's run line

  // Task 12e: the re-sound is off in production (kResoundAtLift); the fixture drives it on unless told otherwise.
  explicit Plugin(uint32_t frames = 256, bool resound = true) : F(frames) {
    BlockAssemblerTestAccess::setResound(assembler, resound);
    id = r.io->allocate();
    base = r.nanos;
    REQUIRE(settings.push(voice(kGen)));
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  }
  double P() const { return double(F) * 1e9 / 48000.0; }
  uint64_t start(int64_t k) const {
    return base + uint64_t(std::llround((double(k) * double(F) + double(k >= skipFrom ? skipFrames : 0)) * 1e9 / 48000.0));
  }
  void cycle(int64_t k, std::vector<MidiEvent> events = {}, bool renderedOffline = false) {
    LiveCycle c;
    c.generation = generation;
    c.startNanos = start(k);
    c.outputSample = 1000 + k * int64_t(F) + (k >= skipFrom ? skipFrames : 0);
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
    in.rate = rate;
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
    for (const MidiEvent& e : events) REQUIRE(midiIn(e));
    BlockAssembler::Input ain;
    ain.instanceId = id;
    ain.generation = kGen;
    ain.hostNanos = h;
    ain.offline = tb.offline;
    ain.lifted = lifted;
    ain.held = tb.holding;                 // Task 12b, as ProcessBlock
    ain.resound = lifted && tb.endsHold;
    ain.gap = blockGap.note(h, blockGapNanos(int(F), 48000.0));   // Task 12b, as ProcessBlock
    ain.midiEpoch = midiEpoch;
    if (duringDrain) std::exchange(duringDrain, nullptr)();
    if (tb.lock.locked) {
      ain.live = &tb.lock.cycle;
      ain.liveSample = tb.lock.liveSample;
      ain.deltaNanos = deltaNanos;
    }
    const BlockAssembler::Result ar = assembler.process(ain, settings, midi, ring);
    pushes[size_t(k)] += ar.pushed + ar.failed;
    device(k);
  }
  // The device renders after every 512 / F Live cycles (called by cycle(), or alone for a cycle with no block: a stall).
  void device(int64_t k) {
    if ((k + 1 + phase) % int64_t(512 / F) == 0) {
      const CycleInfo ci = r.run();
      for (int f = 0; f < kFrames; ++f) {
        const bool clk = r.at(0, f) != 0.f, rst = r.at(2, f) != 0.f, run = r.at(1, f) != 0.f;
        if (clk && !lastClock) ++clockRises;
        if (rst && !lastReset) ++resetRises;
        if (run) runStarted = true;
        else if (runStarted) ++runLowFrames;
        lastClock = clk;
        lastReset = rst;
      }
      buffers.push_back(Buffer{ci.outputHostNanos, ci.outputHostNanos + kCycleNanos, r.at(1, 0) != 0.f, r.at(1, kFrames - 1) != 0.f,
                               r.at(4, kFrames - 1) != 0.f, r.at(4, 0) != 0.f});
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
    p.cycle(k++);                                  // 72: the echo is in
    CHECK(p.lifts == 2);
    CHECK(p.lastLift == 72);
    REQUIRE(p.liftTransportDue != 0);
    for (; k < 72 + 8 * 8; ++k) p.cycle(k);
    CHECK(p.running());   // (the clock through the hold: Task 12c's cases)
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

TEST_CASE("timeline hold (Task 12b): a genuine loss with a note held: the gate drops with the hold and rises once after the lift") {
  Plugin p;   // Live 256 frames, two blocks per device buffer
  int64_t k = 0;
  for (; k < 20; ++k) p.cycle(k);
  REQUIRE(p.lock.locked());
  p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
  for (; k < 30; ++k) p.cycle(k);
  REQUIRE(p.gateHigh());
  REQUIRE(p.assembler.activeVoices() == 1);
  const int lifts = p.lifts;
  const size_t before = p.buffers.size();
  p.generation = 4;   // a new Live timeline (a tap restart)
  p.cycle(k++);
  CHECK(p.lock.losses() == 1);
  CHECK(p.r.io->suspended(p.id));
  for (; k < 50; ++k) p.cycle(k);
  CHECK(p.lifts == lifts + 1);
  CHECK(p.lastLift - 30 <= 4);            // the relock's records and the io cycle's echo
  CHECK(p.assembler.activeVoices() == 1);  // the producer kept the note through the hold
  int lowToHigh = 0;
  bool sawLow = false;
  for (size_t i = before; i < p.buffers.size(); ++i) {
    if (!p.buffers[i].gateEnd) sawLow = true;
    if (i > before && !p.buffers[i - 1].gateEnd && p.buffers[i].gateEnd) ++lowToHigh;
  }
  CHECK(sawLow);                           // the suspension lowered the gate: the envelope starts again
  CHECK(lowToHigh == 1);                   // raised once, after the lift (the re-sound's gate-on, Δ after the lift)
  // The audible gap: the gate's output is low from the io cycle that saw the suspension (its first frame) to the re-sound's
  // gate-on, which is due Δ (30 ms here) after the lift block's Live sample: at least Δ, at most the hold plus Δ plus a
  // device buffer either side. The suspension itself lifted within the hold (two blocks of 256, 10.67 ms).
  uint64_t lowFrom = 0, highAgain = 0;
  for (size_t i = before; i < p.buffers.size(); ++i) {
    if (lowFrom == 0 && !p.buffers[i].gateStart) lowFrom = p.buffers[i].start;
    if (lowFrom != 0 && highAgain == 0 && p.buffers[i].gateEnd) highAgain = p.buffers[i].end;
  }
  REQUIRE(lowFrom != 0);
  REQUIRE(highAgain != 0);
  const uint64_t hold = uint64_t(p.lastLift - 30) * uint64_t(std::llround(p.P()));
  CHECK(highAgain - lowFrom >= uint64_t(p.deltaNanos));
  CHECK(highAgain - lowFrom <= hold + uint64_t(p.deltaNanos) + 3 * kCycleNanos);
  CHECK(p.gateHigh());
  CHECK(p.running());                      // the clock again from the next Transport
  p.cycle(k++, {MidiEvent{0, 0x80, 60, 0}});   // its note-off lands as usual
  for (int i = 0; i < 12; ++i) p.cycle(k++);
  CHECK(p.r.at(4, kFrames - 1) == 0.f);
  CHECK_FALSE(p.r.io->suspended(p.id));
}

TEST_CASE("timeline hold (Task 12b): the lift block fits the held-block budget: four-voice mono, an Octave change, a release") {
  // The largest voice layout (four voices in Mono unison, velocity and mod mapped) stamped for a foreign timeline (Task 13
  // caps such a block's voice commands at kHeldVoiceCommands, 21, with a 9-command reserve per MIDI event in this layout):
  // two keys held into the hold, the Octave changed during it, the upper key released in the lift block. The lift block
  // carries the Silence, then 10 voice commands (the release folded in), nothing dropped, every voice back on the lower
  // note; its next block's release lowers the gates.
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  BlockAssemblerTestAccess::setResound(a, true);   // Task 12e: these cases drive the re-sound
  SettingsRing settings;
  MidiRing midi;
  RoleSettings s;
  s.serial = 1;
  s.generation = kGen;
  s.role = Role::Voice;
  s.voices = 4;
  s.mode = VoiceMode::Mono;
  for (int v = 0; v < 4; ++v) {
    s.voice[size_t(v)].pitchPort = out(1 + v);
    s.voice[size_t(v)].gatePort = PortId{V01Port::Es5Gate, uint8_t(1 + v)};
  }
  s.velocityPort = out(5);
  s.modPort = out(6);
  REQUIRE(settings.push(s));
  LiveCycle live;
  live.generation = 1;
  live.frames = 256;
  live.rate = 48000.0;
  live.outputHostNanos = r.nanos;
  RenderRing& ring = r.io->renderRing(id);
  int octave = 0;
  const auto block = [&](std::vector<MidiEvent> evs, bool held, bool lifted) {
    for (const MidiEvent& e : evs) REQUIRE(midi.push(e));
    BlockAssembler::Input in;
    in.instanceId = id;
    in.generation = kGen;
    in.hostNanos = r.nanos;
    in.offline = held;
    in.held = held;
    in.lifted = lifted;
    in.resound = lifted;
    in.octave = octave;
    if (!held) {
      in.live = &live;
      in.liveSample = 0;
      in.deltaNanos = 30'000'000;
    }
    a.process(in, settings, midi, ring);
    int pushed = 0, gateOn = 0, gateOff = 0;
    Command c;
    while (ring.pop(c)) {
      ++pushed;
      if (c.type == CommandType::SetGate) (c.value != 0.f ? gateOn : gateOff)++;
    }
    return std::array<int, 3>{pushed, gateOn, gateOff};
  };
  block({MidiEvent{0, 0x90, 60, 100}}, false, false);
  block({MidiEvent{0, 0x90, 64, 100}}, false, false);
  octave = 1;
  for (int k = 0; k < 3; ++k) CHECK(block({}, true, false)[0] == 0);
  const std::array<int, 3> lift = block({MidiEvent{0, 0x80, 64, 0}}, false, true);
  CHECK(lift[0] == 1 + 10);   // the Silence, then the voice producer's 10 (no CV slot mapped: the CV producer sends none)
  CHECK(lift[1] == 4);
  CHECK(lift[2] == 0);
  CHECK(a.overflow() == 0);
  CHECK(a.activeVoices() == 1);
  const std::array<int, 3> release = block({MidiEvent{0, 0x80, 60, 0}}, false, false);
  CHECK(release[2] == 4);   // the last key's release lowers every pair
  CHECK(a.activeVoices() == 0);
}

namespace {
// Task 12b: one assembler of a voice instance stamped for a foreign timeline (Task 13's cap applies there once it lands):
// a block's MIDI tagged with its epoch, and what the block pushed.
struct LiftRig {
  Rig r;
  uint32_t id{0};
  LiveCycle live;
  explicit LiftRig() {
    id = r.io->allocate();
    live.generation = 1;
    live.frames = 256;
    live.rate = 48000.0;
    live.outputHostNanos = r.nanos;
  }
  struct Pushed { int count{0}, silences{0}, gateOn{0}, gateOff{0}; };
  // The ports' levels as the renderer leaves them (renderer.cpp): SetCv sets a CV level, SetGate a gate level; the
  // Silence lowers every output that is a gate and holds every CV level. Indexed by port ordinal (ES-8 1-8, ES-5 1-8).
  struct Out { float level{0.f}; bool gate{false}; };
  std::array<Out, 16> outs{};
  static size_t slot(PortId p) { return size_t(p.ordinal); }
  void apply(const Command& c) {
    if (c.type == CommandType::Silence) {
      for (Out& o : outs) if (o.gate) o.level = 0.f;
    } else if (c.type == CommandType::SetCv) {
      outs.at(slot(c.port)) = Out{c.value, false};
    } else if (c.type == CommandType::SetGate) {
      outs.at(slot(c.port)) = Out{c.value, true};
    }
  }
  Pushed block(BlockAssembler& a, SettingsRing& settings, MidiRing& midi, const std::vector<MidiEvent>& evs, uint64_t epoch,
               bool held, bool lifted, bool reset = false, bool gap = false, int octave = 0) {
    for (MidiEvent e : evs) { e.epoch = epoch; REQUIRE(midi.push(e)); }
    BlockAssembler::Input in;
    in.instanceId = id;
    in.generation = kGen;
    in.hostNanos = r.nanos;
    in.offline = held;
    in.held = held;
    in.lifted = lifted;
    in.resound = lifted;
    in.resetPending = reset;
    in.gap = gap;
    in.midiEpoch = epoch;
    in.octave = octave;
    if (!held) {
      in.live = &live;
      in.liveSample = 0;
      in.deltaNanos = 30'000'000;
    }
    const BlockAssembler::Result res = a.process(in, settings, midi, r.io->renderRing(id));
    REQUIRE(res.failed == 0);
    Pushed p;
    Command c;
    while (r.io->renderRing(id).pop(c)) {
      apply(c);
      ++p.count;
      if (c.type == CommandType::Silence) ++p.silences;
      if (c.type == CommandType::SetGate) (c.value != 0.f ? p.gateOn : p.gateOff)++;
    }
    return p;
  }
};

// Port maps: A, pitch on ES-8 1-4, gates on ES-5 1-4, velocity on ES-8 5, mod on 6; B, gates on ES-8 1-4 (A's pitch
// outputs), pitch on 5-8, no velocity or mod; C, as A with voice 1's pitch on ES-8 7 and its gate on ES-8 1.
enum class Ports { A, B, C };
RoleSettings voiceLayout(int voices, VoiceMode mode, bool legato, bool velocity, bool mod, int calibrating, uint32_t serial,
                         Ports ports = Ports::A) {
  RoleSettings s;
  s.serial = serial;
  s.generation = kGen;
  s.role = Role::Voice;
  s.voices = voices;
  s.mode = mode;
  s.legato = legato;
  for (int v = 0; v < 4; ++v) {
    RoleSettings::Voice& vs = s.voice[size_t(v)];
    vs.pitchPort = ports == Ports::B ? out(5 + v) : out(1 + v);
    vs.gatePort = ports == Ports::B ? out(1 + v) : PortId{V01Port::Es5Gate, uint8_t(1 + v)};
    vs.calibrating = v == calibrating;
  }
  if (ports == Ports::C) { s.voice[0].pitchPort = out(7); s.voice[0].gatePort = out(1); }
  if (velocity && ports != Ports::B) s.velocityPort = out(5);
  if (mod && ports != Ports::B) s.modPort = out(6);
  return s;
}
// The CV role on ES-8 1-4 (map A's pitch outputs, map B's gates).
RoleSettings cvLayout(uint32_t serial) {
  RoleSettings s;
  s.serial = serial;
  s.generation = kGen;
  s.role = Role::Cv;
  for (int i = 0; i < 4; ++i) s.cv[size_t(i)].port = out(1 + i);
  return s;
}
}  // namespace

TEST_CASE("timeline hold (Task 12b): a new MIDI epoch in the lift block (Codex's capped case): one emission path, nothing left high") {
  // Four voices in Mono unison, velocity and mod mapped, stamped for a foreign timeline; a key held into the hold; the lift
  // block brings a new epoch (a bypass dropped an event) with a fresh note-on and its note-off. The held key is forgotten,
  // the fresh note folded in and released: the Silence, then 4 pitches, the 4 gates stated low, the velocity and the mod
  // value; no gate raised, none left high, nothing dropped (before, the resync's 4 gate-offs, the mod value and the note-on's 9 left the release
  // past the cap's reserve: overflow 1, four gates high).
  LiftRig g;
  BlockAssembler a;
  BlockAssemblerTestAccess::setResound(a, true);   // Task 12e: these cases drive the re-sound
  SettingsRing settings;
  MidiRing midi;
  REQUIRE(settings.push(voiceLayout(4, VoiceMode::Mono, false, true, true, -1, 1)));
  g.block(a, settings, midi, {MidiEvent{0, 0x90, 60, 100}}, 0, false, false);
  for (int k = 0; k < 3; ++k) CHECK(g.block(a, settings, midi, {}, 0, true, false).count == 0);
  const LiftRig::Pushed lift =
      g.block(a, settings, midi, {MidiEvent{0, 0x90, 64, 100}, MidiEvent{10, 0x80, 64, 0}}, 1, false, true);
  CHECK(lift.silences == 1);
  CHECK(lift.count == 1 + 4 + 4 + 1 + 1);   // the Silence, 4 pitches, 4 gates stated low, the velocity, the mod value
  CHECK(lift.gateOn == 0);
  CHECK(lift.gateOff == 4);
  CHECK(a.overflow() == 0);
  CHECK(a.activeVoices() == 0);
  CHECK(g.block(a, settings, midi, {MidiEvent{0, 0xb0, 123, 0}}, 1, false, false).gateOff == 0);   // no gate believed high
}

TEST_CASE("timeline hold (Task 12b): a pitch output reassigned as a gate during the hold ends low at the lift (Codex's case)") {
  // Voice 1 calibrating: the calibrator holds its pitch output (ES-8 1) at a raw level; its gate on ES-8 2. During the hold
  // new settings end the calibration and move the pitch to ES-8 3 and the gate to ES-8 1. The lift's Silence holds ES-8 1's
  // CV level (it was no gate); the lift states every configured gate's final value, so ES-8 1 goes low (rendered by a real
  // io core: before, it stayed at the calibrator's level with no voice active).
  Rig r;
  const uint32_t id = r.io->allocate();
  BlockAssembler a;
  BlockAssemblerTestAccess::setResound(a, true);   // Task 12e: these cases drive the re-sound
  SettingsRing settings;
  MidiRing midi;
  RoleSettings s = voiceLayout(1, VoiceMode::Mono, false, false, false, 0, 1);
  s.voice[0].pitchPort = out(1);
  s.voice[0].gatePort = out(2);
  REQUIRE(settings.push(s));
  Command level = setCv(id, 1, 0.4f);
  level.flags = kSetCvRaw;               // the calibrator's raw level on the pitch output
  REQUIRE(r.io->controlRing(id).push(level));
  const auto block = [&](bool held, bool lifted) {
    BlockAssembler::Input in;
    in.instanceId = id;
    in.generation = kGen;
    in.hostNanos = r.nanos;
    in.offline = held;
    in.held = held;
    in.lifted = lifted;
    in.resound = lifted;
    a.process(in, settings, midi, r.io->renderRing(id));
    r.run();
  };
  for (int k = 0; k < 3; ++k) block(false, false);
  REQUIRE(r.at(0, kFrames - 1) == 0.4f);
  for (int k = 0; k < 2; ++k) block(true, false);
  s.serial = 2;
  s.voice[0].calibrating = false;
  s.voice[0].pitchPort = out(3);
  s.voice[0].gatePort = out(1);
  REQUIRE(settings.push(s));
  block(true, false);
  block(false, true);
  for (int k = 0; k < 4; ++k) block(false, false);
  CHECK(a.activeVoices() == 0);
  CHECK(r.at(0, kFrames - 1) == 0.f);   // the new gate output, low
}

TEST_CASE("timeline hold (Task 12b): the lift block's one emission path: every layout, port map, MIDI and discontinuity within 10 voice commands") {
  // A sweep over the lift block that ends a timeline hold: 64 layouts (1-4 voices, Poly or Mono, legato, velocity and mod
  // mapped or not) x 4 sets of keys held into the hold (0, 1, 2, 5) x 8 combinations of a host reset, a stall gap and a new
  // MIDI epoch (with a stale event queued before it) in the lift block x 7 settings changes during the hold (none; another
  // voicing on the same ports; map A to B: pitch outputs become gates; B to A: gate outputs become pitch, velocity and mod;
  // A with voice 1 calibrating (the calibrator's level on its pitch output) to C: the calibration ends and that output
  // becomes its gate; Voice to the CV role on A's pitch outputs; the CV role to Voice on map B, its CV outputs becoming
  // gates) x 16 seeded MIDI sequences in it (0-12 events: note-ons, note-offs, velocity-0 note-ons, the mod wheel,
  // all-notes-off, bend, aftertouch): 229376 lift blocks. Each pushes the Silence and at most 10 voice commands, nothing
  // dropped (with Tasks 13-15 applied: under the cap of 21; the lift block runs no MIDI loop, so no reserve applies). With
  // the ports' levels as the renderer leaves them, every gate output of the final settings is at 0 or 1 after the lift,
  // high exactly where the lift raised a gate, and low after the next block's all-notes-off: none keeps a stale CV level.
  int blocks = 0, most = 0;
  uint32_t seed = 12345;
  const auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
  std::vector<std::vector<MidiEvent>> seqs;
  for (int q = 0; q < 16; ++q) {
    std::vector<MidiEvent> evs;
    const int len = q == 0 ? 0 : int(rnd(13));
    for (int i = 0; i < len; ++i) {
      const int32_t off = int32_t(rnd(256));
      const uint8_t key = uint8_t(58 + rnd(12));
      switch (rnd(7)) {
        case 0: case 1: evs.push_back(MidiEvent{off, 0x90, key, uint8_t(1 + rnd(127))}); break;
        case 2: evs.push_back(MidiEvent{off, 0x80, key, 0}); break;
        case 3: evs.push_back(MidiEvent{off, 0x90, key, 0}); break;
        case 4: evs.push_back(MidiEvent{off, 0xb0, rnd(4) == 0 ? uint8_t(123) : uint8_t(1), uint8_t(rnd(128))}); break;
        case 5: evs.push_back(MidiEvent{off, 0xe0, uint8_t(rnd(128)), uint8_t(rnd(128))}); break;
        default: evs.push_back(MidiEvent{off, 0xd0, uint8_t(rnd(128)), 0}); break;
      }
    }
    seqs.push_back(evs);
  }
  rbtest::thin(seqs);   // under a sanitizer: every 8th sequence (the empty one stays); the layouts stay whole
  const uint8_t keys[] = {60, 62, 64, 65, 67};
  enum class Change { None, Voicing, AtoB, BtoA, CalibrationToC, VoiceToCv, CvToVoice };
  const Change changes[] = {Change::None, Change::Voicing, Change::AtoB, Change::BtoA, Change::CalibrationToC, Change::VoiceToCv,
                            Change::CvToVoice};
  LiftRig g;
  int liftsWithoutNoteOn = 0;
  for (bool resoundOn : {true, false})   // Task 12e: with the re-sound on (Task 12b's code) and off (production)
  for (int voices = 1; voices <= 4; ++voices)
    for (VoiceMode mode : {VoiceMode::Poly, VoiceMode::Mono})
      for (int bits = 0; bits < 8; ++bits)
        for (int held : {0, 1, 2, 5})
          for (int flags = 0; flags < 8; ++flags)
            for (Change change : changes)
              for (const std::vector<MidiEvent>& seq : seqs) {
                const bool legato = bits & 1, velocity = bits & 2, mod = bits & 4;
                const bool reset = flags & 1, gap = flags & 2, epochChange = flags & 4;
                auto a = std::make_unique<BlockAssembler>();
                BlockAssemblerTestAccess::setResound(*a, resoundOn);
                auto settings = std::make_unique<SettingsRing>();
                auto midi = std::make_unique<MidiRing>();
                g.outs = {};
                const RoleSettings before =
                    change == Change::BtoA             ? voiceLayout(voices, mode, legato, velocity, mod, -1, 1, Ports::B)
                    : change == Change::CalibrationToC ? voiceLayout(voices, mode, legato, velocity, mod, 0, 1)
                    : change == Change::CvToVoice      ? cvLayout(1)
                                                       : voiceLayout(voices, mode, legato, velocity, mod, -1, 1);
                RoleSettings after = before;
                switch (change) {
                  case Change::None: break;
                  case Change::Voicing:
                    after = voiceLayout(5 - voices, mode == VoiceMode::Mono ? VoiceMode::Poly : VoiceMode::Mono, !legato, velocity,
                                        mod, -1, 2);
                    break;
                  case Change::AtoB: after = voiceLayout(voices, mode, legato, velocity, mod, -1, 2, Ports::B); break;
                  case Change::BtoA: after = voiceLayout(voices, mode, legato, velocity, mod, -1, 2); break;
                  case Change::CalibrationToC: after = voiceLayout(voices, mode, legato, velocity, mod, -1, 2, Ports::C); break;
                  case Change::VoiceToCv: after = cvLayout(2); break;
                  case Change::CvToVoice: after = voiceLayout(voices, mode, legato, velocity, mod, -1, 2, Ports::B); break;
                }
                if (change == Change::CalibrationToC) g.outs[0] = LiftRig::Out{0.4f, false};   // the calibrator's level on ES-8 1
                REQUIRE(settings->push(before));
                for (int h = 0; h < held; ++h) g.block(*a, *settings, *midi, {MidiEvent{0, 0x90, keys[h], 100}}, 0, false, false);
                g.block(*a, *settings, *midi, {}, 0, true, false);
                if (change != Change::None) REQUIRE(settings->push(after));
                g.block(*a, *settings, *midi, {}, 0, true, false);
                if (epochChange) REQUIRE(midi->push(MidiEvent{0, 0x90, 61, 100, 0}));   // queued before the drop: discarded
                const uint64_t epoch = epochChange ? 1 : 0;
                const LiftRig::Pushed lift = g.block(*a, *settings, *midi, seq, epoch, false, true, reset, gap);
                ++blocks;
                const int cvSlots = after.role == Role::Cv ? 4 : 0;   // the CV producer's re-sends (the CV role's slots)
                const int voiceCommands = lift.count - lift.silences - cvSlots;
                most = std::max(most, voiceCommands);
                bool ok = lift.silences == 1 && voiceCommands <= 10 && a->overflow() == 0;
                int high = 0;
                bool levels = true;
                if (after.role == Role::Voice)
                  for (int v = 0; v < after.voices; ++v) {
                    const std::optional<PortId>& gp = after.voice[size_t(v)].gatePort;
                    if (!gp) continue;
                    const float lv = g.outs.at(LiftRig::slot(*gp)).level;
                    if (lv != 0.f && lv != 1.f) levels = false;
                    if (lv == 1.f) ++high;
                  }
                ok = ok && levels && high == lift.gateOn;
                // Task 12e: switched off, the lift raises a gate only for a note its own block left down.
                bool keyDown = false;
                {
                  std::array<bool, 128> down{};
                  std::vector<MidiEvent> sorted = seq;   // in the order the block plays them (sortByOffset: stable)
                  std::stable_sort(sorted.begin(), sorted.end(), [](const MidiEvent& x, const MidiEvent& y) { return x.offset < y.offset; });
                  for (const MidiEvent& e : sorted) {
                    const uint8_t type = uint8_t(e.status & 0xf0);
                    if (type == 0x90 && e.data2 > 0) down[e.data1 & 0x7f] = true;
                    else if (type == 0x80 || type == 0x90) down[e.data1 & 0x7f] = false;
                    else if (type == 0xb0 && (e.data1 == 123 || e.data1 == 120)) down.fill(false);
                  }
                  for (bool d : down) keyDown = keyDown || d;
                }
                if (!resoundOn && !keyDown) {
                  ++liftsWithoutNoteOn;
                  ok = ok && lift.gateOn == 0 && high == 0;
                }
                g.block(*a, *settings, *midi, {MidiEvent{0, 0xb0, 123, 0}}, epoch, false, false);
                if (after.role == Role::Voice)
                  for (int v = 0; v < after.voices; ++v) {
                    const std::optional<PortId>& gp = after.voice[size_t(v)].gatePort;
                    if (gp && g.outs.at(LiftRig::slot(*gp)).level != 0.f) ok = false;
                  }
                if (!ok) {
                  CAPTURE(voices); CAPTURE(int(mode)); CAPTURE(bits); CAPTURE(held); CAPTURE(flags); CAPTURE(int(change));
                  CAPTURE(seq.size()); CAPTURE(voiceCommands); CAPTURE(high); CAPTURE(lift.gateOn); CAPTURE(levels);
                  CAPTURE(resoundOn);
                  CHECK(ok);
                }
              }
  CHECK(blocks == 2 * 14336 * int(seqs.size()));   // 229376 at 16 sequences
  CHECK(liftsWithoutNoteOn > 0);
  CHECK(most == 10);   // the bound is reached
}

TEST_CASE("timeline hold (Task 12b): the MIDI epoch is 64-bit: half-range and larger advances without a block keep the order") {
  // A bypass dropping 2^31 events (or more) before the next block: with 32-bit epochs compared by wrapping difference the
  // queued pre-drop note-on looked newer and its fresh note-off older. 64-bit epochs never wrap (2^64 drops).
  for (uint64_t n : {uint64_t(0x7fffffff), uint64_t(0x80000000), uint64_t(0x80000001), uint64_t(0xffffffff), uint64_t(0x100000000)}) {
    CAPTURE(n);
    Plugin p;
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.midiIn(MidiEvent{0, 0x90, 62, 100}));   // queued before the drops
    p.midiEpoch += n;                                  // n events dropped during one bypass
    REQUIRE(p.midiIn(MidiEvent{0, 0x90, 64, 100}));   // a fresh note
    for (int i = 0; i < 10; ++i) p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 1);
    CHECK(p.gateHigh());
    REQUIRE(p.midiIn(MidiEvent{0, 0x80, 64, 0}));     // its fresh note-off
    for (int i = 0; i < 10; ++i) p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 0);
    CHECK_FALSE(p.gateHigh());
  }
}

TEST_CASE("timeline hold (Task 12b): after a stall of the instance's blocks the held note is forgotten, not re-sounded") {
  // Live's device activator or a frozen track stops the blocks without a host reset; the process watchdog suspends after
  // 0.25 s. When the blocks come back FrameLock's frame count has stalled: a Dropout, a hold, a lift. The note-off may have
  // been lost meanwhile, so the gap (above blockGapNanos, 50 ms here) forgets the notes: the gate stays low.
  for (int stallBlocks : {94, 2000}) {   // 0.5 s and 10.7 s of Live 256
    CAPTURE(stallBlocks);
    Plugin p;
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.gateHigh());
    for (int i = 0; i < stallBlocks; ++i, ++k) {
      if (i == 47) p.gate.suspendAfterStall([&] { p.r.io->setSuspended(p.id, true); });   // the watchdog at 0.25 s
      p.device(k);
    }
    for (int i = 0; i < 40; ++i) p.cycle(k++);   // the blocks come back, with no MIDI at all
    CHECK_FALSE(p.r.io->suspended(p.id));
    CHECK(p.assembler.activeVoices() == 0);
    CHECK(p.r.at(4, kFrames - 1) == 0.f);         // not re-sounded
  }
}

TEST_CASE("timeline hold (Task 12b): a bypass shorter than the watchdog that dropped a note-off forgets the held note") {
  // An AU bypass skips the blocks and drops the MIDI that arrives (ProcessMidiMsg), without a host reset; 27 ms here, below
  // the gap bound and the watchdog's 0.25 s. The note-off it dropped never reaches the producer; the dropped event forgets
  // the notes, so the hold that follows re-sounds nothing.
  for (bool dropped : {true, false}) {
    CAPTURE(dropped);
    Plugin p;
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.gateHigh());
    for (int i = 0; i < 5; ++i) p.device(k++);   // bypassed: no blocks for 26.7 ms
    if (dropped) p.drop();                        // the note-off dropped during the bypass (or nothing was played)
    for (int i = 0; i < 40; ++i) p.cycle(k++);
    CHECK(p.assembler.activeVoices() == (dropped ? 0 : 1));   // without a dropped event the held note sounds again
    CHECK(p.gateHigh() == !dropped);
  }
}

TEST_CASE("timeline hold (Task 12b): a bypass that dropped MIDI forgets the held note on a normal block too") {
  // No hold, no lift: the block after a short bypass (its blocks still within the gap bound) learns that a note-off may have
  // been dropped; the producers resync: the note's gate is lowered and the note forgotten, so a later hold re-sounds nothing.
  Plugin p;
  int64_t k = 0;
  for (; k < 20; ++k) p.cycle(k);
  p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
  for (; k < 30; ++k) p.cycle(k);
  REQUIRE(p.gateHigh());
  p.drop();
  p.cycle(k++);
  CHECK(p.lock.losses() == 0);
  CHECK(p.assembler.activeVoices() == 0);
  for (int i = 0; i < 10; ++i) p.cycle(k++);
  CHECK(p.r.at(4, kFrames - 1) == 0.f);   // lowered (its gate-off due Δ after the block)
  p.generation = 4;                        // a later loss and lift: nothing to re-sound
  for (int i = 0; i < 20; ++i) p.cycle(k++);
  CHECK(p.assembler.activeVoices() == 0);
  CHECK(p.r.at(4, kFrames - 1) == 0.f);
}

TEST_CASE("timeline hold (Task 12b): MIDI queued before a bypass is discarded after it; a fresh note after it plays") {
  // A note held; another note-on of the same key queued just before an AU bypass (no block consumed it); its note-off
  // dropped during the bypass. Without the epoch fence the next block's resync would forget the allocator and then play the
  // queued note-on, leaving the gate high for good. With it the queued event is discarded; a note played after the bypass
  // (the new epoch) sounds: on a normal block (a bypass of no blocks' length) and on a held one (26.7 ms without blocks:
  // the lock went stale, the first block back is held, and the note is followed from silence and re-sounds at the lift).
  for (int stall : {0, 5})
    for (bool fresh : {false, true}) {
      CAPTURE(stall);
      CAPTURE(fresh);
      Plugin p;
      int64_t k = 0;
      for (; k < 20; ++k) p.cycle(k);
      p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
      for (; k < 30; ++k) p.cycle(k);
      REQUIRE(p.gateHigh());
      const int susp = p.suspends;
      p.midiIn(MidiEvent{0, 0x90, 60, 90});                // queued just before the bypass
      for (int i = 0; i < stall; ++i) p.device(k++);       // bypassed: no blocks
      p.midiIn(MidiEvent{0, 0x80, 60, 0}, true);           // the note-off, dropped
      if (fresh) p.midiIn(MidiEvent{0, 0x90, 64, 100});    // a note played after the bypass
      for (int i = 0; i < 40; ++i) p.cycle(k++);
      CHECK(p.suspends == susp + (stall ? 1 : 0));
      CHECK(p.assembler.activeVoices() == (fresh ? 1 : 0));
      CHECK(p.gateHigh() == fresh);
    }
}

TEST_CASE("timeline hold (Task 12b): a full MIDI ring during a stall drops like a bypass: the queued events are discarded") {
  // A note held; a stall of the instance's blocks (AU's MIDI thread keeps queueing): a note-on, then events until the ring
  // is full, then that note's note-off, refused. Played after the stall, the queued note-on would stick (its note-off lost);
  // the refused event starts a new epoch: the queued events are discarded, the held note forgotten, nothing sounds.
  Plugin p;
  int64_t k = 0;
  for (; k < 20; ++k) p.cycle(k);
  p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
  for (; k < 30; ++k) p.cycle(k);
  REQUIRE(p.gateHigh());
  for (int i = 0; i < 3; ++i) p.device(k++);              // stalled: no blocks
  REQUIRE(p.midiIn(MidiEvent{0, 0x90, 64, 100}));
  int queued = 1;
  while (p.midiIn(MidiEvent{0, 0xb0, 7, 100})) ++queued;   // volume CCs: ignored by the voice producer
  CHECK(queued == 511);
  CHECK_FALSE(p.midiIn(MidiEvent{0, 0x80, 64, 0}));       // the note-off, refused
  for (int i = 0; i < 2; ++i) p.device(k++);
  for (int i = 0; i < 40; ++i) p.cycle(k++);
  CHECK(p.assembler.activeVoices() == 0);
  CHECK_FALSE(p.gateHigh());
}

TEST_CASE("timeline hold (Task 12b): a drop during a block's drain: the new epoch's events play after one forget, never forgotten later") {
  // Codex's interleaving: the block loads the epoch, the MIDI thread drops an event (a full ring: a new epoch) and queues a
  // fresh note-on (the new epoch), and the block drains it. The drop is applied in that block, before the note: the held
  // note forgotten, the fresh one sounding, and no later block forgets it again (the key is still down). Likewise with the
  // drop before the block's load and the fresh note during the drain.
  for (bool dropBeforeLoad : {false, true}) {
    CAPTURE(dropBeforeLoad);
    Plugin p;
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.gateHigh());
    if (dropBeforeLoad) p.drop();
    p.duringDrain = [&] {
      if (!dropBeforeLoad) p.drop();
      REQUIRE(p.midiIn(MidiEvent{0, 0x90, 64, 100}));
    };
    p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 1);
    for (int i = 0; i < 40; ++i) p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 1);   // 64 still held: never forgotten after its own epoch began
    CHECK(p.gateHigh());
  }
}

TEST_CASE("timeline hold (Task 12b): two drops inside one block's queue; a drop with no later event; a newer epoch's note-off") {
  SUBCASE("two drops: only the newest epoch's note plays") {
    Plugin p;
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.midiIn(MidiEvent{0, 0x90, 62, 100}));   // epoch 0
    p.drop();
    REQUIRE(p.midiIn(MidiEvent{0, 0x90, 64, 100}));   // epoch 1, queued before the second drop
    p.drop();
    REQUIRE(p.midiIn(MidiEvent{0, 0x90, 67, 100}));   // epoch 2
    p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 1);
    for (int i = 0; i < 40; ++i) p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 1);
    CHECK(p.gateHigh());
  }
  SUBCASE("a drop with no later event, even one the block's load missed: forgotten by the next block") {
    // The drop lands after the block's load: the block plays the queued pre-drop note-on (its epoch is still the
    // current one for that block); the next block loads the new epoch and forgets it, with no event needed.
    Plugin p;
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.midiIn(MidiEvent{0, 0x90, 62, 100}));
    p.duringDrain = [&] { p.drop(); };
    p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 1);   // 62 played (one voice: it took over from 60)
    CHECK(p.gateHigh());
    p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 0);
    for (int i = 0; i < 40; ++i) p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 0);
    CHECK_FALSE(p.gateHigh());
  }
  SUBCASE("a newer epoch's note-off for a sounding note") {
    Plugin p;
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    p.drop();                                          // a CC dropped while bypassed
    REQUIRE(p.midiIn(MidiEvent{0, 0x80, 60, 0}));
    for (int i = 0; i < 40; ++i) p.cycle(k++);
    CHECK(p.assembler.activeVoices() == 0);
    CHECK_FALSE(p.gateHigh());
  }
}

TEST_CASE("timeline hold (Task 12b): a note released during the hold stays off; one struck during it and held sounds") {
  for (bool releaseIt : {true, false}) {
    CAPTURE(releaseIt);
    Plugin p;
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.gateHigh());
    p.generation = 4;
    if (releaseIt) p.cycle(k++, {MidiEvent{0, 0x80, 60, 0}});   // released in the hold's first block
    else p.cycle(k++, {MidiEvent{0, 0x80, 60, 0}, MidiEvent{1, 0x90, 64, 90}});   // swapped for another note, held
    for (; k < 50; ++k) p.cycle(k);
    CHECK(p.assembler.activeVoices() == (releaseIt ? 0 : 1));
    CHECK(p.gateHigh() == !releaseIt);
  }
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

TEST_CASE("timeline hold (Task 12b): Live's freeze inside a held note: the note stays cut, nothing re-sounds (as before)") {
  Plugin p;
  int64_t k = 0;
  for (; k < 20; ++k) p.cycle(k);
  p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
  for (; k < 30; ++k) p.cycle(k);
  REQUIRE(p.gateHigh());
  for (int i = 0; i < 6; ++i) p.cycle(k++, {}, true);
  for (int i = 0; i < 80; ++i) p.cycle(k++);
  CHECK(p.assembler.activeVoices() == 0);
  CHECK(p.r.at(4, kFrames - 1) == 0.f);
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

// ---- Task 12c: the clock through a timeline hold (the owner's decision of 2026-11-10, option (c)) ----

TEST_CASE("timeline hold (Task 12c): a hold and relock between two io cycles: the clock runs on, no pulse lost, no reset") {
  // Live 64 / destination 512, 24 PPQN: the same run with and without one genuine loss (a new Live timeline, no phase
  // step) gives the same clock edges, the start's reset only, and the run line never low.
  Plugin p(64), base(64);
  p.x = base.x = 100'000;
  p.rate = base.rate = ClockRate::Ppqn24;
  int64_t k = 0;
  for (; k < 65; ++k) { p.cycle(k); base.cycle(k); }
  p.generation = 4;
  for (; k < 72 + 8 * 64; ++k) { p.cycle(k); base.cycle(k); }   // 0.78 s at 120 BPM: about 37 pulses
  CHECK(p.lock.losses() == 1);
  CHECK(p.lifts == 2);
  CHECK(p.running());
  CHECK(p.clockRises == base.clockRises);
  CHECK(p.clockRises > 30);
  CHECK(p.resetRises == 1);
  CHECK(base.resetRises == 1);
  CHECK(p.runLowFrames == 0);
}

TEST_CASE("timeline hold (Task 12c): a real phase step at the recovery: below 1/8 beat no reset, above it the jump rule resets") {
  // A sample-time break of Live's device: host time and sample time jump by the skipped frames while Live's rendering
  // (and its transport) runs on, so the recovery's first Transport finds the running clock's phase off by the skip. The
  // clock generator's jump rule: a step under kJumpBeats (1/8 beat: 3000 frames at 120 BPM, 48 kHz) is absorbed (here a
  // backward one: the next pulse waits for the beat), a larger one resets.
  for (int64_t skip : {int64_t(344), int64_t(2900), int64_t(8223)}) {
    CAPTURE(skip);
    Plugin p;   // Live 256
    p.rate = ClockRate::Ppqn24;
    int64_t k = 0;
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.resetRises == 1);
    p.skipFrom = k;
    p.skipFrames = skip;
    for (int i = 0; i < 120; ++i) p.cycle(k++);
    CHECK(p.lock.losses() == 1);
    CHECK(p.running());
    CHECK(p.runLowFrames == 0);                       // the run line held through the hold
    CHECK(p.resetRises == (skip < 3000 ? 1 : 2));     // 344 and 2900 frames: absorbed; 8223 (0.343 beat): a reset
  }
}

TEST_CASE("timeline hold (Task 12c): the clock's one deadline is the renderer's liveness: running at it, stopped one frame after") {
  // The last Transport the renderer applied was due at S0; the hold drops the pending ones. The renderer stops a running
  // clock at the first frame more than 12000 frames (0.25 s at 48 kHz) past its last Transport, after that frame's own
  // commands: a recovery Transport due at S0 + 12001 or earlier finds it running (no reset); one due at S0 + 12002 finds it
  // stopped since S0 + 12001, a start (a reset).
  for (int64_t offset : {int64_t(12001), int64_t(12002)}) {
    CAPTURE(offset);
    Rig r;
    const uint32_t id = r.io->allocate();
    Command claim = clockPorts(id);
    claim.rate = ClockRate::Ppqn24;
    REQUIRE(r.io->controlRing(id).push(claim));
    r.run();
    const int64_t s0 = r.sample;
    Command run0 = transport(id, true, s0);
    REQUIRE(r.io->renderRing(id).push(run0));
    r.run();
    REQUIRE(r.at(1, 0) == 0.5f);
    r.io->suspendTimeline(id, 1);
    int resets = 0;
    bool lastReset = false;
    int64_t runLowAt = -1;
    bool liftPushed = false;
    while (r.sample < s0 + 30 * kFrames) {
      if (!liftPushed && r.sample + kFrames > s0 + offset) {   // the lift, its first Transport due at s0 + offset
        r.io->setSuspended(id, false);
        Command rec = transport(id, true, s0 + offset);
        rec.ppq = double(offset) / 48000.0 * 2.0;   // the beat there at 120 BPM: no phase step
        REQUIRE(r.io->renderRing(id).push(rec));
        liftPushed = true;
      }
      const int64_t first = r.sample;
      r.run();
      for (int f = 0; f < kFrames; ++f) {
        const bool rst = r.at(2, f) != 0.f;
        if (rst && !lastReset) ++resets;
        lastReset = rst;
        if (runLowAt < 0 && r.at(1, f) == 0.f) runLowAt = first + f;
      }
    }
    if (offset == 12001) {
      CHECK(runLowAt < 0);       // never low: the recovery found it running
      CHECK(resets == 0);
    } else {
      CHECK(runLowAt == s0 + 12001);
      CHECK(resets == 1);        // the recovery is a start
    }
  }
}

TEST_CASE("timeline hold (Task 12c): every pair of suspension causes between two destination callbacks: only two timeline holds keep the clock") {
  // Causes: an offline render's block (setSuspended), a deactivation (setSuspended), the watchdog's stall (setSuspended),
  // a timeline hold (suspendTimeline). Any cause other than a timeline hold owes a stop that a later timeline hold does not
  // take back (the freeze's six offline blocks then a held block; a deactivation then a held callback while inactive).
  enum class Cause { Offline, Deactivate, Watchdog, Timeline };
  const Cause all[] = {Cause::Offline, Cause::Deactivate, Cause::Watchdog, Cause::Timeline};
  for (Cause first : all) {
    for (Cause second : all) {
      CAPTURE(int(first));
      CAPTURE(int(second));
      Rig r;
      const uint32_t id = r.io->allocate();
      REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
      r.run();
      REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
      r.run();
      REQUIRE(r.at(1, 0) == 0.5f);
      uint32_t seq = 0;
      for (Cause c : {first, second}) {
        if (c == Cause::Timeline) r.io->suspendTimeline(id, ++seq);
        else r.io->setSuspended(id, true);
      }
      r.run();
      const bool keeps = first == Cause::Timeline && second == Cause::Timeline;
      CHECK((r.at(1, kFrames - 1) == 0.5f) == keeps);
      r.run();   // and it stays so
      CHECK((r.at(1, kFrames - 1) == 0.5f) == keeps);
    }
  }
}

TEST_CASE("timeline hold (Task 12c): overlapping suspension calls: no lift and no timeline hold takes back another suspension's stop") {
  // Forced interleavings (the calls' step hooks, io_core.h): one thread's call runs between another call's counts and its
  // flag stores. Main's watchdog suspension with the render thread's older lift inside it, then a timeline hold (Codex's
  // case); the timeline mark with main's suspension inside it, and the reverse; an io cycle inside either call. Each owes
  // one stop, made at the first suspended io cycle; after the lift and the restart a later timeline hold keeps the clock (no
  // request left uncovered).
  enum class Case { LiftInsideWatchdog, WatchdogInsideTimeline, TimelineInsideWatchdog, IoInsideWatchdog, IoInsideTimeline,
                    UnseenWatchdog };
  for (Case c : {Case::LiftInsideWatchdog, Case::WatchdogInsideTimeline, Case::TimelineInsideWatchdog, Case::IoInsideWatchdog,
                 Case::IoInsideTimeline, Case::UnseenWatchdog}) {
    CAPTURE(int(c));
    Rig r;
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
    r.run();
    REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
    r.run();
    REQUIRE(r.at(1, kFrames - 1) == 0.5f);
    bool stops = true;
    switch (c) {
      case Case::LiftInsideWatchdog:   // the stop request, the older lift, the flag; then the render thread's next hold
        r.io->setSuspendedSteps(id, true, [&] { r.io->setSuspended(id, false); });
        r.io->suspendTimeline(id, 1);
        break;
      case Case::WatchdogInsideTimeline:
        r.io->suspendTimelineSteps(id, 1, [&] { r.io->setSuspended(id, true); });
        break;
      case Case::TimelineInsideWatchdog:
        r.io->setSuspendedSteps(id, true, [&] { r.io->suspendTimeline(id, 1); });
        break;
      case Case::IoInsideWatchdog:     // the io cycle sees the request but no suspension: the stop waits for one
        r.io->setSuspendedSteps(id, true, [&] {
          r.run();
          CHECK(r.at(1, kFrames - 1) == 0.5f);
        });
        break;
      case Case::IoInsideTimeline:     // the io cycle sees the hold's count but no suspension; a timeline hold alone keeps it
        r.io->suspendTimelineSteps(id, 1, [&] { r.run(); });
        stops = false;
        break;
      case Case::UnseenWatchdog:       // a watchdog suspension and its lift between two io cycles: the stop is still owed, so
        r.io->setSuspended(id, true);  // the next suspended cycle makes it (conservative: the clock stops as under option (a))
        r.io->setSuspended(id, false);
        r.io->suspendTimeline(id, 1);
        break;
    }
    r.run();
    CHECK((r.at(1, kFrames - 1) == 0.5f) == !stops);
    r.run();
    CHECK((r.at(1, kFrames - 1) == 0.5f) == !stops);
    r.io->setSuspended(id, false);   // the lift, then the recovery's Transport
    REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample)));
    r.run();
    REQUIRE(r.at(1, kFrames - 1) == 0.5f);
    r.io->suspendTimeline(id, 2);    // a later timeline hold: nothing owed, the clock runs on
    for (int i = 0; i < 3; ++i) {
      r.run();
      CHECK(r.at(1, kFrames - 1) == 0.5f);
    }
  }
}

TEST_CASE("timeline hold (Task 12c): a pre-loss Transport never acts during a hold, whatever the request's state") {
  // A Live stop pushed before the loss and due two cycles later, then a timeline hold whose request equals the echo
  // already given (nothing new to echo): the io thread still drops the instance's pending Transports every hold cycle.
  Rig r(1024);   // + 1024 trim: a Transport stays pending two cycles
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  r.run();
  REQUIRE(r.io->renderRing(id).push(transport(id, true, r.sample - 1024)));
  r.run();
  REQUIRE(r.at(1, 0) == 0.5f);
  r.io->suspendTimeline(id, 1);   // a first hold, echoed
  r.run();
  REQUIRE(r.io->suspendAck(id) == 1);
  r.io->setSuspended(id, false);
  REQUIRE(r.io->renderRing(id).push(transport(id, false, r.sample)));   // Live's stop, due in two cycles
  r.io->suspendTimeline(id, 1);   // the same sequence: no new echo to give
  for (int i = 0; i < 4; ++i) {
    r.run();
    CHECK(r.at(1, kFrames - 1) == 0.5f);   // the stop never applies
  }
}

TEST_CASE("timeline hold (Task 12c): Live's freeze and a hold longer than the liveness window stop the clock as before") {
  Plugin p;
  p.rate = ClockRate::Ppqn24;
  int64_t k = 0;
  for (; k < 30; ++k) p.cycle(k);
  REQUIRE(p.resetRises == 1);
  for (int i = 0; i < 6; ++i) p.cycle(k++, {}, true);   // the freeze's offline render
  for (int i = 0; i < 80; ++i) p.cycle(k++);
  CHECK(p.runLowFrames > 0);
  CHECK(p.resetRises == 2);
  const int low = p.runLowFrames;
  const uint32_t live = p.generation;
  p.generation = 0;   // the tap stopped publishing: held 0.4 s, past the liveness window
  for (int i = 0; i < 75; ++i) p.cycle(k++);
  CHECK_FALSE(p.running());
  CHECK(p.runLowFrames > low);
  p.generation = live + 1;
  for (int i = 0; i < 30; ++i) p.cycle(k++);
  CHECK(p.running());
  CHECK(p.resetRises == 3);
}

namespace {
// Task 12d: an assembler's pushed commands, block by block, with the instance id left out (two instances compared).
// Task 12e (Codex's minor on Task 12d): the whole payload, every field but the instance id, timing included.
struct Payload {
  Command c;
  bool operator==(const Payload& o) const {
    const Command& a = c;
    const Command& b = o.c;
    return a.type == b.type && a.flags == b.flags && a.running == b.running && a.rate == b.rate && a.portMask == b.portMask &&
           a.timeBase == b.timeBase && a.cycleOffset == b.cycleOffset && a.generation == b.generation &&
           a.revision == b.revision && a.port == b.port && a.port2 == b.port2 && a.port3 == b.port3 &&
           a.dueSample == b.dueSample && a.hostNanos == b.hostNanos && a.ppq == b.ppq && a.tempo == b.tempo &&
           a.pulseWidthMs == b.pulseWidthMs && a.slewMs == b.slewMs && a.value == b.value &&
           a.invalidationStamp == b.invalidationStamp && a.ports == b.ports && a.cutGeneration == b.cutGeneration;
  }
};
struct Trace {
  std::vector<std::vector<Payload>> blocks;
  void take(RenderRing& ring) {
    std::vector<Payload> b;
    Command c;
    while (ring.pop(c)) b.push_back(Payload{c});
    blocks.push_back(b);
  }
};
}  // namespace

TEST_CASE("timeline hold (Task 12d): a pause on the same-device path keeps a held note: the commands equal the Task 12a tree's") {
  // Live's own device (no foreign engine: it never holds). A note held, then a pause of 60 ms, 0.5 s or 10 s between two
  // blocks (above blockGapNanos), then blocks again and the note-off. The instance that sees the gap pushes exactly what an
  // instance without the gap rule pushes (the Task 12a tree): the note keeps sounding through the pause, as in M6.
  // Task 12e: the whole payloads compared, and each instance rendered by its own io core: the outputs equal frame by frame.
  for (int64_t pauseMs : {60, 500, 10'000}) {
    CAPTURE(pauseMs);
    Rig rigs[2];
    const uint32_t ids[2] = {rigs[0].io->allocate(), rigs[1].io->allocate()};
    int renderedDiffer = 0;
    BlockAssembler a[2];
    for (BlockAssembler& x : a) BlockAssemblerTestAccess::setResound(x, true);
    SettingsRing settings[2];
    MidiRing midi[2];
    BlockGap gaps[2];
    Trace trace[2];
    for (int i = 0; i < 2; ++i) REQUIRE(settings[i].push(voiceLayout(2, VoiceMode::Poly, false, true, true, -1, 1)));
    uint64_t h = rigs[0].nanos;
    int sawGap = 0;
    const auto block = [&](std::vector<MidiEvent> evs) {
      for (int i = 0; i < 2; ++i) {
        for (const MidiEvent& e : evs) REQUIRE(midi[i].push(e));
        BlockAssembler::Input in;
        in.instanceId = ids[i];
        in.generation = kGen;
        in.hostNanos = h;
        in.gap = i == 0 && gaps[i].note(h, blockGapNanos(256, 48000.0));   // instance 1: no gap rule (Task 12a)
        if (in.gap) ++sawGap;
        a[i].process(in, settings[i], midi[i], rigs[i].io->renderRing(ids[i]));
        RenderRing& ring = rigs[i].io->renderRing(ids[i]);
        trace[i].take(ring);
        for (const Payload& pl : trace[i].blocks.back()) REQUIRE(ring.push(pl.c));   // rendered as pushed
        rigs[i].run();
      }
      if (rigs[0].buf != rigs[1].buf) ++renderedDiffer;
      h += 5'333'333;
    };
    for (int k = 0; k < 4; ++k) block({});
    block({MidiEvent{0, 0x90, 60, 100}});
    for (int k = 0; k < 4; ++k) block({});
    h += uint64_t(pauseMs) * 1'000'000;
    block({MidiEvent{0, 0xb0, 1, 64}});   // the gap block carries a mod-wheel move: its command's timing is compared too
    CHECK(sawGap == 1);
    CHECK(a[0].activeVoices() == 1);
    for (int k = 0; k < 4; ++k) block({});
    block({MidiEvent{0, 0x80, 60, 0}});
    CHECK(trace[0].blocks == trace[1].blocks);
    CHECK(renderedDiffer == 0);
  }
}

TEST_CASE("timeline hold (Task 12d): a gap on a normal block outside a hold changes nothing, then the lift sweep's checks hold") {
  // 64 layouts x 4 sets of held keys x {Live's own device, a foreign engine} x 16 seeded MIDI sequences in the block after the
  // gap: the run with the gap pushes exactly what the run without it pushes, through the gap block, two held blocks and the
  // lift block that ends the hold; the lift block is the Silence and at most 10 voice commands, nothing dropped in it.
  uint32_t seed = 777;
  const auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
  std::vector<std::vector<MidiEvent>> seqs;
  for (int q = 0; q < 16; ++q) {
    std::vector<MidiEvent> evs;
    const int len = q == 0 ? 0 : int(rnd(9));
    for (int i = 0; i < len; ++i) {
      const uint8_t key = uint8_t(58 + rnd(12));
      switch (rnd(5)) {
        case 0: case 1: evs.push_back(MidiEvent{int32_t(rnd(256)), 0x90, key, uint8_t(1 + rnd(127))}); break;
        case 2: evs.push_back(MidiEvent{int32_t(rnd(256)), 0x80, key, 0}); break;
        case 3: evs.push_back(MidiEvent{int32_t(rnd(256)), 0xe0, uint8_t(rnd(128)), uint8_t(rnd(128))}); break;
        default: evs.push_back(MidiEvent{int32_t(rnd(256)), 0xb0, 1, uint8_t(rnd(128))}); break;
      }
    }
    seqs.push_back(evs);
  }
  rbtest::thin(seqs);   // under a sanitizer: every 8th sequence (the empty one stays)
  const uint8_t keys[] = {60, 62, 64, 65, 67};
  LiveCycle live;
  live.generation = 1;
  live.frames = 256;
  live.rate = 48000.0;
  Rig r;
  live.outputHostNanos = r.nanos;
  const uint32_t ids[2] = {r.io->allocate(), r.io->allocate()};
  int runs = 0, most = 0;
  for (bool resoundOn : {true, false})   // Task 12e: the re-sound on (Task 12b's code) and off (production)
  for (int voices = 1; voices <= 4; ++voices)
    for (VoiceMode mode : {VoiceMode::Poly, VoiceMode::Mono})
      for (int bits = 0; bits < 8; ++bits)
        for (int held : {0, 1, 2, 5})
          for (bool foreign : {false, true})
            for (const std::vector<MidiEvent>& seq : seqs) {
              Trace trace[2];
              int liftVoice = 0;
              for (int i = 0; i < 2; ++i) {   // i == 0: the gap; i == 1: none
                auto a = std::make_unique<BlockAssembler>();
                BlockAssemblerTestAccess::setResound(*a, resoundOn);
                auto settings = std::make_unique<SettingsRing>();
                auto midi = std::make_unique<MidiRing>();
                REQUIRE(settings->push(voiceLayout(voices, mode, bits & 1, bits & 2, bits & 4, -1, 1)));
                const auto block = [&](const std::vector<MidiEvent>& evs, bool held, bool lifted, bool gap) {
                  for (const MidiEvent& e : evs) REQUIRE(midi->push(e));
                  BlockAssembler::Input in;
                  in.instanceId = ids[i];
                  in.generation = kGen;
                  in.hostNanos = r.nanos;
                  in.offline = held;
                  in.held = held;
                  in.lifted = lifted;
                  in.resound = lifted;
                  in.gap = gap;
                  if (foreign && !held) {
                    in.live = &live;
                    in.deltaNanos = 30'000'000;
                  }
                  REQUIRE(a->process(in, *settings, *midi, r.io->renderRing(ids[i])).failed == 0);
                  trace[i].take(r.io->renderRing(ids[i]));
                };
                for (int k = 0; k < held; ++k) block({MidiEvent{0, 0x90, keys[k], 100}}, false, false, false);
                block(seq, false, false, i == 0);
                block({}, foreign, false, false);
                block({}, foreign, false, false);
                const uint32_t overflowBefore = a->overflow();   // a normal block may overflow (Task 13's cap); the lift never
                block({}, false, foreign, false);
                CHECK(a->overflow() == overflowBefore);
                if (foreign) {
                  int voiceCommands = 0;
                  for (const auto& c : trace[i].blocks.back()) if (c.c.type != CommandType::Silence) ++voiceCommands;
                  liftVoice = voiceCommands;
                }
              }
              ++runs;
              most = std::max(most, liftVoice);
              if (trace[0].blocks != trace[1].blocks || liftVoice > 10) {
                CAPTURE(voices); CAPTURE(int(mode)); CAPTURE(bits); CAPTURE(held); CAPTURE(foreign); CAPTURE(seq.size());
                CHECK(trace[0].blocks == trace[1].blocks);
                CHECK(liftVoice <= 10);
              }
            }
  CHECK(runs == 2 * 512 * int(seqs.size()));   // 8192 at 16 sequences
  CHECK(most == 10);
}

TEST_CASE("timeline hold (Task 12e): switched off, a hold forgets its notes; only a note struck in the lift block or later sounds") {
  // Production (kResoundAtLift false), rendered by a real io core: a note held into a genuine loss, a note struck inside
  // the hold, a note struck in the lift block. The first two are forgotten as on the Task 12a tree; the third sounds.
  CHECK_FALSE(kResoundAtLift);
  for (int variant = 0; variant < 3; ++variant) {
    CAPTURE(variant);
    Plugin p(256, false);
    int64_t k = 0;
    for (; k < 20; ++k) p.cycle(k);
    p.cycle(k++, {MidiEvent{0, 0x90, 60, 100}});
    for (; k < 30; ++k) p.cycle(k);
    REQUIRE(p.gateHigh());
    p.generation = 4;
    p.cycle(k++);   // the loss: held
    const int liftsBefore = p.lifts;
    if (variant == 1) p.cycle(k++, {MidiEvent{0, 0x90, 64, 100}});   // struck inside the hold (a held block)
    bool inLift = false;
    while (p.lifts == liftsBefore && k < 200) {
      std::vector<MidiEvent> evs;
      if (variant == 2) evs.push_back(MidiEvent{0, 0x90, 67, 100});   // offered to every block until the lift takes it
      p.cycle(k++, evs);
      if (variant == 2 && p.lifts != liftsBefore) inLift = true;
    }
    REQUIRE(p.lifts == liftsBefore + 1);
    for (int i = 0; i < 20; ++i) p.cycle(k++);
    if (variant == 2) {
      CHECK(inLift);
      CHECK(p.gateHigh());
      CHECK(p.assembler.activeVoices() == 1);
    } else {
      CHECK_FALSE(p.gateHigh());
      CHECK(p.assembler.activeVoices() == 0);
    }
  }
}

TEST_CASE("timeline hold (Task 12e): switched off, no gate stays high after a hold for a note not struck in its lift block or later (property)") {
  // Seeded random runs around a genuine loss: notes on normal blocks, then any of a dropped note-off, a block the assembler
  // cannot hold, reordered offsets, a gap, an offline block, or nothing, before the hold or inside it; random notes inside
  // the hold and in the blocks around the lift. After the lift the gate may be high only if a note-on in the lift block or
  // later left a key down. With the re-sound on (the test-only override) the same runs do break it: the property sees a
  // re-sound.
  for (bool resoundOn : {false, true}) {
    CAPTURE(resoundOn);
    uint32_t seed = 31337;
    const auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
    int violations = 0, high = 0, lossyLifts = 0;
    for (int run = 0; run < rbtest::scaled(300); ++run) {
      Plugin p(256, resoundOn);
      int64_t k = 0;
      for (; k < 20; ++k) p.cycle(k);
      std::vector<std::pair<int64_t, MidiEvent>> sent;   // the events each block consumed
      const auto play = [&](std::vector<MidiEvent> evs) {
        std::stable_sort(evs.begin(), evs.end(), [](const MidiEvent& x, const MidiEvent& y) { return x.offset < y.offset; });
        for (const MidiEvent& e : evs) sent.push_back({k, e});
        p.cycle(k++, evs);
      };
      const auto playRaw = [&](const std::vector<MidiEvent>& evs) {   // in the order sent (a batch the sort reorders)
        for (const MidiEvent& e : evs) sent.push_back({k, e});
        p.cycle(k++, evs);
      };
      const auto lossyBatch = [&] {   // Task 12e: a batch the block truncates, or one the sort by offset reorders
        const uint8_t key = uint8_t(60 + rnd(4));
        std::vector<MidiEvent> evs;
        if (rnd(2)) {
          evs.push_back(MidiEvent{0, 0x90, key, 100});
          for (int i = 0; i < 255; ++i) evs.push_back(MidiEvent{0, 0xb0, 7, 0});
          evs.push_back(MidiEvent{0, 0x80, key, 0});
        } else {
          evs.push_back(MidiEvent{100, 0x90, key, 100});
          evs.push_back(MidiEvent{10, 0x80, key, 0});
        }
        return evs;
      };
      const auto randomNote = [&] {
        const bool on = rnd(3) != 0;
        return MidiEvent{int32_t(rnd(200)), uint8_t(on ? 0x90 : 0x80), uint8_t(60 + rnd(4)), uint8_t(on ? 100 : 0)};
      };
      for (int b = 0; b < 6; ++b) play(rnd(3) ? std::vector<MidiEvent>{randomNote()} : std::vector<MidiEvent>{});
      const int loss = int(rnd(7));
      const bool inside = rnd(2) != 0;
      const auto applyLoss = [&] {
        switch (loss) {
          case 1: p.midiIn(MidiEvent{0, 0x80, uint8_t(60 + rnd(4)), 0}, true); break;
          case 2: for (int i = 0; i < 256; ++i) REQUIRE(p.midiIn(MidiEvent{0, 0xb0, 7, 0}));
                  REQUIRE(p.midiIn(MidiEvent{0, 0x80, uint8_t(60 + rnd(4)), 0})); break;
          case 3: { const uint8_t key = uint8_t(60 + rnd(4)); REQUIRE(p.midiIn(MidiEvent{150, 0x90, key, 100}));
                    REQUIRE(p.midiIn(MidiEvent{5, 0x80, key, 0})); break; }
          case 4: for (int i = 0; i < 10; ++i) p.device(k++); break;
          case 5: p.cycle(k++, {}, true); break;
          default: break;
        }
      };
      if (!inside) applyLoss();
      p.generation = 4;
      play({});
      if (inside) applyLoss();
      const int liftsBefore = p.lifts;
      int64_t liftBlock = -1;
      for (int i = 0; i < 80; ++i) {   // a freeze's lift waits 0.25 s of real time: up to 47 blocks
        bool lossy = false;
        if (liftBlock < 0 && rnd(3) == 0 && p.midi.empty()) { playRaw(lossyBatch()); lossy = true; }   // Task 12e: losses in held blocks and the lift block
        else play(i < 8 && rnd(2) ? std::vector<MidiEvent>{randomNote()} : std::vector<MidiEvent>{});
        if (liftBlock < 0 && p.lifts != liftsBefore) { liftBlock = k - 1; lossyLifts += lossy ? 1 : 0; }
      }
      REQUIRE(liftBlock >= 0);
      std::array<bool, 4> down{};
      for (const auto& [block, e] : sent) {
        if (block < liftBlock) continue;
        const uint8_t type = uint8_t(e.status & 0xf0);
        if (e.data1 < 60 || e.data1 > 63) continue;
        down[size_t(e.data1 - 60)] = type == 0x90 && e.data2 > 0;
      }
      const bool anyDown = down[0] || down[1] || down[2] || down[3];
      if (p.gateHigh()) {
        ++high;
        if (!anyDown) ++violations;
      }
    }
    CHECK(high > 0);
    CHECK(lossyLifts > rbtest::atLeast(10));   // 10 of 300 runs; 1 of 18 when scaled   // lift blocks with a truncated or reordered batch are in the runs
    if (!resoundOn) CHECK(violations == 0);
    else CHECK(violations > 0);   // the property detects a re-sound
  }
}

TEST_CASE("timeline hold (Task 12e): the switch changes nothing outside a hold: whole payloads and rendered outputs equal, both paths") {
  // Two instances, the re-sound on (the Task 12d Part 1 code) and off (production), fed the same 200 normal blocks of
  // random notes (a block of 260 events and budget cuts included), on Live's own device and on a foreign engine, each
  // rendered by its own io core: every command equal field by field, every output frame equal.
  LiveCycle live;
  live.generation = 1;
  live.frames = 256;
  live.rate = 48000.0;
  for (bool foreign : {false, true}) {
    CAPTURE(foreign);
    Rig rigs[2];
    live.outputHostNanos = rigs[0].nanos;
    const uint32_t ids[2] = {rigs[0].io->allocate(), rigs[1].io->allocate()};
    auto a = std::make_unique<std::array<BlockAssembler, 2>>();
    BlockAssemblerTestAccess::setResound((*a)[0], true);
    BlockAssemblerTestAccess::setResound((*a)[1], false);
    SettingsRing settings[2];
    MidiRing midi[2];
    Trace trace[2];
    for (int i = 0; i < 2; ++i) REQUIRE(settings[i].push(voiceLayout(4, VoiceMode::Mono, false, true, true, -1, 1)));
    uint32_t seed = 99;
    const auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
    int renderedDiffer = 0;
    for (int b = 0; b < 200; ++b) {
      std::vector<MidiEvent> evs;
      const int n = b % 37 == 0 ? 260 : int(rnd(12));
      for (int e = 0; e < n; ++e)
        evs.push_back(MidiEvent{int32_t(rnd(256)), uint8_t(rnd(2) ? 0x90 : 0x80), uint8_t(58 + rnd(12)), uint8_t(1 + rnd(127))});
      for (int i = 0; i < 2; ++i) {
        for (const MidiEvent& e : evs) REQUIRE(midi[i].push(e));
        BlockAssembler::Input in;
        in.instanceId = ids[i];
        in.generation = kGen;
        in.hostNanos = rigs[i].nanos;
        if (foreign) {
          in.live = &live;
          in.deltaNanos = 30'000'000;
        }
        (*a)[size_t(i)].process(in, settings[i], midi[i], rigs[i].io->renderRing(ids[i]));
        RenderRing& ring = rigs[i].io->renderRing(ids[i]);
        trace[i].take(ring);
        for (const Payload& pl : trace[i].blocks.back()) REQUIRE(ring.push(pl.c));
        rigs[i].run();
      }
      if (rigs[0].buf != rigs[1].buf) ++renderedDiffer;
    }
    CHECK(trace[0].blocks == trace[1].blocks);
    CHECK(renderedDiffer == 0);
    CHECK((*a)[0].midiOverflow() > 0);
    CHECK((*a)[0].overflow() > 0);
  }
}

TEST_CASE("phase D fixes D: the same-device path is untouched by the cut rule: a restart of the device's line changes no payload or frame") {
  // Live's own device (TimeBase::Cycle commands only). Two instances fed the same 220 blocks of random notes, each rendered
  // by its own io core; the second device's output stamps step +2 ms for good at block 40, so its filtered line re-anchors
  // (the step rule, about 1 s later): the anomaly that cuts a foreign engine's pending DueHost commands. Here every
  // command and every output frame stay equal, and nothing is cut.
  Rig rigs[2];
  const uint32_t ids[2] = {rigs[0].io->allocate(), rigs[1].io->allocate()};
  auto a = std::make_unique<std::array<BlockAssembler, 2>>();
  SettingsRing settings[2];
  MidiRing midi[2];
  Trace trace[2];
  for (int i = 0; i < 2; ++i) REQUIRE(settings[i].push(voiceLayout(4, VoiceMode::Mono, false, true, true, -1, 1)));
  uint32_t seed = 7;
  const auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
  int renderedDiffer = 0;
  for (int b = 0; b < 220; ++b) {
    std::vector<MidiEvent> evs;
    const int n = int(rnd(6));
    for (int e = 0; e < n; ++e)
      evs.push_back(MidiEvent{int32_t(rnd(256)), uint8_t(rnd(2) ? 0x90 : 0x80), uint8_t(58 + rnd(12)), uint8_t(1 + rnd(127))});
    for (int i = 0; i < 2; ++i) {
      for (const MidiEvent& e : evs) REQUIRE(midi[i].push(e));
      BlockAssembler::Input in;
      in.instanceId = ids[i];
      in.generation = kGen;
      in.hostNanos = rigs[i].nanos + 10;
      in.cycleOffset = 512;
      (*a)[size_t(i)].process(in, settings[i], midi[i], rigs[i].io->renderRing(ids[i]));
      RenderRing& ring = rigs[i].io->renderRing(ids[i]);
      trace[i].take(ring);
      for (const Payload& pl : trace[i].blocks.back()) REQUIRE(ring.push(pl.c));
      CycleInfo c = rigs[i].next();
      if (i == 1 && b >= 40) c.outputHostNanos += 2'000'000;
      rigs[i].io->render(c, rigs[i].ptrs.data(), kChans);
    }
    if (rigs[0].buf != rigs[1].buf) ++renderedDiffer;
  }
  CHECK(trace[0].blocks == trace[1].blocks);
  CHECK(renderedDiffer == 0);
  CHECK(rigs[1].io->counters().timelineReanchors > rigs[0].io->counters().timelineReanchors);
  CHECK(rigs[1].io->counters().cuts == 0);
  CHECK(rigs[1].io->cuts(ids[1]) == 0);
}

TEST_CASE("timeline hold (Task 12e): a lift block whose MIDI is truncated or reordered creates no sounding state (Codex's reproductions)") {
  // Switched off (production). In the lift block itself: note-on 64, 255 ignored CCs and its note-off (the block holds 256:
  // the note-off is cut), or note-on 64 at offset 100 then its note-off at offset 10 (sorted, the note-off would come
  // first). Either raised gate 64 for good. A lossy lift batch now forgets and takes nothing: every gate ends low, the
  // player strikes again. A clean note-on in the lift block still sounds (the control).
  for (int variant = 0; variant < 3; ++variant) {
    CAPTURE(variant);
    Plugin p(256, false);
    int64_t k = 0;
    for (; k < 30; ++k) p.cycle(k);
    p.generation = 4;
    p.cycle(k++);
    const int liftsBefore = p.lifts;
    const uint32_t overflowBefore = p.assembler.midiOverflow();
    while (p.lifts == liftsBefore && k < 200) {
      std::vector<MidiEvent> evs;
      if (variant == 0) {
        evs.push_back(MidiEvent{0, 0x90, 64, 100});
        for (int i = 0; i < 255; ++i) evs.push_back(MidiEvent{0, 0xb0, 7, 0});
        evs.push_back(MidiEvent{0, 0x80, 64, 0});
      } else if (variant == 1) {
        evs = {MidiEvent{100, 0x90, 64, 100}, MidiEvent{10, 0x80, 64, 0}};
      } else {
        evs = {MidiEvent{0, 0x90, 64, 100}};
      }
      p.cycle(k++, evs);
    }
    REQUIRE(p.lifts == liftsBefore + 1);
    for (int i = 0; i < 20; ++i) p.cycle(k++);
    if (variant == 0) CHECK(p.assembler.midiOverflow() > overflowBefore);
    CHECK(p.gateHigh() == (variant == 2));
    CHECK(p.assembler.activeVoices() == (variant == 2 ? 1 : 0));
  }
}

TEST_CASE("timeline hold (Task 12e): known limitation since M2, unchanged: a truncated or reordered batch on a normal block can leave a note on") {
  // The same two batches on a normal block, no hold: the block plays what it holds in offset order, as M2's assembler always
  // has (the pop loop's 256 and the sort are unchanged since M2, the M6 tree's code): the cut note-off, or the note-off sorted
  // before its note-on, leaves note 64 sounding with its gate high (midiOverflow counts the first). Recorded in the plan and
  // the fix list as a known limitation, not changed by M7.
  for (int variant = 0; variant < 2; ++variant) {
    CAPTURE(variant);
    Plugin p(256, false);
    int64_t k = 0;
    for (; k < 30; ++k) p.cycle(k);
    const uint32_t overflowBefore = p.assembler.midiOverflow();
    std::vector<MidiEvent> evs;
    if (variant == 0) {
      evs.push_back(MidiEvent{0, 0x90, 64, 100});
      for (int i = 0; i < 255; ++i) evs.push_back(MidiEvent{0, 0xb0, 7, 0});
      evs.push_back(MidiEvent{0, 0x80, 64, 0});
    } else {
      evs = {MidiEvent{100, 0x90, 64, 100}, MidiEvent{10, 0x80, 64, 0}};
    }
    p.cycle(k++, evs);
    for (int i = 0; i < 20; ++i) p.cycle(k++);
    CHECK(p.assembler.midiOverflow() == overflowBefore + (variant == 0 ? 1u : 0u));
    CHECK(p.gateHigh());                         // the limitation, as on the M6 tree
    CHECK(p.assembler.activeVoices() == 1);
  }
}

namespace {
// Task 12d: the io core's coherent readouts, as the host line reads them.
ClockTally tallyOf(IoCore& io, uint32_t id) {
  ClockTally t;
  REQUIRE(io.clockTally(id, t));
  return t;
}
}  // namespace

TEST_CASE("timeline hold (Task 12d): the clock's events by cause: a gap without a reset, a jump with its phase step, a stall's stop and restart") {
  SUBCASE("a 2900-frame break at 120 BPM: a gap over the bound, a phase step under 1/8 beat: no reset, no stop") {
    Plugin p;
    p.rate = ClockRate::Ppqn24;
    int64_t k = 0;
    for (; k < 30; ++k) p.cycle(k);
    p.skipFrom = k;
    p.skipFrames = 2900;
    for (int i = 0; i < 120; ++i) p.cycle(k++);
    const ClockTally t = tallyOf(*p.r.io, p.id);
    CHECK(t.starts == 1);
    CHECK(t.jumps == 0);
    CHECK(t.stops == 0);
    CHECK(t.timeouts == 0);
    CHECK(p.resetRises == 1);
  }
  SUBCASE("an 8223-frame break: one jump, its phase step 0.343 beat, no stop") {
    Plugin p;
    p.rate = ClockRate::Ppqn24;
    int64_t k = 0;
    for (; k < 30; ++k) p.cycle(k);
    p.skipFrom = k;
    p.skipFrames = 8223;
    for (int i = 0; i < 120; ++i) p.cycle(k++);
    const ClockTally t = tallyOf(*p.r.io, p.id);
    CHECK(t.starts == 1);
    CHECK(t.jumps == 1);
    CHECK(std::fabs(std::fabs(t.lastJumpBeats) - 8223.0 / 24000.0) < 0.002);
    CHECK(t.stops == 0);
    CHECK(p.resetRises == 2);
  }
  SUBCASE("a 0.5 s stall: the watchdog's stop, a restart with a reset, no jump") {
    Plugin p;
    p.rate = ClockRate::Ppqn24;
    int64_t k = 0;
    for (; k < 30; ++k) p.cycle(k);
    for (int i = 0; i < 94; ++i, ++k) {
      if (i == 47) p.gate.suspendAfterStall([&] { p.r.io->setSuspended(p.id, true); });   // the watchdog at 0.25 s
      p.device(k);
    }
    for (int i = 0; i < 60; ++i) p.cycle(k++);
    const ClockTally t = tallyOf(*p.r.io, p.id);
    CHECK(t.starts == 2);
    CHECK(t.jumps == 0);
    CHECK(t.stops == 1);      // the suspension's stop Transport, before the liveness window ran out
    CHECK(t.timeouts == 0);
    CHECK(p.resetRises == 2);
  }
  SUBCASE("a hold past the liveness window: a timeout, then a restart") {
    Plugin p;
    p.rate = ClockRate::Ppqn24;
    int64_t k = 0;
    for (; k < 30; ++k) p.cycle(k);
    const uint32_t live = p.generation;
    p.generation = 0;   // the tap stopped publishing: held 0.4 s
    for (int i = 0; i < 75; ++i) p.cycle(k++);
    p.generation = live + 1;
    for (int i = 0; i < 30; ++i) p.cycle(k++);
    const ClockTally t = tallyOf(*p.r.io, p.id);
    CHECK(t.timeouts == 1);
    CHECK(t.stops == 0);
    CHECK(t.starts == 2);
    CHECK(t.jumps == 0);
  }
  SUBCASE("Live's freeze: a stop from the offline render's suspension, then a restart") {
    Plugin p;
    p.rate = ClockRate::Ppqn24;
    int64_t k = 0;
    for (; k < 30; ++k) p.cycle(k);
    for (int i = 0; i < 6; ++i) p.cycle(k++, {}, true);
    for (int i = 0; i < 80; ++i) p.cycle(k++);
    const ClockTally t = tallyOf(*p.r.io, p.id);
    CHECK(t.stops == 1);
    CHECK(t.timeouts == 0);
    CHECK(t.starts == 2);
  }
}

TEST_CASE("timeline hold (Task 12d): the clock tally is one coherent snapshot: an interrupted publication is never read half-done") {
  Rig r;
  const uint32_t id = r.io->allocate();
  ClockTally before;
  before.starts = 1;
  r.io->publishClockTallySteps(id, before, [] {});
  ClockTally next;
  next.starts = 2;
  next.jumps = 1;
  next.stops = 1;
  next.lastJumpBeats = 0.357;
  r.io->publishClockTallySteps(id, next, [&] {   // the first half stored (starts, jumps), the rest not yet
    ClockTally t;
    t.starts = 99;
    CHECK_FALSE(r.io->clockTally(id, t, 8));      // a publication in flight: no read, the caller keeps its value
    CHECK(t.starts == 99);
  });
  const ClockTally t = tallyOf(*r.io, id);
  CHECK(t.starts == 2);
  CHECK(t.jumps == 1);
  CHECK(t.stops == 1);
  CHECK(t.lastJumpBeats == 0.357);
  ClockTally huge;                                 // an in-domain jump far past any fixed-point range: the bits as they are
  huge.jumps = 2;
  huge.lastJumpBeats = 4294967.296;
  r.io->publishClockTallySteps(id, huge, [] {});
  CHECK(tallyOf(*r.io, id).lastJumpBeats == 4294967.296);
}

TEST_CASE("timeline record (Task 15a fixes 5): one coherent record; an interrupted publication is never read half-done") {
  TimelineRecordLock lock;
  TimelineRecord out;
  REQUIRE(lock.read(out));
  CHECK(out.locks == 0);   // nothing published: the zero record
  TimelineRecord before;
  before.held = false;
  before.locks = 1;
  before.liveGeneration = 3;
  lock.publish(before);
  // A dropout and its relock in one later block: held true, locks 1 -> 2 when relocked, losses 0 -> 1, by reason dropout,
  // the tap's break count with them. A reader between the two halves must see neither half alone.
  TimelineRecord next = before;
  next.held = true;
  next.reason = uint8_t(FrameLock::Unlock::Dropout);
  next.lastLoss = uint8_t(FrameLock::Unlock::Dropout);
  next.losses = 1;
  next.lossesBy[size_t(FrameLock::Unlock::Dropout)] = 1;
  next.liveBreaks = 1;
  next.maxBlocksPerCycle = 2;
  next.tapBefore = 10;
  next.liveGaps = 4;
  bool readDuring = true;
  lock.publishSteps(next, [&] {
    TimelineRecord t;
    t.locks = 99;
    readDuring = lock.read(t, 8);   // a publication in flight: no read, the caller keeps its value
    CHECK(t.locks == 99);
  });
  CHECK_FALSE(readDuring);
  REQUIRE(lock.read(out));
  CHECK(out.held);
  CHECK(out.reason == uint8_t(FrameLock::Unlock::Dropout));
  CHECK(out.lastLoss == uint8_t(FrameLock::Unlock::Dropout));
  CHECK(out.locks == 1);
  CHECK(out.losses == 1);
  CHECK(out.lossesBy[size_t(FrameLock::Unlock::Dropout)] == 1);
  CHECK(out.liveBreaks == 1);
  CHECK(out.liveGeneration == 3);
  CHECK(out.maxBlocksPerCycle == 2);
  CHECK(out.tapBefore == 10);
  CHECK(out.liveGaps == 4);
  // Every field round-trips at its extremes.
  TimelineRecord big;
  big.held = true;
  big.reason = 6;
  big.lastLoss = 5;
  big.locks = big.losses = big.maxBlocksPerCycle = big.tapBefore = big.tapAfter = 0xFFFFFFFFu;
  big.liveBreaks = big.liveGeneration = big.liveGaps = 0xFFFFFFFEu;
  for (auto& v : big.lossesBy) v = 0xFFFFFFFDu;
  lock.publish(big);
  REQUIRE(lock.read(out));
  CHECK(out == big);
}

TEST_CASE("timeline record (Task 15a fixes 5): the record a block publishes satisfies the evaluator's accounting") {
  // What the plug-in's ProcessBlock does each block (timelineRecordOf): FrameLock, the loss tally and the tap's record.
  FrameLock fl;
  TimelineLossTally tally;
  TapOrderTally order;
  TimelineRecord prev = timelineRecordOf(fl, tally, order, nullptr, TimelineRecord{}, true);
  LiveCycle c{};
  c.generation = 7;
  c.frames = 256;
  c.rate = 48000.0;
  uint64_t t = 1'000'000'000;
  int64_t s = 1000;
  for (int k = 0; k < 40; ++k) {
    c.startNanos = t;
    c.outputSample = s;
    if (k == 20) { c.breaks += 1; s += 256; }   // a dropout: the sample time skips a cycle
    const FrameLock::Result res = fl.onBlock(t + 100'000, 256, &c);
    tally.note(fl);
    const TimelineRecord rec = timelineRecordOf(fl, tally, order, &c, prev, !res.locked);   // timelineBlock's held
    CHECK(rec.held == !res.locked);
    uint32_t by = 0;
    for (uint32_t v : rec.lossesBy) by += v;
    CHECK(by == rec.losses);                                                     // reasons add up to the losses
    const int lockedNow = rec.held ? 0 : 1, lockedBefore = prev.held ? 0 : 1;
    CHECK(int(rec.locks - prev.locks) == int(rec.losses - prev.losses) + (lockedNow - lockedBefore));   // the lock balance
    CHECK(rec.liveBreaks == c.breaks);
    CHECK(rec.liveGeneration == 7);
    prev = rec;
    t += 5'333'333;
    s += 256;
  }
  CHECK(prev.losses == 1);
  CHECK(prev.locks == 2);
}
