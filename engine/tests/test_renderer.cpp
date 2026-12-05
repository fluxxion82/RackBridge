#include <limits>
#include "doctest/doctest.h"
#include "rackbridge/v01_shape.h"
#include "rackbridge/renderer.h"
#include "rackbridge/es5.h"
#include <cmath>
#include <memory>
#include <vector>
using namespace rackbridge;

namespace {
constexpr int kChans = 20;   // Clarett 8Pre
HardwareMap clarett(bool es5 = true) {
  HardwareMap m;
  for (int i = 0; i < 8; ++i) m.es8OutChannel[i] = 10 + i;   // outs 11..18, 0-based 10..17
  m.es5Enabled = es5;
  return m;
}
void setup(Renderer& r, bool es5 = true) { r.setSampleRate(48000.0); r.setHardwareMap(clarett(es5)); }
struct Buf {
  std::vector<std::vector<float>> data; std::vector<float*> ptrs;
  explicit Buf(int frames) : data(kChans, std::vector<float>(frames, 42.f)) { for (auto& v : data) ptrs.push_back(v.data()); }
};
Command cv(PortId p, float v, int64_t due) { Command c; c.type = CommandType::SetCv; c.port = p; c.value = v; c.dueSample = due; c.instanceId = 1; return c; }
Command gate(PortId p, bool on, int64_t due) { Command c; c.type = CommandType::SetGate; c.port = p; c.value = on ? 1.f : 0.f; c.dueSample = due; c.instanceId = 1; return c; }
Command transport(uint32_t id, double ppq, bool running, int64_t due) {
  Command c; c.type = CommandType::Transport; c.instanceId = id; c.ppq = ppq; c.tempo = 120; c.running = running; c.dueSample = due; return c;
}
Command clockPorts(uint32_t id, uint8_t flags, ClockRate rate = ClockRate::Ppqn24,
                   PortId clk = {V01Port::Es5Gate, 1}, PortId run = {V01Port::Es5Gate, 2}, PortId rst = {V01Port::Es5Gate, 3}) {
  Command c; c.type = CommandType::ClockPorts; c.instanceId = id; c.flags = flags; c.rate = rate; c.pulseWidthMs = 5.0;
  c.port = clk; c.port2 = run; c.port3 = rst; return c;
}
Command clockConfig(uint32_t id, ClockRate rate, double pulseWidthMs) {
  Command c; c.type = CommandType::ClockConfig; c.instanceId = id; c.rate = rate; c.pulseWidthMs = pulseWidthMs; return c;
}
float word(uint8_t gates) { return es5::leftWord(gates, 0, 0); }
uint8_t gatesOf(float v) { return uint8_t((int32_t(std::lround(double(v) * es5::kScale)) >> 16) & 0xff); }   // the ES-5 byte of an out-7 sample
Command stamped(Command c, uint32_t revision) { c.revision = revision; return c; }                            // a command built from the settings of that grant
}  // namespace

TEST_CASE("unmapped channels are zeroed, mapped CV holds its value from the due frame") {
  Renderer r; setup(r);
  Buf b(64);
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, 1016)));   // frame 16 of a buffer at 1000
  r.render(1000, 64, b.ptrs.data(), kChans);
  CHECK(b.data[0][0] == 0.f);          // analogue 1: not ours -> 0
  CHECK(b.data[10][15] == 0.f);
  CHECK(b.data[10][16] == 0.5f);
  CHECK(b.data[10][63] == 0.5f);
  CHECK(r.stats().late == 0);          // on time
  Buf b2(64);
  r.render(1064, 64, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][0] == 0.5f);       // held across buffers
}

TEST_CASE("a late deadline applies at frame 0 and is counted; control commands are never late") {
  Renderer r; setup(r);
  Buf b(16);
  r.queueCommand(cv({V01Port::Es8Out, 2}, -0.25f, 900));
  r.queueCommand(clockPorts(1, 0b001));                      // dueSample 0: applies at frame 0, not "late"
  r.render(1000, 16, b.ptrs.data(), kChans);
  CHECK(b.data[11][0] == -0.25f);
  CHECK(r.stats().late == 1);
}

TEST_CASE("ES-5 gates encode into out 7, ES-8 gates are 5 V, out 8 stays CV") {
  Renderer r; setup(r);
  Buf b(8);
  r.queueCommand(gate({V01Port::Es5Gate, 1}, true, 0));
  r.queueCommand(gate({V01Port::Es5Gate, 8}, true, 4));
  r.queueCommand(gate({V01Port::Es8Out, 3}, true, 2));
  r.queueCommand(cv({V01Port::Es8Out, 8}, 0.3f, 0));
  r.render(0, 8, b.ptrs.data(), kChans);
  CHECK(b.data[16][0] == word(0x01));
  CHECK(b.data[16][4] == word(0x81));
  CHECK(b.data[17][0] == 0.3f);
  CHECK(b.data[12][1] == 0.f);
  CHECK(b.data[12][2] == 0.5f);
}

TEST_CASE("with the ES-5 disabled, out 7 is plain CV") {
  Renderer r; setup(r, false);
  Buf b(4);
  r.queueCommand(cv({V01Port::Es8Out, 7}, 0.1f, 0));
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[16][0] == 0.1f);
}

TEST_CASE("the clock owner drives its ports from transport commands") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b111));
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(1200);
  r.render(0, 1200, b.ptrs.data(), kChans);
  // 120 BPM, 24 PPQN, 48 kHz: a tick every 1000 frames, 5 ms = 240 frames wide.
  // frame 0: clock + run + reset = gates 1,2,3 = 0x07; frame 500: run only = 0x02; frame 1000: clock + run = 0x03
  CHECK(b.data[16][0] == word(0x07));
  CHECK(b.data[16][500] == word(0x02));
  CHECK(b.data[16][1000] == word(0x03));
  CHECK(r.clockCount() == 1);
}

TEST_CASE("the owner's config changes the pulse width in device frames") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b001));
  r.queueCommand(clockConfig(1, ClockRate::Ppqn24, 1.0));   // 48 frames
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(100);
  r.render(0, 100, b.ptrs.data(), kChans);
  CHECK(b.data[16][47] == word(0x01));
  CHECK(b.data[16][48] == 0.f);
}

TEST_CASE("pulse width and beats are counted at the device rate, not 48 kHz") {
  Renderer r; r.setSampleRate(44100.0); r.setHardwareMap(clarett());
  r.queueCommand(clockPorts(1, 0b001));                     // 5 ms = 221 frames at 44.1 kHz
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(1000);
  r.render(0, 1000, b.ptrs.data(), kChans);
  CHECK(b.data[16][220] == word(0x01));
  CHECK(b.data[16][221] == 0.f);
  CHECK(b.data[16][919] == word(0x01));    // a 24 PPQN tick is 918.75 frames at 44.1 kHz: tick 1 at frame 919
  CHECK(b.data[16][918] == 0.f);
}

TEST_CASE("a non-owner's config and drop leave the owner's clock alone") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b001));
  r.queueCommand(clockConfig(2, ClockRate::Quarter, 5.0));  // instance 2 does not own the clock
  r.queueCommand(transport(1, 0.0, true, 0));
  r.dropInstance(2);
  Buf b(1001);
  r.render(0, 1001, b.ptrs.data(), kChans);
  CHECK(b.data[16][1000] == word(0x01));   // still 24 PPQN
  CHECK(r.clockCount() == 1);
}

TEST_CASE("a claim with no ports frees the clock and drops its gates") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b010));
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[16][3] == word(0x02));
  r.queueCommand(clockPorts(1, 0));
  Buf b2(4);
  r.render(4, 4, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][0] == 0.f);
  CHECK(r.clockCount() == 0);
}

TEST_CASE("claims with distinct ports both succeed: each instance's transport drives its own clock; dropping one leaves the other") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b010));                 // instance 1: run on gate 2
  r.queueCommand(clockPorts(2, 0b001, ClockRate::Ppqn24, {V01Port::Es5Gate, 4}));   // instance 2: clock on gate 4, its own entry
  r.queueCommand(transport(2, 0.0, true, 0));           // drives instance 2's clock only
  Buf b(8);
  r.render(0, 8, b.ptrs.data(), kChans);
  CHECK(b.data[16][7] == word(0x08));    // instance 2's tick 0 on gate 4; instance 1's run still low
  CHECK(r.clockCount() == 2);
  CHECK(r.stats().refused == 0);
  r.queueCommand(transport(1, 0.0, true, 8));
  Buf b2(8);
  r.render(8, 8, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][0] == word(0x0a));   // instance 1's run on gate 2, instance 2's pulse on gate 4
  r.dropInstance(1);                                    // instance 1's run drops; instance 2's clock runs on
  CHECK(r.clockCount() == 1);
  r.queueCommand(clockPorts(2, 0b001, ClockRate::Ppqn24, {V01Port::Es5Gate, 4}));
  r.queueCommand(transport(2, 0.0, true, 16));
  Buf b3(8);
  r.render(16, 8, b3.ptrs.data(), kChans);
  CHECK(b3.data[16][0] == word(0x08));   // instance 2's clock on gate 4, gate 2 low
  CHECK(r.clockCount() == 1);
}

