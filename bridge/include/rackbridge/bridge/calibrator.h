#pragma once
// The calibration run (design §4.2): a state machine the worker advances one unit at a time, over three abstract
// edges so the tests drive it with fakes: LevelSink (main pushes the pitch level), SampleSource (the capture ring)
// and Clock.
//
// Threads: tick() on the worker only (CalibrationWorker's serial queue, or the test's own thread); start() on main;
// cancel(), cancelled(), progress() and outcome() on any thread. The worker's own state is touched by tick() alone;
// what main reads (progress, outcome, the request) sits under one small mutex; cancel is an atomic the worker polls
// before every sink call and while it waits for samples. Not real-time: allocates, sleeps; never on io or render.
//
// The sample stream: the first tick discards what the ring holds from before the capture's origin() (a previous
// input's backlog), then every sample popped, measured or skipped, goes through one DcBlocker in order (design
// §3.1's high-pass, its state kept across the run's windows); the first window scored follows at least
// DcBlocker::kPreRollSeconds of filtered samples, and so does a window taken again after an overrun. The source's
// rate must be one PitchMeasure supports (44.1..96 kHz), else the run aborts UnsupportedRate at once.
//
// One unit per tick():
//  - Listen (phase Listen until start()): 0.25 s of new samples, the last 0.2 s measured; level, peak, hz, clarity
//    and silent | steady | unsteady | clipping published (clipping only for a measured tone: a clipped window that
//    is not steady reads unsteady). A pending start() moves to Scout after the window.
//  - A step (Scout and Fine): sink.set(volts); the ring position after it returned is the settle origin; skip
//    max(150 ms, 3 x (output + input latency), latency + the 100 ms pre-roll) of samples (the latencies are read at
//    every step: a buffer-size change applies from the next one); without a prediction (the first scout step), a
//    200 ms probe window gives the coarse frequency; windows of PitchMeasure::windowFor(the prediction or the
//    probe): two agreeing within 1 cent give their mean, else a third, and the closest agreeing pair; no pair
//    agrees -> two of three silent: Silent, two of three unsteady or too short: Unsteady, else Unstable. A window
//    during which the source counted an overrun is discarded, the pre-roll skipped, and the window taken again.
//  - Scout: 1 V steps from lo to hi (hi itself last when the grid misses it; the range spans at least 2 V, so at
//    least three steps), each predicted from the nearest steady step at one octave per volt. Unstable steps are
//    measured once more after the last one. The longest run of steady steps whose neighbours rise 0.7..1.4 octaves
//    per volt is the tracking region; the fine range is trimmed to it. Fewer than 3 steady steps: abort NoSignal
//    (silent steps were the majority) or Unsteady; no run of two: NotTracking.
//  - Fine: 1/12 V steps ascending over the region; a reference at the reference voltage (0 V inside the region,
//    else its midpoint) before the first step, after every 24 steps and at the end (after the retries). Octave
//    check: the prediction is the last accepted point times 2^(dV x running oct/V); more than 3 semitones away ->
//    measured once more, then a failed step (OctaveJump). Unstable steps are retried once after the last step,
//    then failed (Unstable). References bound the drift through the run's end: each is measured up to twice; the
//    first must land within 3 semitones of the scout's prediction (its reading at the reference voltage, or log2 f
//    interpolated between the two scout steps around it); a later one more than 50 cents from the first aborts
//    (Drifting). A reference that fails twice (silent, unsteady, or the first off its prediction) aborts
//    DriftReference (design §13): without it there is no baseline, or the drift after the last good one is unbounded.
//  - Result: CalibrationBuilder over the accepted points, references and failed steps; warnings drift (over 10
//    cents), clipping (a window clipped), fewNotes (under 24 notes), overruns (any in the sweep). Fewer than two
//    points: abort TooFewNotes.
// Abort at any check: cancel (Cancelled), the source lost, silent for 1 s, or at a rate other than the stream's
// (InputLost: a stopped capture reports rate 0), more than 10 overruns since the sweep began (Overruns), a refused
// level (SinkFailed), a rate outside 44.1..96 kHz (UnsupportedRate). Cycles dropped while sink.set() waited on main
// count toward neither the abort nor the warning: they held samples from before the push, which the settle skips.
// After an abort, and after cancel(), tick() makes no sink call and returns false.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "rackbridge/bridge/calibration_worker.h"   // WorkerTask (M4)
#include "rackbridge/calibration_builder.h"
#include "rackbridge/pitch_measure.h"

