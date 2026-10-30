#pragma once
// Fakes for the Calibrator's three edges (tests only). A FakeClock that only moves when the calibrator sleeps, a
// FakeSink that records every level with its time (and can hold one push, as a busy main thread would), and a FakeSource that renders the oscillator model's waveform
// for the voltage the sink commanded `delay` seconds earlier, in 512-frame cycles, into a bounded queue that
// overruns like the capture ring. Faults by time: a previous input's backlog before the origin (staleUntil), silence
// (silentAfter), a glide that keeps two windows from agreeing (glideFrom..glideTo), a pitch shift (shiftAfter).
// Everything runs on the calibrator's thread: no locks.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>
#include <vector>
#include "../../engine/tests/oscillator_model.h"
#include "../../engine/tests/synth_signals.h"
#include "rackbridge/bridge/calibrator.h"

namespace calfakes {

class FakeClock final : public rackbridge::bridge::Clock {
public:
  double now() const override { return now_; }
  void sleepFor(double seconds) override {
    now_ += seconds;
    for (auto& h : hooks_)
      if (!h.done && now_ >= h.at) { h.done = true; h.fn(); }
  }
  void at(double seconds, std::function<void()> fn) { hooks_.push_back(Hook{seconds, std::move(fn), false}); }
private:
  struct Hook { double at; std::function<void()> fn; bool done; };
  double now_{0.0};
  std::vector<Hook> hooks_;
};

class FakeSink final : public rackbridge::bridge::LevelSink {
public:
  explicit FakeSink(FakeClock& clock) : clock_(clock) {}
  bool set(double volts, const std::atomic<bool>& cancelled) override {
    if (cancelled.load()) return false;
    if (failAfter >= 0 && int(levels.size()) >= failAfter) return false;
    if (int(levels.size()) == stallAt) clock_.sleepFor(stallSeconds);   // main busy: the push waits
    levels.emplace_back(clock_.now(), volts);
    return true;
  }
  double latencySeconds() const override { return latency; }
  std::vector<std::pair<double, double>> levels;   // (time pushed, volts)
  double latency{0.012};
  int failAfter{-1};                               // refuse every level after this many
  int stallAt{-1};                                 // the level with this index is pushed stallSeconds late
  double stallSeconds{0.0};
private:
  FakeClock& clock_;
};

class FakeSource final : public rackbridge::bridge::SampleSource {
public:
  static constexpr int kCycle = 512;
  static constexpr size_t kCapacity = (size_t(1) << 18) - 1;   // the capture ring's usable size
  FakeSource(FakeClock& clock, FakeSink& sink, oscmodel::Model m) : model(m), clock_(clock), sink_(sink) {}

  double sampleRate() const override { return rate; }
  double latencySeconds() const override { return latency; }
  uint64_t written() const override { render(); return written_; }
  uint64_t read() const override { return read_; }
  // The first sample at or after staleUntil, rounded up to a whole cycle (what InputCapture::start records).
  uint64_t origin() const override {
    if (staleUntil <= 0.0) return 0;
    return uint64_t(std::ceil(staleUntil * rate / kCycle)) * kCycle;
  }
  size_t pop(float* out, size_t max) override {
    render();
    size_t n = 0;
    while (n < max && !queue_.empty()) { out[n++] = queue_.front(); queue_.pop_front(); }
    read_ += n;
    return n;
  }
  uint32_t overruns() const override { render(); return overruns_; }
  bool lost() const override { return lostAfter >= 0.0 && clock_.now() >= lostAfter; }

  oscmodel::Model model;
  synth::Shape shape{synth::Shape::Saw};
  double rate{48000.0};
  double latency{0.006};                 // what the source reports
  double delay{0.018};                   // what it does: the voltage reaches the samples this much later
  double amplitude{0.4};                 // the oscillator's peak, fraction of full scale
  double noiseRms{0.0005};               // about -66 dBFS of hiss
  double lostAfter{-1.0};                // lost() from this time on
  double stallAfter{-1.0};               // no cycle is delivered from this time on
  std::vector<double> dropAt;            // a cycle starting at or after each of these times is dropped (an overrun)
  int harmonics{8};
  double staleUntil{-1.0};               // before this time: a 1 kHz sine at full level (another input's backlog)
  double silentAfter{-1.0};              // from this time on: the oscillator is silent (hiss only)
  double glideFrom{-1.0}, glideTo{-1.0}; // in [from, to): the pitch glides glideCentsPerSecond from where it was
  double glideCentsPerSecond{40.0};
  double shiftAfter{-1.0};               // from this time on: every frequency shiftCents higher
  double shiftCents{0.0};

private:
  void render() const {
    const double now = clock_.now();
    while (true) {
      const double cycleStart = double(cycles_) * kCycle / rate;
      if (double(cycles_ + 1) * kCycle / rate > now) break;
      if (stallAfter >= 0.0 && cycleStart >= stallAfter) break;
      bool drop = false;
      for (size_t i = dropped_; i < dropAt.size(); ++i)
        if (cycleStart >= dropAt[i]) { drop = true; dropped_ = i + 1; break; }
      if (drop || queue_.size() + kCycle > kCapacity) {
        ++overruns_;
        advance(kCycle, nullptr);
      } else {
        float buf[kCycle];
        advance(kCycle, buf);
        for (float v : buf) queue_.push_back(v);
        written_ += kCycle;
      }
      ++cycles_;
    }
  }
  // kCycle samples of the oscillator from sample index cycles_ * kCycle; the phase advances even when dropped. The
  // level follows the sink's history, delayed; a change inside the cycle lands on its own sample.
  void advance(int frames, float* out) const {
    const double t0 = double(cycles_) * kCycle / rate;
    const auto& levels = sink_.levels;
    while (level_ < levels.size() && levels[level_].first + delay <= t0) ++level_;
    double volts = level_ == 0 ? 0.0 : levels[level_ - 1].second;
    double hz = model.hz(volts, t0);
    for (int i = 0; i < frames; ++i) {
      const double t = t0 + double(i) / rate;
      if (level_ < levels.size() && levels[level_].first + delay <= t) {
        volts = levels[level_++].second;
        hz = model.hz(volts, t);
      }
      double f = hz;
      if (glideFrom >= 0.0 && t >= glideFrom && t < glideTo) f *= std::exp2(glideCentsPerSecond * (t - glideFrom) / 1200.0);
      if (shiftAfter >= 0.0 && t >= shiftAfter) f *= std::exp2(shiftCents / 1200.0);
      phase_ += f / rate;
      if (phase_ >= 2.0) phase_ -= 2.0;
      const double hiss = noiseRms * 1.7320508 * rng_.uniform();
      if (!out) continue;
      if (staleUntil > 0.0 && t < staleUntil) out[i] = float(0.9 * std::sin(2.0 * synth::kPi * 1000.0 * t) + hiss);
      else if (silentAfter >= 0.0 && t >= silentAfter) out[i] = float(hiss);
      else out[i] = float(amplitude * synth::waveAt(shape, phase_, f, rate, harmonics) + hiss);
    }
  }

  FakeClock& clock_;
  FakeSink& sink_;
  mutable std::deque<float> queue_;
  mutable uint64_t written_{0}, cycles_{0};
  uint64_t read_{0};
  mutable uint32_t overruns_{0};
  mutable size_t dropped_{0}, level_{0};
  mutable double phase_{0.0};
  mutable synth::Rng rng_{12345};
};

}  // namespace calfakes