TEST_CASE("held transports cannot start the clock, however far ahead they are due") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b010));                     // run on gate 2, claimed from the control ring
  r.queueCommand(transport(1, 0.0, true, 1024));        // running, due two buffers ahead (positive trim)
  r.holdTransports(1);                                  // the host suspended the instance
  r.applyNow(transport(1, 0.0, false, 0));
  Buf b(512);
  r.render(0, 512, b.ptrs.data(), kChans);
  r.render(512, 512, b.ptrs.data(), kChans);
  r.render(1024, 512, b.ptrs.data(), kChans);           // the held transport applies at frame 0 of this buffer
  CHECK(b.data[16][0] == 0.f);                          // run stays low
  CHECK(b.data[16][511] == 0.f);
  CHECK(r.clockCount() == 1);                           // ownership and ports survive the suspension
  r.queueCommand(transport(1, 0.0, true, 1536));        // host active again: its next transport runs
  Buf b2(512);
  r.render(1536, 512, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][0] == word(0x02));
}

TEST_CASE("a claim carries its clock configuration") {
  Renderer r; setup(r);
  r.setLivenessFrames(48000);                               // one transport must cover the whole sweep
  r.queueCommand(clockPorts(1, 0b001, ClockRate::Quarter));
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(24001);
  r.render(0, 24001, b.ptrs.data(), kChans);
  CHECK(b.data[16][0] == word(0x01));
  CHECK(b.data[16][1000] == 0.f);                           // no 24 PPQN tick
  CHECK(b.data[16][24000] == word(0x01));  // the quarter-note tick
}

TEST_CASE("a transport anchored one buffer in the past applies at frame 0 and is not late") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b011));                 // clock on gate 1, run on gate 2
  r.queueCommand(transport(1, 0.0, true, 0));           // Live's block played at sample 0; we render from 512
  Buf b(512);
  r.render(512, 512, b.ptrs.data(), kChans);
  CHECK(b.data[16][0] == word(0x03));    // run from frame 0; tick 0 (sample 0) is in the past and fires late
  CHECK(b.data[16][239] == word(0x03));
  CHECK(b.data[16][240] == word(0x02));  // the late tick-0 pulse (5 ms = 240 frames) has fallen
  CHECK(b.data[16][241] == word(0x02));
  CHECK(b.data[16][488] == word(0x03));  // tick 1 at sample 1000 = frame 488
  CHECK(r.stats().late == 0);
  CHECK(r.stats().lateAnchors == 1);      // but it is an anchor applied after its sample
}

TEST_CASE("a silent owner is stopped after the liveness window") {
  Renderer r; setup(r);
  r.setLivenessFrames(1000);
  r.queueCommand(clockPorts(1, 0b010));                 // run only
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(600);
  r.render(0, 600, b.ptrs.data(), kChans);
  CHECK(b.data[16][599] == word(0x02));
  Buf b2(600);
  r.render(600, 600, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][400] == word(0x02));   // sample 1000: still within the window
  CHECK(b2.data[16][401] == 0.f);                          // sample 1001: forced stop
}

TEST_CASE("commands are applied in due order even if queued out of order") {
  Renderer r; setup(r);
  Buf b(16);
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.2f, 8));
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.1f, 4));
  r.render(0, 16, b.ptrs.data(), kChans);
  CHECK(b.data[10][5] == 0.1f);
  CHECK(b.data[10][9] == 0.2f);
}

TEST_CASE("commands with out-of-range ports are ignored") {
  Renderer r; setup(r);
  Buf b(4);
  r.queueCommand(cv({V01Port::Es8Out, 9}, 0.9f, 0));
  r.queueCommand(gate({V01Port::Es5Gate, 0}, true, 0));
  r.render(0, 4, b.ptrs.data(), kChans);
  for (int ch = 10; ch < 18; ++ch) CHECK(b.data[ch][3] == 0.f);
}

TEST_CASE("dropping an instance discards its queued commands") {
  Renderer r; setup(r);
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, 100));   // instanceId 1, due in the future
  r.dropInstance(1);
  Buf b(200);
  r.render(0, 200, b.ptrs.data(), kChans);
  CHECK(b.data[10][199] == 0.f);
}

TEST_CASE("dropping an instance releases the CV and gates it last set, nobody else's") {
  Renderer r; setup(r);
  r.queueCommand(gate({V01Port::Es8Out, 3}, true, 0));    // instanceId 1
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, 0));      // instanceId 1
  Command other = gate({V01Port::Es5Gate, 2}, true, 0); other.instanceId = 2;
  r.queueCommand(other);
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[12][3] == 0.5f);
  r.dropInstance(1);
  Buf b2(4);
  r.render(4, 4, b2.ptrs.data(), kChans);
  CHECK(b2.data[12][0] == 0.f);
  CHECK(b2.data[10][0] == 0.f);
  CHECK(b2.data[16][0] == word(0x02));   // instance 2's gate survives
}

TEST_CASE("a silenced renderer writes zeros and forgets its levels and owner") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b010));
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, 0));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[10][3] == 0.5f);
  r.setSilenced(true);
  Buf b2(4);
  CHECK(r.render(4, 4, b2.ptrs.data(), kChans));          // reports the silent buffer
  CHECK(b2.data[10][0] == 0.f);
  CHECK(r.clockCount() == 0);
  r.setSilenced(false);
  Buf b3(4);
  CHECK_FALSE(r.render(8, 4, b3.ptrs.data(), kChans));
  CHECK(b3.data[10][0] == 0.f);
}

TEST_CASE("an empty or negative render is harmless") {
  Renderer r; setup(r);
  Buf b(4);
  CHECK_FALSE(r.render(0, 0, b.ptrs.data(), kChans));
  CHECK_FALSE(r.render(0, -5, b.ptrs.data(), kChans));
  CHECK(b.data[10][0] == 42.f);   // nothing was written
}

TEST_CASE("the pulse width follows a sample-rate change") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b001));                     // 5 ms claimed at 48 kHz
  r.setSampleRate(96000.0);                             // the width stays 5 ms: 480 frames
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(600);
  r.render(0, 600, b.ptrs.data(), kChans);
  CHECK(b.data[16][479] == word(0x01));
  CHECK(b.data[16][480] == 0.f);
}

TEST_CASE("a non-finite or absurd pulse width is clamped") {
  SUBCASE("NaN behaves as 5 ms") {
    Renderer r; setup(r);
    Command c = clockPorts(1, 0b001); c.pulseWidthMs = std::nan("");
    r.applyNow(c);
    r.queueCommand(transport(1, 0.0, true, 0));
    Buf b(300);
    r.render(0, 300, b.ptrs.data(), kChans);
    CHECK(b.data[16][239] == word(0x01));
    CHECK(b.data[16][240] == 0.f);
  }
  SUBCASE("1e9 ms is capped at 1000 ms, then at (tick - 1) / 2") {
    Renderer r; setup(r);
    Command c = clockPorts(1, 0b001); c.pulseWidthMs = 1e9;
    r.applyNow(c);
    r.queueCommand(transport(1, 0.0, true, 0));
    Buf b(600);
    r.render(0, 600, b.ptrs.data(), kChans);
    CHECK(b.data[16][498] == word(0x01));   // tick 1000: (1000 - 1) / 2 = 499 frames
    CHECK(b.data[16][499] == 0.f);
  }
}

TEST_CASE("equal due samples keep queue order") {
  Renderer r; setup(r);
  Buf b(16);
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.1f, 8));
  r.queueCommand(cv({V01Port::Es8Out, 2}, 0.7f, 4));
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.2f, 8));
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.3f, 8));
  r.render(0, 16, b.ptrs.data(), kChans);
  CHECK(b.data[10][7] == 0.f);
  CHECK(b.data[10][8] == 0.3f);
  CHECK(b.data[11][4] == 0.7f);
}

TEST_CASE("levelOwner tracks the last setter per port") {
  Renderer r; setup(r);
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, 0));                       // instance 1
  r.queueCommand(gate({V01Port::Es5Gate, 5}, true, 0));                    // instance 1
  Command c2 = cv({V01Port::Es8Out, 1}, 0.3f, 1); c2.instanceId = 2;       // instance 2 takes out1
  r.queueCommand(c2);
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[10][3] == 0.3f);
  CHECK(b.data[16][3] == word(0x10));
  r.dropInstance(1);
  Buf b2(4);
  r.render(4, 4, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][0] == 0.3f);          // out1 now belongs to instance 2
  CHECK(b2.data[16][0] == 0.f);           // gate 5 released
  r.dropInstance(2);
  Buf b3(4);
  r.render(8, 4, b3.ptrs.data(), kChans);
  CHECK(b3.data[10][0] == 0.f);
}

TEST_CASE("a silent owner restarts on its next transport") {
  Renderer r; setup(r);
  r.setLivenessFrames(1000);
  r.queueCommand(clockPorts(1, 0b110));                 // run on gate 2, reset on gate 3
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(1100);
  r.render(0, 1100, b.ptrs.data(), kChans);
  CHECK(b.data[16][1000] == word(0x02));
  CHECK(b.data[16][1001] == 0.f);
  CHECK(r.clockCount() == 1);
  r.queueCommand(transport(1, 4.0, true, 1500));
  Buf b2(512);
  r.render(1200, 512, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][299] == 0.f);
  CHECK(b2.data[16][300] == word(0x06));
  CHECK(b2.data[16][399] == word(0x06));
}

