// The bridge singleton: instance slots and their rings, the port registry, the config file, the process-wide
// hardware lock and the CoreAudio client that renders every instance's commands on the io thread.
// Objective-C++ only for blocks and dispatch queues; no Objective-C objects. Builds with or without ARC (the
// bridge's CMake build compiles it without; the Xcode project may enable it).
#include "rackbridge/bridge/bridge.h"
#include <Block.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <thread>
#include <utility>

#if __has_feature(objc_arc)
#define RB_BLOCK_COPY(b) (b)
#define RB_BLOCK_RELEASE(b) ((void)0)
#define RB_QUEUE_RELEASE(q) ((void)0)
#else
#define RB_BLOCK_COPY(b) Block_copy(b)
#define RB_BLOCK_RELEASE(b) Block_release(b)
#define RB_QUEUE_RELEASE(q) dispatch_release(q)
#endif

namespace rackbridge::bridge {

namespace {

constexpr const char* kNoSlot = "no free instance slot (16 at most)";
constexpr const char* kNoDevice = "device disabled by RACKBRIDGE_NO_DEVICE";
constexpr const char* kLockHeld =
    "another RackBridge bridge owns the hardware (AU and VST3 in one set, or bridge_cli running?)";
constexpr const char* kRateChanged = "sample rate changed";   // CoreAudioClient's lastError() for a rate change

bool envFlag(const char* name) {
  const char* v = std::getenv(name);
  return v && *v && std::strcmp(v, "0") != 0;
}

uint64_t doubleBits(double d) noexcept { uint64_t u; std::memcpy(&u, &d, sizeof u); return u; }
double bitsDouble(uint64_t u) noexcept { double d; std::memcpy(&d, &u, sizeof d); return d; }

// Saturating add: an overflow lands beyond 2^53, which the renderer drops (and counts) instead of wrapping.
int64_t addClamped(int64_t a, int64_t b) noexcept {
  int64_t r = 0;
  if (__builtin_add_overflow(a, b, &r)) return a > 0 ? std::numeric_limits<int64_t>::max() : std::numeric_limits<int64_t>::min();
  return r;
}

bool readNominalRate(AudioDeviceID dev, double& rate) {
  const AudioObjectPropertyAddress a{kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  Float64 sr = 0;
  UInt32 size = sizeof sr;
  if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, &sr) != noErr) return false;
  rate = sr;
  return true;
}

const AudioObjectPropertyAddress kDevicesAddress{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                                 kAudioObjectPropertyElementMain};

// The device-list listener: a block on its own serial queue (refreshes Bridge::devices_ under the mutex).
struct DevicesListener {
  dispatch_queue_t queue{nullptr};
  AudioObjectPropertyListenerBlock block{nullptr};
};

// A client state change on its way from the control queue to the main thread.
struct ClientEvent {
  Bridge* bridge;
  std::shared_ptr<std::atomic<bool>> lifeline;
  uint32_t token;
  ClientState state;
  std::string error;
};

}  // namespace

const char* renderOrderName(RenderOrder o) {
  switch (o) {
    case RenderOrder::Unknown: return "unknown";
    case RenderOrder::AfterHost: return "after-host";
    case RenderOrder::BeforeHost: return "before-host";
  }
  return "unknown";
}

const char* clientStateName(ClientState s) {
  switch (s) {
    case ClientState::Stopped: return "stopped";
    case ClientState::Running: return "running";
    case ClientState::DeviceLost: return "lost";
    case ClientState::Error: return "error";
  }
  return "?";
}

std::string hardwareMapError(const HardwareMap& m, uint32_t deviceOutputs) {
  for (int i = 0; i < 8; ++i) {
    const int ch = m.es8OutChannel[size_t(i)];
    if (ch == -1) continue;   // not mapped
    if (ch < 0) return "ES-8 out " + std::to_string(i + 1) + " has an invalid device channel";
    if (uint32_t(ch) >= deviceOutputs)
      return "ES-8 out " + std::to_string(i + 1) + " is mapped to device output " + std::to_string(ch + 1) + ", but the device has " +
             std::to_string(deviceOutputs) + " outputs";
    for (int j = 0; j < i; ++j)
      if (m.es8OutChannel[size_t(j)] == ch)
        return "device output " + std::to_string(ch + 1) + " is mapped twice (ES-8 out " + std::to_string(j + 1) + " and out " +
               std::to_string(i + 1) + ")";
  }
  if (m.es5Enabled && m.es5Channel() < 0) return "the ES-5 is enabled but ES-8 out 7 (its data output) is not mapped";
  return {};
}

