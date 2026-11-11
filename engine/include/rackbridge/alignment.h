#pragma once
// M7 phase D (design §8.4): aligning a foreign engine with Live's audio, and the command budgets. Pure, main thread
// (the bridge computes these at every start). All times in nanoseconds unless named otherwise.
//
// Timestamps: a cycle's inOutputTime is when its first frame leaves the HAL (the safety offset is already in it on
// this Mac); from there to the jack is the device latency plus the latency of the stream that carries the channel,
// converted at that device's rate. The safety offset is not added again (jackLatencyNanos).
//
// The alignment: Live sample S reaches Live's jack at liveSampleToHost(S) + jackLive. A foreign engine plays its
// command for S at device time liveSampleToHost(S) + Δ, which reaches its jack Δ + jackDev later, so with
//   Δ = jackLive − jackDev + commonDelay + deviceTrim
// every device sounds commonDelay (+ its trim) after Live's audio (alignmentDelta).
//
// commonDelay (commonDelayNanos): one value for the studio, the smallest that keeps every foreign engine's earliest
// command beyond its writable horizon, with a margin of one buffer of that device. Derivation, per foreign engine d
// (buffer B_d frames, safety offset S_d, rate F_d; T_d = B_d / F_d):
//  - a block of Live cycle K is rendered at host time h before the next cycle starts, and Live's output time is at
//    least one Live buffer after its cycle's start, so every command of the block is due at liveSampleToHost(S + k) >= h;
//  - the destination drains it in its first cycle that starts after h, at most T_d later, and that cycle writes from
//    its own output time, at most (B_d + S_d) / F_d after its start: the command is on time when its due host time is
//    at least h + (2 B_d + S_d) / F_d;
//  - with a margin of one buffer for a late IO wakeup: Δ - deviceTrim >= (3 B_d + S_d) / F_d, i.e.
//    commonDelay >= (3 B_d + S_d) / F_d − jackLive + jackDev.
// commonDelay is the largest of these over the foreign engines, and at least 0. A command that still arrives late
// (a negative trim, a stalled IO thread) applies at the buffer's first frame and counts as late, as today.
// v9.5 (Decision 60, Task 9d's outcome 2): the late-anchor allowance. In a late anchor period of Live's device the HAL
// stamps the whole period D late and the IO thread's wake moves with it (Task 9d: `inNow` and the IOProc's entry followed
// every shifted period), so a block's real host time h runs D late against the filtered line the tap publishes: its due
// times sit D earlier relative to h, and the one-buffer margin above is all that absorbs D (64 frames at 48 kHz:
// 1.33 ms, against D up to 2.12 ms). Each foreign engine's term therefore keeps at least kLateAnchorAllowanceNanos of
// margin: it gains max(0, kLateAnchorAllowanceNanos − B_d / F_d) (lateAnchorAllowanceNanos), so Δ, the lead, the budget
// and its refusal follow by construction. Buffers of 120 frames at 48 kHz (110.25 at 44.1 kHz) and more need none.
// The slack max(B_d / F_d, the allowance) covers every D up to the allowance: a late wake of the destination cannot make
// a command late (its due sample is judged against the buffer's first sample; a later wake only drains more), so the
// one buffer above is spare. A command is still late for a late anchor beyond the allowance, or for a Live block read
// later than one Live buffer plus its safety offset after its wake (applied at the buffer's first frame, counted).
//
// The budget (liveBlocksHeld): a destination holds the commands of the Live blocks that arrive during its own buffer
// plus the longest a command waits beyond it, ceil((B_d x scalar_d / F_d + lead) / (B_L x scalar_L / F_L)), twice that
// for loop splits. Phase D fixes (T13-1, Task 13's review): a command is pushed when Live renders its block (h) but is
// due at liveSampleToHost(S + k) + the lead, and liveSampleToHost(S + k) − h, Live's own output lead, is up to
// (2 B_L x scalar_L + S_L) / F_L (the cycle's output time one buffer plus Live's safety offset after its start, plus the
// block's offset): the numerator counts it too, so the pending list sized below holds every admitted configuration
// (before, Live 256 over a 64-frame destination at the admitted trims overflowed it). Review round 2: the lead is not commonDelay alone but every delay a due time carries
// (commandLeadNanos): commonDelay, jackLive - jackDev when positive (Δ adds it), a positive device trim, and the global
// trimMs the io core adds to every due sample. A foreign engine whose bound exceeds kMaxLiveBlocksHeld is not started
// ("ES-8 buffer too large for Live's block", or, when the trims are what exceed it, "ES-8: the trims hold commands too
// long for Live's block"; phase D fixes, T13-4: when Live's jack latency beyond the engine's is, "ES-8: Live's output
// latency holds commands too long for Live's block").
// The enforced budget (review round 1): while an instance's commands are held for a foreign timeline (its block is
// stamped on Live's timeline), each of its blocks pushes at most kHeldCommandsPerBlock commands: BlockProducer's 2, a
// Silence, CvBlockOutput's 8 and the voice producer's kHeldVoiceCommands (its per-block cap, VoiceBlockInput::maxCommands:
// the events past it are dropped and counted in overflow, as M2's 64-command cap does; a chord, a unison note, a bend
// on four voices fit). On Live's own device nothing is held past one cycle and v0.1's cap (64) stays. Sizing that
// follows (static_asserts in renderer.h and io_core.h), for a held instance:
//   Renderer::kMaxPending = 16 instances x kMaxLiveBlocksHeld x kHeldCommandsPerBlock = 16384 (uint16 indices);
//   the render ring (one instance, drained every destination cycle) = 2048 entries >= kMaxLiveBlocksHeld x
//   kHeldCommandsPerBlock (1024). Anything past these (a host calling with more blocks per cycle than a loop split) is
//   counted (dropped, pushFailures), never silent.
#include <cstdint>
#include <string>
#include <vector>

