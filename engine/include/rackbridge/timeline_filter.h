#pragma once
// M7 v9 (Decision 60; design §8.3, "Filtered timelines"; evidence: docs/plans/2026-11-09-m7-timeline-filter-evidence.md):
// a device's IO-cycle timeline (each cycle's output sample and the host time it plays at) smoothed back into the
// straight line it should be.
//
// Why: Task 9b's spike found both HAL timelines piecewise linear (no per-cycle jitter at all), but the Clarett's HAL
// re-anchors every 8192 frames and an occasional anchor is 0.1-2.0 ms LATE for the whole anchor period (171-186 ms), its
// rate scalar jumping with it; the scope follows the smooth line, not the stamps. So no consumer converts with a device's
// newest raw stamps: the timing tap (Task 11) and the destination io thread (Task 12) each feed every cycle to their own
// TimelineFilter and convert with its output.
//
// The filter (the evidence's §3, with v9.1's start-up): a type-2 loop with its own period (gains g1 = 2·dt/τ and
// g2 = (dt/τ)², dt = the cycle's frames / rate, so the response does not depend on the buffer size) on the prediction
// error e = host − (the previous filtered host + its frames × period), clamped to ±kClampNanos: one late stamp moves the
// line by at most g1·C. The line re-anchors (restarts at the raw stamp):
//  - after a same-sign run of |e| > C longer than kStepSeconds (a true step): the period from before the run is restored,
//    undoing the run's clamped pushes; this opens a fast-down window;
//  - at a sample-time discontinuity (sample ≠ previous sample + previous frames): the period is kept (the Clarett's
//    breaks come with a HAL clock-model restart whose scalar is about 10 ppm off); this opens a fast-down window (v9.2:
//    one break in the logs fell at the end of a late period, so a break can anchor on a late stamp);
//  - on an early stamp (e < −C) inside the fast-down window, kFastDownSeconds from reset() (or the first cycle, or a new
//    rate), from a step re-anchor or from a sample-time break ("fast-down": that anchor was a late stamp; every excursion
//    seen was late). The window is one-shot: its fast-down closes it and opens none, so it cannot repeat itself.
// Start-up (v9.1, Codex round 1 on v9): the HAL scalar is never used (inside a late period it is off by up to 564 ppm).
// The period is seeded at nominal (1e9 / rate) and, until the start-up ends, set to the median of the stamps' own
// per-cycle slopes ((host − previous host) / previous frames) over consecutive cycles that were both within the clamp and
// within kStartSlopeGate of nominal: inside one HAL anchor period the stamps are exactly linear, so a clean period's
// slopes are the device's rate, and the out-of-clamp cycles of a late period never count. A fast-down re-anchor during
// the start-up discards the slopes (they were the late period's ramp) and the period goes back to nominal. The start-up
// ends once ready and kMinStartSlopes slopes were taken, or 2 × kReadySeconds after the start; the type-2 loop then
// carries the period. Supported: late anchors held up to 0.9 s (an anchor period of 32768 frames at 44.1 kHz is 743 ms):
// a start inside one beyond the clamp is corrected by fast-down before ready; one within the clamp (v9.3) is invisible
// to fast-down and leaves up to its own size (< 100 us) plus 2 us (v9.4: the start-up's rate estimate, ±100 ppm devices)
// for the loop to pull in; a later one stays within the step rule.
// A device that holds late stamps longer is not protected; its re-anchors show in reanchors().
// Gate D rerun (2026-11-11): a wrong period is not a host step. A Step restores the period from before its run, which is
// exact for a one-off host step but holds a wrong period in place: beyond about 140 ppm the loop's clamped transient
// passes C, the run passes kStepSeconds after every anchor and every Step restores the same period (on the rig a period
// 650 ppm short after a start-up: a Step every 1.2 s for 170 s, the clock up to 541 us early). So the second same-sign
// Step within kChordSeconds of the line's previous Step (or of the fast-down that corrected that Step's anchor) takes
// the period from the chord of the two raw anchor stamps, when it is within kStartSlopeGate of nominal and the run's own
// raw stamps' slope agrees with it within kChordAgreePpm (Codex on 7c036f0 #1: close same-sign host steps make a chord
// too, but their runs are flat), and ends a start-up still running. A chord beyond the gate is refused: a device rate change that large is not chased silently, its Steps
// go on and show in reanchors() while the in-clamp pushes learn the period. A start, a new rate or a break forgets the
// previous Step. The start-up hands over to the loop only once its slopes cover kStartCoverFrames, and a fast-down
// during the start-up restarts the start-up's clocks with its slopes: on the rig a fast-down 0.8 s into the start-up
// left the median of 8 slopes, all from one HAL anchor period whose scalar was 640 ppm low; `ready` waits for the
// restarted start-up (Codex on 7c036f0 #2), so no provisional median is published.
//
// Arithmetic: the line is kept as an integer anchor (the previous cycle's sample, a whole host nanosecond) plus a double
// fraction in [0, 1) ns and a double period (nanoseconds per frame), so absolute host times (1e15 ns and more) lose no
// precision. Pure: no allocation, no locks, no statics; every method noexcept RB_NONBLOCKING. One instance per device
// timeline, owned by the thread that feeds it (the device's IOProc); its owner calls reset() while nothing feeds it.
#include <array>
#include <cstdint>
#include "rackbridge/nonblocking.h"

