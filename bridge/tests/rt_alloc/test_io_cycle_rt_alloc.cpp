// Allocation check for the IOProc core (runIoCycle), the bridge's io core (IoCore::render), the render thread's
// BlockAssembler and (M7 Task 19a) direct capture's proc body (captureCycle) and reader (CaptureReader::read), as a process of its own: like the engine's
// engine/tests/rt_alloc/test_rt_alloc.cpp, this translation unit replaces the global operator new / delete with
// counting versions and measures the calls made inside the counted region. Only the operator new family is
// counted; nothing in the region uses doctest's assertion macros (they may allocate).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "../io_core_fixture.h"
#include "../io_cycle_fixture.h"
#include "rackbridge/bridge/block_assembler.h"
#include "rackbridge/bridge/capture_hub.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <vector>

namespace {
std::size_t gNewCalls = 0;   // single-threaded test
void* counted(std::size_t size) noexcept { ++gNewCalls; return std::malloc(size ? size : 1); }
void* countedAligned(std::size_t size, std::align_val_t alignment) noexcept {
  ++gNewCalls;
  void* p = nullptr;
  const std::size_t align = std::max(static_cast<std::size_t>(alignment), sizeof(void*));
  return posix_memalign(&p, align, size ? size : 1) == 0 ? p : nullptr;
}
}  // namespace

