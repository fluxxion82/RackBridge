#include <limits>
#include "doctest/doctest.h"
#include "rackbridge/renderer.h"
#include "rackbridge/es5.h"
#include <cmath>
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
                   PortId clk = {PortKind::Es5Gate, 1}, PortId run = {PortKind::Es5Gate, 2}, PortId rst = {PortKind::Es5Gate, 3}) {
  Command c; c.type = CommandType::ClockPorts; c.instanceId = id; c.flags = flags; c.rate = rate; c.pulseWidthMs = 5.0;
  c.port = clk; c.port2 = run; c.port3 = rst; return c;
}
Command clockConfig(uint32_t id, ClockRate rate, double pulseWidthMs) {
  Command c; c.type = CommandType::ClockConfig; c.instanceId = id; c.rate = rate; c.pulseWidthMs = pulseWidthMs; return c;
}
float word(uint8_t gates) { return es5::leftWord(gates, 0, 0); }
}  // namespace

TEST_CASE("unmapped channels are zeroed, mapped CV holds its value from the due frame") {
  Renderer r; setup(r);
  Buf b(64);
  REQUIRE(r.queueCommand(cv({PortKind::Es8Out, 1}, 0.5f, 1016)));   // frame 16 of a buffer at 1000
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
  r.queueCommand(cv({PortKind::Es8Out, 2}, -0.25f, 900));
  r.queueCommand(clockPorts(1, 0b001));                      // dueSample 0: applies at frame 0, not "late"
  r.render(1000, 16, b.ptrs.data(), kChans);
  CHECK(b.data[11][0] == -0.25f);
  CHECK(r.stats().late == 1);
}

TEST_CASE("ES-5 gates encode into out 7, ES-8 gates are 5 V, out 8 stays CV") {
  Renderer r; setup(r);
  Buf b(8);
  r.queueCommand(gate({PortKind::Es5Gate, 1}, true, 0));
  r.queueCommand(gate({PortKind::Es5Gate, 8}, true, 4));
  r.queueCommand(gate({PortKind::Es8Out, 3}, true, 2));
  r.queueCommand(cv({PortKind::Es8Out, 8}, 0.3f, 0));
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
  r.queueCommand(cv({PortKind::Es8Out, 7}, 0.1f, 0));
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
  CHECK(r.clockOwner() == 1);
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
  CHECK(r.clockOwner() == 1);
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
  CHECK(r.clockOwner() == 0);
}

TEST_CASE("only the owner's transport and config are honoured; dropping the owner hands the clock on") {
  Renderer r; setup(r);
  r.queueCommand(clockPorts(1, 0b010));                 // instance 1 owns: run on gate 2
  r.queueCommand(clockPorts(2, 0b001, ClockRate::Ppqn24, {PortKind::Es5Gate, 4}));   // instance 2: ignored, 1 owns
  r.queueCommand(transport(2, 0.0, true, 0));           // ignored
  r.queueCommand(clockConfig(2, ClockRate::Quarter, 5.0));   // ignored
  Buf b(8);
  r.render(0, 8, b.ptrs.data(), kChans);
  CHECK(b.data[16][7] == 0.f);
  CHECK(r.clockOwner() == 1);
  r.queueCommand(transport(1, 0.0, true, 8));
  Buf b2(8);
  r.render(8, 8, b2.ptrs.data(), kChans);
  CHECK(b2.data[16][0] == word(0x02));
  r.dropInstance(1);                                    // run drops, owner free
  r.queueCommand(clockPorts(2, 0b001, ClockRate::Ppqn24, {PortKind::Es5Gate, 4}));
  r.queueCommand(transport(2, 0.0, true, 16));
  Buf b3(8);
  r.render(16, 8, b3.ptrs.data(), kChans);
  CHECK(b3.data[16][0] == word(0x08));   // instance 2's clock on gate 4, gate 2 low
  CHECK(r.clockOwner() == 2);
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
  CHECK(r.clockOwner() == 1);                           // ownership and ports survive the suspension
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
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.2f, 8));
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.1f, 4));
  r.render(0, 16, b.ptrs.data(), kChans);
  CHECK(b.data[10][5] == 0.1f);
  CHECK(b.data[10][9] == 0.2f);
}

