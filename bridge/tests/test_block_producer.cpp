// BlockProducer, the plug-in's per-block producer logic: cycle offsets, the ClockConfig record and the commands of
// a block; then end to end through a RenderRing into IoCore with the fake cycles of io_core_fixture.h.
#include "doctest/doctest.h"
#include "io_core_fixture.h"
#include "rackbridge/bridge/block_producer.h"
#include <vector>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {

constexpr uint32_t kId = 0x11;
constexpr uint32_t kGeneration = 3;

// The identity of an IO cycle as Bridge::cycleStamp() reads it. Cycle n of a test is sample 1000 + 512 n.
struct Stamp {
  bool valid{true};
  uint32_t generation{kGeneration};
  int64_t sample{0};
};
Stamp cycleN(int n) { return Stamp{true, kGeneration, 1000 + 512 * int64_t(n)}; }
const Stamp kNoStamp{false, 0, 0};   // a failed read, or no valid snapshot

BlockInput block(int nFrames, Stamp s, int hostBlockSize = 512, uint32_t bufferFrames = 512) {
  BlockInput in;
  in.instanceId = kId;
  in.generation = kGeneration;
  in.bufferFrames = bufferFrames;
  in.hostBlockSize = hostBlockSize;
  in.cycleValid = s.valid;
  in.cycleGeneration = s.generation;
  in.cycleSample = s.sample;
  in.nFrames = nFrames;
  in.playing = true;
  in.ppq = 4.0;
  in.tempo = 120.0;
  in.rate = ClockRate::Ppqn24;
  in.pulseWidthMs = 5.0;
  in.hostNanos = 1'000'000;
  return in;
}

// Runs the blocks through the producer (every ClockConfig push succeeds) and returns each block's stamped offset.
std::vector<int> offsets(BlockProducer& p, const std::vector<BlockInput>& blocks) {
  std::vector<int> r;
  for (const BlockInput& in : blocks) {
    const BlockOutput out = p.process(in);
    if (out.configIndex >= 0) p.configSent(out.commands[out.configIndex]);
    r.push_back(out.cycleOffset);
    for (int i = 0; i < out.count; ++i) CHECK(out.commands[i].cycleOffset == out.cycleOffset);
  }
  return r;
}

const Command* find(const BlockOutput& out, CommandType t) {
  for (int i = 0; i < out.count; ++i)
    if (out.commands[i].type == t) return &out.commands[i];
  return nullptr;
}

}  // namespace

TEST_CASE("block producer: the guard's cap is max(host block, device buffer), this block when the host size is unknown") {
  CHECK(BlockProducer::capFrames(512, 512, 512) == 512);    // Live's matching case
  CHECK(BlockProducer::capFrames(2048, 512, 512) == 2048);  // VST3 maxSamplesPerBlock above the device buffer
  CHECK(BlockProducer::capFrames(256, 256, 512) == 512);    // host block below the device buffer
  CHECK(BlockProducer::capFrames(512, 300, 0) == 512);      // device not running: the host block
  CHECK(BlockProducer::capFrames(0, 300, 512) == 512);
  CHECK(BlockProducer::capFrames(0, 300, 0) == 300);        // nothing known: this block
}

TEST_CASE("block producer: whole blocks, each in a new cycle, start at offset 0") {
  BlockProducer p;
  CHECK(offsets(p, {block(512, cycleN(0)), block(512, cycleN(1)), block(512, cycleN(2))}) == std::vector<int>{0, 0, 0});
  CHECK(p.hasCycle());
}

TEST_CASE("block producer: a loop split (300 + 212) in one cycle stamps 0 and 300, the next cycle starts at 0") {
  BlockProducer p;
  CHECK(offsets(p, {block(300, cycleN(0)), block(212, cycleN(0)), block(512, cycleN(1)), block(100, cycleN(2)),
                    block(200, cycleN(2)), block(212, cycleN(2)), block(512, cycleN(3))}) ==
        std::vector<int>{0, 300, 0, 0, 100, 300, 0});
}

