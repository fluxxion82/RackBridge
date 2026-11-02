// The bridge singleton: instance slots and their rings, the port registry, the config file, the process-wide
// hardware lock and the CoreAudio client that renders every instance's commands on the io thread.
// Objective-C++ only for blocks and dispatch queues; no Objective-C objects. Builds with or without ARC (the
// bridge's CMake build compiles it without; the Xcode project may enable it).
#include "rackbridge/bridge/bridge.h"
#include <Block.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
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

// An address inside this image, for dladdr.
void imageAnchor() {}

ImagePin& imagePinStorage() {
  static ImagePin pin;   // written once, by the Bridge constructor (inside shared()'s static initialisation)
  return pin;
}

// Pins the image that holds this code for the life of the process: RTLD_NODELETE, and the handle is never closed.
// Our own image is already loaded, so RTLD_NOLOAD finds it (and only marks it); the plain open is a fallback.
void pinOwnImage(ImagePin& pin) {
  Dl_info info{};
  if (dladdr(reinterpret_cast<const void*>(&imageAnchor), &info) == 0 || info.dli_fname == nullptr) {
    pin.error = "dladdr found no image for the bridge's code";
    return;
  }
  pin.path = info.dli_fname;
  dlerror();   // clear
  void* h = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);
  if (h == nullptr) h = dlopen(info.dli_fname, RTLD_NOW | RTLD_NODELETE);
  if (h == nullptr) {
    const char* e = dlerror();
    pin.error = e ? e : "dlopen failed";
    return;
  }
  pin.pinned = true;   // never dlclose(h): the reference keeps the image mapped even if the host unloads the bundle
}

}  // namespace

const ImagePin& bridgeImagePin() { return imagePinStorage(); }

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

int startTrimFrames(double trimMs, double sampleRate) {
  const double ms = std::isfinite(trimMs) ? std::clamp(trimMs, -StudioConfig::kMaxTrimMs, StudioConfig::kMaxTrimMs) : 0.0;
  return trimFrames(ms, sampleRate);
}

Bridge& Bridge::shared() {
  // Leaked on purpose: a static Bridge would be destroyed at exit or unload, and HAL calls from a static
  // destructor can hang the host on quit. Leaking keeps the storage, not the code: the devices listener block,
  // the client's property listeners and any main-queue ClientEvent continuation still queued all jump into this
  // image. Hosts normally never unload a plug-in bundle, but if one did, its executable mapping would go and those
  // callbacks would crash; the constructor therefore pins the image (RTLD_NODELETE, never dlclosed), which makes
  // an unload a no-op for our code either way.
  static Bridge* const instance = new Bridge();
  return *instance;
}