namespace rackbridge::bridge {

class InputCapture;

class LevelSink {
public:
  virtual ~LevelSink() = default;
  // Worker. Puts `volts` on the voice's pitch port; returns true once main has pushed the level onto the control
  // ring (so the settle count starts no earlier than the push), false when it cannot (the port or the lease is
  // gone). Must return false within a few milliseconds once `cancelled` reads true, whatever main is doing: the
  // worker's stop waits for it.
  virtual bool set(double volts, const std::atomic<bool>& cancelled) = 0;
  // Seconds from the push to the voltage at the jack (the next io cycle, then the device's buffer, safety offset
  // and latency).
  virtual double latencySeconds() const = 0;
};

class SampleSource {
public:
  virtual ~SampleSource() = default;
  virtual double sampleRate() const = 0;
  virtual double latencySeconds() const = 0;       // input side
  virtual uint64_t written() const = 0;            // samples made available so far, monotonic
  virtual uint64_t read() const = 0;               // samples popped so far, by any consumer, monotonic
  // The first sample of the current capture (InputCapture::start records written() before the proc starts): what
  // the ring holds before it is a previous input's and is discarded unread.
  virtual uint64_t origin() const = 0;
  virtual size_t pop(float* out, size_t max) = 0;  // the worker's read, in order: sample number read() first
  virtual uint32_t overruns() const = 0;           // dropped cycles so far, monotonic
  virtual bool lost() const = 0;                   // the input went away or changed rate
};

class Clock {
public:
  virtual ~Clock() = default;
  virtual double now() const = 0;   // seconds, monotonic
  virtual void sleepFor(double seconds) = 0;
};

class SteadyClock final : public Clock {
public:
  double now() const override;
  void sleepFor(double seconds) override;
};

// The SampleSource over the bridge's InputCapture (Bridge::inputCapture()).
class CaptureSource final : public SampleSource {
public:
  explicit CaptureSource(InputCapture& capture) : capture_(capture) {}
  double sampleRate() const override;
  double latencySeconds() const override;
  uint64_t written() const override;
  uint64_t read() const override;
  uint64_t origin() const override;
  size_t pop(float* out, size_t max) override;
  uint32_t overruns() const override;
  bool lost() const override;   // not Running
private:
  InputCapture& capture_;
};

enum class CalPhase : uint8_t { Idle, Listen, Scout, Fine, Result, Aborted };
const char* calPhaseName(CalPhase p);   // "idle", "listen", "scout", "fine", "result", "aborted" (snapshot schema 3)
enum class AbortReason : uint8_t {
  None, Cancelled, NoSignal, Unsteady, NotTracking, Drifting, Overruns, InputLost, SinkFailed, TooFewNotes, UnsupportedRate,
  DriftReference
};
// "", "cancelled", "noSignal", "unsteady", "notTracking", "drifting", "overruns", "inputLost", "sinkFailed",
// "tooFewNotes", "unsupportedRate", "driftReference"
const char* abortReasonName(AbortReason r);
enum class ListenState : uint8_t { Silent, Steady, Unsteady, Clipping };
const char* listenStateName(ListenState s);   // "silent", "steady", "unsteady", "clipping"
// Result warnings, a bit mask.
enum CalWarning : uint8_t { kWarnDrift = 1, kWarnClipping = 2, kWarnFewNotes = 4, kWarnOverruns = 8 };
std::vector<std::string> warningNames(uint8_t mask);   // "drift", "clipping", "fewNotes", "overruns", in that order

struct CalibrationRequest {
  double a4{kDefaultA4};
  double lo{-4.0};
  double hi{7.5};
  double portVolts{10.0};   // M7 Task 17a (Decision 56): the pitch port's volts at full scale (RackBridge.mm sets it)
};
// a4 within 415..466 Hz; lo and hi finite, clamped to ±min(9 V, 90 % of portVolts) (9 V on a 10 V port, as before), at
// least 2 V apart after the clamp (three scout steps, the fewest a run can track from); portVolts finite and at least
// 1 V (kMinGenericVolts). False with a reason. The levels and the table stay nominal (sent and measured through the
// port's gain, the table holds on its port).
bool normaliseRequest(CalibrationRequest& r, std::string& error);

struct CalibrationProgress {
  CalPhase phase{CalPhase::Idle};
  // Listen: the last 200 ms window.
  double level{0.0};        // rms, fraction of full scale
  double peak{0.0};
  double hz{0.0};           // 0 unless steady or clipping
  double clarity{0.0};
  ListenState listen{ListenState::Silent};
  // Scout and Fine.
  int step{0};              // 1-based, within the phase
  int of{0};                // the phase's steps (references not counted)
  double volts{0.0};        // the level being measured
  double sweepHz{0.0};      // the last accepted measurement
  std::vector<std::pair<double, double>> points;   // fine points so far: (volts, cents against Linear 1 V/oct at a4)
  double driftCents{0.0};   // the last reference against the first
  bool clippingSeen{false};
  uint32_t overruns{0};     // since the sweep began
  AbortReason abort{AbortReason::None};
};

struct CalibrationOutcome {
  CalibrationRequest request;
  CalibrationResult result;   // the builder's; seconds are relative to startedAt
  uint8_t warnings{0};        // CalWarning bits
  double startedAt{0.0};      // the clock's time when the sweep began
  double scoutLo{0.0}, scoutHi{0.0};   // the tracking region the scout found
};

class Calibrator final : public WorkerTask {
public:
  static constexpr double kListenWindowSeconds = 0.2, kListenPeriodSeconds = 0.25;
  static constexpr double kMinSettleSeconds = 0.15, kSettleLatencies = 3.0;
  static constexpr double kMinSpanVolts = 2.0;     // normaliseRequest: three scout steps at least
  static constexpr double kAgreeCents = 1.0;
  static constexpr double kScoutStepVolts = 1.0, kFineStepVolts = 1.0 / 12.0;
  static constexpr double kMinTracking = 0.7, kMaxTracking = 1.4;   // octaves per volt
  static constexpr int kMinSteadyScoutSteps = 3;
  static constexpr int kReferenceEvery = 24;
  static constexpr double kOctaveCheckCents = 300.0;
  static constexpr double kDriftWarnCents = 10.0, kDriftAbortCents = 50.0;
  static constexpr uint32_t kMaxOverruns = 10;
  static constexpr int kFewNotes = 24;
  static constexpr double kMaxVolts = 9.0;
  static constexpr double kStallSeconds = 1.0;     // no new sample for this long: InputLost
  static constexpr double kPollSeconds = 0.005;    // the wait for samples

