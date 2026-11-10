// BlockProducer, the plug-in's per-block producer logic: cycle offsets, the ClockConfig record and the commands of
// a block; then end to end through a RenderRing into IoCore with the fake cycles of io_core_fixture.h.
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "io_core_fixture.h"
#include "rackbridge/bridge/block_producer.h"
#include <array>
#include <vector>

using namespace rackbridge;
using namespace rackbridge::bridge;
using namespace iocorefix;

namespace {

constexpr uint32_t kId = 0x11;
constexpr uint32_t kGeneration = 3;

// The identity of an IO cycle and the device maximum as Bridge::cycleStamp() reads them (one read). Cycle n of a
// test is sample 1000 + 512 n; the device maximum is the fixtures' 4096 unless a test says otherwise.
struct Stamp {
  bool valid{true};
  uint32_t generation{kGeneration};
  int64_t sample{0};
  uint32_t maxFrames{kMaxFrames};
  bool readOk{true};
};
Stamp cycleN(int n, uint32_t maxFrames = kMaxFrames) { return Stamp{true, kGeneration, 1000 + 512 * int64_t(n), maxFrames}; }
const Stamp kNoStamp{false, 0, 0, 0, false};     // a failed (torn) seqlock read: same cycle
const Stamp kInvalidStamp{false, 0, 0, 0, true};  // read ok, no valid snapshot (stopped, not cycled yet): no cycle

BlockInput block(int nFrames, Stamp s, int hostBlockSize = 512) {
  BlockInput in;
  in.instanceId = kId;
  in.generation = kGeneration;
  in.hostBlockSize = hostBlockSize;
  in.cycleReadOk = s.readOk;
  in.cycleValid = s.valid;
  in.cycleGeneration = s.generation;
  in.cycleSample = s.sample;
  in.deviceMaxFrames = s.maxFrames;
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

TEST_CASE("block producer: the guard's cap is max(host block, device maximum), the fallback when the maximum is unknown") {
  CHECK(BlockProducer::capFrames(512, 512, 4096) == 4096);    // Live's case: the device maximum bounds the cycle
  CHECK(BlockProducer::capFrames(8192, 512, 4096) == 8192);   // a host maximum above the device maximum
  CHECK(BlockProducer::capFrames(256, 256, 512) == 512);      // host block below the device maximum
  CHECK(BlockProducer::capFrames(0, 300, 1024) == 1024);      // host size unknown: this block, then the device maximum
  CHECK(BlockProducer::capFrames(0, 2048, 1024) == 2048);
  // Unknown device maximum (no valid snapshot, a failed read or a failed HAL query): kFallbackMaxFrames.
  CHECK(BlockProducer::kFallbackMaxFrames == 16384);
  CHECK(BlockProducer::capFrames(512, 300, 0) == BlockProducer::kFallbackMaxFrames);
  CHECK(BlockProducer::capFrames(0, 300, 0) == BlockProducer::kFallbackMaxFrames);
  CHECK(BlockProducer::capFrames(32768, 300, 0) == 32768);
  CHECK(BlockProducer::capFrames(0, 0x7fffffff, 0xffffffffu) == 0x7fffffff);   // clamped, no overflow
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

TEST_CASE("block producer: the identity decides, not buffer sizes") {
  // Growth (device 256 -> 512, host maximum 512): the split is 0, 300 whatever the epoch reports (no input any more).
  BlockProducer grow;
  CHECK(offsets(grow, {block(256, cycleN(0), 512), block(300, cycleN(1), 512), block(212, cycleN(1), 512),
                       block(512, cycleN(2), 512)}) == std::vector<int>{0, 0, 300, 0});
  // Shrink (device 512 -> 256, host maximum 2048): every 256-frame cycle starts at 0.
  BlockProducer shrink;
  CHECK(offsets(shrink, {block(256, cycleN(0), 2048), block(256, cycleN(1), 2048), block(256, cycleN(2), 2048)}) ==
        std::vector<int>{0, 0, 0});
}

TEST_CASE("block producer: growth 256 -> 512 with a host maximum of 256: a two-block cycle stamps 0, 256") {
  // The device grows from 256 to 512 frames while the host maximum stays 256, so Live renders the 512-frame cycle
  // as two 256-frame blocks reading the same identity. A guard bounded by max(host maximum, the epoch's 256) would
  // reset both to 0; the device maximum (4096) cannot lag and leaves the split alone.
  BlockProducer p;
  CHECK(offsets(p, {block(256, cycleN(0), 256), block(256, cycleN(1), 256), block(256, cycleN(2), 256),
                    block(256, cycleN(2), 256), block(256, cycleN(3), 256), block(256, cycleN(3), 256)}) ==
        std::vector<int>{0, 0, 0, 256, 0, 256});
}

TEST_CASE("block producer: a host block below the device buffer (256-frame blocks, 512-frame cycles) stamps 0, 256") {
  BlockProducer p;
  CHECK(offsets(p, {block(256, cycleN(0), 256), block(256, cycleN(0), 256), block(256, cycleN(1), 256),
                    block(256, cycleN(1), 256)}) == std::vector<int>{0, 256, 0, 256});
  // Even on a device whose maximum is its buffer (512): two blocks of 256 fill the cycle exactly.
  BlockProducer q;
  CHECK(offsets(q, {block(256, cycleN(0, 512), 256), block(256, cycleN(0, 512), 256), block(256, cycleN(1, 512), 256)}) ==
        std::vector<int>{0, 256, 0});
}

TEST_CASE("block producer: a host block size above the device buffer (2048 vs 512)") {
  BlockProducer p;
  CHECK(offsets(p, {block(512, cycleN(0), 2048), block(512, cycleN(1), 2048), block(300, cycleN(2), 2048),
                    block(212, cycleN(2), 2048), block(512, cycleN(3), 2048)}) == std::vector<int>{0, 0, 0, 300, 0});
}

TEST_CASE("block producer: failed reads count as the same cycle; with no device maximum the guard uses the fallback") {
  // A failed read carries no device maximum (deviceMaxFrames 0): cap = max(512, kFallbackMaxFrames) = 16384.
  // 512-frame blocks: 0, 512, ..., 15872, then 16384 + 512 > 16384 restarts at 0.
  constexpr int kBlocks = BlockProducer::kFallbackMaxFrames / 512;
  BlockProducer p;
  std::vector<BlockInput> blocks;
  std::vector<int> want;
  for (int k = 0; k <= kBlocks; ++k) {
    blocks.push_back(block(512, kNoStamp));
    want.push_back(k < kBlocks ? 512 * k : 0);
  }
  CHECK(offsets(p, blocks) == want);
  // The same with a valid identity whose device maximum is unknown (the HAL query failed at start).
  BlockProducer u;
  blocks.clear();
  for (int k = 0; k <= kBlocks; ++k) blocks.push_back(block(512, cycleN(0, 0)));
  CHECK(offsets(u, blocks) == want);
  // A failed read in the middle of a split keeps the stored identity: the following block of the same cycle
  // continues the count, the next cycle's identity starts at 0.
  BlockProducer q;
  CHECK(offsets(q, {block(200, cycleN(0)), block(100, kNoStamp), block(212, cycleN(0)), block(300, cycleN(1))}) ==
        std::vector<int>{0, 200, 300, 0});
}

TEST_CASE("block producer: an invalid snapshot is no cycle: it stamps 0 and clears the identity and the count") {
  // The device is stopped (generation 0, invalid snapshot), then starts: the epoch opens before our first IOProc
  // publish (after-host order), so one block sees the new generation with an invalid snapshot. Nothing builds up.
  BlockProducer p;
  std::vector<BlockInput> blocks;
  for (int k = 0; k < 40; ++k) {   // more than kFallbackMaxFrames frames while stopped
    BlockInput in = block(512, kInvalidStamp);
    in.generation = 0;
    blocks.push_back(in);
  }
  blocks.push_back(block(512, kInvalidStamp));   // the epoch is open, our IOProc has not published yet
  CHECK(offsets(p, blocks) == std::vector<int>(blocks.size(), 0));
  CHECK_FALSE(p.hasCycle());
  // Then valid identities: the first starts at 0, splits are counted as usual.
  CHECK(offsets(p, {block(512, cycleN(0)), block(300, cycleN(1)), block(212, cycleN(1)), block(512, cycleN(2))}) ==
        std::vector<int>{0, 0, 300, 0});
  CHECK(p.hasCycle());
  // A stop invalidates the snapshot: the stored identity is forgotten, so even the old identity starts a new cycle.
  BlockProducer q;
  CHECK(offsets(q, {block(300, cycleN(0)), block(100, kInvalidStamp), block(100, kInvalidStamp)}) == std::vector<int>{0, 0, 0});
  CHECK_FALSE(q.hasCycle());
  CHECK(offsets(q, {block(212, cycleN(0))}) == std::vector<int>{0});
}

TEST_CASE("block producer: an invalid snapshot between the two halves of a split clears the count") {
  BlockProducer p;
  CHECK(offsets(p, {block(300, cycleN(0)), block(100, kInvalidStamp), block(112, cycleN(0)), block(512, cycleN(1))}) ==
        std::vector<int>{0, 0, 0, 0});
  // Contrast: a torn read in the same place keeps the identity and the count (0, 300, 400).
  BlockProducer q;
  CHECK(offsets(q, {block(300, cycleN(0)), block(100, kNoStamp), block(112, cycleN(0))}) == std::vector<int>{0, 300, 400});
}

TEST_CASE("block producer: the guard restarts the count at the device maximum (identity unchanged past maxFrames)") {
  // Device maximum 1024, identity stuck (IOProc calls that published nothing): 0, 512, then 1024 + 512 > 1024.
  BlockProducer p;
  CHECK(offsets(p, {block(512, cycleN(0, 1024)), block(512, cycleN(0, 1024)), block(512, cycleN(0, 1024)),
                    block(512, cycleN(0, 1024))}) == std::vector<int>{0, 512, 0, 512});
  BlockProducer q;   // 300-frame blocks: 0, 300, 600, then 900 + 300 > 1024
  CHECK(offsets(q, {block(300, cycleN(0, 1024), 300), block(300, cycleN(0, 1024), 300), block(300, cycleN(0, 1024), 300),
                    block(300, cycleN(0, 1024), 300)}) == std::vector<int>{0, 300, 600, 0});
  // A device whose maximum is its buffer (512): a missed cycle (identity unchanged across two whole blocks) stamps
  // 0, 0, and a block that would end past the maximum (300 + 300 > 512) restarts the count.
  BlockProducer m;
  CHECK(offsets(m, {block(512, cycleN(0, 512)), block(512, cycleN(0, 512))}) == std::vector<int>{0, 0});
  BlockProducer n;
  CHECK(offsets(n, {block(300, cycleN(0, 512)), block(300, cycleN(0, 512)), block(212, cycleN(0, 512))}) ==
        std::vector<int>{0, 0, 300});
  // A block of at least the cap is always stamped 0 (a host maximum above the device maximum, identity stuck).
  BlockProducer w;
  CHECK(offsets(w, {block(2048, cycleN(0, 1024), 2048), block(2048, cycleN(0, 1024), 2048)}) == std::vector<int>{0, 0});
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
  first.generation = 0;   // the epoch is not open yet (our IOProc already publishes)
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

  CHECK(t->flags == 0);

  in.playing = false;
  t = find(out = p.process(in), CommandType::Transport);
  REQUIRE(t);
  CHECK(t->running == 0);
  CHECK(t->flags == 0);   // the host's stop

  in.playing = true;
  in.active = false;   // the host deactivated the plug-in but keeps calling
  t = find(out = p.process(in), CommandType::Transport);
  REQUIRE(t);
  CHECK(t->running == 0);
  CHECK(t->flags == kTransportHold);   // M5: Live did not stop: the generators keep their hold

  in.playing = false;   // deactivated and Live stopped: the host's stop
  t = find(out = p.process(in), CommandType::Transport);
  REQUIRE(t);
  CHECK(t->flags == 0);
  in.playing = true;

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

// What Bridge::cycleStamp() reads after our IOProc ran cycle c (the fake device's maximum, kMaxFrames, rides along).
// Only for valid cycles: an invalid one publishes nothing, so the read would still show the previous cycle.
Stamp stampOf(const CycleInfo& c) {
  REQUIRE(c.timestampValid);
  return Stamp{true, kGen, c.outputSample, kMaxFrames};
}

// A block as ProcessBlock builds it: the generation from one epoch load, identity and device maximum from one
// stamp read.
BlockInput hostBlock(const Rig& r, uint32_t id, int nFrames, bool playing, uint64_t hostNanos, Stamp s,
                     int hostBlockSize = kFrames) {
  const IoCore::Epoch ep = r.io->epoch();
  BlockInput in;
  in.instanceId = id;
  in.generation = ep.generation;
  in.hostBlockSize = hostBlockSize;
  in.cycleReadOk = s.readOk;
  in.cycleValid = s.valid;
  in.cycleGeneration = s.generation;
  in.cycleSample = s.sample;
  in.deviceMaxFrames = s.maxFrames;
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
    REQUIRE(r.io->clockCount() == 1);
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

TEST_CASE("block producer end to end: growth 256 -> 512 with a host maximum of 256: two blocks land at 0 and 256") {
  // The review's composed case: 256-frame cycles with the epoch republished to 256 and a host maximum of 256; the
  // device grows to 512 and Live renders that cycle as two 256-frame blocks reading the same identity, a start in
  // the first and a stop in the second. Bounded by max(host maximum, the epoch's 256) the guard stamped both 0 and
  // the start and stop cancelled at one sample; bounded by the device maximum they land at 0 and 256.
  for (const int trim : {0, 37}) {
    CAPTURE(trim);
    Rig r(trim);
    r.io->republishBufferFrames(kGen, 256);   // the device ran at 256 frames
    const uint32_t id = r.io->allocate();
    REQUIRE(r.io->controlRing(id).push(clockPorts(id)));
    CycleInfo prev = r.run(true, 256);
    BlockProducer p;
    RenderRing& ring = r.io->renderRing(id);
    CHECK(push(p, ring, hostBlock(r, id, 256, false, r.nanos + 10, stampOf(prev), 256)) == 0);   // a stopped 256 cycle
    prev = r.run(true, 256);
    CHECK(r.allZero(1));
    REQUIRE(r.io->epoch().bufferFrames == 256);
    // The buffer grows: the next cycle is 512 frames, rendered as two host blocks of 256.
    CHECK(push(p, ring, hostBlock(r, id, 256, true, r.nanos + 10, stampOf(prev), 256)) == 0);
    CHECK(push(p, ring, hostBlock(r, id, 256, false, r.nanos + 20, stampOf(prev), 256)) == 256);
    r.run(true, 512);
    CHECK(r.firstFrameNot(1, 0.f) == trim);   // the run gate rises at the start ...
    for (int f = trim; f < 256 + trim; ++f) REQUIRE(r.at(1, f) == 0.5f);
    CHECK(r.at(1, 256 + trim) == 0.f);        // ... and falls at the stop, 256 frames later
    for (int f = 256 + trim; f < kFrames; ++f) REQUIRE(r.at(1, f) == 0.f);
    CHECK(r.io->counters().dropped == 0);
    CHECK(r.io->counters().unanchored == 0);
    CHECK(r.io->counters().lateAnchors == 0);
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
    // The buffer's tail beyond 256 frames is stale: check the cycle only.
    for (int f = 0; f < 256; ++f) REQUIRE(r.at(1, f) == 0.f);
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

TEST_CASE("block producer end to end (M5): a deactivation's stops keep the generators' hold; Live's own stop ends it") {
  for (const bool liveStops : {false, true}) {
    CAPTURE(liveStops);
    Rig r;
    const uint32_t id = r.io->allocate();
    // LFO 1 onto ES-8 out 1: a free saw at 30 Hz (3.2 V a 512-frame cycle) that a transport start resets.
    RouteBank b;
    b.generation = kGen;
    mixWith(b, 0b1);
    Route x;
    x.id = 1;
    x.source = uint8_t(RouteSource::Lfo1);
    x.dest = RouteDest::Mixer;
    x.index = 1;
    b.routes[0] = x;
    b.count = 1;
    b.mod.lfo[0].shape = LfoShape::SawUp;
    b.mod.lfo[0].rateHz = 30.f;
    b.mod.lfo[0].resetOnTransport = true;
    REQUIRE(r.io->publishRoutes(id, b) == RoutePublish::Pushed);
    CycleInfo prev = r.run();
    BlockProducer p;
    RenderRing& ring = r.io->renderRing(id);
    const int64_t from = r.sample;
    std::array<float, kLfos + kEnvelopes> v{};
    std::vector<float> saw;
    // Each cycle Live renders a block (after-host) at 120 BPM from `from`. Cycles 4-9 the plug-in is deactivated:
    // OnActivate(false) suspends the slot and Live keeps calling with active = false, still playing (or, the variant,
    // stopped); from cycle 10 it is active again and Live plays.
    for (int i = 0; i < 12; ++i) {
      const bool inactive = i >= 4 && i < 10;
      if (i == 4) r.io->setSuspended(id, true);
      if (i == 10) r.io->setSuspended(id, false);
      BlockInput in = hostBlock(r, id, kFrames, !(inactive && liveStops), r.nanos + 10, stampOf(prev));
      in.ppq = double(r.sample - from) * 120.0 / (60.0 * kRate);
      in.active = !inactive;
      push(p, ring, in);
      prev = r.run();
      REQUIRE(r.io->modulatorVolts(id, v));
      saw.push_back(v[0]);
    }
    // Free running, the saw's last frame moves 3.2 V a cycle (wrapping at 5 V); a start at cycle 10's first frame puts
    // that frame's saw at 511 / 1600 of a period.
    for (int i = 1; i < 10; ++i) {
      CAPTURE(i);
      const double step = double(saw[size_t(i)] - saw[size_t(i - 1)]);
      CHECK(step == doctest::Approx(step > 0 ? 3.2 : -6.8).epsilon(1e-4));
    }
    if (liveStops) {
      CHECK(saw[10] == doctest::Approx(5.0 * (2.0 * 511.0 / 1600 - 1.0)).epsilon(1e-4));   // Live's start resets
    } else {
      const double step = double(saw[10] - saw[9]);   // the reactivation is not a start
      CHECK(step == doctest::Approx(step > 0 ? 3.2 : -6.8).epsilon(1e-4));
    }
  }
}

TEST_CASE("M7: a foreign engine's blocks carry cycle offset 0 whatever the cycle identity says") {
  BlockProducer p;
  BlockInput in;
  in.instanceId = 17;
  in.generation = 3;
  in.cycleReadOk = true;
  in.cycleValid = true;
  in.cycleGeneration = 3;
  in.cycleSample = 1000;   // the same identity for every block: on Live's device these would be 0, 256, 512
  in.nFrames = 256;
  in.hostNanos = 5;
  in.foreign = true;
  for (int k = 0; k < 3; ++k) {
    const BlockOutput out = p.process(in);
    CHECK(out.cycleOffset == 0);
    REQUIRE(out.count >= 1);
    CHECK(out.commands[out.count - 1].cycleOffset == 0);
    CHECK(out.commands[out.count - 1].timeBase == TimeBase::Cycle);   // the caller stamps (stampAtHost)
  }
  CHECK_FALSE(p.hasCycle());
  CHECK(p.nextOffset() == 0);
}
