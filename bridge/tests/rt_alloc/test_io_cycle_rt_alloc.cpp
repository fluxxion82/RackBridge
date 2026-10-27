// Allocation check for the IOProc core (runIoCycle), as a process of its own: like the engine's
// engine/tests/rt_alloc/test_rt_alloc.cpp, this translation unit replaces the global operator new / delete with
// counting versions and measures the calls made inside the counted region. Only the operator new family is
// counted; nothing in the region uses doctest's assertion macros (they may allocate).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "../io_cycle_fixture.h"
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>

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
