#include "rackbridge/bridge/calibrator.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
#include "rackbridge/bridge/input_capture.h"

namespace rackbridge::bridge {

namespace {
double cents(double a, double b) { return 1200.0 * std::log2(a / b); }
// Linear 1 V/oct at a4: note 60 (C3 in Live) at 0 V.
double linearHz(double volts, double a4) { return noteHz(kLinearZeroNote + 12.0 * volts, a4); }
}  // namespace

double SteadyClock::now() const {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void SteadyClock::sleepFor(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }

double CaptureSource::sampleRate() const { return capture_.sampleRate(); }
double CaptureSource::latencySeconds() const { return capture_.latencySeconds(); }
uint64_t CaptureSource::written() const { return capture_.core().written(); }
uint64_t CaptureSource::read() const { return capture_.core().read(); }
uint64_t CaptureSource::origin() const { return capture_.origin(); }
size_t CaptureSource::pop(float* out, size_t max) { return capture_.core().pop(out, max); }
uint32_t CaptureSource::overruns() const { return capture_.core().overruns(); }
bool CaptureSource::lost() const { return capture_.state() != InputCapture::State::Running; }

const char* calPhaseName(CalPhase p) {
  switch (p) {
    case CalPhase::Idle: return "idle";
    case CalPhase::Listen: return "listen";
    case CalPhase::Scout: return "scout";
    case CalPhase::Fine: return "fine";
    case CalPhase::Result: return "result";
    case CalPhase::Aborted: return "aborted";
  }
  return "idle";
}

const char* abortReasonName(AbortReason r) {
  switch (r) {
    case AbortReason::None: return "";
    case AbortReason::Cancelled: return "cancelled";
    case AbortReason::NoSignal: return "noSignal";
    case AbortReason::Unsteady: return "unsteady";
    case AbortReason::NotTracking: return "notTracking";
    case AbortReason::Drifting: return "drifting";
    case AbortReason::Overruns: return "overruns";
    case AbortReason::InputLost: return "inputLost";
    case AbortReason::SinkFailed: return "sinkFailed";
    case AbortReason::TooFewNotes: return "tooFewNotes";
    case AbortReason::UnsupportedRate: return "unsupportedRate";
    case AbortReason::DriftReference: return "driftReference";
  }
  return "";
}

const char* listenStateName(ListenState s) {
  switch (s) {
    case ListenState::Silent: return "silent";
    case ListenState::Steady: return "steady";
    case ListenState::Unsteady: return "unsteady";
    case ListenState::Clipping: return "clipping";
  }
  return "silent";
}

std::vector<std::string> warningNames(uint8_t mask) {
  std::vector<std::string> out;
  if (mask & kWarnDrift) out.emplace_back("drift");
  if (mask & kWarnClipping) out.emplace_back("clipping");
  if (mask & kWarnFewNotes) out.emplace_back("fewNotes");
  if (mask & kWarnOverruns) out.emplace_back("overruns");
  return out;
}

bool normaliseRequest(CalibrationRequest& r, std::string& error) {
  if (!std::isfinite(r.a4) || r.a4 < kMinA4 || r.a4 > kMaxA4) { error = "A4 must be within 415..466 Hz"; return false; }
  if (!std::isfinite(r.lo) || !std::isfinite(r.hi)) { error = "the range must be finite"; return false; }
  // 1 V: kMinGenericVolts, the least volts at full scale a port may have (module_catalogue.h).
  if (!std::isfinite(r.portVolts) || r.portVolts < 1.0) {
    error = "the output's volts at full scale are not known";
    return false;
  }
  // Decision 56: a sweep stays within 90 % of the port's full scale (9 V on a 10 V port, as before).
  const double top = std::min(Calibrator::kMaxVolts, 0.9 * r.portVolts);
  if (2.0 * top < Calibrator::kMinSpanVolts) { error = "this output's range is too small to calibrate"; return false; }
  r.lo = std::clamp(r.lo, -top, top);
  r.hi = std::clamp(r.hi, -top, top);
  if (r.hi - r.lo < Calibrator::kMinSpanVolts) { error = "the range must span at least 2 V"; return false; }
  return true;
}

Calibrator::Calibrator(LevelSink& sink, SampleSource& source, Clock& clock)
    : sink_(sink), source_(source), clock_(clock), window_(PitchMeasure::kMaxSamples), scratch_(4096) {}

bool Calibrator::start(const CalibrationRequest& request, std::string& error) {
  CalibrationRequest r = request;
  if (!normaliseRequest(r, error)) return false;
  std::lock_guard<std::mutex> g(mutex_);
  if ((progress_.phase != CalPhase::Idle && progress_.phase != CalPhase::Listen) || startRequested_.load()) {
    error = "not listening";
    return false;
  }
  request_ = r;
  startRequested_.store(true, std::memory_order_release);
  return true;
}

CalibrationProgress Calibrator::progress() const {
  std::lock_guard<std::mutex> g(mutex_);
  return progress_;
}

std::optional<CalibrationOutcome> Calibrator::outcome() const {
  std::lock_guard<std::mutex> g(mutex_);
  return outcome_;
}

void Calibrator::abort(AbortReason r) {
  over_ = true;
  phase_ = CalPhase::Aborted;
  std::lock_guard<std::mutex> g(mutex_);
  progress_.phase = CalPhase::Aborted;
  progress_.abort = r;
}

bool Calibrator::checkAbort() {
  if (over_) return true;
  if (cancelled()) { abort(AbortReason::Cancelled); return true; }
  if (source_.lost()) { abort(AbortReason::InputLost); return true; }
  // The stream's rate is fixed once its filter starts (dc_): a capture that stopped (it stores rate 0 before its
  // state) or restarted at another rate is a lost input, never a window of the wrong length.
  if (dc_.rate() > 0.0 && source_.sampleRate() != dc_.rate()) { abort(AbortReason::InputLost); return true; }
  if ((phase_ == CalPhase::Scout || phase_ == CalPhase::Fine) && source_.overruns() - overrunBase_ > kMaxOverruns) {
    {
      std::lock_guard<std::mutex> g(mutex_);
      progress_.overruns = source_.overruns() - overrunBase_;
    }
    abort(AbortReason::Overruns);
    return true;
  }
  return false;
}

bool Calibrator::waitForSamples() {
  if (checkAbort()) return false;
  if (clock_.now() - lastSampleAt_ > kStallSeconds) { abort(AbortReason::InputLost); return false; }
  clock_.sleepFor(kPollSeconds);
  return true;
}

bool Calibrator::discardTo(uint64_t index) {
  while (source_.read() < index) {
    const size_t want = size_t(std::min<uint64_t>(index - source_.read(), scratch_.size()));
    const size_t got = source_.pop(scratch_.data(), want);
    if (got > 0) { lastSampleAt_ = clock_.now(); continue; }
    if (!waitForSamples()) return false;
  }
  return true;
}

bool Calibrator::skipTo(uint64_t index) {
  while (source_.read() < index) {
    const size_t want = size_t(std::min<uint64_t>(index - source_.read(), scratch_.size()));
    const size_t got = source_.pop(scratch_.data(), want);
    if (got > 0) {
      dc_.process(scratch_.data(), scratch_.data(), got);   // the filter sees every sample, in order
      lastSampleAt_ = clock_.now();
      continue;
    }
    if (!waitForSamples()) return false;
  }
  return true;
}

bool Calibrator::preRoll() { return skipTo(source_.read() + dc_.preRollSamples()); }

bool Calibrator::readWindow(size_t n) {
  size_t have = 0;
  float peak = 0.f;
  while (have < n) {
    const size_t got = source_.pop(window_.data() + have, n - have);
    if (got > 0) {
      peak = std::max(peak, dc_.process(window_.data() + have, window_.data() + have, got));
      have += got;
      lastSampleAt_ = clock_.now();
      continue;
    }
    if (!waitForSamples()) return false;
  }
  windowPeak_ = peak;
  return true;
}

Calibrator::Step Calibrator::measureAt(double volts, double expectedHz) {
  Step s;
  if (checkAbort()) return s;
  const uint32_t beforeSet = source_.overruns();
  if (!sink_.set(volts, cancelled_)) {
    abort(cancelled() ? AbortReason::Cancelled : AbortReason::SinkFailed);
    return s;
  }
  // Cycles dropped while set() waited on main (nobody drains the ring then) held samples from before the push, which
  // the settle skips anyway: they neither count toward the abort nor warn.
  overrunBase_ += source_.overruns() - beforeSet;
  if (checkAbort()) return s;
  const double rate = source_.sampleRate();
  const uint64_t origin = source_.written();   // read after the push: the settle starts no earlier than it
  // The latencies are read now, at every step: a buffer-size change applies from the next step on. The third term
  // spells out the pre-roll: the new voltage reaches the input after the latency, and the filter sees at least
  // 100 ms of it before the first window (max(150 ms, 3 x latency) already covers it for any latency).
  const double latency = sink_.latencySeconds() + source_.latencySeconds();
  const double settle = std::max({kMinSettleSeconds, kSettleLatencies * latency, latency + DcBlocker::kPreRollSeconds});
  if (!skipTo(origin + uint64_t(std::llround(settle * rate)))) return s;
  if (!(expectedHz > 0.0)) {
    // No prediction: a 200 ms probe gives the coarse frequency the windows are sized from (design §3.1, 5.); a probe
    // that finds nothing (silent, or under 10 Hz) leaves 1 s windows.
    const size_t probe = size_t(std::llround(kListenWindowSeconds * rate));
    const uint32_t before = source_.overruns();
    if (!readWindow(probe)) return s;
    const PitchResult r = measure_.measure(window_.data(), probe, rate, windowPeak_);
    if (r.ok() && source_.overruns() == before) expectedHz = r.hz;
    else if (source_.overruns() != before && !preRoll()) return s;
  }
  const size_t n = std::min(PitchMeasure::windowFor(expectedHz, rate), window_.size());
  double hz[3] = {0.0, 0.0, 0.0};
  int ok = 0, silent = 0, unsteady = 0, counted = 0;
  while (counted < 3) {
    const uint32_t before = source_.overruns();
    if (!readWindow(n)) return s;
    if (source_.overruns() != before) {   // the window spans dropped samples: take it again after a pre-roll
      if (checkAbort() || !preRoll()) return s;
      continue;
    }
    const PitchResult r = measure_.measure(window_.data(), n, rate, windowPeak_, expectedHz);
    ++counted;
    clipped_ = clipped_ || r.clipped;
    if (r.ok()) hz[ok++] = r.hz;
    else if (r.failure == PitchFailure::Silent) ++silent;
    else ++unsteady;
    double best = kAgreeCents;
    for (int i = 0; i < ok; ++i)
      for (int j = i + 1; j < ok; ++j)
        if (const double d = std::fabs(cents(hz[i], hz[j])); d <= best) { best = d; s.ok = true; s.hz = 0.5 * (hz[i] + hz[j]); }
    if (s.ok) break;
    if (counted == 2 && ok == 0) break;   // no pair can agree any more
  }
  if (!s.ok) s.reason = silent >= 2 ? AbsentReason::Silent : unsteady >= 2 ? AbsentReason::Unsteady : AbsentReason::Unstable;
  s.seconds = clock_.now() - startedAt_;
  std::lock_guard<std::mutex> g(mutex_);
  progress_.clippingSeen = clipped_;
  progress_.overruns = source_.overruns() - overrunBase_;
  return s;
}

void Calibrator::publishStep(int step, int of, double volts) {
  std::lock_guard<std::mutex> g(mutex_);
  progress_.step = step;
  progress_.of = of;
  progress_.volts = volts;
}

bool Calibrator::tick() {
  if (over_) return false;
  if (cancelled()) { abort(AbortReason::Cancelled); return false; }
  switch (phase_) {
    case CalPhase::Idle: {
      phase_ = CalPhase::Listen;
      lastSampleAt_ = clock_.now();
      {
        std::lock_guard<std::mutex> g(mutex_);
        progress_.phase = CalPhase::Listen;
      }
      const double rate = source_.sampleRate();
      if (!(rate > 0.0)) { abort(AbortReason::InputLost); break; }
      if (!PitchMeasure::supportsRate(rate)) { abort(AbortReason::UnsupportedRate); break; }
      // A previous input's backlog is never heard; the stream (and its filter) starts at the capture's origin.
      if (!discardTo(source_.origin())) break;
      dc_.reset(rate);
      if (!preRoll()) break;
      listenTick();
      break;
    }
    case CalPhase::Listen: listenTick(); break;
    case CalPhase::Scout: scoutTick(); break;
    case CalPhase::Fine: fineTick(); break;
    case CalPhase::Result:
    case CalPhase::Aborted: return false;
  }
  return !over_;
}

void Calibrator::listenTick() {
  if (checkAbort()) return;   // a stopped capture (rate 0) would otherwise read empty windows forever
  const double rate = source_.sampleRate();
  const size_t period = std::min(size_t(std::llround(kListenPeriodSeconds * rate)), window_.size());
  const size_t n = size_t(std::llround(kListenWindowSeconds * rate));
  if (!readWindow(period)) return;
  // The clipping peak is the whole 0.25 s read's (the raw samples are filtered in place), 50 ms more than measured.
  const PitchResult r = measure_.measure(window_.data() + (period - n), n, rate, windowPeak_);
  {
    std::lock_guard<std::mutex> g(mutex_);
    progress_.level = r.rms;
    progress_.peak = r.peak;
    progress_.clarity = r.clarity;
    progress_.hz = r.ok() ? r.hz : 0.0;
    // Clipping only for a tone that was measured (design §8: the sweep is allowed, flagged): a clipped window that
    // is not a steady tone reads unsteady, and Start stays off.
    progress_.listen = r.failure == PitchFailure::Silent ? ListenState::Silent
                       : !r.ok()                         ? ListenState::Unsteady
                       : r.clipped                       ? ListenState::Clipping
                                                         : ListenState::Steady;
  }
  if (startRequested_.load(std::memory_order_acquire)) beginSweep();
}

void Calibrator::beginSweep() {
  {
    std::lock_guard<std::mutex> g(mutex_);
    run_ = request_;
  }
  startedAt_ = clock_.now();
  overrunBase_ = source_.overruns();
  for (int k = 0; run_.lo + k * kScoutStepVolts <= run_.hi + 1e-9; ++k) scoutVolts_.push_back(run_.lo + k * kScoutStepVolts);
  if (run_.hi - scoutVolts_.back() > 1e-9) scoutVolts_.push_back(run_.hi);
  phase_ = CalPhase::Scout;
  std::lock_guard<std::mutex> g(mutex_);
  progress_.phase = CalPhase::Scout;
  progress_.step = 0;
  progress_.of = int(scoutVolts_.size());
}

// The nearest steady scout step to step i (below first, at equal distance), at one octave per volt; 0: none yet.
double Calibrator::scoutPrediction(size_t i) const {
  const double v = scoutVolts_[i];
  size_t best = scout_.size();
  for (size_t k = 0; k < scout_.size(); ++k)
    if (k != i && scout_[k].ok &&
        (best == scout_.size() || std::fabs(scoutVolts_[k] - v) < std::fabs(scoutVolts_[best] - v)))
      best = k;
  return best == scout_.size() ? 0.0 : scout_[best].hz * std::exp2(v - scoutVolts_[best]);
}

void Calibrator::scoutTick() {
  const int of = int(scoutVolts_.size());
  if (scout_.size() < scoutVolts_.size()) {
    const size_t i = scout_.size();
    const double v = scoutVolts_[i];
    publishStep(int(i) + 1, of, v);
    const Step s = measureAt(v, scoutPrediction(i));   // no steady step yet: measureAt probes
    if (over_) return;
    scout_.push_back(s);
    if (s.ok) {
      std::lock_guard<std::mutex> g(mutex_);
      progress_.sweepHz = s.hz;
    }
    return;
  }
  // The pass is done: an unstable step (no two windows agreed) is measured once more (design §4.2), one per tick.
  while (scoutRetry_ < scout_.size() && (scout_[scoutRetry_].ok || scout_[scoutRetry_].reason != AbsentReason::Unstable))
    ++scoutRetry_;
  if (scoutRetry_ < scout_.size()) {
    const size_t i = scoutRetry_++;
    publishStep(of, of, scoutVolts_[i]);
    const Step s = measureAt(scoutVolts_[i], scoutPrediction(i));
    if (over_) return;
    scout_[i] = s;
    return;
  }
  beginFine();
}

void Calibrator::beginFine() {
  const size_t n = scout_.size();
  int steady = 0, silent = 0;
  for (const Step& s : scout_) {
    steady += s.ok ? 1 : 0;
    silent += (!s.ok && s.reason == AbsentReason::Silent) ? 1 : 0;
  }
  if (steady < kMinSteadyScoutSteps) {
    abort(silent >= int(n) - steady - silent ? AbortReason::NoSignal : AbortReason::Unsteady);
    return;
  }
  const auto tracks = [&](size_t a, size_t b) {
    const double ratio = std::log2(scout_[b].hz / scout_[a].hz) / (scoutVolts_[b] - scoutVolts_[a]);
    return ratio >= kMinTracking && ratio <= kMaxTracking;
  };
  size_t bestA = 0, bestLen = 0;
  for (size_t a = 0; a < n; ++a) {
    if (!scout_[a].ok) continue;
    size_t b = a;
    while (b + 1 < n && scout_[b + 1].ok && tracks(b, b + 1)) ++b;
    if (b - a + 1 > bestLen) { bestA = a; bestLen = b - a + 1; }
  }
  if (bestLen < 2) { abort(AbortReason::NotTracking); return; }
  const size_t bestB = bestA + bestLen - 1;
  regionLo_ = scoutVolts_[bestA];
  regionHi_ = scoutVolts_[bestB];
  slope_ = std::log2(scout_[bestB].hz / scout_[bestA].hz) / (regionHi_ - regionLo_);
  const int steps = int(std::floor((regionHi_ - regionLo_) / kFineStepVolts + 1e-6));
  for (int k = 0; k <= steps; ++k) fineVolts_.push_back(regionLo_ + k * kFineStepVolts);
  referenceVolts_ = (regionLo_ <= 0.0 && regionHi_ >= 0.0) ? 0.0 : 0.5 * (regionLo_ + regionHi_);
  // The first reference's prediction: the scout's own reading there, or log2 f interpolated between the two steady
  // scout steps around it (every step of the region is steady). Not the region's average slope: an oscillator whose
  // tracking bends puts that hundreds of cents off.
  referencePrediction_ = scout_[bestA].hz;
  for (size_t k = bestA; k < bestB; ++k) {
    const double v0 = scoutVolts_[k], v1 = scoutVolts_[k + 1];
    if (referenceVolts_ < v0 || referenceVolts_ > v1) continue;
    const double l0 = std::log2(scout_[k].hz), l1 = std::log2(scout_[k + 1].hz);
    referencePrediction_ = std::exp2(l0 + (l1 - l0) * (referenceVolts_ - v0) / (v1 - v0));
    break;
  }
  // The prediction's starting point: the scout's measurement at the region's first step.
  accepted_.clear();
  scoutBase_ = Point{regionLo_, scout_[bestA].hz};
  phase_ = CalPhase::Fine;
  std::lock_guard<std::mutex> g(mutex_);
  progress_.phase = CalPhase::Fine;
  progress_.step = 0;
  progress_.of = int(fineVolts_.size());
}

double Calibrator::predict(double volts) const {
  Point base = scoutBase_;
  for (const CalibrationPoint& p : accepted_)
    if (p.volts < volts && p.volts >= base.volts) base = Point{p.volts, p.hz};
  return base.hz * std::exp2((volts - base.volts) * slope_);
}

void Calibrator::acceptFine(double volts, const Step& s) {
  const CalibrationPoint* prev = nullptr;
  for (const CalibrationPoint& p : accepted_)
    if (p.volts < volts && (!prev || p.volts > prev->volts)) prev = &p;
  if (prev && volts - prev->volts > 1e-9)
    slope_ = std::clamp(std::log2(s.hz / prev->hz) / (volts - prev->volts), kMinTracking, kMaxTracking);
  accepted_.push_back(CalibrationPoint{volts, s.hz, s.seconds});
  std::lock_guard<std::mutex> g(mutex_);
  progress_.sweepHz = s.hz;
  progress_.points.emplace_back(volts, cents(s.hz, linearHz(volts, run_.a4)));
}

// One fine or retry step at `volts`, with the octave check; records the point or the failure. False: aborted.
bool Calibrator::fineStep(double volts, bool retry) {
  const double expected = predict(volts);
  Step s = measureAt(volts, expected);
  if (over_) return false;
  if (s.ok && std::fabs(cents(s.hz, expected)) > kOctaveCheckCents) {
    s = measureAt(volts, expected);
    if (over_) return false;
    if (s.ok && std::fabs(cents(s.hz, expected)) > kOctaveCheckCents) { s.ok = false; s.reason = AbsentReason::OctaveJump; }
  }
  if (s.ok) acceptFine(volts, s);
  else if (s.reason == AbsentReason::Unstable && !retry) unstable_.push_back(volts);
  else failed_.push_back(FailedStep{volts, s.reason});
  return true;
}

// References bound the drift through the run's end (design §4.2, §8): the first sets the baseline, every later one
// is checked against it. Nothing is skipped: a reference that cannot be measured leaves the drift after the last
// good one unbounded, so the run aborts.
bool Calibrator::referenceTick() {
  const bool first = references_.empty();
  // The first reference is predicted from the scout steps nearest it; the others are measured against the first.
  const double expected = first ? referencePrediction_ : references_.front().hz;
  {
    std::lock_guard<std::mutex> g(mutex_);
    progress_.volts = referenceVolts_;
  }
  Step s;
  for (int attempt = 0; attempt < 2; ++attempt) {
    s = measureAt(referenceVolts_, expected);
    if (over_) return false;
    if (!s.ok) continue;
    if (first) {
      if (std::fabs(cents(s.hz, expected)) > kOctaveCheckCents) { s.ok = false; continue; }   // not the scout's tone
      references_.push_back(ReferencePoint{s.hz, s.seconds});
      return true;
    }
    const double drift = cents(s.hz, references_.front().hz);
    {
      std::lock_guard<std::mutex> g(mutex_);
      progress_.driftCents = drift;
    }
    if (std::fabs(drift) > kDriftAbortCents) { abort(AbortReason::Drifting); return false; }
    references_.push_back(ReferencePoint{s.hz, s.seconds});
    return true;
  }
  // Failed twice: no baseline (the first), or the drift since the last good reference is unbounded (a later one).
  abort(AbortReason::DriftReference);
  return false;
}

void Calibrator::fineTick() {
  const int of = int(fineVolts_.size());
  if (fineIndex_ < fineVolts_.size()) {
    if (referenceDue_) { referenceDue_ = false; referenceTick(); return; }
    const double v = fineVolts_[fineIndex_];
    publishStep(int(fineIndex_) + 1, of, v);
    if (!fineStep(v, false)) return;
    ++fineIndex_;
    if (fineIndex_ % size_t(kReferenceEvery) == 0 && fineIndex_ < fineVolts_.size()) referenceDue_ = true;
    return;
  }
  if (retryIndex_ < unstable_.size()) {
    const double v = unstable_[retryIndex_++];
    publishStep(of, of, v);
    fineStep(v, true);
    return;
  }
  if (!finalReferenceDone_) {
    finalReferenceDone_ = true;
    referenceTick();
    return;
  }
  finish();
}

void Calibrator::finish() {
  // The final reference read no window after its last check: the input it was measured on must still be there.
  if (checkAbort()) return;
  CalibrationInput in;
  in.points = accepted_;
  in.references = references_;
  in.failed = failed_;
  in.a4 = run_.a4;
  in.gridVolts = kFineStepVolts;
  CalibrationResult r = CalibrationBuilder::build(in);
  if (!r.ok) { abort(AbortReason::TooFewNotes); return; }
  uint8_t warnings = 0;
  if (std::fabs(r.driftCents) > kDriftWarnCents) warnings |= kWarnDrift;
  if (clipped_) warnings |= kWarnClipping;
  if (r.table.count() < kFewNotes) warnings |= kWarnFewNotes;
  if (source_.overruns() != overrunBase_) warnings |= kWarnOverruns;
  if (checkAbort()) return;   // lost while the builder ran: no Result
  over_ = true;
  phase_ = CalPhase::Result;
  std::lock_guard<std::mutex> g(mutex_);
  progress_.phase = CalPhase::Result;
  progress_.driftCents = r.driftCents;
  outcome_ = CalibrationOutcome{run_, std::move(r), warnings, startedAt_, regionLo_, regionHi_};
}

}  // namespace rackbridge::bridge
