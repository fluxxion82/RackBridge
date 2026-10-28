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
  for (ClockEntry& e : clocks_) if (e.id != 0) e.clock.setConfig(ClockConfig{e.rate, pulseFrames(e.pulseWidthMs)});
}
void Renderer::setLivenessFrames(int64_t frames) { livenessFrames_ = frames; }

int32_t Renderer::pulseFrames(double ms) const noexcept RB_NONBLOCKING {
  return int32_t(std::max<long>(1, std::lround(ms * sampleRate_ / 1000.0)));
}

static bool dueInRange(const Command& c) noexcept RB_NONBLOCKING {
  return c.dueSample <= kMaxSampleMagnitude && c.dueSample >= -kMaxSampleMagnitude;
}

bool Renderer::queueCommand(const Command& c) noexcept RB_NONBLOCKING {
  if (nPending_ >= kMaxPending || !dueInRange(c)) { dropped_.fetch_add(1, std::memory_order_relaxed); return false; }
  if (c.type == CommandType::Silence) { dropped_.fetch_add(1, std::memory_order_relaxed); return false; }   // applied at the drain by the io thread, never queued
  if (fenced(c)) { fenced_.fetch_add(1, std::memory_order_relaxed); return false; }   // never enters the list, so never counted twice
  pending_[nPending_++] = c;
  return true;
}

void Renderer::applyNow(const Command& c) noexcept RB_NONBLOCKING {
  if (!dueInRange(c)) { dropped_.fetch_add(1, std::memory_order_relaxed); return; }
  apply(c, c.dueSample);
}

Renderer::ClockEntry* Renderer::entryOf(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return nullptr;
  for (ClockEntry& e : clocks_) if (e.id == id) return &e;
  return nullptr;
}

bool Renderer::collides(const Command& c, const ClockEntry& o) const noexcept RB_NONBLOCKING {
  const PortId mine[3] = {c.port, c.port2, c.port3};
  const PortId theirs[3] = {o.clockPort, o.runPort, o.resetPort};
  for (int i = 0; i < 3; ++i) {
    if (!(c.flags & (1u << i))) continue;
    for (int j = 0; j < 3; ++j)
      if ((o.portFlags & (1u << j)) && theirs[j] == mine[i]) return true;
  }
  return false;
}

void Renderer::dropClockPortsIn(ClockEntry& e, uint16_t mask) noexcept RB_NONBLOCKING {
  const PortId ports[3] = {e.clockPort, e.runPort, e.resetPort};
  for (int i = 0; i < 3; ++i) {   // only a gate the entry still owns goes low: a port another instance took stays
    if (!(e.portFlags & (1u << i))) continue;
    const int o = portOrdinal(ports[i]);
    if (o < 0 || !(mask & (1u << o))) continue;
    if (levelOwner_[size_t(o)] == e.id) { setGate(ports[i], false); levelOwner_[size_t(o)] = 0; }
    e.portFlags = uint8_t(e.portFlags & ~(1u << i));
    e.revision = 0;   // the entry now drives fewer ports than that ClockPorts named: clockRevision() must not read as current
  }
  if (e.portFlags == 0) e.last = {};
}

void Renderer::dropClockPorts(ClockEntry& e) noexcept RB_NONBLOCKING {
  dropClockPortsIn(e, 0xffff);
  e.last = {};
}

void Renderer::setClockGate(ClockEntry& e, PortId p, bool on) noexcept RB_NONBLOCKING {
  setGate(p, on);
  const int o = portOrdinal(p);
  if (o >= 0) {
    // A port changing hands cancels another instance's pending retrigger rise: it must not land inside the clock's gate.
    if (levelOwner_[size_t(o)] != e.id) riseAt_[size_t(o)] = kNoRise;
    levelOwner_[size_t(o)] = e.id;
  }
}

bool Renderer::drivenBy(const ClockEntry& e, PortId p) const noexcept RB_NONBLOCKING {
  const PortId ports[3] = {e.clockPort, e.runPort, e.resetPort};
  for (int i = 0; i < 3; ++i) if ((e.portFlags & (1u << i)) && ports[i] == p) return true;
  return false;
}

uint32_t Renderer::leaseRevision(uint32_t id) const noexcept RB_NONBLOCKING {
  if (id == 0) return 0;
  for (const Lease& L : leases_) if (L.id == id) return L.revision;
  return 0;
}