TEST_CASE("a transport anchored before sample 0 (negative trim) still times out") {
  Renderer r; setup(r);                                 // liveness: the default 12000 frames
  r.applyNow(clockPorts(1, 0b011));                     // clock on gate 1, run on gate 2 (claimed first, from the control ring)
  r.queueCommand(transport(1, 0.0, true, -2400));       // device sample 0 with a -50 ms trim at 48 kHz
  Buf b(10000);
  r.render(0, 10000, b.ptrs.data(), kChans);
  CHECK(b.data[16][0] != 0.f);                          // running from frame 0
  CHECK(b.data[16][9600] == word(0x03));                // sample 9600: tick 12 rises, 12000 frames after the anchor
  CHECK(b.data[16][9601] == 0.f);                       // past the window: clock and run low
  CHECK(b.data[16][9999] == 0.f);
}

TEST_CASE("a rejected transport neither refreshes nor poisons the liveness stop") {
  Command bad = transport(1, 0.25, true, 500);
  SUBCASE("NaN tempo") { bad.tempo = std::nan(""); }
  SUBCASE("zero tempo") { bad.tempo = 0.0; }
  SUBCASE("absurd ppq") { bad.ppq = 2e12; }
  Renderer r; setup(r);
  r.setLivenessFrames(1000);
  r.queueCommand(clockPorts(1, 0b010));                 // run only
  r.queueCommand(transport(1, 0.0, true, 0));
  r.queueCommand(bad);
  Buf b(3000);
  r.render(0, 3000, b.ptrs.data(), kChans);
  CHECK(b.data[16][1000] == word(0x02));                // the good transport's window
  CHECK(b.data[16][1001] == 0.f);                       // ... ends on time: the rejected one did not refresh it
  CHECK(b.data[16][2999] == 0.f);                       // and the stop holds
}

TEST_CASE("a sample rate outside [8000, 384000] is clamped") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b001));                     // 5 ms
  r.setSampleRate(1e-300);                              // clamped to 8000 Hz: 5 ms = 40 frames
  r.queueCommand(transport(1, 0.0, true, 0));
  Buf b(100);
  r.render(0, 100, b.ptrs.data(), kChans);
  CHECK(b.data[16][39] == word(0x01));
  CHECK(b.data[16][40] == 0.f);
  Renderer r2; setup(r2);
  r2.applyNow(clockPorts(1, 0b001));
  r2.setSampleRate(1e9);                                // clamped to 384 kHz: 5 ms = 1920 frames
  r2.queueCommand(transport(1, 0.0, true, 0));
  Buf b2(2000);
  r2.render(0, 2000, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][1919] == word(0x01));
  CHECK(b2.data[16][1920] == 0.f);
  Renderer r3; setup(r3);
  r3.applyNow(clockPorts(1, 0b001));
  r3.setSampleRate(0.0);                                // not a rate: 48 kHz stays, 5 ms = 240 frames
  r3.setSampleRate(-HUGE_VAL);
  r3.setSampleRate(std::nan(""));
  r3.queueCommand(transport(1, 0.0, true, 0));
  Buf b3(300);
  r3.render(0, 300, b3.ptrs.data(), kChans);
  CHECK(b3.data[16][239] == word(0x01));
  CHECK(b3.data[16][240] == 0.f);
}

TEST_CASE("a command due beyond 2^53 samples is dropped") {
  Renderer r; setup(r);
  CHECK_FALSE(r.queueCommand(transport(1, 0.0, true, int64_t(1) << 60)));
  CHECK_FALSE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, -(int64_t(1) << 60))));
  CHECK(r.stats().dropped == 2);
  CHECK(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, int64_t(1) << 53)));   // the bound itself is accepted
  CHECK(r.stats().dropped == 2);
}

TEST_CASE("SetCv drops non-finite values and clamps finite ones to full scale") {
  Renderer r; setup(r);
  r.queueCommand(cv({V01Port::Es8Out, 1}, 0.25f, 0));
  r.queueCommand(cv({V01Port::Es8Out, 1}, std::nanf(""), 1));
  r.queueCommand(cv({V01Port::Es8Out, 1}, HUGE_VALF, 2));
  r.queueCommand(cv({V01Port::Es8Out, 2}, 3.0f, 0));
  r.queueCommand(cv({V01Port::Es8Out, 3}, -7.5f, 0));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[10][3] == 0.25f);                        // NaN and inf left the level alone
  CHECK(b.data[11][3] == 1.f);
  CHECK(b.data[12][3] == -1.f);
}

TEST_CASE("a stop with rejected numeric fields still stops the clock from its due sample") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b111));                 // clock, run, reset
  r.queueCommand(transport(1, 0.0, true, 0));
  Command stop = transport(1, 0.0, false, 1500);
  stop.tempo = std::nan("");
  r.queueCommand(stop);
  Buf b(3000);
  r.render(0, 3000, b.ptrs.data(), kChans);
  CHECK(b.data[16][1499] != 0.f);                       // running (run is high) up to the stop
  for (int f = 1500; f < 3000; ++f) CHECK(b.data[16][f] == 0.f);
}

TEST_CASE("an accepted stop followed by host silence stays low well past the liveness window") {
  Renderer r; setup(r);
  r.setLivenessFrames(1000);
  r.queueCommand(clockPorts(1, 0b111));
  r.queueCommand(transport(1, 0.0, true, 0));
  r.queueCommand(transport(1, 0.1, false, 600));
  Buf b(600);
  r.render(0, 600, b.ptrs.data(), kChans);
  Buf b2(5000);
  r.render(600, 5000, b2.ptrs.data(), kChans);
  for (int f = 0; f < 5000; ++f) CHECK(b2.data[16][f] == 0.f);
}

TEST_CASE("a transport applied after its anchor sample counts a late anchor; one on time and control commands do not") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b011));
  Buf b(64);
  r.queueCommand(transport(1, 0.0, true, 990));         // anchored 10 frames before the buffer start
  r.render(1000, 64, b.ptrs.data(), kChans);
  CHECK(r.stats().lateAnchors == 1);
  CHECK(r.stats().late == 0);                           // an anchor is never a late deadline
  r.queueCommand(transport(1, 0.0, true, 1064));        // due exactly at the next buffer start
  r.render(1064, 64, b.ptrs.data(), kChans);
  CHECK(r.stats().lateAnchors == 1);
  r.queueCommand(clockPorts(1, 0b011));                 // a control command at dueSample 0 is not a transport
  r.queueCommand(clockConfig(1, ClockRate::Ppqn24, 5.0));
  r.render(1128, 64, b.ptrs.data(), kChans);
  CHECK(r.stats().lateAnchors == 1);
}

TEST_CASE("resetStats() zeroes late, dropped and lateAnchors; reset() leaves them") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b011));
  Buf b(64);
  r.queueCommand(cv({V01Port::Es8Out, 2}, -0.25f, 900));
  r.queueCommand(transport(1, 0.0, true, 990));
  CHECK_FALSE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, int64_t(1) << 60)));
  r.render(1000, 64, b.ptrs.data(), kChans);
  CHECK(r.stats().late == 1);
  CHECK(r.stats().lateAnchors == 1);
  CHECK(r.stats().dropped == 1);
  r.reset();
  CHECK(r.stats().late == 1);
  CHECK(r.stats().dropped == 1);
  r.resetStats();
  CHECK(r.stats().late == 0);
  CHECK(r.stats().dropped == 0);
  CHECK(r.stats().lateAnchors == 0);
}

TEST_CASE("a transport the renderer ignores (not the clock owner) is not a late anchor") {
  Renderer r; setup(r);
  Buf b(64);
  r.queueCommand(transport(1, 0.0, false, 0));          // nobody owns the clock: ignored, shifts nothing
  r.render(1000, 64, b.ptrs.data(), kChans);
  CHECK(r.stats().lateAnchors == 0);
}

TEST_CASE("a late owner transport the clock refuses (NaN tempo) is not a late anchor; a late valid one is") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b011));
  Buf b(64);
  Command bad = transport(1, 0.0, true, 990);
  bad.tempo = std::numeric_limits<double>::quiet_NaN();
  r.queueCommand(bad);
  r.render(1000, 64, b.ptrs.data(), kChans);
  CHECK(r.stats().lateAnchors == 0);
  r.queueCommand(transport(1, 0.0, true, 1050));
  r.render(1064, 64, b.ptrs.data(), kChans);
  CHECK(r.stats().lateAnchors == 1);
}

TEST_CASE("a SetCv with slew ramps linearly at the device rate from its due frame; slew 0 is a step") {
  Renderer r; setup(r);
  Buf b(512);
  Command c = cv({V01Port::Es8Out, 1}, 0.5f, 1016);
  c.slewMs = 10.0;   // 480 frames for full scale at 48 kHz: 0.5 takes 240 frames
  REQUIRE(r.queueCommand(c));
  r.render(1000, 512, b.ptrs.data(), kChans);
  const float step = 1.f / 480.f;
  CHECK(b.data[10][15] == 0.f);
  CHECK(b.data[10][16] == doctest::Approx(step));
  CHECK(b.data[10][16 + 119] == doctest::Approx(120 * step));
  CHECK(b.data[10][16 + 239] == doctest::Approx(0.5f));
  CHECK(b.data[10][511] == doctest::Approx(0.5f));
  Buf b2(64);
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, -0.25f, 1512)));   // slewMs 0: a step
  r.render(1512, 64, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][0] == -0.25f);
}