TEST_CASE("block producer: the identity decides, not the buffer sizes the epoch reports") {
  // Growth (device 256 -> 512, host maximum 512, the epoch still says 256): the split is still 0, 300.
  BlockProducer grow;
  CHECK(offsets(grow, {block(256, cycleN(0), 512, 256), block(300, cycleN(1), 512, 256), block(212, cycleN(1), 512, 256),
                       block(512, cycleN(2), 512, 256)}) == std::vector<int>{0, 0, 300, 0});
  // Shrink (device 512 -> 256, host maximum 2048, the epoch still says 512): every 256-frame cycle starts at 0.
  BlockProducer shrink;
  CHECK(offsets(shrink, {block(256, cycleN(0), 2048, 512), block(256, cycleN(1), 2048, 512), block(256, cycleN(2), 2048, 512)}) ==
        std::vector<int>{0, 0, 0});
}

TEST_CASE("block producer: a host block below the device buffer (256-frame blocks, 512-frame cycles) stamps 0, 256") {
  BlockProducer p;
  CHECK(offsets(p, {block(256, cycleN(0), 256, 512), block(256, cycleN(0), 256, 512), block(256, cycleN(1), 256, 512),
                    block(256, cycleN(1), 256, 512)}) == std::vector<int>{0, 256, 0, 256});
}

TEST_CASE("block producer: a host block size above the device buffer (2048 vs 512)") {
  BlockProducer p;
  CHECK(offsets(p, {block(512, cycleN(0), 2048), block(512, cycleN(1), 2048), block(300, cycleN(2), 2048),
                    block(212, cycleN(2), 2048), block(512, cycleN(3), 2048)}) == std::vector<int>{0, 0, 0, 300, 0});
}

TEST_CASE("block producer: failed reads count as the same cycle; the guard restarts the count at the cap") {
  BlockProducer p;
  // 128-frame blocks, cap 512: 0, 128, 256, 384, then 512 + 128 > 512 restarts at 0.
  CHECK(offsets(p, {block(128, kNoStamp), block(128, kNoStamp), block(128, kNoStamp), block(128, kNoStamp),
                    block(128, kNoStamp)}) == std::vector<int>{0, 128, 256, 384, 0});
  // A failed read in the middle of a split keeps the stored identity: the following block of the same cycle
  // continues the count, the next cycle's identity starts at 0.
  BlockProducer q;
  CHECK(offsets(q, {block(200, cycleN(0)), block(100, kNoStamp), block(212, cycleN(0)), block(300, cycleN(1))}) ==
        std::vector<int>{0, 200, 300, 0});
  // Whole blocks with failed reads are each stamped 0 (nFrames >= cap).
  BlockProducer w;
  CHECK(offsets(w, {block(512, kNoStamp), block(512, kNoStamp)}) == std::vector<int>{0, 0});
}

TEST_CASE("block producer: a missed cycle (identity unchanged across two whole blocks) stamps 0, 0") {
  BlockProducer p;
  CHECK(offsets(p, {block(512, cycleN(0)), block(512, cycleN(0))}) == std::vector<int>{0, 0});
  // The same for a block that would end past the cap: 300 + 300 > 512.
  BlockProducer q;
  CHECK(offsets(q, {block(300, cycleN(0)), block(300, cycleN(0)), block(212, cycleN(0))}) == std::vector<int>{0, 0, 300});
}

TEST_CASE("block producer: a generation change is a new cycle even at the same sample time") {
  BlockProducer p;
  Stamp other = cycleN(0);
  other.generation = kGeneration + 1;
  CHECK(offsets(p, {block(300, cycleN(0)), block(212, other)}) == std::vector<int>{0, 0});
}

TEST_CASE("block producer: a reset stamps 0, clears the identity and re-sends the ClockConfig") {
  BlockProducer p;
  CHECK(offsets(p, {block(300, cycleN(0))}) == std::vector<int>{0});
  BlockInput in = block(100, cycleN(0));   // the same identity as before the reset: still 0
  in.resetPending = true;
  const BlockOutput out = p.process(in);
  CHECK(out.cycleOffset == 0);
  REQUIRE(out.configIndex >= 0);
  CHECK(out.commands[out.configIndex].type == CommandType::ClockConfig);
  // A reset with a failed read: 0, and no identity is kept.
  BlockProducer q;
  CHECK(offsets(q, {block(300, cycleN(0))}) == std::vector<int>{0});
  BlockInput r = block(100, kNoStamp);
  r.resetPending = true;
  CHECK(q.process(r).cycleOffset == 0);
  CHECK_FALSE(q.hasCycle());
  CHECK(q.nextOffset() == 100);
}