namespace rackbridge {

namespace timeline {
// τ, the loop's time constant: larger leaks less of each late period (A max 81/58/45/31 us at τ = 1/1.5/2/3 s on the
// real logs) but follows real rate changes more slowly (a 100 ppm step peaks at 36/55/73/105 us; τ = 3 s re-anchors).
inline constexpr double kTauSeconds = 2.0;
// C, the clamp: pairs of 50-85 us late periods occur in most runs, two in a row above 100 us never did (18,500 periods);
// it also keeps a 100 ppm rate step's peak (73 us) inside the clamp.
inline constexpr double kClampNanos = 100'000.0;
// M7 Task 12a: an outlier this far off the line counts in largeOutliers() too (Gate D: a run with late anchor periods
// large enough to test Decision 60 residual risk (1) at small buffers).
inline constexpr double kLargeOutlierNanos = 1'000'000.0;
// The step rule's run: one late anchor period lasts 8192 frames (171-186 ms on the Clarett; the analysis's 0.3 s left
// 61 % margin). 1 s also covers interfaces that re-anchor every 16384 or 32768 frames (372/743 ms at 44.1 kHz). Cost: a
// true host step without a sample break is followed after 1 s (in practice such steps come with a restart or a break).
inline constexpr double kStepSeconds = 1.0;
// Fast-down's one-shot window after a start, a step re-anchor or a sample-time break (v9.1: 1 s, so a start on a late
// period of up to 0.9 s beyond the clamp is corrected when it steps back, before ready); it never fired on the real logs.
inline constexpr double kFastDownSeconds = 1.0;
// The output is `ready` after this much audio since construction or reset() (= the fast-down window: a start inside a
// late anchor period of up to 0.9 s beyond the clamp is corrected by then) and once the start-up has handed over (Codex
// on 7c036f0 #2: a fast-down during the start-up restarts it, so ready then waits for the restarted start-up: at most
// the window's 1 s + 2 x kReadySeconds, plus a cycle). The tap publishes nothing before (Task 11 Step 3c).
inline constexpr double kReadySeconds = 1.0;
// Start-up slopes: at most this far from nominal (0.1 %: a device's clock, never a HAL step, which moves a slope by
// D / frames, 400 ppm and more for a 100 us step over 256 frames, mostly far more) ...
inline constexpr double kStartSlopeGate = 1e-3;
// ... at least this many before the start-up may end (fewer: the loop's own period) ...
inline constexpr int kMinStartSlopes = 8;
// ... and the newest this many kept (64-frame buffers give 750 a second) ...
inline constexpr int kMaxStartSlopes = 256;
// ... and the start-up hands over to the loop only once its slopes cover this many frames: two of the Clarett's HAL
// anchor periods (8192 frames, inside each of which every slope is that period's scalar), so its median never comes from
// one anchor period alone; it is also the most the slope ring holds at 64 frames (256 slopes).
inline constexpr int64_t kStartCoverFrames = 16384;
// Gate D rerun: the longest span between the line's previous Step and a Step that may take the period from their chord.
// A Step looping on a wrong period recurs after kStepSeconds of run plus the in-clamp ramp before it: 1.1-1.4 s for
// 300-1000 ppm, up to 2.5 s near the capture edge (160-300 ppm), at 64-4096 frames and 44.1/48 kHz (replica of this
// filter, 2026-11-11). 3 s covers them all; two true host steps of one sign this close together are not expected (true
// steps come with a restart or a break, which forget the previous Step).
inline constexpr double kChordSeconds = 3.0;
// Codex on 7c036f0 #1: the chord alone is no evidence (two close same-sign host steps make one: the second step over the
// span). It is adopted only when the slope of the current run's own raw stamps (from the run's first stamp to the Step's,
// more than kStepSeconds: five Clarett anchor periods) agrees with it within this: a wrong period ramps the residual
// linearly from the anchor, so both measure the device; a host step leaves the run flat after its jump, so the run's
// slope is the device's and the chord differs by the step over the span. 50 ppm: above the ES-8's stamp wander over a
// second (+-12 us: about 25 ppm between the two), and an adopted chord is then within 50 ppm of a slope measured inside
// the run, well inside the loop's capture range (about 140 ppm): no further Step follows. A late period at either end
// of the run moves its slope by D / 1 s (100 ppm and more beyond the clamp): refused, the next Step measures again.
inline constexpr double kChordAgreePpm = 50.0;
}  // namespace timeline

struct TimelineInput {
  int64_t sample{0};        // the cycle's output sample (inOutputTime.mSampleTime)
  uint64_t hostNanos{0};    // the host time it plays at (inOutputTime.mHostTime in nanoseconds)
  uint32_t frames{0};       // the cycle's frames
  double rate{0.0};         // the device's nominal rate
  double rateScalar{1.0};   // inOutputTime.mRateScalar: never used by the filter (v9.1); passed through on invalid input
};

struct TimelineOutput {
  uint64_t hostNanos{0};    // the filtered host time of the input's sample (nearest nanosecond)
  double rateScalar{1.0};   // the filtered period as a rate scalar, period × rate / 1e9 (nanosPerFrame's convention)
  bool ready{false};        // kReadySeconds of cycles since construction or reset() and the start-up ended (Codex on
                            // 7c036f0 #2: never on a provisional median); a mid-run re-anchor keeps it
  bool filtered{false};     // false: invalid input (rate not finite and positive, or 0 frames), passed through unchanged
};

class TimelineFilter {
public:
  // M7 Task 15c (S12-B): the rule that started the newest line (lastRestart()).
  enum class Restart : uint8_t { None = 0, Start, Rate, Break, FastDown, Step };
  // One call per cycle, in order, on the owner's thread. Invalid input leaves the state as it was and returns its own
  // hostNanos and rateScalar with filtered and ready false.
  TimelineOutput update(const TimelineInput& in) noexcept RB_NONBLOCKING;
  // M7 phase D fixes (Codex gate D1 #1): a cycle of `frames` without valid timestamps (the HAL synthesised them). The
  // device's samples are taken as continuous: the line advances by the frames on its own period, so the next valid
  // cycle is judged against it (clamped like any stamp; a sample that does not follow is a break, as ever) and a gap
  // alone never re-anchors. Nothing is learnt from it: no slope, no step run, no ready count; its frames do count in
  // the fast-down window (time since the window opened). Before the first cycle (or after reset()) it does nothing.
  // Phase D fixes B, C (Codex fixD #6, fixD2 #2): before ready, any window that closes without having been able to see
  // a clean stamp restarts the warm-up: a gap that closes a window (the start's or a break's) before ready resets the
  // filter (the next valid cycle starts afresh, ready false; the counters are kept). "Before ready" is the output's ready
  // (Codex on 1b9c24f #1): a start-up restarted by a fast-down is before ready however long the cycles have run.
  void gap(uint32_t frames) noexcept RB_NONBLOCKING;
  // The next cycle seeds afresh (as the first after construction) and ready goes false; the counters are kept.
  void reset() noexcept RB_NONBLOCKING;
  // Cumulative over the filter's life (reset() keeps them, like FrameLock's locks()/losses(): an owner compares two reads).
  uint32_t reanchors() const noexcept RB_NONBLOCKING { return reanchors_; }   // re-anchors after a first cycle, any rule
  uint32_t outliers() const noexcept RB_NONBLOCKING { return outliers_; }     // cycles whose |e| exceeded kClampNanos
  uint32_t largeOutliers() const noexcept RB_NONBLOCKING { return largeOutliers_; }   // of them, |e| above kLargeOutlierNanos
  // Phase D fixes D: the line's generation: it moves whenever the line restarts (every start, the first included, and every
  // re-anchor of any rule). A host time converted on one generation must not be mixed with one converted on another
  // (IoCore cuts the commands converted on the old line). Cumulative, like the counters.
  uint32_t lines() const noexcept RB_NONBLOCKING { return lines_; }
  // M7 Task 15c (S12-B): which rule started the newest line (it changes exactly when lines() moves): Start (the first
  // cycle, or the first after reset() or a warm-up restart), Rate (a new nominal rate), Break (a sample-time
  // discontinuity: the device's samples did not follow its line), FastDown (an early stamp in the fast-down window), Step
  // (a same-sign run past kStepSeconds); None before the first cycle. The io core classifies a cut by it: only Break is a
  // break of the destination itself. reset() keeps it (the next cycle's Start replaces it).
  Restart lastRestart() const noexcept RB_NONBLOCKING { return lastRestart_; }

private:
  void start(const TimelineInput& in) noexcept RB_NONBLOCKING;    // the first cycle, a new rate: seed at nominal
  void anchor(const TimelineInput& in) noexcept RB_NONBLOCKING;   // the line restarts at the raw stamp
  void takeSlope(const TimelineInput& in) noexcept RB_NONBLOCKING;
  double medianSlope() noexcept RB_NONBLOCKING;
  TimelineOutput output(double rate) const noexcept RB_NONBLOCKING;
  bool readyNow(double rate) const noexcept RB_NONBLOCKING;   // the output's ready (and the gap rule's "before ready")