TEST_CASE("a new target mid-ramp re-aims from the current level; a non-finite or negative slew is a step") {
  Renderer r; setup(r);
  Buf b(128);
  Command up = cv({V01Port::Es8Out, 2}, 1.0f, 0); up.slewMs = 10.0;       // 480 frames to full scale
  Command down = cv({V01Port::Es8Out, 2}, 0.0f, 48); down.slewMs = 10.0;  // after 48 steps, back down
  REQUIRE(r.queueCommand(up));
  REQUIRE(r.queueCommand(down));
  r.render(0, 128, b.ptrs.data(), kChans);
  const float step = 1.f / 480.f;
  CHECK(b.data[11][47] == doctest::Approx(48 * step));
  CHECK(b.data[11][48] == doctest::Approx(47 * step));
  CHECK(b.data[11][95] == 0.f);     // snaps onto the target when within one step
  CHECK(b.data[11][127] == 0.f);
  Command nan = cv({V01Port::Es8Out, 3}, 0.5f, 128); nan.slewMs = std::numeric_limits<double>::quiet_NaN();
  Command neg = cv({V01Port::Es8Out, 4}, 0.5f, 128); neg.slewMs = -5.0;
  REQUIRE(r.queueCommand(nan));
  REQUIRE(r.queueCommand(neg));
  Buf b2(4);
  r.render(128, 4, b2.ptrs.data(), kChans);
  CHECK(b2.data[12][0] == 0.5f);
  CHECK(b2.data[13][0] == 0.5f);
}

TEST_CASE("scale and offset trim every level that is not raw, ES-8 gates too; raw bypasses; the result is clamped") {
  Renderer r; r.setSampleRate(48000.0);
  HardwareMap m = clarett();
  m.es8OutScale[0] = 1.02f; m.es8OutOffset[0] = 0.01f;
  m.es8OutScale[1] = 0.95f; m.es8OutOffset[1] = -0.02f;
  m.es8OutScale[2] = 1.1f;
  m.es8OutScale[3] = 1.05f;
  r.setHardwareMap(m);
  Buf b(4);
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.5f, 0)));
  REQUIRE(r.queueCommand(gate({V01Port::Es8Out, 2}, true, 0)));
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 3}, 1.0f, 0)));
  Command raw = cv({V01Port::Es8Out, 4}, 0.5f, 0); raw.flags = kSetCvRaw;
  REQUIRE(r.queueCommand(raw));
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[10][0] == doctest::Approx(0.5f * 1.02f + 0.01f));
  CHECK(b.data[11][0] == doctest::Approx(0.5f * 0.95f - 0.02f));
  CHECK(b.data[12][0] == 1.f);    // 1.1 clamped to full scale
  CHECK(b.data[13][0] == 0.5f);   // raw: the trim is skipped
}

TEST_CASE("the ES-5 word on out 7 is never trimmed") {
  Renderer r; r.setSampleRate(48000.0);
  HardwareMap m = clarett();
  m.es8OutScale[6] = 1.05f; m.es8OutOffset[6] = 0.02f;
  r.setHardwareMap(m);
  Buf b(2);
  REQUIRE(r.queueCommand(gate({V01Port::Es5Gate, 3}, true, 0)));
  r.render(0, 2, b.ptrs.data(), kChans);
  CHECK(b.data[16][0] == word(0x04));
}

TEST_CASE("retrigger: the gate goes low at its due sample and high again 1 ms later, counted at the device rate") {
  Renderer r; setup(r);   // 48 kHz: 48 frames
  Buf b(128);
  REQUIRE(r.queueCommand(gate({V01Port::Es5Gate, 1}, true, 0)));
  REQUIRE(r.queueCommand(gate({V01Port::Es8Out, 2}, true, 0)));
  Command rt1 = gate({V01Port::Es5Gate, 1}, true, 10); rt1.flags = kSetGateRetrigger;
  Command rt2 = gate({V01Port::Es8Out, 2}, true, 10); rt2.flags = kSetGateRetrigger;
  REQUIRE(r.queueCommand(rt1));
  REQUIRE(r.queueCommand(rt2));
  r.render(0, 128, b.ptrs.data(), kChans);
  CHECK(r.retriggerFrames() == 48);
  CHECK(b.data[16][9] == word(0x01));
  CHECK(b.data[16][10] == word(0x00));
  CHECK(b.data[16][57] == word(0x00));
  CHECK(b.data[16][58] == word(0x01));
  CHECK(b.data[11][9] == 0.5f);
  CHECK(b.data[11][10] == 0.f);
  CHECK(b.data[11][57] == 0.f);
  CHECK(b.data[11][58] == 0.5f);
  Renderer r2; r2.setSampleRate(44100.0); r2.setHardwareMap(clarett());   // 44 frames
  CHECK(r2.retriggerFrames() == 44);   // lround(0.001 * 44100) = lround(44.1) = 44
  Buf b2(64);
  Command rt3 = gate({V01Port::Es5Gate, 1}, true, 0); rt3.flags = kSetGateRetrigger;
  REQUIRE(r2.queueCommand(rt3));
  r2.render(0, 64, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][43] == word(0x00));
  CHECK(b2.data[16][44] == word(0x01));
}

TEST_CASE("a pending rise lands across buffers; a gate off, a new gate or a CV on the port cancels it") {
  Renderer r; setup(r);
  Buf b(32);
  Command rt = gate({V01Port::Es5Gate, 2}, true, 20); rt.flags = kSetGateRetrigger;   // rises at 68
  REQUIRE(r.queueCommand(rt));
  r.render(0, 32, b.ptrs.data(), kChans);
  CHECK(b.data[16][31] == word(0x00));
  Buf b2(64);
  r.render(32, 64, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][35] == word(0x00));
  CHECK(b2.data[16][36] == word(0x02));
  Command rt2 = gate({V01Port::Es5Gate, 2}, true, 100); rt2.flags = kSetGateRetrigger;   // would rise at 148
  REQUIRE(r.queueCommand(rt2));
  REQUIRE(r.queueCommand(gate({V01Port::Es5Gate, 2}, false, 120)));
  Buf b3(128);
  r.render(96, 128, b3.ptrs.data(), kChans);
  CHECK(b3.data[16][127] == word(0x00));   // the off cancelled the rise
  Command rt3 = gate({V01Port::Es8Out, 5}, true, 224); rt3.flags = kSetGateRetrigger;
  REQUIRE(r.queueCommand(rt3));
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 5}, 0.3f, 240)));   // the output becomes a CV: no rise
  Buf b4(128);
  r.render(224, 128, b4.ptrs.data(), kChans);
  CHECK(b4.data[14][127] == 0.3f);
  Command rt4 = gate({V01Port::Es8Out, 6}, true, 352); rt4.flags = kSetGateRetrigger;
  REQUIRE(r.queueCommand(rt4));
  REQUIRE(r.queueCommand(gate({V01Port::Es8Out, 6}, true, 360)));   // a plain gate on: high at 360, no later rise
  Buf b5(128);
  r.render(352, 128, b5.ptrs.data(), kChans);
  CHECK(b5.data[15][7] == 0.f);
  CHECK(b5.data[15][8] == 0.5f);
  CHECK(b5.data[15][48] == 0.5f);   // no second rise at 400: the plain gate on cancelled it
}

TEST_CASE("a silenced render and dropInstance forget slews and pending rises") {
  Renderer r; setup(r);
  Command c = cv({V01Port::Es8Out, 1}, 1.0f, 0); c.slewMs = 1000.0;
  Command rt = gate({V01Port::Es5Gate, 1}, true, 0); rt.flags = kSetGateRetrigger;
  REQUIRE(r.queueCommand(c));
  REQUIRE(r.queueCommand(rt));
  Buf b(8);
  r.render(0, 8, b.ptrs.data(), kChans);
  r.dropInstance(1);
  Buf b2(64);
  r.render(8, 64, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][63] == 0.f);
  CHECK(b2.data[16][63] == word(0x00));
}

TEST_CASE("a silenced render forgets a queued slew and a pending rise") {
  Renderer r; setup(r);
  Command c = cv({V01Port::Es8Out, 1}, 1.0f, 0); c.slewMs = 1000.0;
  Command rt = gate({V01Port::Es5Gate, 1}, true, 0); rt.flags = kSetGateRetrigger;
  REQUIRE(r.queueCommand(c));
  REQUIRE(r.queueCommand(rt));
  Buf b(8);
  r.render(0, 8, b.ptrs.data(), kChans);
  r.setSilenced(true);
  Buf b2(8);
  r.render(8, 8, b2.ptrs.data(), kChans);
  r.setSilenced(false);
  Buf b3(64);
  r.render(16, 64, b3.ptrs.data(), kChans);
  CHECK(b3.data[10][63] == 0.f);               // no ramp resumes
  CHECK(b3.data[16][63] == word(0x00));        // no pending rise lands
}

TEST_CASE("a 10 s slew at 96 kHz takes 960000 frames, to within two, in double precision") {
  Renderer r; r.setSampleRate(96000.0); r.setHardwareMap(clarett());
  Command c = cv({V01Port::Es8Out, 1}, 1.0f, 0); c.slewMs = 10000.0;
  REQUIRE(r.queueCommand(c));
  constexpr int kBlock = 4096;
  Buf b(kBlock);
  int64_t reached = -1;   // the frame count at which the output first equals the target
  for (int64_t start = 0; start < 1000000 && reached < 0; start += kBlock) {
    r.render(start, kBlock, b.ptrs.data(), kChans);
    for (int f = 0; f < kBlock; ++f)
      if (b.data[10][f] == 1.f) { reached = start + f + 1; break; }
  }
  REQUIRE(reached > 0);
  CHECK(reached >= 960000);
  CHECK(reached <= 960002);
}