TEST_CASE("block producer: generation 0 pushes nothing but tracks the identity and advances the offset") {
  BlockProducer p;
  BlockInput first = block(300, cycleN(0));
  first.generation = 0;
  first.bufferFrames = 0;   // device not running
  const BlockOutput a = p.process(first);
  CHECK(a.count == 0);
  CHECK(a.configIndex == -1);
  CHECK(a.cycleOffset == 0);
  CHECK(p.nextOffset() == 300);
  CHECK(p.hasCycle());
  // The epoch opens between the two halves of a loop-split cycle: the second half is still stamped 300.
  const BlockOutput b = p.process(block(212, cycleN(0)));
  CHECK(b.cycleOffset == 300);
  REQUIRE(b.count == 2);
  CHECK(b.commands[0].type == CommandType::ClockConfig);
  CHECK(b.commands[1].type == CommandType::Transport);
}

TEST_CASE("block producer: before-host and after-host stamps give the same offsets") {
  // The same host blocks (cycle by cycle: 512 | 300 + 212 | 512 | 100 + 200 + 212). After-host, Live renders
  // before our IOProc publishes, so its blocks read the previous cycle's stamp; before-host, they read the
  // current cycle's. Either way the stamp changes once per cycle, between the cycles' blocks.
  const std::vector<std::vector<int>> cycles{{512}, {300, 212}, {512}, {100, 200, 212}};
  for (const bool beforeHost : {false, true}) {
    CAPTURE(beforeHost);
    std::vector<BlockInput> blocks;
    for (int k = 0; k < int(cycles.size()); ++k)
      for (int n : cycles[size_t(k)]) blocks.push_back(block(n, cycleN(beforeHost ? k : k - 1)));
    BlockProducer p;
    CHECK(offsets(p, blocks) == std::vector<int>{0, 0, 300, 0, 0, 100, 300});
  }
}

TEST_CASE("block producer: offline pushes nothing, stamps 0 and clears the identity") {
  BlockProducer p;
  CHECK(offsets(p, {block(300, cycleN(0))}) == std::vector<int>{0});
  BlockInput off = block(212, cycleN(0));
  off.offline = true;
  const BlockOutput out = p.process(off);
  CHECK(out.count == 0);
  CHECK(out.cycleOffset == 0);
  CHECK(p.nextOffset() == 0);
  CHECK_FALSE(p.hasCycle());
  CHECK(offsets(p, {block(212, cycleN(0)), block(300, cycleN(1)), block(212, cycleN(1))}) == std::vector<int>{0, 0, 300});
}

TEST_CASE("block producer: instance id 0 pushes nothing") {
  BlockProducer p;
  BlockInput in = block(512, cycleN(0));
  in.instanceId = 0;
  CHECK(p.process(in).count == 0);
}

