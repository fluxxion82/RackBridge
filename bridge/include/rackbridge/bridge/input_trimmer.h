#pragma once
// The input trim run (design §7): a reference ES-8 output, DMM-trimmed and patched into the input, is sent known
// volts; the input's raw samples are read back, a line V = gain x sample + offset fitted and checked. A state machine
// the worker advances one step per tick (CalibrationWorker, WorkerTask), over three abstract edges so the tests drive
// it with fakes: LevelSink (main pushes the reference level: a trimmed SetCv, not raw, on the claimed output),
// InputStatsSource (the io core's per-cycle raw statistics of the armed input) and Clock (calibrator.h's).
//
// Threads: tick() on the worker only; start() on main; cancel(), progress() and outcome() on any thread (progress
// and outcome under one small mutex, cancel an atomic). Not real-time: sleeps while it waits for records. Like the
// calibrator's worker, it never takes the bridge mutex, never touches the registry or a ring other than the stats
// ring it consumes.
//
// One step per tick, in order kTrimFitVolts (-4, -2, 0, +2, +4 V) then kTrimCheckVolts (-3, +3 V), each scaled by
// trimLevelScale(input's volts, reference's volts) (M7 Task 17a, Decision 56: 1 for two Expert Sleepers ports):
//  - sink.set(volts); everything the source holds when it returns was recorded before the push and is skipped;
//  - settle: max(kMinSettleSeconds, kSettleLatencies x (output + input latency)) of frames skipped, the latencies read
//    at every step (M3's rule);
//  - windows of kWindowSeconds (whole cycles): a window with a cycle that did not deliver the input refuses InputLost;
//    one with a raw sample at or beyond kTrimClipFraction refuses Clipping; two consecutive windows whose means agree
//    within kStableVolts (in raw terms: kStableVolts / the input's voltsFs) and whose ripple (max - min) stays within
//    kMaxRippleVolts (likewise) give the step their mean; kMaxWindows windows without such a pair refuse Unstable.
// After the fit steps: fitInputTrim() bounded by the input's voltsFs, refused NoSignal when it refuses. After each check: its residual; beyond
// kTrimMaxResidualVolts it refuses CheckFailed, naming that check's volts. Then Result.
// Ends early: cancel (Cancelled), the source lost or no record for kStallSeconds (InputLost), a refused level
// (SinkFailed). lost() is also checked before every level and before a stable mean or the result is accepted, so a
// restart while records still arrive never yields a step or a result (batch B, rev7). After the end tick() returns
// false and makes no sink call.
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/bridge/calibration_worker.h"
#include "rackbridge/bridge/calibrator.h"   // LevelSink, Clock
#include "rackbridge/bridge/io_core.h"      // InputCycleStats
#include "rackbridge/input_trim.h"