TEST_CASE("two instances run their own clocks at their own rates in one buffer") {
  Renderer r; setup(r);
  r.setLivenessFrames(1 << 30);   // one second without a transport refresh: the default 12000 would stop both
  r.applyNow(clockPorts(1, 0b001, ClockRate::Quarter, {V01Port::Es5Gate, 1}));
  r.applyNow(clockPorts(2, 0b001, ClockRate::Eighth, {V01Port::Es5Gate, 2}));
  CHECK(r.clockCount() == 2);
  REQUIRE(r.queueCommand(transport(1, 0.0, true, 0)));
  REQUIRE(r.queueCommand(transport(2, 0.0, true, 0)));
  Buf b(48000);   // one second at 120 BPM: two quarter pulses, four eighth pulses
  r.render(0, 48000, b.ptrs.data(), kChans);
  int rises1 = 0, rises2 = 0;
  bool p1 = false, p2 = false;
  for (int f = 0; f < 48000; ++f) {
    const uint8_t g = gatesOf(b.data[16][f]);
    const bool g1 = g & 1, g2 = g & 2;
    if (g1 && !p1) ++rises1;
    if (g2 && !p2) ++rises2;
    p1 = g1; p2 = g2;
  }
  CHECK(rises1 == 2);
  CHECK(rises2 == 4);
  CHECK(r.stats().lateAnchors == 0);
}

TEST_CASE("a ClockPorts whose ports collide with another live clock is refused and counted; moving one's own ports is fine") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b111));   // gates 1, 2, 3
  r.applyNow(clockPorts(2, 0b001, ClockRate::Ppqn24, {V01Port::Es5Gate, 3}));   // collides with 1's reset
  CHECK(r.clockCount() == 1);
  CHECK(r.stats().refused == 1);
  r.applyNow(clockPorts(1, 0b011));   // instance 1 keeps gates 1, 2 and drops 3
  CHECK(r.clockCount() == 1);
  r.applyNow(clockPorts(2, 0b001, ClockRate::Ppqn24, {V01Port::Es5Gate, 3}));   // gate 3 is free now
  CHECK(r.clockCount() == 2);
  CHECK(r.stats().refused == 1);
  r.applyNow(clockPorts(1, 0b111));   // 1 wants gate 3 back: refused, it keeps gates 1, 2
  CHECK(r.stats().refused == 2);
  CHECK(r.clockCount() == 2);
}

TEST_CASE("a Transport or ClockConfig from an instance without a clock entry is ignored; flags 0 frees the entry and lowers its gates") {
  Renderer r; setup(r);
  Buf b(100);
  REQUIRE(r.queueCommand(transport(3, 0.0, true, 0)));   // no entry: nothing runs, nothing counted
  r.applyNow(clockConfig(3, ClockRate::Ppqn48, 2.0));
  r.render(0, 100, b.ptrs.data(), kChans);
  CHECK(b.data[16][99] == word(0x00));
  CHECK(r.clockCount() == 0);
  r.applyNow(clockPorts(1, 0b011));
  REQUIRE(r.queueCommand(transport(1, 0.0, true, 100)));
  Buf b2(100);
  r.render(100, 100, b2.ptrs.data(), kChans);
  CHECK((gatesOf(b2.data[16][99]) & 2) != 0);   // run high
  r.applyNow(clockPorts(1, 0));
  CHECK(r.clockCount() == 0);
  Buf b3(10);
  r.render(200, 10, b3.ptrs.data(), kChans);
  CHECK(b3.data[16][0] == word(0x00));
}

TEST_CASE("dropInstance frees its clock entry; the other clock keeps running") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b010, ClockRate::Quarter, {V01Port::Es5Gate, 1}, {V01Port::Es5Gate, 2}));
  r.applyNow(clockPorts(2, 0b010, ClockRate::Quarter, {V01Port::Es5Gate, 3}, {V01Port::Es5Gate, 4}));
  REQUIRE(r.queueCommand(transport(1, 0.0, true, 0)));
  REQUIRE(r.queueCommand(transport(2, 0.0, true, 0)));
  Buf b(10);
  r.render(0, 10, b.ptrs.data(), kChans);
  CHECK(gatesOf(b.data[16][9]) == 0x0a);   // both run lines high
  r.dropInstance(1);
  CHECK(r.clockCount() == 1);
  Buf b2(10);
  r.render(10, 10, b2.ptrs.data(), kChans);
  CHECK(gatesOf(b2.data[16][9]) == 0x08);
}

TEST_CASE("silenceInstance lowers the gates the instance set, drops its pending deadlines, holds its CVs and its clock ports") {
  Renderer r; setup(r);
  Buf b(8);
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.4f, 0)));
  REQUIRE(r.queueCommand(gate({V01Port::Es8Out, 2}, true, 0)));
  REQUIRE(r.queueCommand(gate({V01Port::Es5Gate, 1}, true, 0)));
  Command other = gate({V01Port::Es5Gate, 2}, true, 0); other.instanceId = 2;
  REQUIRE(r.queueCommand(other));
  r.render(0, 8, b.ptrs.data(), kChans);
  CHECK(b.data[11][7] == 0.5f);
  CHECK(gatesOf(b.data[16][7]) == 0x03);
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.9f, 20)));                        // a pending deadline
  Command rt = gate({V01Port::Es5Gate, 1}, true, 10); rt.flags = kSetGateRetrigger;   // a pending rise
  REQUIRE(r.queueCommand(rt));
  r.silenceInstance(1);
  Buf b2(128);
  r.render(8, 128, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][127] == 0.4f);            // the CV holds; the 0.9 never lands
  CHECK(b2.data[11][0] == 0.f);               // the ES-8 gate is low
  CHECK(gatesOf(b2.data[16][127]) == 0x02);   // our ES-5 gate low; instance 2's stays
  r.silenceInstance(1);                       // idempotent, and harmless for an id that set nothing
  r.silenceInstance(9);
  Buf b3(4);
  r.render(136, 4, b3.ptrs.data(), kChans);
  CHECK(b3.data[10][3] == 0.4f);
  REQUIRE(r.queueCommand(gate({V01Port::Es5Gate, 1}, true, 140)));   // after a lift a gate lands again
  Buf b4(4);
  r.render(140, 4, b4.ptrs.data(), kChans);
  CHECK(gatesOf(b4.data[16][0]) == 0x03);
}

TEST_CASE("silenceInstance leaves the gates a clock entry drives to its loop: a Silence alone keeps the run line high, a stop lowers it") {
  Renderer r; setup(r);
  r.setLivenessFrames(1 << 30);
  r.applyNow(clockPorts(1, 0b010, ClockRate::Quarter, {V01Port::Es5Gate, 1}, {V01Port::Es5Gate, 2}));
  REQUIRE(r.queueCommand(transport(1, 0.0, true, 0)));
  REQUIRE(r.queueCommand(gate({V01Port::Es5Gate, 3}, true, 0)));   // a voice gate of the same instance
  Buf b(10);
  r.render(0, 10, b.ptrs.data(), kChans);
  CHECK(gatesOf(b.data[16][9]) == 0x06);      // the run line (gate 2) and the voice gate (gate 3) high
  r.silenceInstance(1);                       // a suspension the io thread never saw (Silence from the render ring): no stop Transport
  Buf b2(10);
  r.render(10, 10, b2.ptrs.data(), kChans);
  CHECK(gatesOf(b2.data[16][0]) == 0x02);     // the voice gate went low at once; the run line never dropped ...
  CHECK(gatesOf(b2.data[16][9]) == 0x02);     // ... and stays high: the clock still runs
  r.applyNow(transport(1, 0.0, false, 20));   // the io thread's order for a suspended slot: a stop now, then silenceInstance
  r.silenceInstance(1);
  Buf b3(10);
  r.render(20, 10, b3.ptrs.data(), kChans);
  CHECK(gatesOf(b3.data[16][0]) == 0x00);     // the clock loop lowered the run line through the stopped clock
}

TEST_CASE("the liveness timeout runs per clock entry") {
  Renderer r; setup(r);
  r.setLivenessFrames(2000);
  r.applyNow(clockPorts(1, 0b010, ClockRate::Quarter, {V01Port::Es5Gate, 1}, {V01Port::Es5Gate, 2}));
  r.applyNow(clockPorts(2, 0b010, ClockRate::Quarter, {V01Port::Es5Gate, 3}, {V01Port::Es5Gate, 4}));
  REQUIRE(r.queueCommand(transport(1, 0.0, true, 0)));
  REQUIRE(r.queueCommand(transport(2, 0.0, true, 0)));
  Buf b(4000);
  r.render(0, 4000, b.ptrs.data(), kChans);
  CHECK(gatesOf(b.data[16][100]) == 0x0a);    // both run lines high
  CHECK(gatesOf(b.data[16][3999]) == 0x00);   // both timed out
  REQUIRE(r.queueCommand(transport(2, 0.0, true, 4000)));   // only instance 2 refreshes
  Buf b2(100);
  r.render(4000, 100, b2.ptrs.data(), kChans);
  CHECK((gatesOf(b2.data[16][99]) & 0x0a) == 0x08);
  CHECK(r.clockCount() == 2);                 // a timeout stops the clock; the entry stays
}