Bridge::Bridge() {
  pinOwnImage(imagePinStorage());   // unconditional (also with RACKBRIDGE_NO_DEVICE, where it is merely harmless)
  noDevice_ = envFlag("RACKBRIDGE_NO_DEVICE");
  capture_ = std::make_unique<InputCapture>(noDevice_);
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

uint32_t Bridge::attach() {
  std::lock_guard<std::mutex> g(mutex_);
  const uint32_t id = io_.allocate();
  if (id == 0) { error_ = kNoSlot; return 0; }
  wantsHardware_[id & uint32_t(kMaxInstances - 1)] = false;
  if (error_ == kNoSlot) error_.clear();
  return id;
}

void Bridge::requestHardware(uint32_t id) {
  std::lock_guard<std::mutex> g(mutex_);
  if (!io_.isLive(id)) return;
  bool& wants = wantsHardware_[id & uint32_t(kMaxInstances - 1)];
  if (wants) return;
  wants = true;
  if (wantHardware_++ == 0) startLocked();
}

void Bridge::detach(uint32_t id) {
  std::lock_guard<std::mutex> g(mutex_);
  if (!io_.isLive(id)) return;
  if (calibration_ && calibration_->instanceId == id) calibration_.reset();   // a closed instance's run is over
  registry_.releaseAll(id);
  bool& wants = wantsHardware_[id & uint32_t(kMaxInstances - 1)];
  if (wants) {
    wants = false;
    --wantHardware_;
  }
  if (client_.state() == ClientState::Running) {
    // The io thread retires the slot; a stalled device leaves a zombie that stopLocked() reclaims.
    const DeviceTiming t = client_.deviceTiming();
    io_.retire(id, IoCore::retireTimeout(t.bufferFrames, t.sampleRate));
  } else {
    io_.release(id);   // no IOProc runs: the main thread is the consumer
  }
  if (wantHardware_ == 0) stopLocked();
}

bool Bridge::tryBeginCalibration(uint32_t id, int voice, const std::string& label, CalibrationHold* holder) {
  std::lock_guard<std::mutex> g(mutex_);
  if (calibration_ && calibration_->instanceId != id) {
    if (holder) *holder = *calibration_;
    return false;
  }
  if (!io_.isLive(id)) return false;
  calibration_ = CalibrationHold{id, voice, label};
  return true;
}

void Bridge::endCalibration(uint32_t id) {
  std::lock_guard<std::mutex> g(mutex_);
  if (calibration_ && calibration_->instanceId == id) calibration_.reset();
}

uint32_t Bridge::calibrating() const {
  std::lock_guard<std::mutex> g(mutex_);
  return calibration_ ? calibration_->instanceId : 0;
}

double Bridge::outputLatencySeconds() const {
  std::lock_guard<std::mutex> g(mutex_);
  if (client_.state() != ClientState::Running) return 0.0;
  const DeviceTiming t = client_.deviceTiming();
  return t.sampleRate > 0.0 ? double(2 * t.bufferFrames + t.safetyOffset + t.outputLatency) / t.sampleRate : 0.0;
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

bool Bridge::serviceRestart() {
  std::lock_guard<std::mutex> g(mutex_);
  if (!io_.restartRequested()) return false;
  stopLocked();   // its reclaim() clears the request
  if (wantHardware_ > 0) startLocked();
  return true;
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

Bridge::CycleStamp Bridge::cycleStamp() const noexcept RB_NONBLOCKING {
  TimingSnapshot s;
  if (!client_.tryTiming(s)) return CycleStamp{false, false, 0, 0, 0};   // torn: the writer was in flight throughout
  if (!s.valid) return CycleStamp{true, false, 0, 0, 0};                  // stopped, not cycled yet, or invalidated
  return CycleStamp{true, true, s.generation, s.sampleTime, s.maxFrames};
}

BridgeStatus Bridge::status() const {
  BridgeStatus s;
  const IoCore::Counters io = io_.counters();
  std::lock_guard<std::mutex> g(mutex_);
  const ClientState cs = client_.state();
  s.state = effectiveState_ ? *effectiveState_ : (!error_.empty() && cs != ClientState::Running) ? ClientState::Error : cs;
  s.error = error_;
  if (!effectiveState_ && error_.empty() && (cs == ClientState::DeviceLost || cs == ClientState::Error)) {
    // The client tore itself down on its control queue and the main-thread event has not run yet: say why now
    // (a sample-rate change restarts by itself once that event runs).
    s.error = client_.lastError();
    if (s.error.empty()) s.error = cs == ClientState::DeviceLost ? "device lost" : "audio error";
  }
  s.warning = warning_;
  s.deviceName = deviceName_.empty() ? config_.deviceName : deviceName_;
  const Epoch e = epoch();
  s.generation = e.generation;
  s.bufferFrames = e.bufferFrames;
  s.sampleRate = e.generation != 0 ? sampleRate_ : 0.0;
  s.instances = io_.liveInstances();
  s.clocks = io_.clockCount();
  s.renderOrder = io_.renderOrder();
  s.late = io.late;
  s.lateAnchors = io.lateAnchors;
  s.dropped = io.dropped + io.unanchored + io.mismatched + io.rewindDropped;
  s.overloads = client_.overloads();
  s.badCycles = client_.badCycles();
  s.cycles = client_.cycles();
  s.pushFailures = pushFailures_.load(std::memory_order_relaxed);
  s.zombies = io.zombies;
  s.rejected = io.rejected;
  s.refused = io.refused;
  s.fenced = io.fenced;
  s.evicted = evicted_;
  s.lastEviction = lastEviction_;
  s.restartRequested = io_.restartRequested();
  s.rewinds = io.rewinds;
  s.registryRevision = registry_.revision();
  s.calibration = calibration_;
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
  effectiveState_.reset();   // every start attempt replaces the last device event's state; a failure sets error_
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
  io_.prepare(IoCore::StartParams{rate, map, startTrimFrames(config_.trimMs, rate)});
  client_.resetCounters();   // stopped just above: no IOProc, no overload listener
  // A render thread may still push: a failure landing between this store and the next read is simply counted in the new run.
  pushFailures_.store(0, std::memory_order_relaxed);
  sampleRate_ = rate;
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
  if (!client_.start(dev->id, [this](const CycleInfo& c, const InputBlock& in, float* const* chans, int n) { io_.render(c, in, chans, n); }, err)) {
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
  io_.setOutputTiming(t.safetyOffset, t.outputLatency);
  error_.clear();
  warning_.clear();   // the outputs are driven again: the last stop's warning no longer applies
  deviceName_ = dev->name;
  // Last: an instance that sees the new epoch may push at once. Every start (and every teardown) gives the client
  // a new generation, so commands stamped before this start are dropped on the io thread.
  io_.publishEpoch(client_.generation(), t.bufferFrames);
}

// A clean stop (the last instance detached, restart, setConfig) clears error_ and effectiveState_: nothing is
// wrong once nobody wants the hardware. onClientEvent sets them again after its stop. With RACKBRIDGE_NO_DEVICE
// the error stays: status keeps saying why there is no hardware.
void Bridge::stopLocked() {
  // Unconditional while the device runs: a rewind closes the epoch from the io thread before it raises the restart
  // request, and the device keeps running either way, so zeros must be presented before any stop.
  if (client_.state() == ClientState::Running) {
    // The ES-8 holds the last sample it received, so zeros must be presented, not just rendered, before the stop.
    io_.setSilenced(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    bool presented = false;
    for (;;) {
      const uint64_t at = io_.silencePresentedNanos();
      if (at != 0 && hostNanosNow() >= at) { presented = true; break; }
      if (std::chrono::steady_clock::now() >= deadline) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!presented) warning_ = "silence not confirmed before stop";   // do not claim the guarantee; not an error
  }
  io_.publishEpoch(0, 0);                                  // instances stop pushing
  startToken_.fetch_add(1, std::memory_order_acq_rel);    // events from the client being stopped are now stale
  client_.stop();
  cleanupStoppedLocked();
  effectiveState_.reset();
  if (!noDevice_) error_.clear();
}

void Bridge::cleanupStoppedLocked() {
  io_.reclaim();   // epoch 0, renderer and anchor reset, rings cleared, zombies freed
  sampleRate_ = 0.0;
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
    // Only while the epoch is still this generation: one the io thread closed after a rewind stays closed.
    const Epoch e = epoch();
    if (e.generation == 0 || client_.state() != ClientState::Running) return;
    io_.republishBufferFrames(e.generation, client_.deviceTiming().bufferFrames);
    return;
  }
  // DeviceLost or Error: the client already tore itself down. Clean up (idempotent), then say why.
  const bool rateChange = st == ClientState::Error && err == kRateChanged;
  stopLocked();
  effectiveState_ = st;
  error_ = !err.empty() ? err : st == ClientState::DeviceLost ? "device lost" : "audio error";
  if (rateChange && wantHardware_ > 0) startLocked();   // once; the new rate is validated there
}

}  // namespace rackbridge::bridge