namespace rackbridge {

inline constexpr int kMaxLiveBlocksHeld = 32;
inline constexpr int kHeldVoiceCommands = 21;
inline constexpr int kHeldCommandsPerBlock = 2 + 1 + 8 + kHeldVoiceCommands;   // 32
inline constexpr int kMaxCommandsPerBlock = 75;   // unheld (Live's own device): 2 + Silence + 64 + 8
inline constexpr double kResidualThresholdMs = 0.1;   // a stream whose latency differs more than this is shown
// v9.5: the least margin commonDelay keeps for a late anchor of Live's device (above). The largest late anchor seen is
// 2.12 ms: the Clarett at 256 frames, 44.1/48 kHz, about 85 minutes of logs (Task 9b: 3280 s, 95 late periods up to
// 2.1 ms; Task 9d: 1800 s, 295 periods, median 65 us, 90th percentile 317 us, largest 2.12 ms), Live closed; 2.5 ms
// leaves 0.38 ms on top for the destination's own wake. Confirmed by the owner on 2026-11-10 (plan v9.5): changing it
// is this line plus the numbers in the v9.5 tests (test_alignment.cpp, test_bridge.cpp).
inline constexpr int64_t kLateAnchorAllowanceNanos = 2'500'000;

struct StreamLatency {
  uint32_t firstChannel{1};   // 1-based device channel of the stream's first channel (kAudioStreamPropertyStartingChannel)
  uint32_t channels{0};
  uint32_t latencyFrames{0};  // kAudioStreamPropertyLatency
  bool operator==(const StreamLatency& o) const {
    return firstChannel == o.firstChannel && channels == o.channels && latencyFrames == o.latencyFrames;
  }
};

// One device's output timing, as the HAL reports it at a start.
struct DeviceLatency {
  double rate{48000.0};
  double rateScalar{1.0};
  uint32_t bufferFrames{0};
  uint32_t safetyOffset{0};
  uint32_t deviceLatency{0};          // kAudioDevicePropertyLatency, output scope
  std::vector<StreamLatency> streams;
  // Phase D fixes (T11-4, T13-2): every fact the alignment and the budget read, so a notification that changes none of
  // them restarts nothing.
  bool operator==(const DeviceLatency& o) const {
    return rate == o.rate && rateScalar == o.rateScalar && bufferFrames == o.bufferFrames && safetyOffset == o.safetyOffset &&
           deviceLatency == o.deviceLatency && streams == o.streams;
  }
  bool operator!=(const DeviceLatency& o) const { return !(*this == o); }
};

// The stream latency of the stream that carries `channel` (1-based); the first stream's for a channel no stream
// carries (0 without streams).
uint32_t streamLatencyFrames(const DeviceLatency& d, int channel);
// Review round 1: the latency the engine's stop waits out before it stops the device (the presentation of its silence,
// an ESX-8CV's flush): deviceLatency + the largest stream latency over the channels it writes (each stream's own; the
// first stream's when none is given).
uint32_t flushLatencyFrames(const DeviceLatency& d, const std::vector<int>& channels);
// Review round 1 (Gate D): the device trim after one measurement. With trim t in force the device sounds
// commonDelay + t + u after Live (u: the converter latency the HAL does not report), so the measured offset m gives
// u = m − commonDelay − t and the trim that cancels it is t + (commonDelay − m); clamped to ±maxTrimMs.
double deviceTrimAfterMeasurement(double currentTrimMs, double measuredOffsetMs, double commonDelayMs, double maxTrimMs);
// (deviceLatency + streamLatencyFrames(channel)) frames at the device's rate, in nanoseconds (0 for an unusable rate).
int64_t jackLatencyNanos(const DeviceLatency& d, int channel);
// The horizon of one foreign engine: (3 B + S) / F in nanoseconds.
int64_t horizonNanos(const DeviceLatency& d);

struct ForeignEngine {
  DeviceLatency latency;
  int referenceChannel{1};   // the stream of its first mapped output in module order (design §8.4)
};
// v9.5: max(0, kLateAnchorAllowanceNanos − B / F) in nanoseconds: what one foreign engine's term adds to its one-buffer
// margin (0 at 120 frames and up at 48 kHz; 0 for an unusable rate).
int64_t lateAnchorAllowanceNanos(const DeviceLatency& d);
// max(0, max over engines of horizonNanos(e) + lateAnchorAllowanceNanos(e) − jackLive + jackDev) (v9.5: the
// allowance); 0 without foreign engines.
int64_t commonDelayNanos(const DeviceLatency& live, int liveChannel, const std::vector<ForeignEngine>& engines);
// jackLive − jackDev + commonDelay + deviceTrimMs (the trim clamped to ±maxTrimMs, NaN as 0), in nanoseconds.
int64_t alignmentDelta(int64_t jackLive, int64_t jackDev, int64_t commonDelay, double deviceTrimMs, double maxTrimMs);
// The Live blocks a destination may hold (above), loop splits included; INT32_MAX for an unusable rate or buffer.
// `lead`: how long a command may wait beyond one destination buffer (commandLeadNanos); Live's own output lead (from
// `live`: its buffer, scalar and safety offset) is added here.
int liveBlocksHeld(const DeviceLatency& dev, const DeviceLatency& live, int64_t lead);
// Review round 2: commonDelay + max(0, jackLive - jackDev) + max(0, deviceTrimMs) + max(0, trimMs), the trims clamped
// to ±maxTrimMs (NaN as 0), in nanoseconds.
int64_t commandLeadNanos(int64_t commonDelay, int64_t jackLive, int64_t jackDev, double deviceTrimMs, double trimMs, double maxTrimMs);

// A module with an output on a stream of another latency than the engine's reference (design §8.4: shown, not
// compensated): "ES-3: +0.4 ms against ES-8" when |difference| > kResidualThresholdMs. Every stream a module writes is
// probed (review round 1); a module that spans streams of different latencies names each one's first channel:
// "ES-8 (ch 9): +0.4 ms against ES-8".
struct ResidualProbe {
  std::string label;           // the module's label
  std::vector<int> channels;   // every device channel it writes (1-based): its mapped outputs, an ES-5's data channels
};
std::vector<std::string> latencyResiduals(const DeviceLatency& d, const std::string& referenceLabel, int referenceChannel,
                                          const std::vector<ResidualProbe>& modules);

}  // namespace rackbridge