namespace rackbridge::bridge {

class Bridge;

// The armed input's per-cycle raw statistics, as the trimmer reads them.
class InputStatsSource {
public:
  virtual ~InputStatsSource() = default;
  virtual double sampleRate() const = 0;      // the device's; 0 while stopped
  virtual double latencySeconds() const = 0;  // input side: a voltage at the jack to the cycle that delivers it
  virtual size_t pop(InputCycleStats* out, size_t max) = 0;   // this run's records, in order
  virtual uint32_t overruns() const = 0;      // records dropped so far (the ring was full); never decreases within one
                                              // generation (the io core resets it at a device start, when lost() reads true)
  virtual bool lost() const = 0;              // the device stopped or restarted since the run began
};

// The bridge's stream (Bridge::armTrimStats): main constructs it, which arms the input, and destroys it after the
// worker stopped, which disarms only while its arm is still the current one (Bridge::disarmTrimStats: a newer source's
// arm stays). pop() drops records of another arm or of another generation (an arm survives a restart) unread. Rate
// and latency as main read them at construction; lost() compares the generation (lock-free) with the one at
// construction.
class BridgeStatsSource final : public InputStatsSource {
public:
  BridgeStatsSource(Bridge& bridge, int input);
  ~BridgeStatsSource() override;
  BridgeStatsSource(const BridgeStatsSource&) = delete;
  BridgeStatsSource& operator=(const BridgeStatsSource&) = delete;
  double sampleRate() const override { return rate_; }
  double latencySeconds() const override { return latency_; }
  size_t pop(InputCycleStats* out, size_t max) override;
  uint32_t overruns() const override;
  bool lost() const override;
private:
  Bridge& bridge_;
  uint32_t arm_{0};
  uint32_t generation_{0};
  double rate_{0.0}, latency_{0.0};
};

enum class TrimPhase : uint8_t { Idle, Measuring, Result, Refused };
const char* trimPhaseName(TrimPhase p);   // "idle", "measuring", "result", "refused"

struct TrimProgress {
  TrimPhase phase{TrimPhase::Idle};
  int step{0};                  // 1-based; 7 steps: five fit levels, two checks
  int of{int(kTrimFitVolts.size() + kTrimCheckVolts.size())};
  double volts{0.0};            // the level being measured
  double lastMean{0.0};         // the last stable mean (raw sample)
  TrimRefusal refusal{TrimRefusal::None};
  double refusedAtVolts{0.0};   // the step that refused (Clipping, Unstable, CheckFailed, InputLost)
  double residualMv{0.0};       // CheckFailed: the failed check's residual
};

struct TrimOutcome {
  int input{1};
  InputTrimFit fit;
  std::array<TrimPoint, kTrimFitVolts.size()> points{};
  std::array<double, kTrimCheckVolts.size()> checkMv{};   // the residuals at -3 V and +3 V, millivolts
};

class InputTrimmer final : public WorkerTask {
public:
  static constexpr double kMinSettleSeconds = 0.15, kSettleLatencies = 3.0;   // M3's settle
  static constexpr double kWindowSeconds = 0.1;
  static constexpr int kMaxWindows = 8;
  static constexpr double kStableVolts = 0.0005;     // two windows' means within 0.5 mV
  static constexpr double kMaxRippleVolts = 0.02;    // a window's max - min within 20 mV
  static constexpr double kStallSeconds = 1.0;
  static constexpr double kPollSeconds = 0.005;

  // M7 Task 17a: inputVolts, referenceVolts: the two ports' volts at full scale (StudioTable; 10 on Expert Sleepers ports).
  InputTrimmer(LevelSink& sink, InputStatsSource& source, Clock& clock, int input, double inputVolts = kUntrimmedGain,
               double referenceVolts = kUntrimmedGain);
  // Main: begin with the next tick. Refused (false, error) unless Idle, or for an input outside 1..4.
  bool start(std::string& error);
  void cancel() override { cancelled_.store(true, std::memory_order_release); }
  bool cancelled() const { return cancelled_.load(std::memory_order_acquire); }
  bool tick() override;   // worker: one step; false once over (Result, Refused, cancelled) or before start()
  TrimProgress progress() const;
  std::optional<TrimOutcome> outcome() const;   // at Result only

private:
  struct Mean { bool ok{false}; double sample{0.0}; };
  bool next(InputCycleStats& rec);   // the next record, waiting; false: ended (refused or cancelled)
  Mean measure(double volts);        // settle and average one step; !ok: ended
  void refuse(TrimRefusal r, double atVolts, double residualMv = 0.0);
  void publish(int step, double volts, double lastMean);

  LevelSink& sink_;
  InputStatsSource& source_;
  Clock& clock_;
  const int input_;
  const double inputVolts_;    // the input's volts at full scale: the stability and ripple thresholds, the fit's bound
  const double levelScale_;    // trimLevelScale(input, reference): the levels sent and recorded
  std::atomic<bool> cancelled_{false};
  std::atomic<bool> started_{false};
  mutable std::mutex mutex_;   // progress_, outcome_
  TrimProgress progress_;
  std::optional<TrimOutcome> outcome_;
  // Worker only.
  bool over_{false};
  size_t step_{0};
  uint64_t frames_{0};                // frames of this run's records popped so far
  double lastRecordAt_{0.0};
  std::vector<InputCycleStats> pending_;
  size_t pendingAt_{0};
  TrimOutcome work_;
};

}  // namespace rackbridge::bridge