TEST_CASE("the clock loop owns the gates it drives; freeing the entry lowers only those still its own") {
  Renderer r; setup(r);
  r.applyNow(clockPorts(1, 0b010, ClockRate::Quarter, {V01Port::Es5Gate, 1}, {V01Port::Es5Gate, 2}));
  REQUIRE(r.queueCommand(transport(1, 0.0, true, 0)));
  Buf b(10);
  r.render(0, 10, b.ptrs.data(), kChans);
  CHECK(gatesOf(b.data[16][9]) == 0x02);      // run high, owned by instance 1
  Command other = gate({V01Port::Es5Gate, 2}, true, 10); other.instanceId = 2;   // instance 2 takes the port (no lease: allowed)
  REQUIRE(r.queueCommand(other));
  Buf b2(10);
  r.render(10, 10, b2.ptrs.data(), kChans);
  r.applyNow(clockPorts(1, 0));               // frees the entry: gate 2 is instance 2's now and stays high
  Buf b3(10);
  r.render(20, 10, b3.ptrs.data(), kChans);
  CHECK(gatesOf(b3.data[16][9]) == 0x02);
  CHECK(r.clockCount() == 0);
}

TEST_CASE("silenceInstance freezes a slew in flight") {
  Renderer r; setup(r);
  Command c = cv({V01Port::Es8Out, 1}, 1.0f, 0); c.slewMs = 10.0;   // 480 frames to full scale
  REQUIRE(r.queueCommand(c));
  Buf b(240);
  r.render(0, 240, b.ptrs.data(), kChans);
  CHECK(b.data[10][239] == doctest::Approx(0.5f).epsilon(0.01));
  r.silenceInstance(1);
  Buf b2(240);
  r.render(240, 240, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][239] == doctest::Approx(0.5f).epsilon(0.01));   // holds where it was: no step towards 1.0
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.f, 480)));      // after a lift the next command moves it
  Buf b3(4);
  r.render(480, 4, b3.ptrs.data(), kChans);
  CHECK(b3.data[10][3] == 0.f);
}


TEST_CASE("SetLease zeroes only the levels this instance still owns on the ports that leave its lease") {
  Renderer r; setup(r);
  Buf b(4);
  Command lease; lease.type = CommandType::SetLease; lease.instanceId = 1; lease.revision = 1;
  lease.ports = maskPorts(uint16_t((1u << portOrdinal({V01Port::Es8Out, 1})) | (1u << portOrdinal({V01Port::Es8Out, 2})) |
                            (1u << portOrdinal({V01Port::Es5Gate, 1}))));
  r.applyNow(lease);
  REQUIRE(r.queueCommand(stamped(cv({V01Port::Es8Out, 1}, 0.4f, 0), 1)));
  REQUIRE(r.queueCommand(stamped(gate({V01Port::Es5Gate, 1}, true, 0), 1)));
  REQUIRE(r.queueCommand(stamped(cv({V01Port::Es8Out, 2}, 0.1f, 0), 1)));          // ours first ...
  Command takeover = cv({V01Port::Es8Out, 2}, 0.7f, 4); takeover.instanceId = 2;   // due at the second render's start: the successful push below is not late
  CHECK_FALSE(r.queueCommand(takeover));                                             // ... instance 2 cannot: out 2 is leased to us
  CHECK(r.stats().fenced == 1);
  CHECK(r.stats().refused == 0);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[11][3] == 0.1f);
  lease.revision = 2; lease.ports = maskPorts(0);                                            // we give everything up
  r.applyNow(lease);
  REQUIRE(r.queueCommand(takeover));                                                 // free now
  Buf b2(4);
  r.render(4, 4, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][0] == 0.f);           // ours: zeroed by the lease
  CHECK(b2.data[11][3] == 0.7f);          // instance 2 set it after: untouched by us
  CHECK(b2.data[16][0] == word(0x00));
  CHECK(r.stats().late == 0);             // a control command is never late
}

TEST_CASE("a command from an older grant is refused; SetLease drops the sender's stale pending commands") {
  Renderer r; setup(r);
  Command lease; lease.type = CommandType::SetLease; lease.instanceId = 1; lease.revision = 1;
  lease.ports = maskPorts(uint16_t((1u << portOrdinal({V01Port::Es8Out, 1})) | (1u << portOrdinal({V01Port::Es8Out, 2}))));
  r.applyNow(lease);
  REQUIRE(r.queueCommand(stamped(cv({V01Port::Es8Out, 1}, 0.4f, 0), 1)));
  REQUIRE(r.queueCommand(stamped(cv({V01Port::Es8Out, 2}, 0.9f, 40), 1)));        // pending, from grant 1
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[10][3] == 0.4f);
  CHECK_FALSE(r.queueCommand(stamped(cv({V01Port::Es8Out, 3}, 0.5f, 4), 1)));      // outside the lease
  CHECK_FALSE(r.queueCommand(stamped(cv({V01Port::Es8Out, 1}, 0.5f, 4), 7)));      // not the lease's revision
  CHECK(r.stats().fenced == 2);
  lease.revision = 2;                                                               // the same ports, a new grant (a signal moved)
  r.applyNow(lease);
  CHECK_FALSE(r.queueCommand(stamped(cv({V01Port::Es8Out, 1}, 0.5f, 4), 1)));      // a straggler of grant 1
  CHECK(r.stats().fenced == 3);
  REQUIRE(r.queueCommand(stamped(cv({V01Port::Es8Out, 1}, 0.6f, 4), 2)));
  Buf b2(60);
  r.render(4, 60, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][0] == 0.6f);
  CHECK(b2.data[11][59] == 0.f);          // the 0.9 of grant 1 never lands
  CHECK(r.leaseRevision(1) == 2);
  CHECK(r.leaseRevision(2) == 0);
  r.dropInstance(1);                      // dropInstance (and reset()) frees the lease
  CHECK(r.leaseRevision(1) == 0);
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.3f, 64)));   // no lease, no fence (the unleased default)
  CHECK(r.stats().fenced == 3);
  CHECK(r.stats().refused == 0);
}

TEST_CASE("a leased port is fenced against every other instance, leased or not; a clock port inside a lease needs the lease's revision") {
  Renderer r; setup(r);
  Command lease; lease.type = CommandType::SetLease; lease.instanceId = 2; lease.revision = 5;
  lease.ports = maskPorts(uint16_t(1u << portOrdinal({V01Port::Es5Gate, 1})));
  r.applyNow(lease);
  CHECK_FALSE(r.queueCommand(gate({V01Port::Es5Gate, 1}, true, 0)));              // instance 1, no lease: refused on 2's port
  REQUIRE(r.queueCommand(gate({V01Port::Es5Gate, 2}, true, 0)));                   // a free port
  r.applyNow(clockPorts(1, 0b001, ClockRate::Ppqn24, {V01Port::Es5Gate, 1}));      // 2's port as a clock port: refused
  CHECK(r.clockCount() == 0);
  CHECK(r.stats().fenced == 2);
  CHECK(r.stats().refused == 0);
  Command cp = clockPorts(2, 0b001, ClockRate::Ppqn24, {V01Port::Es5Gate, 1});
  r.applyNow(cp);                                                                   // revision 0 is not grant 5
  CHECK(r.clockCount() == 0);
  cp.revision = 5;
  r.applyNow(cp);
  CHECK(r.clockCount() == 1);
  CHECK(r.clockRevision(2) == 5);
  CHECK(r.clockRevision(1) == 0);
  lease.revision = 6; lease.ports = maskPorts(0);                                           // the port leaves the lease: the clock flag goes
  r.applyNow(lease);
  CHECK(r.clockCount() == 1);             // the entry stays (its config, its transport state); it drives nothing
  Buf b(10);
  REQUIRE(r.queueCommand(transport(2, 0.0, true, 0)));
  r.render(0, 10, b.ptrs.data(), kChans);
  CHECK((gatesOf(b.data[16][9]) & 0x01) == 0);
  CHECK(r.clockRevision(2) == 0);         // the entry drives fewer ports now: its revision no longer reads as current
  CHECK(r.stats().fenced == 3);
  CHECK(r.stats().refused == 0);
}

TEST_CASE("a flags-0 ClockPorts needs the sender's current grant too: a stale release does not free a newer entry") {
  Renderer r; setup(r);
  Command lease; lease.type = CommandType::SetLease; lease.instanceId = 1; lease.revision = 3;
  lease.ports = maskPorts(uint16_t(1u << portOrdinal({V01Port::Es5Gate, 1})));
  r.applyNow(lease);
  Command cp = clockPorts(1, 0b001, ClockRate::Ppqn24, {V01Port::Es5Gate, 1}); cp.revision = 3;
  r.applyNow(cp);
  CHECK(r.clockCount() == 1);
  Command stale = clockPorts(1, 0); stale.revision = 2;   // a release built from the previous grant (the render ring may hold one across a grant change)
  r.applyNow(stale);
  CHECK(r.clockCount() == 1);
  CHECK(r.stats().fenced == 1);
  CHECK(r.stats().refused == 0);
  stale.revision = 3;
  r.applyNow(stale);
  CHECK(r.clockCount() == 0);
}

TEST_CASE("SetLease drops the sender's pending deadlines of an older grant on every port, keeps the newer ones") {
  Renderer r; setup(r);
  Command lease; lease.type = CommandType::SetLease; lease.instanceId = 1; lease.revision = 1; lease.ports = maskPorts(0x000f);
  r.applyNow(lease);
  REQUIRE(r.queueCommand(stamped(gate({V01Port::Es8Out, 3}, true, 50), 1)));   // grant 1, pending
  lease.revision = 2;                                                           // the plug-in re-leased the same ports
  r.applyNow(lease);
  REQUIRE(r.queueCommand(stamped(gate({V01Port::Es8Out, 4}, true, 50), 2)));   // grant 2, pending
  Buf b(100);
  r.render(0, 100, b.ptrs.data(), kChans);
  CHECK(b.data[12][99] == 0.f);     // out 3: dropped with grant 1
  CHECK(b.data[13][99] == 0.5f);    // out 4: landed
}