bool clockPortsValid(const Command& c) noexcept {
  if (c.flags & ~7u) return false;
  const PortId ports[3] = {c.port, c.port2, c.port3};
  for (int i = 0; i < 3; ++i) {
    if (!(c.flags & (1u << i))) continue;
    if (portOrdinal(ports[i]) < 0) return false;
    for (int j = 0; j < i; ++j)
      if ((c.flags & (1u << j)) && ports[j] == ports[i]) return false;
  }
  return true;
}

Bridge& Bridge::shared() {
  // Leaked on purpose: a static Bridge would be destroyed at exit or unload, and HAL calls from a static
  // destructor can hang the host on quit.
  static Bridge* const instance = new Bridge();
  return *instance;
}

Bridge::Bridge() {
  noDevice_ = envFlag("RACKBRIDGE_NO_DEVICE");
  std::lock_guard<std::mutex> g(mutex_);
  config_ = store_.load();
  applyReservationsLocked();
  if (noDevice_) return;   // no HAL call at all: not even enumeration
  devices_ = listOutputDevices();
  auto* l = new DevicesListener;
  l->queue = dispatch_queue_create("com.rackbridge.devices", DISPATCH_QUEUE_SERIAL);
  Bridge* const self = this;
  const std::shared_ptr<std::atomic<bool>> life = lifeline_;
  AudioObjectPropertyListenerBlock b = ^(UInt32, const AudioObjectPropertyAddress*) {
    if (!life->load(std::memory_order_acquire)) return;
    std::vector<DeviceInfo> fresh = listOutputDevices();   // outside the mutex: HAL calls can take a while
    std::lock_guard<std::mutex> g2(self->mutex_);
    self->devices_ = std::move(fresh);
  };
  l->block = RB_BLOCK_COPY(b);
  if (AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &kDevicesAddress, l->queue, l->block) != noErr) {
    RB_BLOCK_RELEASE(l->block);
    RB_QUEUE_RELEASE(l->queue);
    delete l;
    return;   // the cache is refreshed on every start that misses the device anyway
  }
  devicesListener_ = l;
}

// shared() never destroys the bridge, so this runs for nobody; it is kept correct in case that ever changes
// (main thread, never from a static destructor).
Bridge::~Bridge() {
  {
    std::lock_guard<std::mutex> g(mutex_);
    stopLocked();
  }
  lifeline_->store(false, std::memory_order_release);   // a main-thread continuation still queued does nothing
  if (auto* l = static_cast<DevicesListener*>(devicesListener_)) {
    AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject, &kDevicesAddress, l->queue, l->block);
    // Without holding mutex_ (the listener takes it): once this returns, no listener block is still running.
    dispatch_sync(l->queue, ^{});
    RB_BLOCK_RELEASE(l->block);
    RB_QUEUE_RELEASE(l->queue);
    delete l;
    devicesListener_ = nullptr;
  }
}

Bridge::Slot* Bridge::liveSlotLocked(uint32_t id) {
  if (id == 0) return nullptr;
  Slot& s = slots_[id & 15];
  const uint64_t st = s.state.load(std::memory_order_acquire);
  return Slot::idOf(st) == id && Slot::phaseOf(st) == Phase::Live ? &s : nullptr;
}

uint32_t Bridge::attach() {
  std::lock_guard<std::mutex> g(mutex_);
  for (uint32_t i = 0; i < uint32_t(kMaxInstances); ++i) {
    Slot& s = slots_[i];
    if (Slot::idOf(s.state.load(std::memory_order_acquire)) != 0) continue;
    // Unique for the life of the process (2^28 attaches); the slot index rides in the low bits.
    const uint32_t id = (nextSeq_++ << 4) | i;
    s.suspended.store(false, std::memory_order_relaxed);
    s.wantsHardware = false;
    s.state.store(Slot::pack(Phase::Live, id), std::memory_order_release);   // the rings were cleared when the slot was freed
    if (error_ == kNoSlot) error_.clear();
    return id;
  }
  error_ = kNoSlot;
  return 0;
}