uint32_t Renderer::clockRevision(uint32_t id) const noexcept RB_NONBLOCKING {
  if (id == 0) return 0;
  for (const ClockEntry& e : clocks_) if (e.id == id) return e.revision;
  return 0;
}

Renderer::Lease* Renderer::leaseOf(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return nullptr;
  for (Lease& L : leases_) if (L.id == id) return &L;
  return nullptr;
}

const Renderer::Lease* Renderer::effectiveLease(uint32_t id) const noexcept RB_NONBLOCKING {
  if (id == 0) return nullptr;
  for (const Lease& L : leases_)
    if (L.id == id) return (L.mask == 0 && L.revision == 0) ? nullptr : &L;   // the empty 0/0 entry is no lease
  return nullptr;
}

bool Renderer::unleased(uint32_t id) const noexcept RB_NONBLOCKING {
  return effectiveLease(id) == nullptr;
}

bool Renderer::portFenced(uint32_t sender, uint32_t revision, PortId p) const noexcept RB_NONBLOCKING {
  const int o = portOrdinal(p);
  if (o < 0) return false;
  for (const Lease& L : leases_) {
    if (L.id == 0 || L.id == sender) continue;
    if (L.mask & (1u << o)) return true;              // leased to another instance
  }
  const Lease* mine = effectiveLease(sender);
  if (!mine) return false;                            // no lease (or the empty one): any unleased port (M1, and the tests' default)
  return revision != mine->revision || !(mine->mask & (1u << o));   // not the grant this command was built from
}

bool Renderer::fenced(const Command& c) const noexcept RB_NONBLOCKING {
  if (c.instanceId == 0) return false;
  if (c.type == CommandType::ClockPorts) {
    const Lease* mine = effectiveLease(c.instanceId);   // a sender with a lease names its grant, flags 0 included: a stale release frees nothing
    if (mine && c.revision != mine->revision) return true;
    const PortId ports[3] = {c.port, c.port2, c.port3};
    for (int i = 0; i < 3; ++i)
      if ((c.flags & (1u << i)) && portFenced(c.instanceId, c.revision, ports[i])) return true;
    return false;
  }
  return isDeadline(c.type) && portFenced(c.instanceId, c.revision, c.port);
}

void Renderer::freeClock(ClockEntry& e) noexcept RB_NONBLOCKING {
  dropClockPorts(e);
  e = ClockEntry{};
}

void Renderer::publishClockCount() noexcept RB_NONBLOCKING {
  uint32_t n = 0;
  for (const ClockEntry& e : clocks_) n += e.id != 0 ? 1 : 0;
  clockCountPublished_.store(n, std::memory_order_relaxed);
}

void Renderer::reset() noexcept RB_NONBLOCKING {
  out_.fill(Level{});
  es5Gates_ = 0;
  levelOwner_.fill(0);
  leases_.fill(Lease{});
  riseAt_.fill(kNoRise);
  nPending_ = 0;
  for (ClockEntry& e : clocks_) e = ClockEntry{};
  publishClockCount();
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
  if (Lease* L = leaseOf(id)) *L = Lease{};
  if (ClockEntry* e = entryOf(id)) { freeClock(*e); publishClockCount(); }
}

void Renderer::silenceInstance(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  int keep = 0;
  for (int i = 0; i < nPending_; ++i)
    if (!(pending_[i].instanceId == id && isDeadline(pending_[i].type))) pending_[keep++] = pending_[i];
  nPending_ = keep;
  const ClockEntry* e = entryOf(id);   // the gates its clock loop drives are the loop's: a stop Transport (which the io thread
                                       // applies before silenceInstance for a suspended slot) lowers them through the clock; a
                                       // Silence alone leaves a running clock's run line high (lowered here, the loop's cached
                                       // outputs would still say "high" and the line would stay low until the next stop)
  for (int o = 0; o < 16; ++o) {
    if (levelOwner_[size_t(o)] != id) continue;
    if (e && drivenBy(*e, portOfOrdinal(o))) continue;
    riseAt_[size_t(o)] = kNoRise;
    if (o >= 8) { es5Gates_ = uint8_t(es5Gates_ & ~(1u << (o - 8))); continue; }
    Level& L = out_[size_t(o)];
    if (L.gate) setGate(portOfOrdinal(o), false);
    else { L.target = L.level; L.step = 0.0; }   // a slew in flight freezes: nothing moves while suspended
  }
}

void Renderer::holdTransports(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  for (int i = 0; i < nPending_; ++i)
    if (pending_[i].instanceId == id && pending_[i].type == CommandType::Transport) pending_[i].running = 0;
}

