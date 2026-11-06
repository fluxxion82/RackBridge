// M5: the generators' volts publication (mod_publication.h), with its reads interleaved with writes at every point.
#include "doctest/doctest.h"
#include "rackbridge/bridge/mod_publication.h"
using namespace rackbridge;
using namespace rackbridge::bridge;

namespace {
using Volts = std::array<float, ModPublication::kValues>;
constexpr uint32_t kA = 0x11, kB = 0x21;   // two instances on one slot (slot 1), A before B
const Volts kSquares{5.f, -5.f, 5.f, -5.f};
const Volts kSaws{1.25f, 2.5f, 3.75f, 4.f};
const Volts kUntouched{7.f, 7.f, 7.f, 7.f};
constexpr size_t kPoints = ModPublication::kValues + 2;   // after the tag, after each value, after the liveness
}  // namespace

TEST_CASE("mod publication: a read returns the instance's own whole, live publication") {
  ModPublication p;
  Volts out = kUntouched;
  CHECK_FALSE(modRead(p, kA, out, [](size_t) {}));   // nothing published: id 0
  modPublish(p, kA, kSquares, true);
  REQUIRE(modRead(p, kA, out, [](size_t) {}));
  CHECK(out == kSquares);
  out = kUntouched;
  CHECK_FALSE(modRead(p, kB, out, [](size_t) {}));   // another instance's id
  CHECK_FALSE(modRead(p, 0, out, [](size_t) {}));
  modPublish(p, kA, kSaws, false);
  CHECK_FALSE(modRead(p, kA, out, [](size_t) {}));   // the renderer holds no bank for it
  modClear(p);
  CHECK_FALSE(modRead(p, kA, out, [](size_t) {}));
  CHECK(out == kUntouched);
  p.tag.store((uint64_t(kA) << 32) | 5u);            // a write in flight under A
  CHECK_FALSE(modRead(p, kA, out, [](size_t) {}));
  CHECK(out == kUntouched);
}

TEST_CASE("mod publication: a frame carries the phases and the envelopes' stages with the volts, whole (M6)") {
  ModPublication p;
  ModFrame f;
  f.volts = kSaws;
  f.phase = {0.25f, 0.5f, 0.75f, 1.f};
  f.stage = {uint8_t(EnvStage::Decay), uint8_t(EnvStage::Release)};
  f.rate = {8.f, 0.25f};
  modPublish(p, kA, f, true);
  ModFrame out;
  REQUIRE(modRead(p, kA, out, [](size_t) {}));
  CHECK(out.volts == kSaws);
  CHECK(out.phase == f.phase);
  CHECK(out.stage == f.stage);
  CHECK(out.rate == f.rate);
  // Codex plan round 2 #5: the read carries the publication's identity, so the editor can tell a new cycle's frame from
  // the same one read again (a stalled io thread).
  ModFrame again;
  REQUIRE(modRead(p, kA, again, [](size_t) {}));
  CHECK(again.seq == out.seq);
  CHECK(out.seq != 0);
  modPublish(p, kA, f, true);   // the next cycle, the same values
  REQUIRE(modRead(p, kA, again, [](size_t) {}));
  CHECK(again.seq != out.seq);
  // The volts-only write (M5's) publishes zero phases and idle stages; the volts-only read still works.
  modPublish(p, kA, kSquares, true);
  REQUIRE(modRead(p, kA, out, [](size_t) {}));
  CHECK(out.phase == std::array<float, ModPublication::kValues>{});
  CHECK(out.stage == std::array<uint8_t, size_t(kEnvelopes)>{});
  Volts v = kUntouched;
  REQUIRE(modRead(p, kA, v, [](size_t) {}));
  CHECK(v == kSquares);
  // A write in the middle of a frame's read fails it, whichever load it lands after.
  for (size_t k = 0; k < kPoints; ++k) {
    CAPTURE(k);
    modPublish(p, kA, f, true);
    ModFrame torn;
    CHECK_FALSE(modRead(p, kA, torn, [&](size_t at) { if (at == k) modPublish(p, kA, kSquares, true); }));
  }
}

TEST_CASE("mod publication: a release and a reuse during a read never pass (the cleared zeros, then the new instance live)") {
  // Codex gate D: the reader reads the cleared zeros, the old identity still validates, then the reused slot's
  // instance publishes live. Here at every interleaving point: the release's clear, then B's first cycle.
  for (size_t at = 0; at < kPoints; ++at) {
    for (size_t reuse = at; reuse < kPoints; ++reuse) {
      CAPTURE(at);
      CAPTURE(reuse);
      ModPublication p;
      modPublish(p, kA, kSquares, true);
      Volts out = kUntouched;
      const bool ok = modRead(p, kA, out, [&](size_t k) {
        if (k == at) modClear(p);
        if (k == reuse) modPublish(p, kB, kSaws, true);
      });
      CHECK_FALSE(ok);
      CHECK(out == kUntouched);
    }
  }
}

TEST_CASE("mod publication: a write of the same instance, a clear alone or a reuse alone during a read never pass") {
  for (size_t at = 0; at < kPoints; ++at) {
    CAPTURE(at);
    for (int kind = 0; kind < 3; ++kind) {
      CAPTURE(kind);
      ModPublication p;
      modPublish(p, kA, kSquares, true);
      Volts out = kUntouched;
      const bool ok = modRead(p, kA, out, [&](size_t k) {
        if (k != at) return;
        if (kind == 0) modPublish(p, kA, kSaws, true);   // the next cycle: the read may straddle it, so it retries
        if (kind == 1) modClear(p);
        if (kind == 2) modPublish(p, kB, kSaws, true);   // main's clear already happened (a fresh publication)
      });
      CHECK_FALSE(ok);
      CHECK(out == kUntouched);
      if (kind == 0) {   // the next read sees the new cycle whole
        REQUIRE(modRead(p, kA, out, [](size_t) {}));
        CHECK(out == kSaws);
      }
    }
  }
}
