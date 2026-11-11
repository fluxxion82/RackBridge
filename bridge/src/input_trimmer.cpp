#include "rackbridge/bridge/input_trimmer.h"
#include <algorithm>
#include <cmath>
#include "rackbridge/bridge/bridge.h"

namespace rackbridge::bridge {

const char* trimPhaseName(TrimPhase p) {
  switch (p) {
    case TrimPhase::Idle: return "idle";
    case TrimPhase::Measuring: return "measuring";
    case TrimPhase::Result: return "result";
    case TrimPhase::Refused: return "refused";
  }
  return "idle";
}

BridgeStatsSource::BridgeStatsSource(Bridge& bridge, int input) : bridge_(bridge) {
  generation_ = bridge.generation();
  rate_ = bridge.status().sampleRate;
  latency_ = bridge.inputLatencySeconds();
  arm_ = bridge.armTrimStats(input);
}

BridgeStatsSource::~BridgeStatsSource() { bridge_.disarmTrimStats(arm_); }   // a newer arm is not ours to end

size_t BridgeStatsSource::pop(InputCycleStats* out, size_t max) {
  size_t n = 0;
  InputCycleStats r;
  // Another arm's record (an earlier run's backlog) and another generation's (the arm survives a restart: cycles of
  // the restarted device, or of a rewind's closed epoch, carry the same arm) are dropped unread.
  while (n < max && bridge_.trimStats().pop(r))
    if (r.arm == arm_ && r.generation == generation_ && generation_ != 0) out[n++] = r;
  return n;
}

uint32_t BridgeStatsSource::overruns() const { return bridge_.trimStatsOverruns(); }

bool BridgeStatsSource::lost() const { return generation_ == 0 || bridge_.generation() != generation_; }

InputTrimmer::InputTrimmer(LevelSink& sink, InputStatsSource& source, Clock& clock, int input, double inputVolts,
                           double referenceVolts)
    : sink_(sink), source_(source), clock_(clock), input_(input), inputVolts_(inputVolts),
      levelScale_(trimLevelScale(inputVolts, referenceVolts)) {
  work_.input = input;
  pending_.reserve(64);
}

bool InputTrimmer::start(std::string& error) {
  if (input_ < 1 || input_ > 4) { error = "input must be 1..4"; return false; }
  std::lock_guard<std::mutex> l(mutex_);
  if (progress_.phase != TrimPhase::Idle) { error = "already started"; return false; }
  progress_.phase = TrimPhase::Measuring;
  started_.store(true, std::memory_order_release);
  return true;
}

TrimProgress InputTrimmer::progress() const {
  std::lock_guard<std::mutex> l(mutex_);
  return progress_;
}

std::optional<TrimOutcome> InputTrimmer::outcome() const {
  std::lock_guard<std::mutex> l(mutex_);
  return outcome_;
}

void InputTrimmer::refuse(TrimRefusal r, double atVolts, double residualMv) {
  over_ = true;
  std::lock_guard<std::mutex> l(mutex_);
  progress_.phase = TrimPhase::Refused;
  progress_.refusal = r;
  progress_.refusedAtVolts = atVolts;
  progress_.residualMv = residualMv;
}

void InputTrimmer::publish(int step, double volts, double lastMean) {
  std::lock_guard<std::mutex> l(mutex_);
  progress_.step = step;
  progress_.volts = volts;
  progress_.lastMean = lastMean;
}

bool InputTrimmer::next(InputCycleStats& rec) {
  const double volts = progress().volts;
  for (;;) {
    if (cancelled()) { refuse(TrimRefusal::Cancelled, volts); return false; }
    if (pendingAt_ < pending_.size()) {
      rec = pending_[pendingAt_++];
      frames_ += rec.raw.frames;
      return true;
    }
    pending_.resize(64);
    const size_t n = source_.pop(pending_.data(), pending_.size());
    pending_.resize(n);
    pendingAt_ = 0;
    if (n > 0) { lastRecordAt_ = clock_.now(); continue; }
    if (source_.lost() || clock_.now() - lastRecordAt_ > kStallSeconds) { refuse(TrimRefusal::InputLost, volts); return false; }
    clock_.sleepFor(kPollSeconds);
  }
}

InputTrimmer::Mean InputTrimmer::measure(double volts) {
  if (source_.lost()) { refuse(TrimRefusal::InputLost, volts); return {}; }   // no level for a device that restarted
  if (!sink_.set(volts, cancelled_)) {
    refuse(cancelled() ? TrimRefusal::Cancelled : TrimRefusal::SinkFailed, volts);
    return {};
  }
  // What the source holds now was recorded before the push: skipped unread.
  for (; pendingAt_ < pending_.size(); ++pendingAt_) frames_ += pending_[pendingAt_].raw.frames;
  for (;;) {
    pending_.resize(64);
    const size_t n = source_.pop(pending_.data(), pending_.size());
    for (size_t i = 0; i < n; ++i) frames_ += pending_[i].raw.frames;
    if (n == 0) break;
    lastRecordAt_ = clock_.now();
  }
  pending_.clear();
  pendingAt_ = 0;
  const double rate = source_.sampleRate();
  if (!(rate > 0.0) || source_.lost()) { refuse(TrimRefusal::InputLost, volts); return {}; }
  const double latency = sink_.latencySeconds() + source_.latencySeconds();
  const double settle = std::max(kMinSettleSeconds, kSettleLatencies * latency);
  const uint64_t until = frames_ + uint64_t(std::ceil(settle * rate));
  InputCycleStats rec;
  while (frames_ < until) {
    if (!next(rec)) return {};
    if (!rec.delivered) { refuse(TrimRefusal::InputLost, volts); return {}; }
  }
  const uint32_t window = uint32_t(std::ceil(kWindowSeconds * rate));
  bool havePrev = false, prevQuiet = false;
  double prevMean = 0.0;
  for (int w = 0; w < kMaxWindows; ++w) {
    const uint32_t overrunsBefore = source_.overruns();
    SampleStats s;
    while (s.frames < window) {
      if (!next(rec)) return {};
      if (!rec.delivered) { refuse(TrimRefusal::InputLost, volts); return {}; }
      s.add(rec.raw);
    }
    if (s.clipped > 0) { refuse(TrimRefusal::Clipping, volts); return {}; }
    if (source_.overruns() != overrunsBefore) { havePrev = false; continue; }   // a gap in the window: take it again
    const double mean = s.mean();
    const bool quiet = double(s.max - s.min) * inputVolts_ <= kMaxRippleVolts;   // raw: kMaxRippleVolts / voltsFs
    if (havePrev && prevQuiet && quiet && std::fabs(mean - prevMean) * inputVolts_ <= kStableVolts) {
      // Records can still arrive after the source was lost (a restart mid-window): such a mean is not accepted.
      if (source_.lost()) { refuse(TrimRefusal::InputLost, volts); return {}; }
      return Mean{true, 0.5 * (mean + prevMean)};
    }
    havePrev = true;
    prevQuiet = quiet;
    prevMean = mean;
  }
  refuse(TrimRefusal::Unstable, volts);
  return {};
}

bool InputTrimmer::tick() {
  if (over_ || !started_.load(std::memory_order_acquire)) return false;
  if (cancelled()) { refuse(TrimRefusal::Cancelled, progress().volts); return false; }
  constexpr size_t nFit = kTrimFitVolts.size(), nCheck = kTrimCheckVolts.size();
  if (step_ == 0) lastRecordAt_ = clock_.now();
  const double volts = levelScale_ * (step_ < nFit ? kTrimFitVolts[step_] : kTrimCheckVolts[step_ - nFit]);
  publish(int(step_) + 1, volts, progress().lastMean);
  const Mean m = measure(volts);
  if (!m.ok) return false;
  if (step_ < nFit) {
    work_.points[step_] = TrimPoint{volts, m.sample};
    if (step_ + 1 == nFit && !fitInputTrim(work_.points.data(), nFit, work_.fit, inputVolts_)) {
      refuse(TrimRefusal::NoSignal, volts);
      return false;
    }
  } else {
    const double residual = trimResidual(work_.fit, TrimPoint{volts, m.sample});
    work_.checkMv[step_ - nFit] = residual * 1000.0;
    if (std::fabs(residual) > kTrimMaxResidualVolts) {
      refuse(TrimRefusal::CheckFailed, volts, residual * 1000.0);
      return false;
    }
  }
  publish(int(step_) + 1, volts, m.sample);
  if (++step_ < nFit + nCheck) return true;
  if (source_.lost()) { refuse(TrimRefusal::InputLost, volts); return false; }   // the result's last chance to see it
  over_ = true;
  std::lock_guard<std::mutex> l(mutex_);
  outcome_ = work_;
  progress_.phase = TrimPhase::Result;
  return false;
}

}  // namespace rackbridge::bridge