  Calibrator(LevelSink& sink, SampleSource& source, Clock& clock);
  // Main: begin the sweep after the current listen window. Refused (false, error) unless Idle or Listen, or when the
  // request does not normalise.
  bool start(const CalibrationRequest& request, std::string& error);
  void cancel() override { cancelled_.store(true, std::memory_order_release); }
  bool cancelled() const { return cancelled_.load(std::memory_order_acquire); }
  // Worker: one unit of work. False once the run is over (Result or Aborted, cancel included); then a no-op.
  bool tick() override;
  CalibrationProgress progress() const;
  std::optional<CalibrationOutcome> outcome() const;   // at Result only

private:
  struct Step {
    bool ok{false};
    double hz{0.0};
    AbsentReason reason{AbsentReason::Unstable};
    double seconds{0.0};
  };
  struct Point {
    double volts{0.0};
    double hz{0.0};
  };
  bool checkAbort();                       // cancel, lost, overruns: aborts and returns true
  void abort(AbortReason r);
  bool waitForSamples();                   // one poll: false when the run aborted (cancel, lost, stalled)
  bool discardTo(uint64_t index);          // drop samples unfiltered until source_.read() == index (the origin)
  bool skipTo(uint64_t index);             // filter and drop samples until source_.read() == index
  bool preRoll();                          // skip the filter's pre-roll
  bool readWindow(size_t n);               // the next n samples, filtered, into window_; their raw peak in windowPeak_
  Step measureAt(double volts, double expectedHz);
  void listenTick();
  void beginSweep();
  void scoutTick();
  double scoutPrediction(size_t i) const;   // the nearest steady scout step, one octave per volt; 0: none
  void beginFine();
  void fineTick();
  bool referenceTick();                    // false: aborted
  bool fineStep(double volts, bool retry);  // false: aborted
  void acceptFine(double volts, const Step& s);
  double predict(double volts) const;      // from the nearest accepted point below (or the region's start)
  void finish();
  void publishStep(int step, int of, double volts);

  LevelSink& sink_;
  SampleSource& source_;
  Clock& clock_;
  std::atomic<bool> cancelled_{false};
  std::atomic<bool> startRequested_{false};

  mutable std::mutex mutex_;   // progress_, outcome_, request_
  CalibrationProgress progress_;
  std::optional<CalibrationOutcome> outcome_;
  CalibrationRequest request_;

  // Worker only.
  PitchMeasure measure_;
  DcBlocker dc_;
  std::vector<float> window_, scratch_;
  double windowPeak_{0.0};
  double lastSampleAt_{0.0};
  uint32_t overrunBase_{0};
  bool clipped_{false};
  bool over_{false};
  CalPhase phase_{CalPhase::Idle};
  CalibrationRequest run_;
  double startedAt_{0.0};
  std::vector<double> scoutVolts_;
  std::vector<Step> scout_;
  size_t scoutRetry_{0};                   // the next scout step to look at for a retry, once the pass is done
  double regionLo_{0.0}, regionHi_{0.0}, slope_{1.0};
  std::vector<double> fineVolts_;
  size_t fineIndex_{0};
  bool referenceDue_{true};
  double referenceVolts_{0.0};
  double referencePrediction_{0.0};        // the first reference's: the scout's hz at referenceVolts_ (interpolated)
  std::vector<ReferencePoint> references_;
  std::vector<CalibrationPoint> accepted_;
  std::vector<FailedStep> failed_;
  std::vector<double> unstable_;
  size_t retryIndex_{0};
  bool finalReferenceDone_{false};
  Point scoutBase_;                        // the scout's measurement at the region's first step
};

}  // namespace rackbridge::bridge