bool Renderer::apply(const Command& c, int64_t now) noexcept RB_NONBLOCKING {
  if (fenced(c)) { fenced_.fetch_add(1, std::memory_order_relaxed); return false; }
  bool accepted = true;   // false: a Transport without a clock entry, or one the clock refused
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
    case CommandType::Transport: {
      ClockEntry* e = entryOf(c.instanceId);
      if (!e) { accepted = false; break; }   // no clock entry: ignored, not counted
      // Only an accepted transport refreshes the liveness window; a rejected one changes nothing. A stopped
      // clock has nothing to time out.
      if (e->clock.onTransport(TransportState{c.ppq, c.tempo, c.running != 0, c.dueSample, sampleRate_})) {
        e->transportLive = c.running != 0;
        e->lastTransportSample = c.dueSample;
      } else {
        accepted = false;
      }
      break;
    }
    case CommandType::ClockConfig:
      // Without a clock entry the configuration is ignored: the claim carries the configuration it wants.
      if (ClockEntry* e = entryOf(c.instanceId)) {
        e->pulseWidthMs = clampWidth(c.pulseWidthMs);
        e->rate = c.rate;
        e->clock.setConfig(ClockConfig{c.rate, pulseFrames(e->pulseWidthMs)});
      }
      break;
    case CommandType::ClockPorts: {
      ClockEntry* e = entryOf(c.instanceId);
      if (c.flags == 0) { if (e) { freeClock(*e); publishClockCount(); } break; }
      bool refused = false;
      for (const ClockEntry& o : clocks_)
        if (o.id != 0 && o.id != c.instanceId && collides(c, o)) refused = true;
      if (!refused && !e) {
        for (ClockEntry& f : clocks_) if (f.id == 0) { e = &f; break; }
        if (!e) refused = true;   // cannot happen with kMaxClocks == IoCore::kMaxInstances; counted anyway
        else { *e = ClockEntry{}; e->id = c.instanceId; }
      }
      if (refused) { refused_.fetch_add(1, std::memory_order_relaxed); break; }
      dropClockPorts(*e);
      e->pulseWidthMs = clampWidth(c.pulseWidthMs);
      e->rate = c.rate;
      e->clock.setConfig(ClockConfig{c.rate, pulseFrames(e->pulseWidthMs)});
      e->clockPort = c.port; e->runPort = c.port2; e->resetPort = c.port3; e->portFlags = c.flags;
      e->revision = c.revision;
      publishClockCount();
      break;
    }
    case CommandType::SetLease: {
      if (c.instanceId == 0) break;
      Lease* L = leaseOf(c.instanceId);
      // A new lease shrinks from every port (an unleased sender has no effectiveLease(): no entry, or the empty 0/0 one): what the sender drove
      // unleased outside the grant goes too.
      const uint16_t previous = effectiveLease(c.instanceId) ? L->mask : uint16_t(0xffff);
      if (!L) {
        for (Lease& f : leases_) if (f.id == 0) { L = &f; break; }
        if (!L) { refused_.fetch_add(1, std::memory_order_relaxed); break; }   // cannot happen: one lease per slot
        L->id = c.instanceId;
      }
      const uint16_t leaving = uint16_t(previous & ~c.portMask);
      int keep = 0;   // every pending deadline of the sender from another grant goes: it was built from older settings
      for (int i = 0; i < nPending_; ++i) {
        const Command& p = pending_[i];
        const bool drop = p.instanceId == c.instanceId && isDeadline(p.type) && p.revision != c.revision;
        if (!drop) pending_[keep++] = pending_[i];
      }
      nPending_ = keep;
      if (ClockEntry* e = entryOf(c.instanceId)) dropClockPortsIn(*e, leaving);   // the entry stays; its flags there go
      for (int o = 0; o < 16; ++o) {
        if (!(leaving & (1u << o)) || levelOwner_[size_t(o)] != c.instanceId) continue;
        clearLevel(o);
        levelOwner_[size_t(o)] = 0;
      }
      // A leased port has one driver (design §14): every unleased other instance loses the granted ports. They leave
      // its clock entry's flags (the entry stays, its revision reads 0); a level or pending rise it owns there is
      // cleared. Owner guard: only what the other instance owns goes, the sender's own levels on the granted ports
      // stay. Another leased instance is never touched: its lease is its own to shrink, and an overlap fences both
      // (portFenced) until it does. At most 16 x 16 steps, on the control path only.
      for (ClockEntry& e : clocks_)
        if (e.id != 0 && e.id != c.instanceId && unleased(e.id)) dropClockPortsIn(e, c.portMask);
      for (int o = 0; o < 16; ++o) {
        if (!(c.portMask & (1u << o))) continue;
        const uint32_t owner = levelOwner_[size_t(o)];
        if (owner == 0 || owner == c.instanceId || !unleased(owner)) continue;
        clearLevel(o);
        levelOwner_[size_t(o)] = 0;
      }
      L->mask = c.portMask;
      L->revision = c.revision;
      break;
    }
    case CommandType::Silence:   // the io thread applies it itself (IoCore::render, Task 7); here it is a no-op
      break;
    case CommandType::None: break;
  }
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