TEST_CASE("block producer: the ClockConfig goes out once per generation, rate and pulse width, and again after a failed push") {
  BlockProducer p;
  BlockOutput out = p.process(block(512, cycleN(0)));
  REQUIRE(out.count == 2);
  REQUIRE(out.configIndex == 0);
  const Command& c = out.commands[0];
  CHECK(c.type == CommandType::ClockConfig);
  CHECK(c.instanceId == kId);
  CHECK(c.generation == kGeneration);
  CHECK(c.rate == ClockRate::Ppqn24);
  CHECK(c.pulseWidthMs == 5.0);
  p.configSent(c);

  out = p.process(block(512, cycleN(0)));
  CHECK(out.count == 1);   // Transport only
  CHECK(out.configIndex == -1);
  CHECK(out.commands[0].type == CommandType::Transport);

  BlockInput in = block(512, cycleN(0));
  in.generation = kGeneration + 1;   // a new generation (restart)
  out = p.process(in);
  REQUIRE(out.configIndex == 0);
  CHECK(out.commands[0].generation == kGeneration + 1);
  // The push failed: the caller does not call configSent, so the next block sends it again.
  out = p.process(in);
  REQUIRE(out.configIndex == 0);
  p.configSent(out.commands[0]);
  CHECK(p.process(in).configIndex == -1);

  in.rate = ClockRate::Sixteenth;    // a rate change
  out = p.process(in);
  REQUIRE(out.configIndex == 0);
  CHECK(out.commands[0].rate == ClockRate::Sixteenth);
  p.configSent(out.commands[0]);
  CHECK(p.process(in).configIndex == -1);

  in.pulseWidthMs = 12.5;            // a width change
  out = p.process(in);
  REQUIRE(out.configIndex == 0);
  CHECK(out.commands[0].pulseWidthMs == 12.5);
  p.configSent(out.commands[0]);
  CHECK(p.process(in).configIndex == -1);
}

TEST_CASE("block producer: the Transport runs only while playing and active, every block that is not offline") {
  BlockProducer p;
  BlockInput in = block(512, cycleN(0));
  in.ppq = 7.25;
  in.tempo = 133.0;
  BlockOutput out = p.process(in);
  const Command* t = find(out, CommandType::Transport);
  REQUIRE(t);
  CHECK(t->running == 1);
  CHECK(t->ppq == 7.25);
  CHECK(t->tempo == 133.0);
  CHECK(t->instanceId == kId);
  CHECK(t->generation == kGeneration);

  in.playing = false;
  t = find(out = p.process(in), CommandType::Transport);
  REQUIRE(t);
  CHECK(t->running == 0);

  in.playing = true;
  in.active = false;   // the host deactivated the plug-in but keeps calling
  t = find(out = p.process(in), CommandType::Transport);
  REQUIRE(t);
  CHECK(t->running == 0);

  in.active = true;
  in.offline = true;
  CHECK(p.process(in).count == 0);
}

TEST_CASE("block producer: one hostNanos per block, carried into both commands") {
  BlockProducer p;
  BlockInput in = block(212, cycleN(0));
  in.hostNanos = 123'456'789;
  p.process(block(300, cycleN(0)));   // the same cycle: offset 300 for the next block
  const BlockOutput out = p.process(in);
  REQUIRE(out.count == 2);
  for (int i = 0; i < out.count; ++i) {
    CHECK(out.commands[i].hostNanos == 123'456'789u);
    CHECK(out.commands[i].cycleOffset == 300);
  }
}

// ---- end to end: the producer's commands through a RenderRing into IoCore -------------------------------------
// The cycle identity is derived from the fake cycles the test feeds IoCore, as the real IOProc publishes it: once
// per cycle, at our IOProc's entry. After-host (Live's IOProc first, the normal order), Live's blocks in a cycle read
// the stamp of the previous cycle; before-host, of the current one.

namespace {

// What Bridge::cycleStamp() reads after our IOProc ran cycle c.
Stamp stampOf(const CycleInfo& c) { return Stamp{c.timestampValid, kGen, c.outputSample}; }

// A block as ProcessBlock builds it: generation and buffer from one epoch load, the identity from one stamp read.
BlockInput hostBlock(const Rig& r, uint32_t id, int nFrames, bool playing, uint64_t hostNanos, Stamp s,
                     int hostBlockSize = kFrames) {
  const IoCore::Epoch ep = r.io->epoch();
  BlockInput in;
  in.instanceId = id;
  in.generation = ep.generation;
  in.bufferFrames = ep.bufferFrames;
  in.hostBlockSize = hostBlockSize;
  in.cycleValid = s.valid;
  in.cycleGeneration = s.generation;
  in.cycleSample = s.sample;
  in.nFrames = nFrames;
  in.playing = playing;
  in.ppq = 0.0;
  in.tempo = 120.0;
  in.rate = ClockRate::Quarter;
  in.pulseWidthMs = 5.0;
  in.hostNanos = hostNanos;
  return in;
}

// Pushes a block's commands as ProcessBlock does (every push must succeed); returns the block's cycle offset.
int push(BlockProducer& p, RenderRing& ring, const BlockInput& in) {
  const BlockOutput out = p.process(in);
  for (int i = 0; i < out.count; ++i) {
    REQUIRE(ring.push(out.commands[i]));
    if (i == out.configIndex) p.configSent(out.commands[i]);
  }
  return out.cycleOffset;
}

}  // namespace