TEST_CASE("the pending list holds 16384 commands (16 instances x 32 Live blocks x the held budget of 32)") {
  auto r = std::make_unique<Renderer>(); setup(*r);
  CHECK(Renderer::kMaxPending == 16384);
  CHECK(Renderer::kMaxPending == 16 * kMaxLiveBlocksHeld * kHeldCommandsPerBlock);
  int accepted = 0;
  for (int i = 0; i < 16384 + 108; ++i) if (r->queueCommand(cv({V01Port::Es8Out, 1}, 0.1f, 10000))) ++accepted;
  CHECK(accepted == 16384);
  CHECK(r->stats().dropped == 108);
}

TEST_CASE("a late command the leases fence at apply time is counted as fenced only, not as late") {
  Renderer r; setup(r);
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.4f, 0)));              // instance 1, unleased: accepted, due before the buffer
  Command lease; lease.type = CommandType::SetLease; lease.instanceId = 2; lease.revision = 1;
  lease.ports = maskPorts(uint16_t(1u << portOrdinal({V01Port::Es8Out, 1})));
  r.applyNow(lease);                                                        // now out 1 is leased to instance 2
  Buf b(4);
  r.render(100, 4, b.ptrs.data(), kChans);
  CHECK(r.stats().fenced == 1);
  CHECK(r.stats().late == 0);
  CHECK(b.data[10][3] == 0.f);
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 2}, 0.4f, 0)));              // a free port: late and accepted
  r.render(104, 4, b.ptrs.data(), kChans);
  CHECK(r.stats().late == 1);
  CHECK(r.stats().fenced == 1);
}

TEST_CASE("queueCommand refuses a Silence and counts it dropped") {
  Renderer r; setup(r);
  Command s; s.type = CommandType::Silence; s.instanceId = 1;
  CHECK_FALSE(r.queueCommand(s));
  CHECK(r.stats().dropped == 1);
  CHECK(r.stats().refused == 0);
  CHECK(r.stats().fenced == 0);
}

TEST_CASE("reset() forgets leases and clock entries: an old revision on an unleased port is accepted again") {
  Renderer r; setup(r);
  Command lease; lease.type = CommandType::SetLease; lease.instanceId = 1; lease.revision = 4;
  lease.ports = maskPorts(uint16_t((1u << portOrdinal({V01Port::Es8Out, 1})) | (1u << portOrdinal({V01Port::Es5Gate, 1}))));
  r.applyNow(lease);
  Command cp = clockPorts(1, 0b001, ClockRate::Ppqn24, {V01Port::Es5Gate, 1}); cp.revision = 4;
  r.applyNow(cp);
  CHECK(r.leaseRevision(1) == 4);
  CHECK(r.clockCount() == 1);
  CHECK_FALSE(r.queueCommand(stamped(cv({V01Port::Es8Out, 3}, 0.2f, 0), 4)));   // outside the lease
  CHECK(r.stats().fenced == 1);
  r.reset();
  CHECK(r.leaseRevision(1) == 0);
  CHECK(r.clockCount() == 0);
  CHECK(r.clockRevision(1) == 0);
  REQUIRE(r.queueCommand(stamped(cv({V01Port::Es8Out, 3}, 0.2f, 0), 4)));       // no lease any more: the unleased behaviour
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[12][3] == 0.2f);
}

TEST_CASE("a partial shrink of a lease keeps the level on the port that stays and zeroes the one that leaves") {
  Renderer r; setup(r);
  Command lease; lease.type = CommandType::SetLease; lease.instanceId = 1; lease.revision = 1;
  lease.ports = maskPorts(uint16_t((1u << portOrdinal({V01Port::Es8Out, 1})) | (1u << portOrdinal({V01Port::Es8Out, 2}))));
  r.applyNow(lease);
  REQUIRE(r.queueCommand(stamped(cv({V01Port::Es8Out, 1}, 0.4f, 0), 1)));
  REQUIRE(r.queueCommand(stamped(cv({V01Port::Es8Out, 2}, 0.6f, 0), 1)));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[10][3] == 0.4f);
  CHECK(b.data[11][3] == 0.6f);
  lease.revision = 2; lease.ports = maskPorts(uint16_t(1u << portOrdinal({V01Port::Es8Out, 1})));
  r.applyNow(lease);
  Buf b2(4);
  r.render(4, 4, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][0] == 0.4f);          // stays
  CHECK(b2.data[11][0] == 0.f);           // left the lease: zeroed
}

namespace {
Command setLease(uint32_t id, uint32_t revision, uint16_t mask) {
  Command c; c.type = CommandType::SetLease; c.instanceId = id; c.revision = revision; c.ports = maskPorts(mask); return c;
}
uint16_t bitOf(PortId p) { return uint16_t(1u << portOrdinal(p)); }
Command from(uint32_t id, Command c) { c.instanceId = id; return c; }
}  // namespace

TEST_CASE("a first lease clears what the sender drove unleased outside the grant and keeps what it drove inside") {
  Renderer r; setup(r);
  r.setLivenessFrames(1 << 30);
  Command cp = clockPorts(1, 0b010, ClockRate::Quarter, {V01Port::Es5Gate, 3}, {V01Port::Es5Gate, 4}); cp.revision = 9;   // unleased: any revision passes
  r.applyNow(cp);
  REQUIRE(r.queueCommand(transport(1, 0.0, true, 0)));
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, 0.8f, 0)));                     // outside the grant below
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 2}, 0.3f, 0)));                     // inside
  REQUIRE(r.queueCommand(gate({V01Port::Es5Gate, 1}, true, 0)));                  // outside
  Command rt = gate({V01Port::Es5Gate, 2}, true, 0); rt.flags = kSetGateRetrigger;   // outside, its rise pending at 48
  REQUIRE(r.queueCommand(rt));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[10][3] == 0.8f);
  CHECK(gatesOf(b.data[16][3]) == 0x09);   // gate 1 and the run line (gate 4) high
  CHECK(r.clockRevision(1) == 9);
  r.applyNow(setLease(1, 2, bitOf({V01Port::Es8Out, 2})));
  Buf b2(100);
  r.render(4, 100, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][0] == 0.f);            // the unleased level outside the grant is gone
  CHECK(b2.data[11][99] == 0.3f);          // the one inside stays
  bool anyGate = false;
  for (int f = 0; f < 100; ++f) anyGate = anyGate || gatesOf(b2.data[16][f]) != 0;
  CHECK_FALSE(anyGate);                    // gate 1 low, the rise cancelled, the run line no longer driven
  CHECK(r.clockRevision(1) == 0);          // the entry lost its flagged port: its revision no longer reads as current
  CHECK(r.clockCount() == 1);
  CHECK(r.leaseRevision(1) == 2);
}

TEST_CASE("a lease takes its ports from another instance's clock entry and levels: the old driver never overwrites the new one") {
  Renderer r; setup(r);
  r.setLivenessFrames(1 << 30);
  Command cp = clockPorts(1, 0b011, ClockRate::Quarter, {V01Port::Es5Gate, 2}, {V01Port::Es5Gate, 1}); cp.revision = 9;   // A: clock on gate 2, run on gate 1
  r.applyNow(cp);
  REQUIRE(r.queueCommand(transport(1, 0.0, true, 0)));
  REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 2}, 0.6f, 0)));                     // A, unleased, on out 2
  Buf b(10);
  r.render(0, 10, b.ptrs.data(), kChans);
  CHECK((gatesOf(b.data[16][9]) & 0x01) != 0);   // the run line high
  CHECK(b.data[11][9] == 0.6f);
  CHECK(r.clockRevision(1) == 9);
  r.applyNow(setLease(2, 4, uint16_t(bitOf({V01Port::Es5Gate, 1}) | bitOf({V01Port::Es8Out, 2}))));   // B
  CHECK(r.clockRevision(1) == 0);          // A's entry no longer drives gate 1
  CHECK(r.clockCount() == 1);
  Buf b2(10);
  r.render(10, 10, b2.ptrs.data(), kChans);
  CHECK((gatesOf(b2.data[16][0]) & 0x01) == 0);   // A's run line went low with the lease
  CHECK(b2.data[11][0] == 0.f);                   // A's CV on out 2 is gone
  REQUIRE(r.queueCommand(from(2, stamped(gate({V01Port::Es5Gate, 1}, true, 20), 4))));
  REQUIRE(r.queueCommand(from(2, stamped(cv({V01Port::Es8Out, 2}, 0.25f, 20), 4))));
  CHECK_FALSE(r.queueCommand(cv({V01Port::Es8Out, 2}, 0.9f, 20)));                 // A on B's port: fenced
  REQUIRE(r.queueCommand(transport(1, 0.0, false, 30)));                            // A's clock stops mid-buffer
  Buf b3(20);
  r.render(20, 20, b3.ptrs.data(), kChans);
  CHECK((gatesOf(b3.data[16][0]) & 0x01) != 0);   // B's gate landed ...
  CHECK((gatesOf(b3.data[16][19]) & 0x01) != 0);  // ... and A's stop did not lower it
  CHECK((gatesOf(b3.data[16][19]) & 0x02) == 0);  // the stop did run: A's clock gate (still its own) is low
  CHECK(b3.data[11][19] == 0.25f);
  CHECK(r.stats().fenced == 1);
  CHECK(r.stats().refused == 0);
}