void* operator new(std::size_t size) { if (void* p = counted(size)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t size) { if (void* p = counted(size)) return p; throw std::bad_alloc(); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return counted(size); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return counted(size); }
void* operator new(std::size_t size, std::align_val_t a) { if (void* p = countedAligned(size, a)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t size, std::align_val_t a) { if (void* p = countedAligned(size, a)) return p; throw std::bad_alloc(); }
void* operator new(std::size_t size, std::align_val_t a, const std::nothrow_t&) noexcept { return countedAligned(size, a); }
void* operator new[](std::size_t size, std::align_val_t a, const std::nothrow_t&) noexcept { return countedAligned(size, a); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }

using namespace rackbridge::bridge;
using namespace iofix;

TEST_CASE("rt alloc (bridge): the probe sees an allocation") {
  const std::size_t start = gNewCalls;
  { auto v = std::make_unique<int[]>(64); v[0] = 1; }
  CHECK(gNewCalls - start >= 1);
}

TEST_CASE("rt alloc (bridge): the IOProc core allocates nothing on any path") {
  // Everything that allocates is built first.
  Client c(20, 4096);
  HalBuffers interleaved({{20, 512}});
  HalBuffers split({{2, 512}, {0, 0}, {2, 512, true}, {16, 512}});
  HalBuffers odd({{20, 512, false, 6}});
  HalBuffers tooBig({{20, 8192}});
  HalBuffers tooManyChannels({{16, 512}, {8, 512}});
  HalBuffers empty({});
  AudioBufferList* lists[] = {interleaved.abl, split.abl, odd.abl, tooBig.abl, tooManyChannels.abl, empty.abl, nullptr};
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const AudioTimeStamp now = nowTs(), noHostNow = nowTs(0);
  std::size_t published = 0, bad = 0, rendered = 0;

  const std::size_t start = gNewCalls;
  for (int b = 0; b < 2000; ++b) {
    const double sample = 512.0 * b;
    const AudioTimeStamp outs[] = {
        outTs(sample), outTs(sample, kOutFlags | kAudioTimeStampRateScalarValid, 1.0001), outTs(nan), outTs(4.0e18),
        outTs(sample, kOutFlags | kAudioTimeStampRateScalarValid, -1.0), outTs(sample, kAudioTimeStampHostTimeValid)};
    const AudioTimeStamp& out = outs[b % 6];
    const AudioTimeStamp* nowPtr = (b % 11 == 0) ? &noHostNow : (b % 13 == 0) ? nullptr : &now;
    const IoCycleResult r = c.run(nowPtr, (b % 17 == 0) ? nullptr : &out, lists[b % 7], uint32_t(b));
    published += r.published;
    bad += r.bad;
    rendered += r.rendered;
  }
  const std::size_t allocations = gNewCalls - start;

  CHECK(allocations == 0);
  CHECK(published > 0);   // guards: every kind of outcome was reached
  CHECK(bad > 0);
  CHECK(rendered > 0);
  CHECK(c.renders == int(rendered));
}

TEST_CASE("rt alloc (bridge): IoCore::render allocates nothing on any path") {
  using namespace iocorefix;
  // Everything that allocates is built first: the core (its rings), the scratch buffers, the instances.
  Rig r(64);
  r.io->setOutputTiming(74, 100);
  uint32_t ids[3];
  for (uint32_t& id : ids) id = r.io->allocate();
  Command ports = clockPorts(ids[0]);
  Command alias = clockPorts(ids[1]);
  alias.port2 = alias.port;
  std::size_t pushes = 0;

  const std::size_t start = gNewCalls;
  for (int b = 0; b < 400; ++b) {
    const uint32_t a = ids[0], o = ids[1], z = ids[2];
    if (b == 0) pushes += r.io->controlRing(a).push(ports);
    if (b % 50 == 7) pushes += r.io->controlRing(o).push(alias);   // rejected
    Command t = transport(a, b % 40 < 30, r.sample + 100);
    if (b % 3 == 0) { t.hostNanos = r.nanos - kCycleNanos + 10; t.cycleOffset = 128; }   // anchored on the previous cycle
    pushes += r.io->renderRing(a).push(t);
    pushes += r.io->renderRing(o).push(setCv(o, 4, float(b % 5) / 5.f));
    Command gate = cmd(o, CommandType::SetGate);
    gate.port = out(5);
    gate.value = float(b & 1);
    gate.dueSample = r.sample + (b % 7) * 64;
    pushes += r.io->renderRing(o).push(gate);
    pushes += r.io->renderRing(o).push(setCv(a, 6, 0.5f));          // mismatched
    Command stale = setCv(o, 4, 0.1f);
    stale.generation = kGen + 1;
    pushes += r.io->renderRing(o).push(stale);
    Command huge = setCv(o, 4, 0.1f);
    huge.dueSample = std::numeric_limits<int64_t>::max();          // saturates with the trim, dropped
    pushes += r.io->renderRing(o).push(huge);
    if (b % 25 == 0) for (int i = 0; i < 300; ++i) pushes += r.io->renderRing(o).push(setCv(o, 4, 0.2f));   // pending list overflows
    // M7 Task 15c: DueHost commands (a foreign engine's), cut in the cycles without timestamps and at the sample breaks
    // below, classified (undecided, decided, eligible, over the bound) and published in the cut record.
    for (int i = 0; i < 2; ++i) {
      Command due = setCv(o, 7, 0.3f);
      due.timeBase = rackbridge::TimeBase::DueHost;
      due.hostNanos = r.nanos + 2 * kCycleNanos + uint64_t(i + 1) * 30'000'000;
      due.cutGeneration = uint16_t(r.io->cuts(o));
      pushes += r.io->renderRing(o).push(due);
    }
    if (b % 37 == 20) r.sample += 48;                              // a sample-time break of the device
    r.io->setSuspended(a, b % 60 >= 50);
    if (b == 200) r.io->retire(z, std::chrono::nanoseconds(0));    // no wait: a zombie that the next cycle acknowledges
    if (b == 350) r.io->setSilenced(true);
    if (b == 300) r.sample -= 100 * kFrames;                       // a sample-time rewind: everything dropped, epoch closed
    if (b == 302) r.io->publishEpoch(kGen, kFrames);               // main's restart (outside render(); the rest runs on)
    r.run(b % 9 != 4);                                             // some cycles with synthesised timestamps
  }
  const std::size_t allocations = gNewCalls - start;

  CHECK(allocations == 0);
  const IoCore::Counters n = r.io->counters();   // guards: every path was reached
  CHECK(pushes > 0);
  CHECK(n.drained > 0);
  CHECK(n.unanchored > 0);
  CHECK(n.rejected > 0);
  CHECK(n.mismatched > 0);
  CHECK(n.dropped > 0);
  CHECK(n.zombies == 1);
  CHECK(n.rewinds == 1);
  CHECK(n.rewindDropped > 0);
  CHECK(r.io->restartRequested());
  CHECK(r.io->renderOrder() != RenderOrder::Unknown);
  CHECK(r.io->silencePresentedNanos() != 0);
  CutRecord rec;
  REQUIRE(r.io->cutRecord(rec));
  CHECK(rec.cuts() > 0);
}

TEST_CASE("rt alloc (bridge): BlockAssembler::process allocates nothing on any path") {
  using namespace iocorefix;
  // Everything that allocates is built first: the core, the assembler (its producers and MIDI block), the two rings,
  // the two settings copies.
  Rig r;
  const uint32_t id = r.io->allocate();
  auto a = std::make_unique<BlockAssembler>();
  auto settings = std::make_unique<SettingsRing>();
  auto midi = std::make_unique<MidiRing>();
  auto voice = std::make_unique<RoleSettings>();
  voice->generation = kGen;
  voice->role = Role::Voice;
  voice->voices = 4;
  voice->mode = VoiceMode::Poly;
  for (int v = 0; v < 2; ++v) { voice->voice[size_t(v)].pitchPort = out(1 + 2 * v); voice->voice[size_t(v)].gatePort = out(2 + 2 * v); }
  voice->voice[2].gatePort = out(7);   // a voice without a pitch port
  voice->modPort = out(5);
  voice->velocityPort = out(6);
  auto cv = std::make_unique<RoleSettings>();
  cv->generation = kGen;
  cv->role = Role::Cv;
  cv->cv[0].port = out(8);   // nobody's in the Voice settings: its frames are the CV role's
  cv->cv[1].port = out(4);
  cv->cv[1].range = CvRangeMode::Pm5;
  // 12 events a block, not in offset order (sorted by the assembler): a bend and CC1 first, then the notes.
  const MidiEvent events[12] = {{400, 0xe0, 0, 80}, {300, 0xb0, 1, 64},  {0, 0x90, 60, 100},  {50, 0x80, 60, 0},
                                {60, 0x90, 64, 90},  {100, 0x90, 67, 80}, {150, 0x80, 64, 0},  {200, 0x90, 72, 70},
                                {250, 0x90, 67, 0},  {350, 0x80, 72, 0},  {450, 0x90, 60, 110}, {500, 0x80, 60, 0}};
  int pushed = 0, failed = 0, gateFrames = 0, cvFrames = 0;
  uint32_t serial = 0;

  const std::size_t start = gNewCalls;
  for (int b = 0; b < 300; ++b) {
    if (b % 50 == 0) {
      RoleSettings& s = (b / 50) % 2 == 0 ? *voice : *cv;
      s.serial = ++serial;
      settings->push(s);
    }
    for (const MidiEvent& e : events) midi->push(e);
    const CycleInfo c = r.run();
    for (int f = 0; f < kFrames; ++f) {
      if (r.at(1, f) != 0.f) ++gateFrames;
      if (r.at(7, f) != 0.f) ++cvFrames;
    }
    BlockAssembler::Input in;
    in.instanceId = id;
    in.generation = kGen;
    in.hostNanos = c.cycleStartNanos + 10;
    in.cycleOffset = 512;
    in.offline = b % 40 == 39;
    in.lifted = b % 40 == 0 && b > 0;
    in.resetPending = b % 70 == 3;
    in.octave = (b / 30) % 3 - 1;
    in.bendRange = b % 90 < 45 ? 2.0 : 12.0;
    in.cvValues[0] = double(b % 10) / 10.0;
    in.cvValues[1] = double(b % 7) / 7.0;
    r.io->setSuspended(id, in.offline);
    const BlockAssembler::Result res = a->process(in, *settings, *midi, r.io->renderRing(id));
    pushed += res.pushed;
    failed += res.failed;
  }
  // A full render ring (the CV role is current after the loop): the CV slots refused and marked unsent; then the Voice
  // role's commands refused (a Silence and a resync owed); then the CV role again with the Silence refused (the block's
  // outputs discarded, its slots marked unsent); then the ring drained and the owed Silence landing.
  RenderRing& ring = r.io->renderRing(id);
  int fullPushed = 0, fullFailed = 0;
  auto block = [&](const CycleInfo& c, double cv0) {
    BlockAssembler::Input in;
    in.instanceId = id;
    in.generation = kGen;
    in.hostNanos = c.cycleStartNanos + 10;
    in.cycleOffset = 512;
    in.cvValues[0] = cv0;
    in.cvValues[1] = 0.3;
    const BlockAssembler::Result res = a->process(in, *settings, *midi, ring);
    fullPushed += res.pushed;
    fullFailed += res.failed;
  };
  CycleInfo c = r.run();
  while (ring.push(cmd(id, CommandType::ClockConfig))) {}
  block(c, 0.15);
  voice->serial = ++serial;
  settings->push(*voice);
  for (const MidiEvent& e : events) midi->push(e);
  block(c, 0.15);
  cv->serial = ++serial;
  settings->push(*cv);
  block(c, 0.35);
  c = r.run();
  block(c, 0.35);
  const uint32_t overflowBefore = a->midiOverflow();
  for (int i = 0; i < MidiBlock::kMaxEvents + 8; ++i) midi->push(MidiEvent{i % 512, 0xb0, 1, uint8_t(i & 0x7f)});
  block(r.run(), 0.35);   // more events than a block holds
  const std::size_t allocations = gNewCalls - start;

  CHECK(allocations == 0);
  CHECK(pushed > 0);       // guards: both roles produced, and the device saw a gate and a CV
  CHECK(failed == 0);
  CHECK(gateFrames > 0);
  CHECK(cvFrames > 0);
  CHECK(overflowBefore == 0);
  CHECK(fullFailed > 0);   // the full-ring blocks reached the refused branches
  CHECK(fullPushed > 0);   // and the owed Silence landed
  CHECK(a->midiOverflow() == 8);
}

TEST_CASE("rt alloc (bridge): the duplex IOProc core (M4) allocates nothing on any input path") {
  Client c(20, 4096);
  c.st.plan = planInputs({20}, {true}, {{12, 13, 14, 15}});   // built before the counted region (it allocates)
  HalBuffers out({{20, 512}});
  HalBuffers clarett({{20, 512}});
  for (UInt32 f = 0; f < 512; ++f) clarett.set(0, f, 13, f % 7 == 0 ? std::numeric_limits<float>::quiet_NaN() : 0.25f);
  HalBuffers shortIn({{20, 256}});
  HalBuffers mono(std::vector<BufSpec>(20, BufSpec{1, 512}));
  HalBuffers nullData({{20, 512, true}});
  const AudioBufferList* ins[] = {clarett.abl, shortIn.abl, mono.abl, nullData.abl, nullptr};
  const AudioTimeStamp now = nowTs(), inGood = inTs(0.0), inBad = inTs(0.0, kAudioTimeStampHostTimeValid);
  std::size_t delivered = 0, lost = 0;
  uint32_t nonFinite = 0;

  const std::size_t start = gNewCalls;
  for (int b = 0; b < 1000; ++b) {
    const AudioTimeStamp outT = outTs(512.0 * b);
    const IoCycleResult r = c.runDuplex(&now, ins[b % 5], (b % 9 == 4) ? &inBad : &inGood, &outT, out.abl);
    delivered += r.input.valid == 0x0f ? 1 : 0;
    lost += r.input.valid == 0 ? 1 : 0;
    nonFinite += r.input.nonFinite;
  }
  const std::size_t allocations = gNewCalls - start;
  CHECK(allocations == 0);
  CHECK(delivered > 0);   // guards
  CHECK(lost > 0);
  CHECK(nonFinite > 0);
}

TEST_CASE("rt alloc (bridge): IoCore::render with inputs and route banks (M4) allocates nothing") {
  using namespace iocorefix;
  Rig r;
  const uint32_t a = r.io->allocate(), b = r.io->allocate();
  RouteBank mix;
  mix.generation = kGen;
  mixWith(mix, 0b11);
  RouteBank cvBank;
  cvBank.generation = kGen;
  cvBank.cv[0].out = 4;
  for (int k = 0; k < 8; ++k) {
    Route x;
    x.id = uint16_t(k + 1);
    x.source = uint8_t(1 + k % 4);
    x.dest = RouteDest::Mixer;
    x.index = uint8_t(1 + k % 2);
    x.amount = 0.9f;
    mix.routes[size_t(mix.count++)] = x;
  }
  Route c;
  c.id = 1; c.source = 3; c.dest = RouteDest::CvLevel; c.index = 1; c.amount = 2.f; c.slewMs = 3.f;
  cvBank.routes[0] = c;
  cvBank.count = 1;
  r.io->setInputTrim(1, 10.2, 0.01, true);
  int pushed = 0, lostCycles = 0;
  uint64_t meterReads = 0;
  uint32_t clips = 0;
  InputCycleStats rec;
  const std::size_t start = gNewCalls;
  for (int k = 0; k < 600; ++k) {
    if (r.io->publishRoutes(a, mix) == RoutePublish::Pushed) ++pushed;
    if (k % 50 == 0 && r.io->publishRoutes(b, cvBank) == RoutePublish::Pushed) ++pushed;
    if (k == 100) r.io->armTrimStats(1);
    if (k == 300) r.io->armTrimStats(0);
    r.io->setInputHeld(3, k % 70 > 60);
    r.io->setSuspended(a, k % 90 > 80);
    const float x = float(std::sin(0.01 * k));
    const std::array<float, 4> raw{{x, 0.5f * x, k % 37 == 5 ? std::numeric_limits<float>::quiet_NaN() : 0.99f, -x}};
    r.runInputs(raw, k % 200 != 150);
    while (r.io->trimStats().pop(rec)) {}
    clips |= r.io->takeRouteClips(b);
    lostCycles = int(r.io->counters().inputLost);
    InputsSnapshot snap;
    if (r.io->readInputs(snap)) meterReads += snap.in[0].clips + snap.outputClips[0] + 1;
  }
  const std::size_t allocations = gNewCalls - start;
  CHECK(allocations == 0);
  CHECK(pushed > 100);
  CHECK(lostCycles > 0);
  CHECK(clips != 0);
  CHECK(r.io->counters().trimStatsOverruns == 0);
  CHECK(meterReads > 0);
}

TEST_CASE("rt alloc (bridge): direct capture's proc body and a reader allocate nothing on any path (M7 Task 19a)") {
  // Built first: the ring (its only allocation), the layout, a one-stream buffer list of 4 channels x 256 frames.
  CaptureRing ring(4096);
  const std::optional<CaptureLayout> layout = captureLayout({4});
  REQUIRE(layout);
  ring.open(layout->channels, 48000.0, 256);
  std::vector<float> data(size_t(256) * 4, 0.25f);
  AudioBufferList list{};
  list.mNumberBuffers = 1;
  list.mBuffers[0].mNumberChannels = 4;
  list.mBuffers[0].mDataByteSize = UInt32(data.size() * sizeof(float));
  list.mBuffers[0].mData = data.data();
  AudioBufferList bad = list;
  bad.mBuffers[0].mDataByteSize = 6;   // a partial frame: a bad cycle
  CaptureReader reader, fast, stalled;
  std::array<double, kMaxReadBlock> out{};
  StreamView view;
  bool ok = true;
  const std::size_t start = gNewCalls;
  // Priming, then played; a fast and a slow reader make skips and repeats; one that stops reading is overrun; a cycle
  // announced over a reader's copy laps it; a channel past the ring's is silence; a bad cycle writes nothing.
  for (int k = 0; k < 400; ++k) {
    ok = captureCycle(&list, *layout, ring) && ok;
    if (k % 3 == 0) captureCycle(&list, *layout, ring);   // the device a third faster: skips
    reader.read(ring, 1, 256, 256, out.data(), view);
    fast.read(ring, 2, 128, 128, out.data());
    if (k < 10 || k > 300) stalled.read(ring, 0, 64, 64, out.data());   // stalls, then overrun
  }
  ok = !captureCycle(&bad, *layout, ring) && ok;
  ring.begin(4096);
  reader.read(ring, 1, 256, 256, out.data(), view);   // lapped
  ring.end(4096);
  reader.read(ring, 9, 256, 256, out.data(), view);   // past the kept channels
  reader.rejoin();
  reader.holdLast(out.data(), 256);
  const std::size_t calls = gNewCalls - start;
  CHECK(ok);
  CHECK(calls == 0);
  CHECK(reader.counters.skips.load() + reader.counters.overruns.load() > 0);
  CHECK(stalled.counters.overruns.load() >= 1);
  CHECK(reader.counters.laps.load() == 1);
  CHECK(ring.badCycles() == 1);
}