TEST_CASE("block producer end to end: a whole block's anchor lands at the cycle's output sample + trim") {
  for (const int trim : {0, 37}) {
    CAPTURE(trim);
    Rig r(trim);
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));   // run on ES-8 out 2 (channel 1)
    const CycleInfo prev = r.run();
    REQUIRE(r.io->clockOwner() == id);
    BlockProducer p;
    // Live renders the block during the next cycle, before our IOProc runs in it (after-host order).
    CHECK(push(p, r.io->renderRing(id), hostBlock(r, id, kFrames, true, r.nanos + 10, stampOf(prev))) == 0);
    r.run();
    CHECK(r.io->renderOrder() == RenderOrder::AfterHost);
    CHECK(r.firstFrameNot(1, 0.f) == trim);   // anchor = this cycle's outputSample + 0 + trim
    CHECK(r.at(1, kFrames - 1) == 0.5f);
    CHECK(r.io->counters().lateAnchors == 0);
  }
}

TEST_CASE("block producer end to end: a loop-split pair anchors at the cycle's output sample + 0 and + 300 (+ trim)") {
  for (const int trim : {0, 37}) {
    CAPTURE(trim);
    Rig r(trim);
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
    const CycleInfo prev = r.run();
    BlockProducer p;
    // One IO cycle split in two host blocks: the first starts the transport, the second stops it, so the run
    // gate is high exactly from the first anchor to the second.
    RenderRing& ring = r.io->renderRing(id);
    CHECK(push(p, ring, hostBlock(r, id, 300, true, r.nanos + 10, stampOf(prev))) == 0);
    CHECK(push(p, ring, hostBlock(r, id, 212, false, r.nanos + 20, stampOf(prev))) == 300);
    r.run();
    const int start = trim, stop = 300 + trim;
    if (start > 0) CHECK(r.at(1, start - 1) == 0.f);
    CHECK(r.at(1, start) == 0.5f);
    CHECK(r.at(1, stop - 1) == 0.5f);
    CHECK(r.at(1, stop) == 0.f);
    CHECK(r.firstFrameNot(1, 0.f) == start);
    CHECK(r.io->counters().dropped == 0);
    CHECK(r.io->counters().unanchored == 0);
  }
}

TEST_CASE("block producer end to end: buffer growth 256 -> 512 while the epoch still says 256: a split lands at 0 and 300") {
  // The review's case: the device runs 512-frame cycles, the host maximum is 512, and the epoch still reports 256
  // (the main thread republishes it after the buffer-size listener). Sizes would stamp the split 0, 0, and a start
  // and stop in one cycle would cancel out; the cycle identity stamps 0, 300.
  for (const int trim : {0, 37}) {
    CAPTURE(trim);
    Rig r(trim);
    r.io->republishBufferFrames(kGen, 256);   // the device ran at 256 frames
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
    CycleInfo prev = r.run(true, 256);
    BlockProducer p;
    RenderRing& ring = r.io->renderRing(id);
    CHECK(push(p, ring, hostBlock(r, id, 256, false, r.nanos + 10, stampOf(prev))) == 0);   // a stopped 256 cycle
    prev = r.run(true, 256);
    REQUIRE(r.io->epoch().bufferFrames == 256);
    // The buffer grows: the next cycle is 512 frames, split by a loop point at 300.
    CHECK(push(p, ring, hostBlock(r, id, 300, true, r.nanos + 10, stampOf(prev))) == 0);
    CHECK(push(p, ring, hostBlock(r, id, 212, false, r.nanos + 20, stampOf(prev))) == 300);
    r.run(true, 512);
    CHECK(r.firstFrameNot(1, 0.f) == trim);   // the run gate rises at the start ...
    CHECK(r.at(1, 300 + trim - 1) == 0.5f);
    CHECK(r.at(1, 300 + trim) == 0.f);        // ... and falls at the stop, 300 frames later
    CHECK(r.io->counters().dropped == 0);
    CHECK(r.io->counters().unanchored == 0);
  }
}

