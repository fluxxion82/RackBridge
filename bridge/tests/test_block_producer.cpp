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

BlockInput block(int nFrames, int hostBlockSize = 512, uint32_t bufferFrames = 512) {
  BlockInput in;
  in.instanceId = kId;
  in.generation = kGeneration;
  in.bufferFrames = bufferFrames;
  in.hostBlockSize = hostBlockSize;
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

TEST_CASE("block producer: the cycle length is min(host block, device buffer), the host block when either is unknown") {
  CHECK(BlockProducer::cycleFrames(512, 512, 512) == 512);    // Live's matching case
  CHECK(BlockProducer::cycleFrames(2048, 512, 512) == 512);   // VST3 maxSamplesPerBlock above the device buffer
  CHECK(BlockProducer::cycleFrames(256, 256, 512) == 256);    // host block below the buffer (epoch lagging a shrink, or out of scope)
  CHECK(BlockProducer::cycleFrames(512, 300, 0) == 512);      // device not running: the host block
  CHECK(BlockProducer::cycleFrames(0, 300, 512) == 300);      // no host block size: this block
  CHECK(BlockProducer::cycleFrames(0, 300, 0) == 300);
}

TEST_CASE("block producer: whole blocks start every cycle at offset 0") {
  BlockProducer p;
  CHECK(offsets(p, {block(512), block(512), block(512)}) == std::vector<int>{0, 0, 0});
  CHECK(p.nextOffset() == 0);
}

TEST_CASE("block producer: a loop split (300 + 212 at 512) stamps 0 and 300, then the next cycle starts at 0") {
  BlockProducer p;
  CHECK(offsets(p, {block(300), block(212), block(512), block(100), block(200), block(212)}) ==
        std::vector<int>{0, 300, 0, 0, 100, 300});
  CHECK(p.nextOffset() == 0);
}

TEST_CASE("block producer: a block that would overrun the cycle starts a new one") {
  BlockProducer p;
  // 300, then 300 (300 + 300 > 512: a new cycle at 0), then 212 fits after it (300 + 212 == 512).
  CHECK(offsets(p, {block(300), block(300), block(212), block(512)}) == std::vector<int>{0, 0, 300, 0});
}

TEST_CASE("block producer: a reset zeroes the offset and re-sends the ClockConfig") {
  BlockProducer p;
  CHECK(offsets(p, {block(300)}) == std::vector<int>{0});
  BlockInput in = block(212);
  in.resetPending = true;
  const BlockOutput out = p.process(in);
  CHECK(out.cycleOffset == 0);
  REQUIRE(out.configIndex >= 0);
  CHECK(out.commands[out.configIndex].type == CommandType::ClockConfig);
}

TEST_CASE("block producer: a host block size above the device buffer (2048 vs 512) stamps 0 on every 512-frame block") {
  BlockProducer p;
  CHECK(offsets(p, {block(512, 2048), block(512, 2048), block(512, 2048), block(512, 2048)}) ==
        std::vector<int>{0, 0, 0, 0});
  CHECK(offsets(p, {block(300, 2048), block(212, 2048), block(512, 2048)}) == std::vector<int>{0, 300, 0});
}

TEST_CASE("block producer: a host block below the device buffer (256 vs 512) stamps both halves with 0") {
  // Out of M1 scope: two host blocks per IO cycle cannot be told apart from two cycles, so both get offset 0 and
  // the second half's commands land 256 frames early: the clock is right to within one host block. The same rule
  // covers a buffer that grew while the epoch still says 256 (min() keeps 256 for one republish delay).
  BlockProducer p;
  CHECK(offsets(p, {block(256, 256), block(256, 256), block(256, 256)}) == std::vector<int>{0, 0, 0});
}

TEST_CASE("block producer: generation 0 pushes nothing but still advances the offset") {
  BlockProducer p;
  BlockInput first = block(300);
  first.generation = 0;
  first.bufferFrames = 0;   // device not running: the host block is the cycle
  const BlockOutput a = p.process(first);
  CHECK(a.count == 0);
  CHECK(a.configIndex == -1);
  CHECK(a.cycleOffset == 0);
  CHECK(p.nextOffset() == 300);
  // The device starts between the two halves of a loop-split cycle: the second half is still stamped 300.
  const BlockOutput b = p.process(block(212));
  CHECK(b.cycleOffset == 300);
  REQUIRE(b.count == 2);
  CHECK(b.commands[0].type == CommandType::ClockConfig);
  CHECK(b.commands[1].type == CommandType::Transport);
}

TEST_CASE("block producer: an epoch with buffer 0 uses the host block size") {
  BlockProducer p;
  CHECK(offsets(p, {block(300, 512, 0), block(212, 512, 0), block(300, 512, 0), block(300, 512, 0)}) ==
        std::vector<int>{0, 300, 0, 0});
  CHECK(offsets(p, {block(200, 0, 0), block(100, 0, 0)}) == std::vector<int>{0, 0});   // no size at all: every block is a cycle
}

TEST_CASE("block producer: offline pushes nothing and zeroes the offset") {
  BlockProducer p;
  CHECK(offsets(p, {block(300)}) == std::vector<int>{0});
  BlockInput off = block(212);
  off.offline = true;
  const BlockOutput out = p.process(off);
  CHECK(out.count == 0);
  CHECK(p.nextOffset() == 0);
  CHECK(offsets(p, {block(300), block(212)}) == std::vector<int>{0, 300});
}

TEST_CASE("block producer: instance id 0 pushes nothing") {
  BlockProducer p;
  BlockInput in = block(512);
  in.instanceId = 0;
  CHECK(p.process(in).count == 0);
}

TEST_CASE("block producer: the ClockConfig goes out once per generation, rate and pulse width, and again after a failed push") {
  BlockProducer p;
  BlockOutput out = p.process(block(512));
  REQUIRE(out.count == 2);
  REQUIRE(out.configIndex == 0);
  const Command& c = out.commands[0];
  CHECK(c.type == CommandType::ClockConfig);
  CHECK(c.instanceId == kId);
  CHECK(c.generation == kGeneration);
  CHECK(c.rate == ClockRate::Ppqn24);
  CHECK(c.pulseWidthMs == 5.0);
  p.configSent(c);

  out = p.process(block(512));
  CHECK(out.count == 1);   // Transport only
  CHECK(out.configIndex == -1);
  CHECK(out.commands[0].type == CommandType::Transport);

  BlockInput in = block(512);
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
  BlockInput in = block(512);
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
  BlockInput in = block(212);
  in.hostNanos = 123'456'789;
  p.process(block(300));   // offset 300 for the next block
  const BlockOutput out = p.process(in);
  REQUIRE(out.count == 2);
  for (int i = 0; i < out.count; ++i) {
    CHECK(out.commands[i].hostNanos == 123'456'789u);
    CHECK(out.commands[i].cycleOffset == 300);
  }
}

// ---- end to end: the producer's commands through a RenderRing into IoCore -------------------------------------

namespace {

// Pushes a block's commands as ProcessBlock does; false if any push failed.
bool push(BlockProducer& p, RenderRing& ring, const BlockInput& in) {
  const BlockOutput out = p.process(in);
  bool ok = true;
  for (int i = 0; i < out.count; ++i) {
    if (ring.push(out.commands[i])) {
      if (i == out.configIndex) p.configSent(out.commands[i]);
    } else {
      ok = false;
    }
  }
  return ok;
}

BlockInput hostBlock(uint32_t id, int nFrames, bool playing, uint64_t hostNanos) {
  BlockInput in;
  in.instanceId = id;
  in.generation = kGen;
  in.bufferFrames = kFrames;
  in.hostBlockSize = kFrames;
  in.nFrames = nFrames;
  in.playing = playing;
  in.ppq = 0.0;
  in.tempo = 120.0;
  in.rate = ClockRate::Quarter;
  in.pulseWidthMs = 5.0;
  in.hostNanos = hostNanos;
  return in;
}

}  // namespace

TEST_CASE("block producer end to end: a whole block's anchor lands at the cycle's output sample + trim") {
  for (const int trim : {0, 37}) {
    CAPTURE(trim);
    Rig r(trim);
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));   // run on ES-8 out 2 (channel 1)
    r.run();
    REQUIRE(r.io->clockOwner() == id);
    BlockProducer p;
    // Live renders the block during the next cycle, before our IOProc runs in it (after-host order).
    REQUIRE(push(p, r.io->renderRing(id), hostBlock(id, kFrames, true, r.nanos + 10)));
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
    r.run();
    BlockProducer p;
    // One IO cycle split in two host blocks: the first starts the transport, the second stops it, so the run
    // gate is high exactly from the first anchor to the second.
    RenderRing& ring = r.io->renderRing(id);
    REQUIRE(push(p, ring, hostBlock(id, 300, true, r.nanos + 10)));
    REQUIRE(push(p, ring, hostBlock(id, 212, false, r.nanos + 20)));
    CHECK(p.nextOffset() == 0);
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