TEST_CASE("a retrigger rise another instance scheduled on a port does not land after the port is leased") {
  Renderer r; setup(r);
  Command rt = gate({V01Port::Es5Gate, 5}, true, 0); rt.flags = kSetGateRetrigger;   // A, unleased: low now, high at 48
  REQUIRE(r.queueCommand(rt));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  r.applyNow(setLease(2, 1, bitOf({V01Port::Es5Gate, 5})));
  Buf b2(100);
  r.render(4, 100, b2.ptrs.data(), kChans);
  bool high = false;
  for (int f = 0; f < 100; ++f) high = high || (gatesOf(b2.data[16][f]) & 0x10) != 0;
  CHECK_FALSE(high);
}

TEST_CASE("a clock entry taking a port cancels another instance's pending retrigger rise there") {
  Renderer r; setup(r);
  Command rt = from(1, gate({V01Port::Es5Gate, 1}, true, 0)); rt.flags = kSetGateRetrigger;   // A: low now, high again at 48
  REQUIRE(r.queueCommand(rt));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  r.applyNow(clockPorts(3, 0b001));                                        // C's clock line is gate 1
  r.applyNow(clockConfig(3, ClockRate::Ppqn24, 0.1));                      // a pulse of about 5 frames
  REQUIRE(r.queueCommand(transport(3, 0.0, true, 10)));
  Buf b2(100);
  r.render(4, 100, b2.ptrs.data(), kChans);
  int highFrames = 0, lateHigh = 0;
  for (int f = 0; f < 100; ++f) {
    const bool high = (gatesOf(b2.data[16][f]) & 0x01) != 0;
    highFrames += high ? 1 : 0;
    if (high && 4 + f >= 30) ++lateHigh;
  }
  CHECK(highFrames > 0);       // C's own pulse
  CHECK(highFrames < 20);
  CHECK(lateHigh == 0);        // A's rise at 48 never lands
}

TEST_CASE("overlapping leases fence both on the overlap until the earlier holder's own shrink removes it") {
  Renderer r; setup(r);
  const PortId out1{V01Port::Es8Out, 1}, out2{V01Port::Es8Out, 2};
  r.applyNow(setLease(1, 3, uint16_t(bitOf(out1) | bitOf(out2))));
  REQUIRE(r.queueCommand(stamped(cv(out1, 0.4f, 0), 3)));
  REQUIRE(r.queueCommand(stamped(cv(out2, 0.5f, 0), 3)));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[11][3] == 0.5f);
  r.applyNow(setLease(2, 7, bitOf(out2)));
  CHECK(r.leaseRevision(1) == 3);         // A's lease is untouched: out 2 is in both
  CHECK(r.leaseRevision(2) == 7);
  CHECK_FALSE(r.queueCommand(stamped(cv(out2, 0.6f, 4), 3)));           // A on out 2: fenced
  REQUIRE(r.queueCommand(stamped(cv(out1, 0.7f, 4), 3)));               // A on out 1: accepted
  CHECK_FALSE(r.queueCommand(from(2, stamped(cv(out2, 0.2f, 4), 7))));  // B on out 2: fenced too
  Buf b2(4);
  r.render(4, 4, b2.ptrs.data(), kChans);
  CHECK(b2.data[10][0] == 0.7f);
  CHECK(b2.data[11][0] == 0.5f);          // A's level on out 2 stays: B's grant does not clear a leased instance's state
  r.applyNow(setLease(1, 4, bitOf(out1)));   // A's own shrink: out 2 is B's alone
  CHECK(r.leaseRevision(1) == 4);
  CHECK(r.leaseRevision(2) == 7);
  REQUIRE(r.queueCommand(from(2, stamped(cv(out2, 0.2f, 8), 7))));      // B on out 2: accepted
  REQUIRE(r.queueCommand(stamped(cv(out1, 0.3f, 8), 4)));               // A on out 1, its new grant: accepted
  CHECK_FALSE(r.queueCommand(stamped(cv(out2, 0.6f, 8), 4)));           // A on out 2: B's port
  Buf b3(4);
  r.render(8, 4, b3.ptrs.data(), kChans);
  CHECK(b3.data[10][0] == 0.3f);
  CHECK(b3.data[11][0] == 0.2f);
  CHECK(r.stats().fenced == 3);
  CHECK(r.stats().refused == 0);
}

TEST_CASE("a stale grant and shrink from the old holder never take a port from its new lease, in either drain order") {
  // A held P under grant 2 and pushed grant 3 {P, Q} then shrink 4 {Q} before the io thread drained its ring; B
  // claimed P after A released it in the registry and pushed grant 5 {P} on its own ring.
  const PortId P{V01Port::Es8Out, 3}, Q{V01Port::Es8Out, 4};
  Renderer r; setup(r);
  r.applyNow(setLease(1, 2, bitOf(P)));
  REQUIRE(r.queueCommand(stamped(cv(P, 0.4f, 0), 2)));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[12][3] == 0.4f);
  auto aDrains = [&] {
    r.applyNow(setLease(1, 3, uint16_t(bitOf(P) | bitOf(Q))));
    r.applyNow(setLease(1, 4, bitOf(Q)));
  };
  SUBCASE("B's ring drains first") {
    r.applyNow(setLease(2, 5, bitOf(P)));
    aDrains();
  }
  SUBCASE("A's ring drains first") {
    aDrains();
    r.applyNow(setLease(2, 5, bitOf(P)));
  }
  CHECK(r.leaseRevision(1) == 4);
  CHECK(r.leaseRevision(2) == 5);
  REQUIRE(r.queueCommand(from(2, stamped(cv(P, 0.2f, 4), 5))));   // B on P: accepted
  CHECK_FALSE(r.queueCommand(stamped(cv(P, 0.6f, 4), 4)));        // A on P: fenced
  REQUIRE(r.queueCommand(stamped(cv(Q, 0.7f, 4), 4)));            // A on Q: accepted
  Buf b2(4);
  r.render(4, 4, b2.ptrs.data(), kChans);
  CHECK(b2.data[12][0] == 0.2f);
  CHECK(b2.data[13][0] == 0.7f);
  CHECK(r.stats().fenced == 1);
  CHECK(r.stats().refused == 0);
}

TEST_CASE("the pending sort is stable over a reversed 1024 burst and a burst of sixteen interleaved runs") {
  // Every command sets out 1 to its queue index / 1024, so each frame shows which command applied last there.
  // Commands come in pairs with equal due samples: the later one in queue order must win.
  SUBCASE("reversed") {
    Renderer r; setup(r);
    for (int i = 0; i < 1024; ++i) REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, float(i) / 1024.f, 1000 + (1023 - i) / 2)));
    Buf b(512);
    r.render(1000, 512, b.ptrs.data(), kChans);
    int wrong = 0;
    for (int f = 0; f < 512; ++f) wrong += b.data[10][f] == float(1023 - 2 * f) / 1024.f ? 0 : 1;
    CHECK(wrong == 0);
    CHECK(r.stats().late == 0);
  }
  SUBCASE("sixteen runs") {
    Renderer r; setup(r);
    for (int k = 0; k < 16; ++k)          // run k: 64 commands in due order, at 8j + k/2; runs 2q and 2q+1 tie
      for (int j = 0; j < 64; ++j) REQUIRE(r.queueCommand(cv({V01Port::Es8Out, 1}, float(k * 64 + j) / 1024.f, 1000 + 8 * j + k / 2)));
    Buf b(512);
    r.render(1000, 512, b.ptrs.data(), kChans);
    int wrong = 0;
    for (int f = 0; f < 512; ++f) {
      const int j = f / 8, q = f % 8;
      wrong += b.data[10][f] == float((2 * q + 1) * 64 + j) / 1024.f ? 0 : 1;
    }
    CHECK(wrong == 0);
  }
}

TEST_CASE("an empty 0/0 lease entry is no lease at all; a mask-0 grant with a real revision refuses everything") {
  Renderer r; setup(r);
  const PortId p{V01Port::Es8Out, 3};
  const PortId g{V01Port::Es5Gate, 1};
  auto setLease = [&](uint16_t mask, uint32_t rev) {
    Command l; l.type = CommandType::SetLease; l.instanceId = 1; l.ports = maskPorts(mask); l.revision = rev;
    r.applyNow(l);
  };
  auto flaggedClock = [&](uint32_t rev) {
    Command cp = clockPorts(1, 0b001, ClockRate::Ppqn24, g); cp.revision = rev;
    r.applyNow(cp);
  };
  SUBCASE("no entry") {
    CHECK(r.queueCommand(stamped(cv(p, 0.2f, 0), 7)));
    CHECK(r.stats().fenced == 0);
    flaggedClock(7);
    CHECK(r.clockCount() == 1);
    CHECK(r.stats().fenced == 0);
  }
  SUBCASE("after SetLease(A, 0, 0)") {
    setLease(0, 0);
    CHECK(r.leaseRevision(1) == 0);
    CHECK(r.queueCommand(stamped(cv(p, 0.2f, 0), 7)));
    CHECK(r.stats().fenced == 0);
    flaggedClock(7);
    CHECK(r.clockCount() == 1);
    CHECK(r.stats().fenced == 0);
  }
  SUBCASE("after SetLease(A, 0, 5)") {
    setLease(0, 5);
    CHECK(r.leaseRevision(1) == 5);
    CHECK_FALSE(r.queueCommand(stamped(cv(p, 0.2f, 0), 5)));
    CHECK(r.stats().fenced == 1);
    flaggedClock(5);
    CHECK(r.clockCount() == 0);
    CHECK(r.stats().fenced == 2);
  }
}