TEST_CASE("block producer end to end: buffer shrink 512 -> 256 (host maximum 2048, epoch still 512): a stop applies at frame 0") {
  // Sizes would count 256-frame cycles against 512 (0, 256) and land the stop one buffer late; every new cycle's
  // identity stamps 0.
  for (const int trim : {0, 37}) {
    CAPTURE(trim);
    Rig r(trim);
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
    CycleInfo prev = r.run();
    BlockProducer p;
    RenderRing& ring = r.io->renderRing(id);
    CHECK(push(p, ring, hostBlock(r, id, 512, true, r.nanos + 10, stampOf(prev), 2048)) == 0);   // start in a 512 cycle
    prev = r.run();
    CHECK(r.at(1, kFrames - 1) == 0.5f);
    REQUIRE(r.io->epoch().bufferFrames == 512);
    // The buffer shrinks to 256; the epoch keeps saying 512.
    std::vector<int> offs;
    offs.push_back(push(p, ring, hostBlock(r, id, 256, true, r.nanos + 10, stampOf(prev), 2048)));   // still running
    prev = r.run(true, 256);
    for (int f = 0; f < 256; ++f) REQUIRE(r.at(1, f) == 0.5f);
    offs.push_back(push(p, ring, hostBlock(r, id, 256, false, r.nanos + 10, stampOf(prev), 2048)));  // stop
    prev = r.run(true, 256);
    if (trim > 0) CHECK(r.at(1, trim - 1) == 0.5f);
    CHECK(r.at(1, trim) == 0.f);              // the stop lands at this cycle's frame 0 (+ trim), not a buffer late
    CHECK(r.at(1, 255) == 0.f);
    offs.push_back(push(p, ring, hostBlock(r, id, 256, false, r.nanos + 10, stampOf(prev), 2048)));
    r.run(true, 256);
    for (int f = 0; f < 256; ++f)   // (the buffer's tail beyond 256 frames is stale: check the cycle only) REQUIRE(r.at(1, f) == 0.f);
    CHECK(offs == std::vector<int>{0, 0, 0});
    CHECK(r.io->counters().dropped == 0);
    CHECK(r.io->counters().unanchored == 0);
  }
}

TEST_CASE("block producer end to end: before-host order, the stamp of the current cycle") {
  // Our IOProc runs first in each cycle and publishes before Live renders, so Live's blocks read the current
  // cycle's stamp; they are rendered after our entry and drained in the next cycle (a stop lands one buffer late:
  // the documented before-host limitation). The offsets are the same as after-host.
  Rig r;
  const uint32_t id = r.io->allocate();
  REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
  CycleInfo cur = r.run();
  BlockProducer p;
  RenderRing& ring = r.io->renderRing(id);
  std::vector<int> offs;
  offs.push_back(push(p, ring, hostBlock(r, id, 300, true, cur.entryNanos + 10, stampOf(cur))));
  offs.push_back(push(p, ring, hostBlock(r, id, 212, true, cur.entryNanos + 20, stampOf(cur))));
  cur = r.run();
  CHECK(r.io->renderOrder() == RenderOrder::BeforeHost);
  CHECK(r.at(1, 0) == 0.5f);   // the start anchored in the previous cycle applies at once
  offs.push_back(push(p, ring, hostBlock(r, id, 512, true, cur.entryNanos + 10, stampOf(cur))));
  cur = r.run();
  offs.push_back(push(p, ring, hostBlock(r, id, 300, true, cur.entryNanos + 10, stampOf(cur))));
  offs.push_back(push(p, ring, hostBlock(r, id, 212, false, cur.entryNanos + 20, stampOf(cur))));
  r.run();
  CHECK(offs == std::vector<int>{0, 300, 0, 0, 300});
  CHECK(r.io->counters().dropped == 0);
  CHECK(r.io->counters().unanchored == 0);
}