  bool valid_{false};
  int64_t sample_{0};        // the previous cycle's sample ...
  uint64_t hostBase_{0};     // ... and its filtered host time: hostBase_ + frac_
  double frac_{0.0};         // [0, 1) ns
  double period_{0.0};       // nanoseconds per frame
  int64_t nextSample_{0};    // sample_ + its frames
  double rate_{0.0};         // the rate the filter started at
  int64_t runFrames_{0};     // the current same-sign out-of-clamp run: its frames, sign and the period before it
  int runSign_{0};
  double runPeriod_{0.0};
  int64_t runSample_{0};     // Codex on 7c036f0 #1: the run's first raw stamp (its slope corroborates a chord)
  uint64_t runHost_{0};
  int64_t fastFrames_{-1};   // frames since the fast-down window opened (a start, a step re-anchor, a break) up to the
                             // next cycle's start, gaps included; -1: closed
  int64_t readyFrames_{0};   // frames since construction or reset() (saturates at kReadySeconds)
  // Start-up (v9.1): the stamps' per-cycle slopes.
  bool starting_{false};
  int64_t startFrames_{0};          // frames since the start-up began (saturates)
  bool prevClean_{false};           // the previous cycle was within the clamp (or an anchor) on this line ...
  uint64_t prevHost_{0};            // ... its raw host time and frames
  int64_t prevFrames_{0};
  std::array<double, timeline::kMaxStartSlopes> slopes_{};   // a ring, the newest kMaxStartSlopes
  std::array<double, timeline::kMaxStartSlopes> scratch_{};  // medianSlope's working copy
  int slopeCount_{0};
  int slopeNext_{0};
  int64_t slopeFrames_{0};          // the frames the slopes taken since the start-up (re)began cover (saturates)
  // Gate D rerun: the previous Step's raw anchor stamp (or the fast-down's that corrected it) and its run's sign.
  bool chordBase_{false};
  int chordSign_{0};
  int64_t chordSample_{0};
  uint64_t chordHost_{0};
  uint32_t reanchors_{0};
  uint32_t outliers_{0};
  uint32_t largeOutliers_{0};
  uint32_t lines_{0};
  Restart lastRestart_{Restart::None};
};

const char* timelineRestartName(TimelineFilter::Restart r) noexcept;   // "none", "start", "rate", "break", "fast-down", "step"

}  // namespace rackbridge