void Bridge::requestHardware(uint32_t id) {
  std::lock_guard<std::mutex> g(mutex_);
  Slot* s = liveSlotLocked(id);
  if (!s || s->wantsHardware) return;
  s->wantsHardware = true;
  if (wantHardware_++ == 0) startLocked();
}

void Bridge::detach(uint32_t id) {
  std::lock_guard<std::mutex> g(mutex_);
  Slot* s = liveSlotLocked(id);
  if (!s) return;
  registry_.releaseAll(id);
  if (s->wantsHardware) {
    s->wantsHardware = false;
    --wantHardware_;
  }
  if (client_.state() == ClientState::Running) {
    // The io thread is the consumer: it drains both rings, drops the instance from the renderer and acknowledges.
    s->state.store(Slot::pack(Phase::Retiring, id), std::memory_order_release);
    bool acked = false;
    for (int waited = 0; waited <= 100; ++waited) {
      if (Slot::phaseOf(s->state.load(std::memory_order_acquire)) == Phase::Retired) { acked = true; break; }
      if (waited < 100) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (acked) {   // the consumer role came back with the acknowledgement (release CAS, acquire load)
      s->render.clear();
      s->control.clear();
      s->suspended.store(false, std::memory_order_relaxed);
      s->state.store(0, std::memory_order_release);
    } else {
      zombies_.fetch_add(1, std::memory_order_relaxed);   // device stalled: never reused while the client runs; stopLocked() reclaims it
    }
  } else {
    // No IOProc runs: the main thread is the consumer.
    renderer_.dropInstance(id);
    s->render.clear();
    s->control.clear();
    s->suspended.store(false, std::memory_order_relaxed);
    s->state.store(0, std::memory_order_release);
  }
  if (wantHardware_ == 0) stopLocked();
}

StudioConfig Bridge::config() const {
  std::lock_guard<std::mutex> g(mutex_);
  return config_;
}

void Bridge::setConfig(const StudioConfig& c) {
  std::lock_guard<std::mutex> g(mutex_);
  store_.save(c);   // a failed save keeps the new settings for this session
  stopLocked();
  config_ = c;
  applyReservationsLocked();
  if (wantHardware_ > 0) startLocked();
}

void Bridge::restart() {
  std::lock_guard<std::mutex> g(mutex_);
  stopLocked();
  if (wantHardware_ > 0) startLocked();
}

std::vector<DeviceInfo> Bridge::devices() const {
  std::lock_guard<std::mutex> g(mutex_);
  return devices_;
}

std::optional<Bridge::WriteHead> Bridge::writeHead() const {
  TimingSnapshot s;
  if (!client_.tryTiming(s) || !s.valid || s.frames == 0) return std::nullopt;
  const Epoch e = epoch();
  if (e.generation == 0 || s.generation != e.generation) return std::nullopt;   // stopped, or a snapshot of another timeline
  return WriteHead{s.sampleTime, s.frames};
}

BridgeStatus Bridge::status() const {
  BridgeStatus s;
  const Renderer::Stats rs = renderer_.stats();
  std::lock_guard<std::mutex> g(mutex_);
  const ClientState cs = client_.state();
  s.state = effectiveState_ ? *effectiveState_ : (!error_.empty() && cs != ClientState::Running) ? ClientState::Error : cs;
  s.deviceName = deviceName_.empty() ? config_.deviceName : deviceName_;
  s.error = error_;
  const Epoch e = epoch();
  s.generation = e.generation;
  s.bufferFrames = e.bufferFrames;
  s.sampleRate = e.generation != 0 ? bitsDouble(ioRateBits_.load(std::memory_order_relaxed)) : 0.0;
  for (const Slot& slot : slots_) {
    const uint64_t st = slot.state.load(std::memory_order_acquire);
    if (Slot::idOf(st) != 0 && Slot::phaseOf(st) == Phase::Live) ++s.instances;
  }
  s.clockOwner = renderer_.clockOwner();
  s.renderOrder = RenderOrder(renderOrder_.load(std::memory_order_relaxed));
  s.late = rs.late;
  s.lateAnchors = rs.lateAnchors;
  s.dropped = rs.dropped + unanchored_.load(std::memory_order_relaxed);
  s.overloads = client_.overloads();
  s.badCycles = client_.badCycles();
  s.cycles = client_.cycles();
  s.pushFailures = pushFailures_.load(std::memory_order_relaxed);
  s.zombies = zombies_.load(std::memory_order_relaxed);
  s.rejected = rejected_.load(std::memory_order_relaxed);
  s.evicted = evicted_;
  s.lastEviction = lastEviction_;
  return s;
}

void Bridge::applyReservationsLocked() {
  auto reserve = [&](PortId p, const char* reason) {
    if (std::optional<Claim> ev = registry_.reserve(p, reason)) {
      ++evicted_;
      lastEviction_ = Eviction{p, ev->instanceId, ev->label, reason};
    }
  };
  const PortId out7{PortKind::Es8Out, 7};
  if (config_.es5Enabled) reserve(out7, "ES-5 data"); else registry_.unreserve(out7);
  for (uint8_t gate = 1; gate <= uint8_t(kEs5Gates); ++gate) {
    const PortId p{PortKind::Es5Gate, gate};
    if (!config_.es5Enabled) reserve(p, "ES-5 disabled"); else registry_.unreserve(p);
  }
}

void Bridge::startLocked() {
  if (client_.state() == ClientState::Running) return;
  if (noDevice_) { error_ = kNoDevice; return; }
  std::optional<DeviceInfo> dev = findDevice(devices_, config_.deviceName);
  if (!dev) {   // the listener may not have caught up (or failed to install): look again
    devices_ = listOutputDevices();
    dev = findDevice(devices_, config_.deviceName);
  }
  if (!dev) { error_ = "device '" + config_.deviceName + "' not found"; return; }
  const HardwareMap map = config_.hardwareMap();
  if (const std::string e = hardwareMapError(map, dev->outputChannels); !e.empty()) { error_ = "config: " + e; return; }
  if (!lock_.tryLock()) { error_ = kLockHeld; return; }
  double rate = 0;
  if (!readNominalRate(dev->id, rate) || !(rate > 0.0)) {
    error_ = "could not read the sample rate of '" + dev->name + "'";
    lock_.unlock();
    return;
  }

  // Barrier: the client's control queue is serial, so once stop() returns no listener of an earlier run is still
  // executing the onStateChange we replace below. Harmless when stopped (it only bumps the client's generation).
  client_.stop();
  // No IOProc runs: the io-owned objects are ours. Fresh timeline.
  renderer_.setSilenced(false);
  renderer_.reset();
  renderer_.setSampleRate(rate);
  renderer_.setHardwareMap(map);
  renderer_.setLivenessFrames(int64_t(0.25 * rate));
  anchor_.reset();
  for (Slot& s : slots_) { s.render.clear(); s.control.clear(); }   // nothing from before this start is applied
  const double trimMs = std::isfinite(config_.trimMs) ? std::clamp(config_.trimMs, -StudioConfig::kMaxTrimMs, StudioConfig::kMaxTrimMs) : 0.0;
  trimFrames_.store(trimFrames(trimMs, rate), std::memory_order_relaxed);
  ioRateBits_.store(doubleBits(rate), std::memory_order_relaxed);
  silencePresentedNanos_.store(0, std::memory_order_relaxed);
  renderOrder_.store(uint8_t(RenderOrder::Unknown), std::memory_order_relaxed);
  applyReservationsLocked();

  // The token is fixed before the start, so an event from this very start carries it; the callback is installed
  // before client_.start(), whose work runs on the control queue, so no event can precede it. It reads no bridge
  // member except the client's error and posts to the main thread.
  const uint32_t token = startToken_.fetch_add(1, std::memory_order_acq_rel) + 1;
  client_.onStateChange = [this, token, lifeline = lifeline_](ClientState st) {
    auto* ev = new ClientEvent{this, lifeline, token, st, client_.lastError()};
    dispatch_async_f(dispatch_get_main_queue(), ev, &Bridge::handleClientEvent);
  };
  std::string err;
  if (!client_.start(dev->id, [this](const CycleInfo& c, float* const* chans, int n) { render(c, chans, n); }, err)) {
    error_ = err.empty() ? client_.lastError() : err;
    startToken_.fetch_add(1, std::memory_order_acq_rel);
    client_.stop();
    cleanupStoppedLocked();
    return;
  }
  const DeviceTiming t = client_.deviceTiming();
  if (t.sampleRate != rate) {   // the rate moved between our read and the client's
    error_ = "sample rate changed during start";
    startToken_.fetch_add(1, std::memory_order_acq_rel);
    client_.stop();
    cleanupStoppedLocked();
    return;
  }
  ioSafetyOffset_.store(t.safetyOffset, std::memory_order_relaxed);
  ioOutputLatency_.store(t.outputLatency, std::memory_order_relaxed);
  error_.clear();
  effectiveState_.reset();
  deviceName_ = dev->name;
  // Last: an instance that sees the new epoch may push at once. Every start (and every teardown) gives the client
  // a new generation, so commands stamped before this start are dropped on the io thread.
  epoch_.store((uint64_t(client_.generation()) << 32) | uint64_t(t.bufferFrames), std::memory_order_release);
}

void Bridge::stopLocked() {
  if (client_.state() == ClientState::Running && epoch_.load(std::memory_order_acquire) != 0) {
    // The ES-8 holds the last sample it received, so zeros must be presented, not just rendered, before the stop.
    renderer_.setSilenced(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    bool presented = false;
    for (;;) {
      const uint64_t at = silencePresentedNanos_.load(std::memory_order_acquire);
      if (at != 0 && hostNanosNow() >= at) { presented = true; break; }
      if (std::chrono::steady_clock::now() >= deadline) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!presented) error_ = "silence not confirmed before stop";   // do not claim the guarantee
  }
  epoch_.store(0, std::memory_order_release);              // instances stop pushing
  startToken_.fetch_add(1, std::memory_order_acq_rel);    // events from the client being stopped are now stale
  client_.stop();
  cleanupStoppedLocked();
}

void Bridge::cleanupStoppedLocked() {
  epoch_.store(0, std::memory_order_release);
  renderer_.setSilenced(false);
  renderer_.reset();
  anchor_.reset();
  silencePresentedNanos_.store(0, std::memory_order_relaxed);
  renderOrder_.store(uint8_t(RenderOrder::Unknown), std::memory_order_relaxed);
  for (Slot& s : slots_) {
    const uint64_t st = s.state.load(std::memory_order_acquire);
    if (Slot::idOf(st) == 0) continue;
    s.render.clear();
    s.control.clear();
    if (Slot::phaseOf(st) != Phase::Live) {   // a zombie (detached, never acknowledged): no consumer runs now
      s.suspended.store(false, std::memory_order_relaxed);
      s.state.store(0, std::memory_order_release);
    }
  }
  zombies_.store(0, std::memory_order_relaxed);
  deviceName_.clear();
  lock_.unlock();
}

void Bridge::handleClientEvent(void* ctx) {   // main thread
  std::unique_ptr<ClientEvent> ev(static_cast<ClientEvent*>(ctx));
  if (!ev->lifeline->load(std::memory_order_acquire)) return;
  ev->bridge->onClientEvent(ev->token, ev->state, ev->error);
}

void Bridge::onClientEvent(uint32_t token, ClientState st, const std::string& err) {
  std::lock_guard<std::mutex> g(mutex_);
  if (token != startToken_.load(std::memory_order_acquire)) return;   // from before a restart or stop
  if (st == ClientState::Running) {
    // Buffer-size change: the IO buffer size is per process and the change does not restart mSampleTime (probe,
    // errata Task 12), so only the buffer size is republished: no anchor or renderer reset, no new generation.
    const Epoch e = epoch();
    if (e.generation == 0 || client_.state() != ClientState::Running) return;
    epoch_.store((uint64_t(e.generation) << 32) | uint64_t(client_.deviceTiming().bufferFrames), std::memory_order_release);
    return;
  }
  // DeviceLost or Error: the client already tore itself down. Clean up (idempotent), then say why.
  const bool rateChange = st == ClientState::Error && err == kRateChanged;
  stopLocked();
  effectiveState_ = st;
  error_ = !err.empty() ? err : st == ClientState::DeviceLost ? "device lost" : "audio error";
  if (rateChange && wantHardware_ > 0) startLocked();   // once; the new rate is validated there
}

// io thread: no allocation, locks, logging or Objective-C.
void Bridge::render(const CycleInfo& cycle, float* const* chans, int nChans) {
  // 1. The anchor. A cycle with synthesised timestamps resets it: a block rendered in that cycle must not be
  //    mapped onto an older cycle.
  if (cycle.timestampValid)
    anchor_.onCycle(CycleStamp{cycle.cycleStartNanos, cycle.entryNanos, cycle.outputSample, cycle.frames});
  else
    anchor_.reset();

  // 2. Drain every slot: control ring first, then the render ring, each bounded by its capacity so a producer
  //    that refills continuously cannot starve the cycle.
  const Epoch ep = epoch();
  const int64_t trim = trimFrames_.load(std::memory_order_relaxed);
  for (Slot& slot : slots_) {
    const uint64_t st = slot.state.load(std::memory_order_acquire);
    const uint32_t id = Slot::idOf(st);
    if (id == 0) continue;
    const Phase phase = Slot::phaseOf(st);
    if (phase == Phase::Retired) continue;   // main owns it now
    if (phase == Phase::Retiring) {
      slot.control.clear();
      slot.render.clear();
      renderer_.dropInstance(id);
      uint64_t expected = Slot::pack(Phase::Retiring, id);
      slot.state.compare_exchange_strong(expected, Slot::pack(Phase::Retired, id), std::memory_order_acq_rel);
      continue;
    }
    const bool suspended = slot.suspended.load(std::memory_order_relaxed);
    Command c;
    for (size_t n = 0; n < kControlRingCapacity && slot.control.pop(c); ++n) {
      c.instanceId = id;
      if (ep.generation == 0 || c.generation != ep.generation) continue;   // another timeline
      if (c.type == CommandType::ClockPorts && !clockPortsValid(c)) { rejected_.fetch_add(1, std::memory_order_relaxed); continue; }
      c.dueSample = cycle.outputSample;
      renderer_.applyNow(c);
    }
    for (size_t n = 0; n < kRenderRingCapacity && slot.render.pop(c); ++n) {
      c.instanceId = id;
      if (ep.generation == 0 || c.generation != ep.generation) continue;
      if (c.type == CommandType::ClockPorts && !clockPortsValid(c)) { rejected_.fetch_add(1, std::memory_order_relaxed); continue; }
      int64_t due = c.dueSample;
      if (c.hostNanos != 0) {
        const std::optional<int64_t> s = anchor_.sampleFor(c.hostNanos);
        if (!s) { unanchored_.fetch_add(1, std::memory_order_relaxed); continue; }   // no cycle yet, or too old to anchor honestly
        if (c.type == CommandType::Transport)
          renderOrder_.store(uint8_t(anchor_.hostRenderedBeforeUs(c.hostNanos) ? RenderOrder::AfterHost : RenderOrder::BeforeHost),
                             std::memory_order_relaxed);
        due = addClamped(*s, c.cycleOffset);
      }
      c.dueSample = addClamped(due, trim);   // device frames, converted exactly once
      renderer_.queueCommand(c);             // a full pending list counts in dropped; the next Transport re-anchors
    }
    if (suspended) {
      // Every pending Transport of this instance becomes a stop (with a positive trim one can stay pending across
      // cycles), then a stop now. Ownership and ports stay: the next Transport after reactivation runs the clock.
      renderer_.holdTransports(id);
      Command stop;
      stop.type = CommandType::Transport;
      stop.instanceId = id;
      stop.running = 0;
      stop.dueSample = cycle.outputSample;
      renderer_.applyNow(stop);
    }
  }

  // 3. Render.
  const bool silent = renderer_.render(cycle.outputSample, cycle.frames, chans, nChans);

  // 4. The first buffer that really took the silence branch: when its last frame has left the converter.
  //    inOutputTime (outputHostNanos) already includes the safety offset on this Mac (measured), so adding it
  //    again makes the wait about one safety offset conservative; kept on purpose (the plan's formula).
  if (silent && cycle.timestampValid && silencePresentedNanos_.load(std::memory_order_relaxed) == 0) {
    const double rate = bitsDouble(ioRateBits_.load(std::memory_order_relaxed));
    if (rate > 0.0) {
      const double frames = double(cycle.frames) + double(ioSafetyOffset_.load(std::memory_order_relaxed)) +
                            double(ioOutputLatency_.load(std::memory_order_relaxed));
      const uint64_t at = cycle.outputHostNanos + uint64_t(frames / rate * 1e9);
      silencePresentedNanos_.store(at != 0 ? at : 1, std::memory_order_release);
    }
  }
}

}  // namespace rackbridge::bridge