void Renderer::sortPending() noexcept RB_NONBLOCKING {
  const int n = nPending_;
  bool sorted = true;   // the common case (one buffer's commands, pushed in time order): one pass, nothing moves
  for (int i = 1; i < n && sorted; ++i) sorted = pending_[i - 1].dueSample <= pending_[i].dueSample;
  if (sorted) return;
  // Bottom-up merge sort of indices by due sample: log2(1024) = 10 passes, no recursion. A tie takes the left run
  // first, so equal due samples keep queue order.
  uint16_t* src = order_.data();
  uint16_t* dst = orderScratch_.data();
  for (int i = 0; i < n; ++i) src[i] = uint16_t(i);
  for (int width = 1; width < n; width *= 2) {
    for (int lo = 0; lo < n; lo += 2 * width) {
      const int mid = std::min(lo + width, n), hi = std::min(lo + 2 * width, n);
      int a = lo, b = mid, k = lo;
      while (a < mid && b < hi) dst[k++] = pending_[src[b]].dueSample < pending_[src[a]].dueSample ? src[b++] : src[a++];
      while (a < mid) dst[k++] = src[a++];
      while (b < hi) dst[k++] = src[b++];
    }
    uint16_t* t = src; src = dst; dst = t;
  }
  // Position k takes pending_[src[k]]: apply the permutation in place, one cycle at a time (each command moves once,
  // plus one copy per cycle). A settled position is marked src[k] == k.
  for (int k = 0; k < n; ++k) {
    if (src[k] == k) continue;
    const Command first = pending_[size_t(k)];
    int j = k;
    while (src[j] != k) {
      const int from = src[j];
      pending_[size_t(j)] = pending_[size_t(from)];
      src[j] = uint16_t(j);
      j = from;
    }
    pending_[size_t(j)] = first;
    src[j] = uint16_t(j);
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
  // Control commands carry dueSample 0, so they always apply at frame 0 and never count as late.
  sortPending();
  int next = 0;
  for (int f = 0; f < nFrames; ++f) {
    const int64_t s = start + f;
    while (next < nPending_ && pending_[next].dueSample <= s) {
      const Command& c = pending_[next];
      const bool late = c.dueSample < start;
      const bool accepted = apply(c, s);
      if (late && accepted && isDeadline(c.type)) late_.fetch_add(1, std::memory_order_relaxed);   // a fenced command is not also late
      if (late && accepted && c.type == CommandType::Transport)
        lateAnchors_.fetch_add(1, std::memory_order_relaxed);   // accepted implies a clock entry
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
    for (ClockEntry& e : clocks_) {
      if (e.id == 0) continue;
      if (e.transportLive && s - e.lastTransportSample > livenessFrames_) {
        e.clock.stop();   // the host stopped calling this instance: stop its clock, whatever its last transport said
        e.transportLive = false;
      }
      const ClockOutputs o = e.clock.at(s);
      if ((e.portFlags & 1) && o.clock != e.last.clock) setClockGate(e, e.clockPort, o.clock);
      if ((e.portFlags & 2) && o.run != e.last.run) setClockGate(e, e.runPort, o.run);
      if ((e.portFlags & 4) && o.reset != e.last.reset) setClockGate(e, e.resetPort, o.reset);
      e.last = o;   // the entry owns the gates it drives: dropClockPorts() lowers only those still its own
    }
    writeFrame(f, chans, nChans);
  }
  // Keep not-yet-due commands for the next buffer.
  int keep = 0;
  for (int i = next; i < nPending_; ++i) pending_[keep++] = pending_[i];
  nPending_ = keep;
  return false;
}

}  // namespace rackbridge
