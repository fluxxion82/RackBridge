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

Renderer::Renderer() {
  riseAt_.fill(kNoRise);
  outputVolts_.fill(std::numeric_limits<float>::quiet_NaN());
}

void Renderer::setOutputTable(const DeviceOutputTable& t) {
  table_ = t;
  table_.es5Count = std::min(std::max(t.es5Count, 0), kMaxModules);   // review fix (Opus Task 6 #4): every loop is bounded by it
  outputVolts_.fill(std::numeric_limits<float>::quiet_NaN());
  ports_ = std::min(std::max(t.ports, 0), kMaxPorts);
  nLevelPorts_ = 0;
  nCv12Ports_ = 0;
  ownedChannel_.fill(false);
  for (auto& e : es5Gates_)
    for (auto& h : e) h.fill(-1);
  for (auto& e : cvPorts_)
    for (auto& h : e) h.fill(-1);
  for (auto& e : mux_)
    for (Cv12Mux& m : e) m.reset();
  anyCv_ = false;
  wasSilenced_ = false;
  flushLeft_ = 0;
  for (int o = 0; o < ports_; ++o) {
    const DeviceOutputTable::Port& p = table_.port[size_t(o)];
    if (!p.here) continue;
    if (p.kind == PortKind::Level && p.channel >= 0 && p.channel < kMaxDeviceChannel) {
      levelPorts_[size_t(nLevelPorts_++)] = uint16_t(o);
      ownedChannel_[size_t(p.channel)] = true;
    } else if (p.kind == PortKind::Gate && p.es5 >= 0 && p.es5 < table_.es5Count && p.header >= 1 && p.header <= 6 && p.bit < 8) {
      es5Gates_[size_t(p.es5)][size_t(p.header - 1)][p.bit] = int16_t(o);
    } else if (p.kind == PortKind::Cv12 && p.es5 >= 0 && p.es5 < table_.es5Count && p.header >= 2 && p.header <= 6 && p.bit < kCv12Dacs) {
      cvPorts_[size_t(p.es5)][size_t(p.header - 1)][p.bit] = int16_t(o);
      cv12Ports_[size_t(nCv12Ports_++)] = uint16_t(o);
    }
  }
  for (int e = 0; e < table_.es5Count; ++e) {
    const DeviceOutputTable::Es5& x = table_.es5[size_t(e)];
    for (HeaderKind k : x.header) anyCv_ = anyCv_ || k == HeaderKind::Cv;
    if (x.left >= 0 && x.left < kMaxDeviceChannel) ownedChannel_[size_t(x.left)] = true;
    if (x.rightUsed && x.right >= 0 && x.right < kMaxDeviceChannel) ownedChannel_[size_t(x.right)] = true;
  }
}
void Renderer::setSampleRate(double sr) {
  if (!(sr > 0.0) || !std::isfinite(sr)) return;                          // not a rate: keep the current one
  sampleRate_ = std::min(kMaxSampleRate, std::max(kMinSampleRate, sr));   // the clock's operating domain
  retriggerFrames_ = int32_t(std::max<long>(1, std::lround(0.001 * sampleRate_)));
  fadeStep_ = routeFadeStep(sampleRate_);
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
  if (c.type == CommandType::Silence || c.type == CommandType::SetRoutes || c.type == CommandType::ModTrigger) {   // applied at the drain, never queued
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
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

void Renderer::dropClockPortsIn(ClockEntry& e, const PortSet& mask) noexcept RB_NONBLOCKING {
  const PortId ports[3] = {e.clockPort, e.runPort, e.resetPort};
  for (int i = 0; i < 3; ++i) {   // only a gate the entry still owns goes low: a port another instance took stays
    if (!(e.portFlags & (1u << i))) continue;
    const int o = portOrdinal(ports[i]);
    if (o < 0 || !mask.test(o)) continue;
    if (levelOwner_[size_t(o)] == e.id) { setGate(ports[i], false); levelOwner_[size_t(o)] = 0; }
    e.portFlags = uint8_t(e.portFlags & ~(1u << i));
    e.revision = 0;   // the entry now drives fewer ports than that ClockPorts named: clockRevision() must not read as current
  }
  if (e.portFlags == 0) e.last = {};
}

void Renderer::dropClockPorts(ClockEntry& e) noexcept RB_NONBLOCKING {
  dropClockPortsIn(e, PortSet::all());
  e.last = {};
}

void Renderer::setClockGate(ClockEntry& e, PortId p, bool on) noexcept RB_NONBLOCKING {
  setGate(p, on);
  const int o = portOrdinal(p);
  if (o >= 0) {
    // A port changing hands cancels another instance's pending retrigger rise: it must not land inside the clock's gate.
    if (levelOwner_[size_t(o)] != e.id) riseAt_[size_t(o)] = kNoRise;
    levelOwner_[size_t(o)] = e.id;
    if (!isGate(o)) levelRevision_[size_t(o)] = e.revision;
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

ClockTally Renderer::clockTally(uint32_t id) const noexcept RB_NONBLOCKING {
  ClockTally t;
  if (id == 0) return t;
  for (const ClockEntry& e : clocks_)
    if (e.id == id) {
      t.starts = e.clock.starts();
      t.jumps = e.clock.jumps();
      t.stops = e.stops;
      t.timeouts = e.timeouts;
      t.lastJumpBeats = e.clock.lastJumpBeats();
    }
  return t;
}

Renderer::Lease* Renderer::leaseOf(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return nullptr;
  for (Lease& L : leases_) if (L.id == id) return &L;
  return nullptr;
}

const Renderer::Lease* Renderer::effectiveLease(uint32_t id) const noexcept RB_NONBLOCKING {
  if (id == 0) return nullptr;
  for (const Lease& L : leases_)
    if (L.id == id) return (L.mask.none() && L.revision == 0) ? nullptr : &L;   // the empty 0/0 entry is no lease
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
    if (L.mask.test(o)) return true;                  // leased to another instance
  }
  const Lease* mine = effectiveLease(sender);
  if (!mine) return false;                            // no lease (or the empty one): any unleased port (M1, and the tests' default)
  return revision != mine->revision || !mine->mask.test(o);   // not the grant this command was built from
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
  gateBits_.clear();
  levelOwner_.fill(0);
  levelRevision_.fill(0);
  leases_.fill(Lease{});
  riseAt_.fill(kNoRise);
  nPending_ = 0;
  for (ClockEntry& e : clocks_) e = ClockEntry{};
  for (RouteEntry& e : routes_) e = RouteEntry{};
  bindings_.fill(Binding{});
  bindingOwner_.fill(0);
  outFade_.fill(0.0);
  outputClips_.clear();
  outputVolts_.fill(std::numeric_limits<float>::quiet_NaN());   // M6 (Codex gate 2 #3): nothing rendered since
  publishClockCount();
}

void Renderer::setGate(PortId p, bool on) noexcept RB_NONBLOCKING {
  const int o = portOrdinal(p);
  if (o < 0 || o >= ports_) return;   // commands come from a queue; never trust the index
  if (isGate(o)) {
    if (on) gateBits_.set(o);
    else gateBits_.reset(o);
  } else {
    Level& L = out_[size_t(o)];
    L.level = L.target = on ? 0.5 : 0.0;   // 5 V on a +-10 V output, trimmed like any level
    L.step = 0.0;
    L.raw = false;
    L.gate = true;
    L.source = kOtherLevel;
  }
}

void Renderer::clearLevel(int o) noexcept RB_NONBLOCKING {
  if (o < 0 || o >= kMaxPorts) return;
  if (!isGate(o)) { out_[size_t(o)] = Level{}; levelRevision_[size_t(o)] = 0; }
  else gateBits_.reset(o);
  riseAt_[size_t(o)] = kNoRise;
}

void Renderer::dropInstance(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  int keep = 0;
  for (int i = 0; i < nPending_; ++i) if (pending_[i].instanceId != id) pending_[keep++] = pending_[i];
  nPending_ = keep;
  for (int o = 0; o < ports_; ++o) {   // ordinal order (M7: the table's ports)
    if (levelOwner_[size_t(o)] != id) continue;
    clearLevel(o);
    levelOwner_[size_t(o)] = 0;
  }
  if (Lease* L = leaseOf(id)) *L = Lease{};
  if (ClockEntry* e = entryOf(id)) { freeClock(*e); publishClockCount(); }
  if (RouteEntry* e = routeEntryOf(id)) *e = RouteEntry{};
  settleOwedLows();   // phase D fixes G: its lease is gone: another instance's owed low may now apply
}

void Renderer::silenceInstance(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  if (RouteEntry* re = routeEntryOf(id)) re->manual = 0;   // M6: the Trigger buttons go with the gates
  const ClockEntry* e = entryOf(id);
  // Phase D fixes D (the discard invariant, renderer.h): a gate command it drops still names a port the instance drives
  // as a gate; that port goes low as a gate now (through the leases: a port no longer its own is left alone), even while
  // it still holds a CV level (a CV output its settings turned into a gate, whose low is the command being dropped).
  for (int i = 0; i < nPending_; ++i)
    if (pending_[i].instanceId == id && pending_[i].type == CommandType::SetGate) lowerDiscardedGate(pending_[i]);
  // Phase D fixes E: every port the instance's current grant names as a gate goes low, whatever it last held (a CV level
  // its new role made a gate, its low dropped by a later grant), except its clock's lines.
  // Phase D fixes F: each through lowerGate, the ordinary fenced gate-low of the current grant (owed while an earlier
  // holder's overlapping lease fences it).
  if (const Lease* L = effectiveLease(id)) {
    const PortSet gates = L->mask & L->gates;
    for (int o = 0; o < ports_; ++o)
      if (gates.test(o) && !(e && drivenBy(*e, portOfOrdinal(o)))) lowerGate(id, o);
  }
  int keep = 0;
  for (int i = 0; i < nPending_; ++i)
    if (!(pending_[i].instanceId == id && isDeadline(pending_[i].type))) pending_[keep++] = pending_[i];
  nPending_ = keep;   // the gates its clock loop drives are the loop's: a stop Transport (which the io thread
                                       // applies before silenceInstance for a suspended slot) lowers them through the clock; a
                                       // Silence alone leaves a running clock's run line high (lowered here, the loop's cached
                                       // outputs would still say "high" and the line would stay low until the next stop)
  // Its own ports: a pending rise is its own pending command (discarded with the others); a gate it set goes low, through
  // lowerGate for a leased instance (phase D fixes F: the ordinary fenced gate-low; an unleased one, M1's and the tests'
  // default, writes it as before); a CV level holds, a slew in flight freezes: nothing moves while suspended.
  const bool leased = effectiveLease(id) != nullptr;
  for (int o = 0; o < ports_; ++o) {
    if (levelOwner_[size_t(o)] != id) continue;
    if (e && drivenBy(*e, portOfOrdinal(o))) continue;
    riseAt_[size_t(o)] = kNoRise;
    Level& L = out_[size_t(o)];
    if (isGate(o) || L.gate) {
      if (leased) lowerGate(id, o);
      else if (isGate(o)) gateBits_.reset(o);
      else setGate(portOfOrdinal(o), false);
      continue;
    }
    L.target = L.level;
    L.step = 0.0;
  }
}

void Renderer::lowerGate(uint32_t id, int o) noexcept RB_NONBLOCKING {
  Lease* L = leaseOf(id);
  if (!L || !effectiveLease(id) || o < 0 || o >= ports_ || !L->mask.test(o)) return;
  Command low;
  low.type = CommandType::SetGate;
  low.instanceId = id;
  low.revision = L->revision;
  low.port = portOfOrdinal(o);
  low.value = 0.f;
  if (portFenced(id, L->revision, low.port)) {   // only another instance's overlapping lease can fence it here
    L->owedLows.set(o);
    return;
  }
  L->owedLows.reset(o);
  apply(low, 0);   // the ordinary path: owner, the level's revision, the pending rise cancelled
}

void Renderer::settleOwedLows() noexcept RB_NONBLOCKING {
  for (Lease& L : leases_) {
    if (L.id == 0 || L.owedLows.none()) continue;
    for (int o = 0; o < ports_; ++o)
      if (L.owedLows.test(o) && !portFenced(L.id, L.revision, portOfOrdinal(o))) lowerGate(L.id, o);
  }
}

void Renderer::lowerDiscardedGate(const Command& c) noexcept RB_NONBLOCKING {
  if (c.type != CommandType::SetGate || c.instanceId == 0) return;
  if (const ClockEntry* e = entryOf(c.instanceId); e && drivenBy(*e, c.port)) return;   // its clock's line, not a gate of its own
  Command low = c;
  low.value = 0.f;
  low.flags = 0;
  apply(low, low.dueSample);   // fenced like any gate command of its revision
}

void Renderer::cutInstance(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  dropTransports(id);    // the clock runs on from its last applied anchor (a timeline hold's rule, Task 12c)
  silenceInstance(id);   // every pending deadline dropped, the ports its gate commands name low, its gates low
}

bool Renderer::hasPendingDueHost(uint32_t id) const noexcept RB_NONBLOCKING {
  for (int i = 0; i < nPending_; ++i)
    if (pending_[i].instanceId == id && pending_[i].timeBase == TimeBase::DueHost) return true;
  return false;
}

void Renderer::holdTransports(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  for (int i = 0; i < nPending_; ++i)
    if (pending_[i].instanceId == id && pending_[i].type == CommandType::Transport && pending_[i].running) {
      pending_[i].running = 0;
      pending_[i].flags = uint8_t(pending_[i].flags | kTransportHold);   // M5: Live did not stop: a route entry keeps its hold
    }
}

void Renderer::dropTransports(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  int keep = 0;
  for (int i = 0; i < nPending_; ++i)
    if (!(pending_[i].instanceId == id && pending_[i].type == CommandType::Transport)) pending_[keep++] = pending_[i];
  nPending_ = keep;
}

bool Renderer::apply(const Command& c, int64_t now) noexcept RB_NONBLOCKING {
  if (fenced(c)) { fenced_.fetch_add(1, std::memory_order_relaxed); return false; }
  bool accepted = true;   // false: a Transport without a clock entry, or one the clock refused
  switch (c.type) {
    case CommandType::SetCv:
      // Policy: a non-finite value is dropped (the level and its owner stay as they were); a finite one is
      // clamped to full scale, [-1, 1]. Device samples are never NaN, inf or beyond full scale.
      // slewMs <= 0, non-finite, or shorter than one frame: the level jumps.
      if (portOrdinal(c.port) >= 0 && portOrdinal(c.port) < ports_ && !isGate(portOrdinal(c.port)) && std::isfinite(c.value)) {
        const int o = portOrdinal(c.port);
        Level& L = out_[size_t(o)];
        L.target = double(std::min(1.f, std::max(-1.f, c.value)));
        L.raw = (c.flags & kSetCvRaw) != 0;
        L.gate = false;
        const bool pitch = (c.flags & kSetCvPitch) != 0 && std::isfinite(c.ppq);
        L.note = pitch ? c.ppq : 0.0;
        L.source = pitch ? kNoteLevel : kOtherLevel;
        const double frames = (std::isfinite(c.slewMs) && c.slewMs > 0.0) ? std::min(c.slewMs, kMaxSlewMs) * sampleRate_ / 1000.0 : 0.0;
        L.step = frames >= 1.0 ? 1.0 / frames : 0.0;
        if (L.step == 0.0) L.level = L.target;
        riseAt_[size_t(o)] = kNoRise;
        levelOwner_[size_t(o)] = c.instanceId;
        levelRevision_[size_t(o)] = c.revision;
        if (Lease* Ls = leaseOf(c.instanceId)) Ls->owedLows.reset(o);   // phase D fixes G: a newer command: the debt is obsolete
      }
      break;
    case CommandType::SetGate:
      if (portOrdinal(c.port) >= 0 && portOrdinal(c.port) < ports_) {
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
        if (!isGate(o)) levelRevision_[size_t(o)] = c.revision;
        if (Lease* Ls = leaseOf(c.instanceId)) Ls->owedLows.reset(o);   // phase D fixes G: a newer command: the debt is obsolete
      }
      break;
    case CommandType::Transport: {
      // M5: the instance's generators keep its transport whatever its role (design §6). Not counted in `accepted`, which
      // stays the clock entry's (lateAnchors counts a clock's late anchors only).
      if (RouteEntry* re = routeEntryOf(c.instanceId)) {
        if (c.flags & kTransportHold) {
          modTransportHold(re->transport);   // the io core's stop: no host numbers, the last tempo stays
        } else if (modTransportAccept(re->transport, TransportState{c.ppq, c.tempo, c.running != 0, c.dueSample, sampleRate_}) &&
                   c.running == 0) {
          re->transport.wasRunning = false;   // Live's own stop: a start in the same frame is still a start (as the clock's)
        }
      }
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
    case CommandType::SetGatePorts: {   // phase D fixes E: the gate identity of the grant that follows
      if (c.instanceId == 0) break;
      Lease* L = leaseOf(c.instanceId);
      if (!L) {   // before the first grant: an entry without a lease (mask 0, revision 0: no effective lease) to carry it
        for (Lease& f : leases_) if (f.id == 0) { L = &f; break; }
        if (!L) { refused_.fetch_add(1, std::memory_order_relaxed); break; }
        *L = Lease{};
        L->id = c.instanceId;
      }
      L->nextGates = c.ports;
      L->nextGatesRevision = c.revision;
      break;
    }
    case CommandType::SetLease: {
      if (c.instanceId == 0) break;
      Lease* L = leaseOf(c.instanceId);
      // A new lease shrinks from every port (an unleased sender has no effectiveLease(): no entry, or the empty 0/0 one): what the sender drove
      // unleased outside the grant goes too.
      const PortSet previous = effectiveLease(c.instanceId) ? L->mask : PortSet::all();
      if (!L) {
        for (Lease& f : leases_) if (f.id == 0) { L = &f; break; }
        if (!L) { refused_.fetch_add(1, std::memory_order_relaxed); break; }   // cannot happen: one lease per slot
        L->id = c.instanceId;
      }
      const PortSet leaving = previous & ~c.ports;
      int keep = 0;   // every pending deadline of the sender from another grant goes: it was built from older settings
      for (int i = 0; i < nPending_; ++i) {
        const Command& p = pending_[i];
        const bool drop = p.instanceId == c.instanceId && isDeadline(p.type) && p.revision != c.revision;
        if (!drop) pending_[keep++] = pending_[i];
      }
      nPending_ = keep;
      if (ClockEntry* e = entryOf(c.instanceId)) dropClockPortsIn(*e, leaving);   // the entry stays; its flags there go
      for (int o = 0; o < ports_; ++o) {
        if (!leaving.test(o) || levelOwner_[size_t(o)] != c.instanceId) continue;
        clearLevel(o);
        levelOwner_[size_t(o)] = 0;
      }
      // A leased port has one driver (design §14): every unleased other instance loses the granted ports. They leave
      // its clock entry's flags (the entry stays, its revision reads 0); a level or pending rise it owns there is
      // cleared. Owner guard: only what the other instance owns goes, the sender's own levels on the granted ports
      // stay. Another leased instance is never touched: its lease is its own to shrink, and an overlap fences both
      // (portFenced) until it does. At most 16 x kMaxPorts steps, on the control path only.
      for (ClockEntry& e : clocks_)
        if (e.id != 0 && e.id != c.instanceId && unleased(e.id)) dropClockPortsIn(e, c.ports);
      for (int o = 0; o < ports_; ++o) {
        if (!c.ports.test(o)) continue;
        const uint32_t owner = levelOwner_[size_t(o)];
        if (owner == 0 || owner == c.instanceId || !unleased(owner)) continue;
        clearLevel(o);
        levelOwner_[size_t(o)] = 0;
      }
      L->mask = c.ports;
      if (L->revision != c.revision) L->owedLows = PortSet{};   // phase D fixes F: owed under the grant it replaces: gone
      L->revision = c.revision;
      L->gates = L->nextGatesRevision == c.revision ? L->nextGates : PortSet{};   // phase D fixes E: its gate identity
      settleOwedLows();   // phase D fixes F: a shrink may have opened another instance's owed low
      break;
    }
    case CommandType::Silence:   // the io thread applies it itself (IoCore::render, Task 7); here it is a no-op
      break;
    case CommandType::SetRoutes:   // the io thread hands the bank over itself (setRoutes); here it is a no-op
      break;
    case CommandType::ModTrigger:   // M6: the editor's Trigger buttons, the whole state (no entry yet: nothing to hold)
      if (RouteEntry* re = routeEntryOf(c.instanceId)) re->manual = uint8_t(c.flags & ((1u << kEnvelopes) - 1));
      break;
    case CommandType::None: break;
  }
  return accepted;
}

void Renderer::writeFrame(int f, float* const* chans, int nChans) noexcept RB_NONBLOCKING {
  // M7: the level ports this renderer places on a channel (outputVolts_ of every other port stays NaN: setOutputTable,
  // reset), then each ES-5 encoder's words from its six headers (gate bits and multiplexer bytes: writeEncoders; never trimmed).
  for (int k = 0; k < nLevelPorts_; ++k) {
    const int i = levelPorts_[size_t(k)];
    const DeviceOutputTable::Port& p = table_.port[size_t(i)];
    const int ch = p.channel;
    if (ch >= nChans) {
      outputVolts_[size_t(i)] = std::numeric_limits<float>::quiet_NaN();
      continue;
    }
    const Level& L = out_[size_t(i)];
    bool raw = L.raw;
    float v = 0.f;
    if (bindings_[size_t(i)].kind != Bind::None) {   // M4: a route bank's output (the class comment)
      bool clipped = false;
      v = routedLevel(i, L, clipped, raw);
      if (clipped) {
        outputClips_.set(i);
        routes_[size_t(bindings_[size_t(i)].entry)].clips |= liveTo_[size_t(i)];   // only the routes that add something
      }
    } else {
      const float level = float(L.level);   // the one cast to float
      v = std::min(1.f, std::max(-1.f, L.raw ? level : level * p.scale + p.offset));
    }
    // Decision 56: the engine's levels are nominal (volts x kFsPerVolt); the port's own full scale applies here, after
    // the trim, and clamps there (v then reads back what the jack carries). A 10 V port's gain is exactly 1: nothing
    // changes, bit for bit.
    if (p.gain != 1.f) {
      float d = v * p.gain;
      if (d > 1.f || d < -1.f) {
        d = d > 1.f ? 1.f : -1.f;
        v = d / p.gain;
        outputClips_.set(i);
        if (bindings_[size_t(i)].kind != Bind::None) routes_[size_t(bindings_[size_t(i)].entry)].clips |= liveTo_[size_t(i)];
      }
      chans[ch][f] = d;
    } else {
      chans[ch][f] = v;
    }
    // M6: the volts the output is meant to carry: the trim undone (a raw level is written untrimmed), x 10 V.
    const double scale = double(p.scale);
    const double fraction = raw || scale == 0.0 ? double(v) : (double(v) - double(p.offset)) / scale;
    outputVolts_[size_t(i)] = float(fraction / kFsPerVolt);
  }
  // M7 (review round 1): a routed ESX-8CV output's level, every frame (its fade steps per frame); cvCode converts it
  // when the multiplexer reaches its DAC. outputVolts_ stays NaN for Cv12 ports (Decision 22).
  for (int k = 0; k < nCv12Ports_; ++k) {
    const int i = cv12Ports_[size_t(k)];
    if (bindings_[size_t(i)].kind == Bind::None) continue;
    bool clipped = false, raw = false;
    cv12Routed_[size_t(i)] = routedLevel(i, out_[size_t(i)], clipped, raw);
    if (clipped) {
      outputClips_.set(i);
      routes_[size_t(bindings_[size_t(i)].entry)].clips |= liveTo_[size_t(i)];
    }
  }
  writeEncoders(f, chans, nChans, false);
}

uint16_t Renderer::cvCode(int e, int h, int dac) const noexcept RB_NONBLOCKING {
  const int o = cvPorts_[size_t(e)][size_t(h)][size_t(dac)];
  if (o < 0) return kCv12Zero;
  const Level& L = out_[size_t(o)];
  const DeviceOutputTable::Port& p = table_.port[size_t(o)];
  // After the output's trim; a routed output's value is the routes' algebra on that level (writeFrame, this frame).
  const double fraction = bindings_[size_t(o)].kind != Bind::None ? double(cv12Routed_[size_t(o)])
                        : L.raw ? L.level : L.level * double(p.scale) + double(p.offset);
  return cv12Code(fraction / kFsPerVolt, cv12RangeVolts(CvRange(p.range)));
}

void Renderer::writeEncoders(int f, float* const* chans, int nChans, bool flushing) noexcept RB_NONBLOCKING {
  // Design §7.2, §7.3: six header bytes per encoder: the gate ports' bits (gate n in bit n-1, design §2), an ESX-8CV's
  // multiplexer byte. Flushing (the encoder shutdown): only encoders with an ESX-8CV, their gates at 0, every DAC 2048.
  for (int e = 0; e < table_.es5Count; ++e) {
    const DeviceOutputTable::Es5& x = table_.es5[size_t(e)];
    bool cv = false;
    for (HeaderKind k : x.header) cv = cv || k == HeaderKind::Cv;
    if (flushing && !cv) continue;
    uint8_t h[6] = {0, 0, 0, 0, 0, 0};
    for (int k = 0; k < 6; ++k) {
      if (x.header[size_t(k)] == HeaderKind::Gates && !flushing) {
        for (int b = 0; b < 8; ++b) {
          const int o = es5Gates_[size_t(e)][size_t(k)][size_t(b)];
          if (o >= 0 && gateBits_.test(o)) h[k] = uint8_t(h[k] | (1u << b));
        }
      } else if (x.header[size_t(k)] == HeaderKind::Cv) {
        Cv12Mux& m = mux_[size_t(e)][size_t(k)];
        if (!flushing)
          if (const int d = m.dacDue(); d >= 0) m.setCode(d, cvCode(e, k, d));
        h[k] = m.step();
      }
    }
    if (x.left >= 0 && x.left < nChans) chans[x.left][f] = es5::leftWord(h[0], h[1], h[2]);
    if (x.rightUsed && x.right >= 0 && x.right < nChans) chans[x.right][f] = es5::rightWord(h[3], h[4], h[5]);
  }
}

uint64_t Renderer::routeKey(const Route& r) noexcept RB_NONBLOCKING {
  return uint64_t(r.id) | (uint64_t(r.source) << 16) | (uint64_t(uint8_t(r.dest)) << 24) | (uint64_t(r.index) << 32) |
         (uint64_t(uint8_t(r.mode)) << 40);
}

Renderer::RouteEntry* Renderer::routeEntryOf(uint32_t id) noexcept RB_NONBLOCKING {
  if (id == 0) return nullptr;
  for (RouteEntry& e : routes_) if (e.id == id) return &e;
  return nullptr;
}

void Renderer::setRoutes(uint32_t id, const RouteBank* bank) noexcept RB_NONBLOCKING {
  if (id == 0) return;
  RouteEntry* e = routeEntryOf(id);
  if (!bank) { if (e) *e = RouteEntry{}; return; }
  if (!e) {
    for (RouteEntry& f : routes_) if (f.id == 0) { e = &f; break; }
    if (!e) return;   // cannot happen: one entry per bridge slot, as the clocks
    *e = RouteEntry{};
    e->id = id;
    resetModulators(*e);
  } else if (bank->resetState) {
    resetModulators(*e);   // a recall: the generators restart; the transport stays the instance's
    e->manual = 0;         // M6: and the Trigger buttons, whose state the editor drew before the load, let go
  }
  stateScratch_ = e->state;
  keyScratch_ = e->key;
  voiceScratch_ = e->voiceState;
  const int n = std::min(std::max(bank->count, 0), kRouteBankCapacity);
  for (int i = 0; i < kRouteBankCapacity; ++i) {
    e->state[size_t(i)] = RouteState{};
    if (i < kMaxRoutesPerInstance) e->voiceState[size_t(i)].fill(RouteState{});
    e->key[size_t(i)] = 0;
    if (i >= n) continue;
    const uint64_t k = routeKey(bank->routes[size_t(i)]);
    e->key[size_t(i)] = k;
    if (bank->resetState) continue;
    for (int j = 0; j < kRouteBankCapacity; ++j)
      if (keyScratch_[size_t(j)] == k) {
        e->state[size_t(i)] = stateScratch_[size_t(j)];
        if (i < kMaxRoutesPerInstance && j < kMaxRoutesPerInstance) e->voiceState[size_t(i)] = voiceScratch_[size_t(j)];
        break;
      }
  }
  e->bank = bank;
}

void Renderer::resetModulators(RouteEntry& e) noexcept RB_NONBLOCKING {
  for (int n = 0; n < kLfos; ++n) resetLfo(e.lfo[size_t(n)], lfoSeed(e.id, n));
  for (auto& copies : e.env) copies.fill(EnvState{});
  e.lfoVolts.fill(0.0);
  for (auto& v : e.envVolts) v.fill(0.0);
}

bool Renderer::gateHigh(uint32_t id, int o) const noexcept RB_NONBLOCKING {
  if (o < 0 || o >= ports_ || id == 0 || levelOwner_[size_t(o)] != id) return false;   // another instance's gate is not this voice's
  if (isGate(o)) return gateBits_.test(o);
  const Level& L = out_[size_t(o)];
  return L.gate && L.level > 0.25;   // setGate: 0.5 high, 0 low
}

void Renderer::stepModulators(int64_t s, int f, const RouteInputs& in) noexcept RB_NONBLOCKING {
  for (RouteEntry& e : routes_) {
    if (e.id == 0 || !e.bank) continue;
    const RouteBank& b = *e.bank;
    // M1's liveness rule, as a hold: Live stopped calling the device, it did not stop (the process watchdog's suspension
    // comes after the window, M4 fixes "Notes for M5"), so the first running Transport after it is not a start.
    if (e.transport.live && s - e.transport.lastSample > livenessFrames_) modTransportHold(e.transport);
    const ModClock c = modClockAt(e.transport, s, sampleRate_);
    uint8_t gates = 0;
    for (int v = 0; v < kRouteVoices; ++v)
      if (gateHigh(e.id, b.voice[size_t(v)].gate)) gates = uint8_t(gates | (1u << v));
    const bool noteOn = (gates & ~e.gates) != 0;   // a gate rising: a note-on, or a retrigger's rise after its gap
    e.gates = gates;
    for (int n = 0; n < kLfos; ++n) e.lfoVolts[size_t(n)] = stepLfo(e.lfo[size_t(n)], b.mod.lfo[size_t(n)], c, noteOn);
    for (int n = 0; n < kEnvelopes; ++n) {
      const EnvSettings& es = b.mod.env[size_t(n)];
      if (es.trigger == EnvTrigger::Gate) {   // one copy per voice, each on its own gate
        // A trigger change to Gate: every voice's copy takes over from the shared one (its stage and level), then reads
        // its own gate (stepEnv: low releases, high runs on).
        if (e.env[size_t(n)][0].stepped && e.env[size_t(n)][0].trigger != EnvTrigger::Gate)
          for (int v = 1; v < kRouteVoices; ++v) e.env[size_t(n)][size_t(v)] = e.env[size_t(n)][0];
        for (int v = 0; v < kRouteVoices; ++v) {
          EnvInputs gv;
          gv.gate = (gates & (1u << v)) != 0;
          gv.manual = (e.manual & (1u << n)) != 0;   // M6: the Trigger button: every voice copy
          e.envVolts[size_t(n)][size_t(v)] = stepEnv(e.env[size_t(n)][size_t(v)], es, c, gv);
        }
        continue;
      }
      EnvInputs ei;
      ei.manual = (e.manual & (1u << n)) != 0;   // M6: the Trigger button (an Input envelope; Loop and Grid ignore it)
      if (es.trigger == EnvTrigger::Input) {
        const int i = es.input - 1;
        // A non-finite sample reads low: here when the io core substituted 0 V for it (in.nonFinite, the whole cycle),
        // in stepEnv when one arrives as it is.
        const bool delivered = i >= 0 && i < kRouteInputs && (in.valid & (1u << i)) && in.volts[size_t(i)] != nullptr &&
                               !(in.held & (1u << i)) && !(in.nonFinite & (1u << i));
        ei.inputValid = delivered;
        ei.inputVolts = delivered ? double(in.volts[size_t(i)][f]) : 0.0;
      }
      e.envVolts[size_t(n)][0] = stepEnv(e.env[size_t(n)][0], es, c, ei);
    }
  }
}

void Renderer::holdRoutes(uint32_t id, bool held) noexcept RB_NONBLOCKING {
  if (RouteEntry* e = routeEntryOf(id)) e->held = held;
}

uint32_t Renderer::routeClips(uint32_t id) const noexcept RB_NONBLOCKING {
  if (id == 0) return 0;
  for (const RouteEntry& e : routes_) if (e.id == id) return e.clips;
  return 0;
}

Renderer::ModValues Renderer::modValues(uint32_t id) const noexcept RB_NONBLOCKING {
  ModValues v;
  if (id == 0) return v;
  for (const RouteEntry& e : routes_) {
    if (e.id != id || !e.bank) continue;
    v.live = true;
    for (int n = 0; n < kLfos; ++n) {
      v.lfo[size_t(n)] = float(e.lfoVolts[size_t(n)]);
      v.lfoPhase[size_t(n)] = float(e.lfo[size_t(n)].y);
      v.lfoRate[size_t(n)] = float(e.lfo[size_t(n)].hz);
    }
    for (int n = 0; n < kEnvelopes; ++n) {
      double x = e.envVolts[size_t(n)][0];
      int copy = 0;   // M6: the copy whose stage and position go with the value (-1: none, idle at 0)
      if (e.bank->mod.env[size_t(n)].trigger == EnvTrigger::Gate) {
        // Routes read a Gate envelope as 0 V off a voice destination, and a bank without voices has none: the retained
        // copies of a role switched away from Voice are not shown.
        if (e.bank->voices > 0) {
          for (int c = 1; c < kRouteVoices; ++c)
            if (e.envVolts[size_t(n)][size_t(c)] > x) { x = e.envVolts[size_t(n)][size_t(c)]; copy = c; }
        } else {
          x = 0.0;
          copy = -1;
        }
      }
      v.env[size_t(n)] = float(x);
      v.envStage[size_t(n)] = copy >= 0 ? e.env[size_t(n)][size_t(copy)].stage : EnvStage::Idle;
      v.envPhase[size_t(n)] = copy >= 0 ? float(e.env[size_t(n)][size_t(copy)].u) : 0.f;
    }
  }
  return v;
}

void Renderer::tryBind(int out, int entry, Bind kind, int slot, PortSet& conflicts) noexcept RB_NONBLOCKING {
  if (out < 0 || out >= ports_) return;
  // M7: only a level this renderer writes binds: a level on a channel, or an ESX-8CV output of one of its encoders (review
  // round 1); never a gate, an ES-5 data output, an unmapped or another device's port.
  const DeviceOutputTable::Port& tp = table_.port[size_t(out)];
  const bool level = tp.kind == PortKind::Level && tp.channel >= 0;
  const bool cv12 = tp.kind == PortKind::Cv12 && tp.es5 >= 0 && tp.es5 < table_.es5Count;
  if (!tp.here || !(level || cv12)) return;
  const RouteEntry& e = routes_[size_t(entry)];
  const PortId port(out);
  bool stale = false;
  if (portFenced(e.id, e.bank->revision, port)) {
    // Fenced under the bank's revision but not under the lease in force: a re-grant kept the port (rev3 I2). The bank
    // stays bound to fade its routes out (routedLevel) until main republishes it. Any other fence drops it at once.
    const Lease* mine = effectiveLease(e.id);
    if (!mine || portFenced(e.id, mine->revision, port)) return;
    stale = true;
  }
  Binding& b = bindings_[size_t(out)];
  if (conflicts.test(out)) return;
  if (b.kind != Bind::None && b.entry != entry) {   // two banks name one output: neither drives it
    b = Binding{};
    conflicts.set(out);
    return;
  }
  if (b.kind != Bind::None) return;   // the same bank names it twice (two voices on one port): the first wins
  b = Binding{int8_t(entry), kind, uint8_t(slot), stale};
}

void Renderer::bindRoutes() noexcept RB_NONBLOCKING {
  bindings_.fill(Binding{});
  outputClips_.clear();
  PortSet conflicts;
  for (int k = 0; k < kMaxClocks; ++k) {
    RouteEntry& e = routes_[size_t(k)];
    e.clips = 0;
    if (e.id == 0 || !e.bank) continue;
    const RouteBank& b = *e.bank;
    for (int v = 0; v < kRouteVoices; ++v) tryBind(b.voice[size_t(v)].out, k, Bind::Pitch, v, conflicts);
    for (int v = 0; v < kRouteVoices; ++v) tryBind(b.voice[size_t(v)].aux, k, Bind::Aux, v, conflicts);
    for (int c = 0; c < kRouteCvSlots; ++c) tryBind(b.cv[size_t(c)].out, k, Bind::Cv, c, conflicts);
    for (int o = 0; o < kMixerOutputs; ++o) tryBind(b.mixerOutput[size_t(o)], k, Bind::Mixer, o, conflicts);   // M7: slot o
  }
  for (int o = 0; o < ports_; ++o) {
    const Binding& b = bindings_[size_t(o)];
    // The binding's instance, kind and slot (not its staleness): a change of any (a voice moved to another port of the
    // same instance, a port that turned from a voice into a CV slot) is a new binding, and it fades in.
    const uint64_t owner = b.kind == Bind::None ? 0
                                                : uint64_t(routes_[size_t(b.entry)].id) | (uint64_t(uint8_t(b.kind)) << 32) |
                                                      (uint64_t(b.slot) << 40);
    if (owner != bindingOwner_[size_t(o)]) outFade_[size_t(o)] = 0.0;
    bindingOwner_[size_t(o)] = owner;
  }
  // Each route's outputs (bound to its own bank, of the kind and slot it names) and its slew step at this rate.
  for (int k = 0; k < kMaxClocks; ++k) {
    const RouteEntry& e = routes_[size_t(k)];
    if (e.id == 0 || !e.bank) continue;
    const RouteBank& b = *e.bank;
    const int n = std::min(std::max(b.count, 0), kRouteBankCapacity);
    for (int i = 0; i < n; ++i) {
      const Route& r = b.routes[size_t(i)];
      PortSet outs;
      auto reach = [&](int out, Bind kind, int slot) noexcept RB_NONBLOCKING {
        if (out < 0 || out >= ports_) return;
        const Binding& bd = bindings_[size_t(out)];
        if (bd.entry == k && bd.kind == kind && bd.slot == slot) outs.set(out);
      };
      switch (r.dest) {
        case RouteDest::VoicePitch:
        case RouteDest::VoiceFine:
          if (r.index == 0) {
            for (int v = 0; v < b.voices && v < kRouteVoices; ++v) reach(b.voice[size_t(v)].out, Bind::Pitch, v);
          } else if (r.index <= kRouteVoices) {
            reach(b.voice[size_t(r.index - 1)].out, Bind::Pitch, r.index - 1);
          }
          break;
        case RouteDest::CvLevel:
          if (r.index >= 1 && r.index <= kRouteCvSlots) reach(b.cv[size_t(r.index - 1)].out, Bind::Cv, r.index - 1);
          break;
        case RouteDest::Mixer:   // M7: the route's slot, on the output the bank holds there
          if (r.index >= 1 && r.index <= kMixerOutputs) reach(b.mixerOutput[size_t(r.index - 1)], Bind::Mixer, r.index - 1);
          break;
        case RouteDest::VoiceAux:
          if (r.index == 0) {
            for (int v = 0; v < b.voices && v < kRouteVoices; ++v) reach(b.voice[size_t(v)].aux, Bind::Aux, v);
          } else if (r.index <= kRouteVoices) {
            reach(b.voice[size_t(r.index - 1)].aux, Bind::Aux, r.index - 1);
          }
          break;
        case RouteDest::None: break;
      }
      routeOuts_[size_t(k)][size_t(i)] = outs;
      routeSlew_[size_t(k)][size_t(i)] = routeSlewStep(routeUnit(r.dest, r.mode), double(r.slewMs), sampleRate_);
    }
  }
}

namespace {
// One route's contribution into an output's sums, by destination (design §3: routes onto one destination add).
void addTo(OutputSums& s, const Route& r, double c) noexcept RB_NONBLOCKING {
  switch (r.dest) {
    case RouteDest::VoicePitch: if (r.mode == PitchMode::Raw) s.volts += c; else s.notes += c; break;
    case RouteDest::VoiceFine: s.notes += c / 100.0; break;
    case RouteDest::CvLevel: s.percent += c; break;
    case RouteDest::Mixer:
    case RouteDest::VoiceAux: s.volts += c; break;   // M5: the Aux output is summed in volts, as the Mixer
    case RouteDest::None: break;
  }
}
bool voiceDest(RouteDest d) noexcept RB_NONBLOCKING {
  return d == RouteDest::VoicePitch || d == RouteDest::VoiceFine || d == RouteDest::VoiceAux;
}
int voicePort(const RouteBank& b, RouteDest d, int v) noexcept RB_NONBLOCKING {
  return d == RouteDest::VoiceAux ? b.voice[size_t(v)].aux : b.voice[size_t(v)].out;
}
}  // namespace

void Renderer::stepRoutes(int f, const RouteInputs& in) noexcept RB_NONBLOCKING {
  sums_.fill(OutputSums{});
  liveTo_.fill(0);
  for (int k = 0; k < kMaxClocks; ++k) {
    RouteEntry& e = routes_[size_t(k)];
    if (e.id == 0 || !e.bank) continue;
    const RouteBank& b = *e.bank;
    const int n = std::min(std::max(b.count, 0), kRouteBankCapacity);
    for (int i = 0; i < n; ++i) {
      const Route& r = b.routes[size_t(i)];
      const UnitInfo u = routeUnit(r.dest, r.mode);
      const double slew = routeSlew_[size_t(k)][size_t(i)];
      const PortSet& outs = routeOuts_[size_t(k)][size_t(i)];
      const int m = envOfSource(r.source);
      const bool perVoice = m >= 0 && b.mod.env[size_t(m)].trigger == EnvTrigger::Gate;
      if (m >= 0 && voiceDest(r.dest)) {
        // M5: an envelope onto a voice destination runs one chain per voice: voice `index` alone, or (all voices) every
        // voice 1..4, each through its own chain state and onto its own output only, while the bank has that voice (a
        // voice the bank drops keeps stepping, so it comes back on its chain's present level, not a frozen one). A Gate
        // envelope gives each voice its own copy, any other trigger every voice the shared one; the chains run either
        // way, so a trigger change to or from Gate carries on each voice's own slew and fade instead of stepping onto
        // another voice's. A voice adds only through its own binding: should two voices share a port (claims keep them
        // apart), the first binds it and it alone writes there, as for M4's pitch.
        const bool all = r.index == 0;
        const int first = all ? 0 : r.index - 1;
        const int last = all ? kRouteVoices - 1 : std::min(r.index - 1, kRouteVoices - 1);
        const int voices = std::min(b.voices, kRouteVoices);
        const bool sound = r.on && !e.held;
        for (int v = first; v <= last; ++v) {
          RouteState* st = &e.state[size_t(i)];
          if (all && v > 0) {
            // voiceState covers bank indices 0..kMaxRoutesPerInstance-1: a Voice bank has no Mixer routes (its
            // mixerOutput slots are all -1), so normaliseBank leaves its at most kMaxRoutesPerInstance routes there. A voice route
            // further on (a hand-made bank with Mixer routes ahead of it) runs voice 1's chain alone.
            if (i >= kMaxRoutesPerInstance) break;
            st = &e.voiceState[size_t(i)][size_t(v - 1)];
          }
          const double x = e.envVolts[size_t(m)][size_t(perVoice ? v : 0)];
          const double c = stepRoute(*st, r, u, true, x, slew, fadeStep_, sound);
          const int o = voicePort(b, r.dest, v);
          if (c == 0.0 || (all && v >= voices) || !outs.test(o)) continue;
          if (bindings_[size_t(o)].slot != v) continue;   // a port two voices share: the first voice's binding, its chain alone
          liveTo_[size_t(o)] |= 1u << i;
          addTo(sums_[size_t(o)], r, c);
        }
        continue;
      }
      bool valid = false, inputHeld = false;
      double sample = 0.0;
      if (isInputSource(r.source)) {
        const int src = inputOfSource(r.source);   // M7: the device-local input
        valid = src < kRouteInputs && (in.valid & (1u << src)) && in.volts[size_t(src)] != nullptr;
        sample = valid ? double(in.volts[size_t(src)][f]) : 0.0;
        inputHeld = src < kRouteInputs && (in.held & (1u << src)) != 0;
      } else if (const int l = lfoOfSource(r.source); l >= 0) {   // M5: a generator is always delivered
        valid = true;
        sample = e.lfoVolts[size_t(l)];
      } else if (m >= 0) {
        valid = true;
        sample = perVoice ? 0.0 : e.envVolts[size_t(m)][0];   // a Gate envelope off a voice destination: no gate, 0 V
      }
      const double volts = std::isfinite(sample) ? sample : 0.0;   // never a NaN in the quantizer or the sum (rev3 M3)
      const bool sound = r.on && !e.held && valid && !inputHeld;
      const double c = stepRoute(e.state[size_t(i)], r, u, valid, volts, slew, fadeStep_, sound);
      if (c == 0.0 || outs.none()) continue;
      for (int w = 0; w < 2; ++w)
        for (uint64_t bits = outs.w[size_t(w)]; bits != 0; bits &= bits - 1) {   // M7: each output the route reaches
          const int o = w * 64 + __builtin_ctzll(bits);
          liveTo_[size_t(o)] |= 1u << i;
          addTo(sums_[size_t(o)], r, c);
        }
    }
  }
}

float Renderer::routedLevel(int i, const Level& L, bool& clipped, bool& raw) noexcept RB_NONBLOCKING {
  raw = L.raw;
  const Binding& bd = bindings_[size_t(i)];
  const RouteBank& b = *routes_[size_t(bd.entry)].bank;
  const float scale = table_.port[size_t(i)].scale, offset = table_.port[size_t(i)].offset;
  // The output's own fade: a voice's pitch only while its level is a note of the algebra the bank names (a table level
  // is raw, a Linear one is not: rev3 I1) and the voice is not calibrating; none while the binding is stale.
  const bool notePath = bd.kind == Bind::Pitch && L.source == kNoteLevel && L.raw == b.voice[bd.slot].useTable;
  const bool sumOnly = bd.kind == Bind::Mixer || bd.kind == Bind::Aux;   // M5: a voice's Aux output is written as a Mixer's
  const bool engaged = !heldOutputs_.test(i) && !bd.stale &&
                       (bd.kind == Bind::Pitch ? (notePath && !b.voice[bd.slot].calibrating)
                                               : sumOnly || (!L.raw && !L.gate));
  double& g = outFade_[size_t(i)];
  // A stale Mixer binding yields to the new grant: once a command of a grant after the bank's (the one in force, or an
  // earlier re-grant that kept the port while the bank stayed stale; an instance's revisions only grow) has set the
  // output (a level, a gate, its clock), the output is no longer a Mixer, so its fading sum is dropped and that level is
  // written as in M3. Any other level (of the bank's grant or older, or cleared) is a leftover: the sum fades to 0 and
  // the output stays the Mixer's, at 0, until the bank is republished (Codex E1). A stale voice pitch or CV slot needs
  // no such test: its level is the base its routes add to, and they add (fading out) only while that level is still of
  // the binding's kind (a note of its algebra, a plain CV level), else M3 below.
  const bool yielded = bd.stale && sumOnly && levelOwner_[size_t(i)] == routes_[size_t(bd.entry)].id &&
                       levelRevision_[size_t(i)] > b.revision;
  const double goal = engaged ? 1.0 : 0.0;
  g = yielded ? 0.0 : std::fabs(g - goal) <= fadeStep_ * (1.0 + 1e-9) ? goal : g + (goal > g ? fadeStep_ : -fadeStep_);
  OutputSums s = sums_[size_t(i)];
  s.notes *= g;
  s.volts *= g;
  s.percent *= g;
  const bool routed = s.notes != 0.0 || s.volts != 0.0 || s.percent != 0.0;
  bool clamp = false;
  float v = 0.f;
  // Nothing reaches a pitch or CV output now (an empty bank, every route faded out, the output's fade at zero): its
  // M3 value below, bit for bit, saturated notes and non-identity trims included. A Mixer output has no other value.
  // A stale Mixer that yielded writes the output's level instead, until the bank is republished.
  if (routed || (sumOnly && !yielded)) switch (bd.kind) {
    case Bind::Pitch:
      if (!notePath) break;   // not a note, or not of the bank's algebra: written as before, below
      raw = b.voice[bd.slot].useTable;   // M6 (outputVolts): a table's fraction is written untrimmed
      v = b.voice[bd.slot].useTable ? pitchThroughTable(b.voice[bd.slot].table, L.note, s, scale, clamp)
                                    : pitchLinear(L.note, s, scale, offset, clamp);
      if (routed) clipped = clamp;
      return v;
    case Bind::Cv:
      if (L.raw || L.gate) break;
      raw = false;
      v = cvSlotLevel(L.level, s, b.cv[bd.slot].range, scale, offset, clamp);
      if (routed) clipped = clamp;
      return v;
    case Bind::Mixer:
    case Bind::Aux:
      raw = false;
      v = mixerLevel(s, scale, offset, clamp);
      if (routed) clipped = clamp;
      return v;
    case Bind::None: break;
  }
  const float level = float(L.level);
  v = L.raw ? level : level * scale + offset;
  return std::min(1.f, std::max(-1.f, v));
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
  return render(start, nFrames, chans, nChans, RouteInputs{});
}

bool Renderer::render(int64_t start, int nFrames, float* const* chans, int nChans, const RouteInputs& inputs) noexcept RB_NONBLOCKING {
  if (nFrames <= 0) return false;   // the HAL caller guarantees nFrames > 0; this only makes a broken call harmless
  // Channels we do not own are always zero (the HAL sums IOProc outputs; ours must add nothing there).
  for (int ch = 0; ch < nChans; ++ch)
    if (ch >= kMaxDeviceChannel || !ownedChannel_[size_t(ch)]) std::fill(chans[ch], chans[ch] + nFrames, 0.f);
  if (silenced_.load(std::memory_order_acquire)) {
    if (!wasSilenced_) {   // M7 (design §7.3): the encoder shutdown begins: 2048 to every DAC, the round in progress and two more
      wasSilenced_ = true;
      flushLeft_ = 0;
      if (anyCv_) {
        for (auto& e : mux_)
          for (Cv12Mux& m : e) {
            m.setAll(kCv12Zero);
            flushLeft_ = std::max(flushLeft_, m.framesToRoundEnd() + 2 * kCv12Round);
          }
      }
    }
    reset();
    for (int ch = 0; ch < nChans; ++ch) std::fill(chans[ch], chans[ch] + nFrames, 0.f);
    const int flushFrames = std::min(flushLeft_, nFrames);
    for (int f = 0; f < flushFrames; ++f) writeEncoders(f, chans, nChans, true);
    flushLeft_ -= flushFrames;
    // M6 (Codex gate 2 #3): the readouts follow the zeros written (writeFrame's rules: the trim undone, no volts for a
    // port not written as a level).
    for (int k = 0; k < nLevelPorts_; ++k) {
      const int i = levelPorts_[size_t(k)];
      const DeviceOutputTable::Port& p = table_.port[size_t(i)];
      const double scale = double(p.scale);
      outputVolts_[size_t(i)] = p.channel >= nChans ? std::numeric_limits<float>::quiet_NaN()
                              : scale == 0.0 ? 0.f
                                             : float(-double(p.offset) / scale / kFsPerVolt);
    }
    return flushFrames == 0;   // all zeros only once the flush is out
  }
  wasSilenced_ = false;
  // Control commands carry dueSample 0, so they always apply at frame 0 and never count as late.
  sortPending();
  heldOutputs_ = inputs.heldOutputs;
  bindRoutes();   // M4: the leases are this cycle's (control commands applied at the drain, before this call)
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
    for (int o = 0; o < ports_; ++o) {   // retriggered gates whose gap has passed rise now
      if (riseAt_[size_t(o)] == kNoRise || riseAt_[size_t(o)] > s) continue;
      riseAt_[size_t(o)] = kNoRise;
      // Phase D fixes F: the rise is the owner's gate-on, fenced as one at its current grant (another instance's
      // overlapping lease now holds the port: it does not fire).
      const uint32_t ow = levelOwner_[size_t(o)];
      if (const Lease* L = effectiveLease(ow); L && portFenced(ow, L->revision, portOfOrdinal(o))) continue;
      setGate(portOfOrdinal(o), true);
    }
    for (int o = 0; o < ports_; ++o) {   // slews: at most one step per frame, snapping onto the target (the tolerance absorbs double rounding from a re-aimed ramp)
      Level& L = out_[size_t(o)];
      if (L.step <= 0.0 || L.level == L.target) continue;
      const double d = L.target - L.level;
      L.level = std::fabs(d) <= L.step * (1.0 + 1e-9) ? L.target : L.level + (d > 0.0 ? L.step : -L.step);
    }
    for (ClockEntry& e : clocks_) {
      if (e.id == 0) continue;
      bool timedOut = false;
      if (e.transportLive && s - e.lastTransportSample > livenessFrames_) {
        e.clock.stop();   // the host stopped calling this instance: stop its clock, whatever its last transport said
        e.transportLive = false;
        timedOut = true;
      }
      const ClockOutputs o = e.clock.at(s);
      if (!o.run && e.last.run) ++(timedOut ? e.timeouts : e.stops);   // M7 Task 12d
      if ((e.portFlags & 1) && o.clock != e.last.clock) setClockGate(e, e.clockPort, o.clock);
      if ((e.portFlags & 2) && o.run != e.last.run) setClockGate(e, e.runPort, o.run);
      if ((e.portFlags & 4) && o.reset != e.last.reset) setClockGate(e, e.resetPort, o.reset);
      e.last = o;   // the entry owns the gates it drives: dropClockPorts() lowers only those still its own
    }
    stepModulators(s, f, inputs);   // M5: the generators, after the frame's commands (a Transport, a gate) and before the routes
    stepRoutes(f, inputs);
    writeFrame(f, chans, nChans);
  }
  // Keep not-yet-due commands for the next buffer.
  int keep = 0;
  for (int i = next; i < nPending_; ++i) pending_[keep++] = pending_[i];
  nPending_ = keep;
  return false;
}

}  // namespace rackbridge
