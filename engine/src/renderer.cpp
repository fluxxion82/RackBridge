#include "rackbridge/renderer.h"
#include <algorithm>
#include <cmath>
#include "rackbridge/config.h"
#include "rackbridge/es5.h"

namespace rackbridge {

// The longest slew the renderer honours, ms: CvSettings::kMaxSlewMs (config.h is not on the io surface's
// interface, so the value is repeated here and pinned by the static_assert). Beyond ~7e5 ms the per-frame step
// would fall below half a float ULP near the target and the level could stall short.
static constexpr double kMaxSlewMs = 10000.0;
static_assert(kMaxSlewMs == CvSettings::kMaxSlewMs, "keep in step with CvSettings::kMaxSlewMs");

Renderer::Renderer() { riseAt_.fill(kNoRise); }

void Renderer::setHardwareMap(const HardwareMap& m) { map_ = m; }
void Renderer::setSampleRate(double sr) {
  if (!(sr > 0.0) || !std::isfinite(sr)) return;                          // not a rate: keep the current one
  sampleRate_ = std::min(kMaxSampleRate, std::max(kMinSampleRate, sr));   // the clock's operating domain
  retriggerFrames_ = int32_t(std::max<long>(1, std::lround(0.001 * sampleRate_)));
  if (owner_ != 0) clock_.setConfig(ClockConfig{clockRate_, pulseFrames(pulseWidthMs_)});
}
void Renderer::setLivenessFrames(int64_t frames) { livenessFrames_ = frames; }

int32_t Renderer::pulseFrames(double ms) const noexcept RB_NONBLOCKING {
  return int32_t(std::max<long>(1, std::lround(ms * sampleRate_ / 1000.0)));
}

void Renderer::setPulseWidthMs(double ms) noexcept RB_NONBLOCKING {
  pulseWidthMs_ = std::isfinite(ms) ? std::min(1000.0, std::max(0.1, ms)) : 5.0;
}

static bool dueInRange(const Command& c) noexcept RB_NONBLOCKING {
  return c.dueSample <= kMaxSampleMagnitude && c.dueSample >= -kMaxSampleMagnitude;
}

bool Renderer::queueCommand(const Command& c) noexcept RB_NONBLOCKING {
  if (nPending_ >= kMaxPending || !dueInRange(c)) { dropped_.fetch_add(1, std::memory_order_relaxed); return false; }
  pending_[nPending_++] = c;
  return true;
}

void Renderer::applyNow(const Command& c) noexcept RB_NONBLOCKING {
  if (!dueInRange(c)) { dropped_.fetch_add(1, std::memory_order_relaxed); return; }
  apply(c, c.dueSample);
}

void Renderer::reset() noexcept RB_NONBLOCKING {
  out_.fill(Level{});
  es5Gates_ = 0;
  levelOwner_.fill(0);
  riseAt_.fill(kNoRise);
  nPending_ = 0;
  clock_ = ClockGenerator{};
  owner_ = 0;
  ownerPublished_.store(0, std::memory_order_relaxed);
  clockPortFlags_ = 0;
  lastClock_ = {};
  transportLive_ = false;
}

void Renderer::setGate(PortId p, bool on) noexcept RB_NONBLOCKING {
  if (portOrdinal(p) < 0) return;   // commands come from a queue; never trust the index
  if (p.kind == PortKind::Es5Gate) {
    const uint8_t bit = uint8_t(1u << (p.index - 1));
    es5Gates_ = on ? uint8_t(es5Gates_ | bit) : uint8_t(es5Gates_ & ~bit);
  } else {
    Level& L = out_[size_t(p.index - 1)];
    L.level = L.target = on ? 0.5 : 0.0;   // 5 V on a +-10 V output, trimmed like any level
    L.step = 0.0;
    L.raw = false;
    L.gate = true;
  }
}

void Renderer::clearLevel(int o) noexcept RB_NONBLOCKING {
  if (o < 8) out_[size_t(o)] = Level{};
  else es5Gates_ = uint8_t(es5Gates_ & ~(1u << (o - 8)));
  riseAt_[size_t(o)] = kNoRise;
}

void Renderer::dropClockPorts() noexcept RB_NONBLOCKING {
  if (clockPortFlags_ & 1) setGate(clockPort_, false);
  if (clockPortFlags_ & 2) setGate(runPort_, false);
  if (clockPortFlags_ & 4) setGate(resetPort_, false);
  clockPortFlags_ = 0;
  lastClock_ = {};
}

void Renderer::freeClock() noexcept RB_NONBLOCKING {
  dropClockPorts();
  owner_ = 0;
  clock_ = ClockGenerator{};
  transportLive_ = false;
  ownerPublished_.store(0, std::memory_order_relaxed);
}

void Renderer::dropInstance(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  int keep = 0;
  for (int i = 0; i < nPending_; ++i) if (pending_[i].instanceId != id) pending_[keep++] = pending_[i];
  nPending_ = keep;
  for (int o = 0; o < 16; ++o) {   // ordinal order: es8.out1..8 then es5.gate1..8; no allPorts(): it allocates
    if (levelOwner_[size_t(o)] != id) continue;
    clearLevel(o);
    levelOwner_[size_t(o)] = 0;
  }
  if (id == owner_) freeClock();
}

void Renderer::holdTransports(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  for (int i = 0; i < nPending_; ++i)
    if (pending_[i].instanceId == id && pending_[i].type == CommandType::Transport) pending_[i].running = 0;
}

bool Renderer::apply(const Command& c, int64_t now) noexcept RB_NONBLOCKING {
  bool accepted = true;   // false only for an owner Transport the clock refused
  switch (c.type) {
    case CommandType::SetCv:
      // Policy: a non-finite value is dropped (the level and its owner stay as they were); a finite one is
      // clamped to full scale, [-1, 1]. Device samples are never NaN, inf or beyond full scale.
      // slewMs <= 0, non-finite, or shorter than one frame: the level jumps.
      if (c.port.kind == PortKind::Es8Out && portOrdinal(c.port) >= 0 && std::isfinite(c.value)) {
        const int o = portOrdinal(c.port);
        Level& L = out_[size_t(o)];
        L.target = double(std::min(1.f, std::max(-1.f, c.value)));
        L.raw = (c.flags & kSetCvRaw) != 0;
        L.gate = false;
        const double frames = (std::isfinite(c.slewMs) && c.slewMs > 0.0) ? std::min(c.slewMs, kMaxSlewMs) * sampleRate_ / 1000.0 : 0.0;
        L.step = frames >= 1.0 ? 1.0 / frames : 0.0;
        if (L.step == 0.0) L.level = L.target;
        riseAt_[size_t(o)] = kNoRise;
        levelOwner_[size_t(o)] = c.instanceId;
      }
      break;
    case CommandType::SetGate:
      if (portOrdinal(c.port) >= 0) {
        const int o = portOrdinal(c.port);
        const bool on = c.value >= 0.5f;
        if (on && (c.flags & kSetGateRetrigger)) {
          // A retrigger on a gate that is already low still waits the 1 ms gap before rising: deliberate, 1 ms of
          // latency in the rare case the allocator thinks a voice sounds while its gate was lowered elsewhere.
          setGate(c.port, false);
          riseAt_[size_t(o)] = now + retriggerFrames_;
        } else {
          setGate(c.port, on);
          riseAt_[size_t(o)] = kNoRise;
        }
        levelOwner_[size_t(o)] = c.instanceId;
      }
      break;
    case CommandType::Transport:
      if (c.instanceId != owner_) { accepted = false; break; }
      // Only an accepted transport refreshes the liveness window; a rejected one changes nothing. A stopped
      // clock has nothing to time out.
      if (clock_.onTransport(TransportState{c.ppq, c.tempo, c.running != 0, c.dueSample, sampleRate_})) {
        transportLive_ = c.running != 0;
        lastTransportSample_ = c.dueSample;
      } else {
        accepted = false;
      }
      break;
    case CommandType::ClockConfig:
      // A non-owner's configuration is ignored: its claim carries the configuration it wants.
      if (c.instanceId == owner_) { setPulseWidthMs(c.pulseWidthMs); clockRate_ = c.rate; clock_.setConfig(ClockConfig{c.rate, pulseFrames(pulseWidthMs_)}); }
      break;
    case CommandType::ClockPorts:
      if (c.flags == 0) { if (c.instanceId == owner_) freeClock(); break; }
      if (owner_ != 0 && owner_ != c.instanceId) break;   // somebody else owns the clock
      dropClockPorts();
      if (owner_ != c.instanceId) { clock_ = ClockGenerator{}; transportLive_ = false; }
      setPulseWidthMs(c.pulseWidthMs); clockRate_ = c.rate;
      clock_.setConfig(ClockConfig{c.rate, pulseFrames(pulseWidthMs_)});
      owner_ = c.instanceId;
      clockPort_ = c.port; runPort_ = c.port2; resetPort_ = c.port3; clockPortFlags_ = c.flags;
      break;
    case CommandType::None: break;
  }
  ownerPublished_.store(owner_, std::memory_order_relaxed);
  return accepted;
}

void Renderer::writeFrame(int f, float* const* chans, int nChans) noexcept RB_NONBLOCKING {
  for (int i = 0; i < 8; ++i) {
    const int ch = map_.es8OutChannel[size_t(i)];
    if (ch < 0 || ch >= nChans) continue;
    if (map_.es5Enabled && i == 6) { chans[ch][f] = es5::leftWord(es5Gates_, 0, 0); continue; }   // the ES-5 word: never trimmed
    const Level& L = out_[size_t(i)];
    const float level = float(L.level);   // the one cast to float
    const float v = L.raw ? level : level * map_.es8OutScale[size_t(i)] + map_.es8OutOffset[size_t(i)];
    chans[ch][f] = std::min(1.f, std::max(-1.f, v));
  }
}

bool Renderer::render(int64_t start, int nFrames, float* const* chans, int nChans) noexcept RB_NONBLOCKING {
  if (nFrames <= 0) return false;   // the HAL caller guarantees nFrames > 0; this only makes a broken call harmless
  // Channels we do not own are always zero (the HAL sums IOProc outputs; ours must add nothing there).
  for (int ch = 0; ch < nChans; ++ch) {
    bool mapped = false;
    for (int i = 0; i < 8; ++i) if (map_.es8OutChannel[i] == ch) mapped = true;
    if (!mapped) std::fill(chans[ch], chans[ch] + nFrames, 0.f);
  }
  if (silenced_.load(std::memory_order_acquire)) {
    reset();
    for (int ch = 0; ch < nChans; ++ch) std::fill(chans[ch], chans[ch] + nFrames, 0.f);
    return true;
  }
  // Sort this buffer's commands by due time (n is small; insertion sort, no allocation). Control
  // commands carry dueSample 0, so they always apply at frame 0 and never count as late.
  for (int i = 1; i < nPending_; ++i) {
    Command key = pending_[i]; int j = i - 1;
    while (j >= 0 && pending_[j].dueSample > key.dueSample) { pending_[j + 1] = pending_[j]; --j; }
    pending_[j + 1] = key;
  }
  int next = 0;
  for (int f = 0; f < nFrames; ++f) {
    const int64_t s = start + f;
    while (next < nPending_ && pending_[next].dueSample <= s) {
      const Command& c = pending_[next];
      const bool late = c.dueSample < start;
      if (late && isDeadline(c.type)) late_.fetch_add(1, std::memory_order_relaxed);
      const bool accepted = apply(c, s);
      if (late && accepted && c.type == CommandType::Transport && owner_ != 0)
        lateAnchors_.fetch_add(1, std::memory_order_relaxed);   // an owner transport applied after its anchor
      ++next;
    }
    for (int o = 0; o < 16; ++o) {   // retriggered gates whose gap has passed rise now
      if (riseAt_[size_t(o)] == kNoRise || riseAt_[size_t(o)] > s) continue;
      setGate(portOfOrdinal(o), true);
      riseAt_[size_t(o)] = kNoRise;
    }
    for (Level& L : out_) {          // slews: at most one step per frame, snapping onto the target (the tolerance absorbs double rounding from a re-aimed ramp)
      if (L.step <= 0.0 || L.level == L.target) continue;
      const double d = L.target - L.level;
      L.level = std::fabs(d) <= L.step * (1.0 + 1e-9) ? L.target : L.level + (d > 0.0 ? L.step : -L.step);
    }
    if (owner_ != 0 && transportLive_ && s - lastTransportSample_ > livenessFrames_) {
      clock_.stop();   // the host stopped calling us: stop the clock, whatever its last transport said
      transportLive_ = false;
    }
    const ClockOutputs o = clock_.at(s);
    if ((clockPortFlags_ & 1) && o.clock != lastClock_.clock) setGate(clockPort_, o.clock);
    if ((clockPortFlags_ & 2) && o.run != lastClock_.run) setGate(runPort_, o.run);
    if ((clockPortFlags_ & 4) && o.reset != lastClock_.reset) setGate(resetPort_, o.reset);
    lastClock_ = o;
    writeFrame(f, chans, nChans);
  }
  // Keep not-yet-due commands for the next buffer.
  int keep = 0;
  for (int i = next; i < nPending_; ++i) pending_[keep++] = pending_[i];
  nPending_ = keep;
  return false;
}

}  // namespace rackbridge
