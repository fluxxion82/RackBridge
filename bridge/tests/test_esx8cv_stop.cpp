#include <algorithm>
#include "doctest/doctest.h"
#include "io_core_fixture.h"
#include "rackbridge/studio_table.h"
using namespace iocorefix;

TEST_CASE("M7: the stop's presentation wait covers the ESX-8CV flush (design §7.3), in buffers shorter than a round") {
  Studio s;
  s.devices.push_back({"dev1", "ES8-UID", "ES-8"});
  s.liveDevice = {"CL-UID", "Clarett 8Pre", 1};
  StudioModule es8;
  es8.id = "es8";
  es8.label = "ES-8";
  es8.device = "dev1";
  es8.outs = {1, 2, 3, 4, 5, 6, 7, 8};
  es8.ins = {1, 2, 3, 4};
  StudioModule es5;
  es5.id = "es5";
  es5.type = ModuleType::Es5;
  es5.label = "ES-5";
  es5.host = "es8";
  es5.pair = 4;
  StudioModule cv;
  cv.id = "esx8cv";
  cv.type = ModuleType::Esx8Cv;
  cv.label = "ESX-8CV";
  cv.host = "es5";
  cv.header = 2;
  s.modules = {es8, es5, cv};
  REQUIRE(studioError(s) == "");
  DeviceOutputTable table;
  REQUIRE(deviceOutputTable(s, StudioTable(s), "dev1", {}, table) == "");
  Rig r;
  r.io->prepare(IoCore::StartParams{kRate, table, 0});
  r.io->publishEpoch(kGen, kFrames);
  r.run(true, 16);                          // the multiplexer at position 16 of 24
  r.io->setSilenced(true);
  for (int k = 0; k < 4; ++k) {             // 8 frames to the round's end and 48 more: four 16-frame cycles
    r.run(true, 16);
    CHECK(r.io->silencePresentedNanos() == 0);
    CHECK(std::any_of(r.buf[6].begin(), r.buf[6].begin() + 16, [](float v) { return v != 0.f; }));   // the ES-5's words carry the flush
  }
  const CycleInfo c = r.run(true, 16);      // the first all-zero buffer: its presentation is what the stop waits for
  CHECK(r.io->silencePresentedNanos() >= c.outputHostNanos);
  CHECK(std::all_of(r.buf[6].begin(), r.buf[6].begin() + 16, [](float v) { return v == 0.f; }));
}