TEST_CASE("commands with out-of-range ports are ignored") {
  Renderer r; setup(r);
  Buf b(4);
  r.queueCommand(cv({PortKind::Es8Out, 9}, 0.9f, 0));
  r.queueCommand(gate({PortKind::Es5Gate, 0}, true, 0));
  r.render(0, 4, b.ptrs.data(), kChans);
  for (int ch = 10; ch < 18; ++ch) CHECK(b.data[ch][3] == 0.f);
}

TEST_CASE("dropping an instance discards its queued commands") {
  Renderer r; setup(r);
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.5f, 100));   // instanceId 1, due in the future
  r.dropInstance(1);
  Buf b(200);
  r.render(0, 200, b.ptrs.data(), kChans);
  CHECK(b.data[10][199] == 0.f);
}

TEST_CASE("dropping an instance releases the CV and gates it last set, nobody else's") {
  Renderer r; setup(r);
  r.queueCommand(gate({PortKind::Es8Out, 3}, true, 0));    // instanceId 1
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.5f, 0));      // instanceId 1
  Command other = gate({PortKind::Es5Gate, 2}, true, 0); other.instanceId = 2;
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
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.5f, 0));
  Buf b(4);
  r.render(0, 4, b.ptrs.data(), kChans);
  CHECK(b.data[10][3] == 0.5f);
  r.setSilenced(true);
  Buf b2(4);
  CHECK(r.render(4, 4, b2.ptrs.data(), kChans));          // reports the silent buffer
  CHECK(b2.data[10][0] == 0.f);
  CHECK(r.clockOwner() == 0);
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
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.1f, 8));
  r.queueCommand(cv({PortKind::Es8Out, 2}, 0.7f, 4));
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.2f, 8));
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.3f, 8));
  r.render(0, 16, b.ptrs.data(), kChans);
  CHECK(b.data[10][7] == 0.f);
  CHECK(b.data[10][8] == 0.3f);
  CHECK(b.data[11][4] == 0.7f);
}

TEST_CASE("levelOwner tracks the last setter per port") {
  Renderer r; setup(r);
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.5f, 0));                       // instance 1
  r.queueCommand(gate({PortKind::Es5Gate, 5}, true, 0));                    // instance 1
  Command c2 = cv({PortKind::Es8Out, 1}, 0.3f, 1); c2.instanceId = 2;       // instance 2 takes out1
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
  CHECK(r.clockOwner() == 1);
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
  CHECK_FALSE(r.queueCommand(cv({PortKind::Es8Out, 1}, 0.5f, -(int64_t(1) << 60))));
  CHECK(r.stats().dropped == 2);
  CHECK(r.queueCommand(cv({PortKind::Es8Out, 1}, 0.5f, int64_t(1) << 53)));   // the bound itself is accepted
  CHECK(r.stats().dropped == 2);
}

TEST_CASE("SetCv drops non-finite values and clamps finite ones to full scale") {
  Renderer r; setup(r);
  r.queueCommand(cv({PortKind::Es8Out, 1}, 0.25f, 0));
  r.queueCommand(cv({PortKind::Es8Out, 1}, std::nanf(""), 1));
  r.queueCommand(cv({PortKind::Es8Out, 1}, HUGE_VALF, 2));
  r.queueCommand(cv({PortKind::Es8Out, 2}, 3.0f, 0));
  r.queueCommand(cv({PortKind::Es8Out, 3}, -7.5f, 0));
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
  r.queueCommand(cv({PortKind::Es8Out, 2}, -0.25f, 900));
  r.queueCommand(transport(1, 0.0, true, 990));
  CHECK_FALSE(r.queueCommand(cv({PortKind::Es8Out, 1}, 0.5f, int64_t(1) << 60)));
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
