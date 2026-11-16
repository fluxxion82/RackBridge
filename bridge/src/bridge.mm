// The bridge singleton: instance slots and their rings, the port registry, the config file, the process-wide
// hardware lock and the CoreAudio client that renders every instance's commands on the io thread.
// Objective-C++ only for blocks and dispatch queues; no Objective-C objects. Builds with or without ARC (the
// bridge's CMake build compiles it without; the Xcode project may enable it).
#include "rackbridge/bridge/bridge.h"
#include "rackbridge/bridge/block_producer.h"   // BlockProducer::kFallbackMaxFrames
#include "rackbridge/bridge/io_cycle.h"         // planInputs (the fake's input plan, Task 16)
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

// A failed save's error: the store's own reason when it has one (Phase G: no copy of an unreadable config.json could be
// kept), else kConfigSaveFailed. Either way nothing changed.
std::string saveFailedText(const ConfigStore& store) {
  return store.failure().empty() ? std::string(kConfigSaveFailed) : store.failure();
}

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

// M7: an aggregate property change on its way to the main thread.
struct AggregateEvent {
  Bridge* bridge;
  std::shared_ptr<std::atomic<bool>> lifeline;
  uint32_t token;
};

// M7: a timing-tap state change on its way to the main thread (as ClientEvent).
struct TapEvent {
  Bridge* bridge;
  std::shared_ptr<std::atomic<bool>> lifeline;
  uint32_t token;
  ClientState state;
  std::string error;
};

// Gate F fixes (review #3): the device list moved; on its way to main (the refusal's watch follows Live's device).
struct DevicesEvent {
  Bridge* bridge;
  std::shared_ptr<std::atomic<bool>> lifeline;
};

// Gate F fixes (M2, Note 2): a notification of the refused start's listener on Live's device, on its way to main.
struct LiveRetryEvent {
  Bridge* bridge;
  std::shared_ptr<std::atomic<bool>> lifeline;
  uint32_t token;
};

// Gate F fixes (M2, Note 2): that listener: its block on Live's device's rate and buffer size, its queue.
const AudioObjectPropertyAddress kLiveRetryProps[] = {
    {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
    {kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
struct LiveRetryListener {
  AudioObjectID device{kAudioObjectUnknown};
  dispatch_queue_t queue{nullptr};
  AudioObjectPropertyListenerBlock block{nullptr};
  std::vector<AudioObjectPropertyAddress> installed;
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

// Task 15b: the start's refusal when the authoritative timing's buffer is still not the configured size after one re-set.
std::string bufferSettledText(const std::string& name, uint32_t requested, uint32_t settled) {
  return "'" + name + "': buffer " + std::to_string(requested) + " frames requested, but its timing settled at " +
         std::to_string(settled) + " frames (another client in this process changed it)";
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

StudioDeviceLookup resolveStudioDevice(const std::vector<DeviceInfo>& devices, const StudioDevice& d) {
  StudioDeviceLookup r;
  if (!d.uid.empty()) {
    for (const DeviceInfo& x : devices)
      if (x.uid == d.uid) r.device = x;
    if (!r.device) r.error = "'" + d.name + "' is not connected";   // offline: never replaced by another of that name
    return r;
  }
  std::vector<std::string> names;
  for (const DeviceInfo& x : devices) names.push_back(x.name);
  const std::vector<size_t> hits = matchDeviceName(names, d.name);
  if (hits.size() == 1) r.device = devices[hits[0]];
  else r.error = "device '" + d.name + "' not found";
  return r;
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
  tap_->holdUntil(io_.timelineReadyFlag());   // M7 v9.2: Live's timeline is published once both filters are ready
  std::lock_guard<std::mutex> g(mutex_);
  config_ = store_.load();
  syncMigratedStudio(config_);   // M7: phase B's v2 view (see setConfig)
  rebuildStudioLocked();
  if (noDevice_) return;   // no HAL call at all: not even enumeration
  devices_ = listOutputDevices();
  auto* l = new DevicesListener;
  l->queue = dispatch_queue_create("com.rackbridge.devices", DISPATCH_QUEUE_SERIAL);
  Bridge* const self = this;
  const std::shared_ptr<std::atomic<bool>> life = lifeline_;
  AudioObjectPropertyListenerBlock b = ^(UInt32, const AudioObjectPropertyAddress*) {
    if (!life->load(std::memory_order_acquire)) return;
    std::vector<DeviceInfo> fresh = listOutputDevices();   // outside the mutex: HAL calls can take a while
    {
      std::lock_guard<std::mutex> g2(self->mutex_);
      self->devices_ = std::move(fresh);
    }
    // Gate F fixes (review #3): main reconciles the refused start's watch with the new list.
    dispatch_async_f(dispatch_get_main_queue(), new DevicesEvent{self, life}, &Bridge::handleDevicesEvent);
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
  const uint32_t id = io_.allocate(nextInstanceSeq_);   // M7: the bridge's sequence, process-wide (design §8.2)
  if (id == 0) { error_ = kNoSlot; return 0; }
  nextInstanceSeq_ = nextInstanceSequence(nextInstanceSeq_);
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
  if (wantHardware_++ == 0) {   // Task 15c (GD-3): the first start opens an epoch: an attempt like any restart
    const uint32_t a = beginRestartLocked("start", engineDeviceNameLocked(), "");
    startLocked();
    endRestartLocked(a);
  }
}

void Bridge::detach(uint32_t id) {
  std::lock_guard<std::mutex> g(mutex_);
  if (!io_.isLive(id)) return;
  // M4: a trim run's input hold of this instance becomes the bridge's cleanup (a run its instance did not end is ended
  // here), and the measurement hold stays taken until that cleanup completes (serviceInputReleaseLocked).
  const bool trimHold = inputHold_ && inputHold_->instanceId == id;
  if (trimHold) {
    inputHold_->releasing = true;
    inputHold_->detached = true;
  }
  if (calibration_ && calibration_->instanceId == id && !trimHold) calibration_.reset();   // a closed instance's run is over
  registry_.releaseAll(id);
  bool& wants = wantsHardware_[id & uint32_t(kMaxInstances - 1)];
  if (wants) {
    wants = false;
    --wantHardware_;
  }
  if (runningLocked()) {
    // The io thread retires the slot; a stalled device leaves a zombie that stopLocked() reclaims.
    const DeviceTiming t = timingLocked();
    const bool acknowledged = io_.retire(id, IoCore::retireTimeout(t.bufferFrames, t.sampleRate));
    // M4: the instance's outputs are no longer driven once the io thread acknowledged (a zombie's acknowledgement
    // may still come: serviceInputReleaseLocked asks the io core again).
    if (acknowledged && trimHold) inputHold_->sourceGone = true;
  } else {
    io_.release(id);   // no IOProc runs: the main thread is the consumer
  }
  if (io_.liveInstances() == 0) inputsEnabled_ = false;   // M4: the last instance takes the latch with it
  if (wantHardware_ == 0) stopLocked();   // a stop discards a pending release: reclaim cleared every hold
  serviceInputReleaseLocked();
}

bool Bridge::tryBeginCalibration(uint32_t id, int voice, const std::string& label, CalibrationHold* holder) {
  std::lock_guard<std::mutex> g(mutex_);
  serviceInputReleaseLocked();
  // M4: an ended trim run's input release still pending keeps the hold, from every instance (its own included).
  const bool releasing = inputHold_ && inputHold_->releasing;
  // Batch B (T6 review): the holder's own live trim run holds its input; a voice asked for now would be given back by
  // that run's release (serviceInputReleaseLocked), ending an M3 calibration that never ended itself.
  const bool ownTrim = voice != 0 && inputHold_ && inputHold_->instanceId == id;
  if (calibration_ && (calibration_->instanceId != id || releasing || ownTrim)) {
    if (holder) *holder = *calibration_;
    return false;
  }
  if (!io_.isLive(id)) return false;
  // The trim holder asking again while its run's input hold is live keeps that run (Codex fix C2): a restart that
  // discards the input hold must still let that run's releaseInputWhenClear() give the measurement hold back. Any
  // other grant is a new acquisition: no run has called holdInput() under it yet.
  const bool sameRun = calibration_ && calibration_->instanceId == id && calibration_->voice == 0 && voice == 0 &&
                       inputHold_ && inputHold_->instanceId == id;
  calibration_ = CalibrationHold{id, voice, label};
  if (!sameRun) measurementRun_.reset();
  return true;
}

void Bridge::endCalibration(uint32_t id) {
  std::lock_guard<std::mutex> g(mutex_);
  if (inputHold_ && inputHold_->instanceId == id) return;   // M4: a trim run's hold goes with its input release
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

double Bridge::inputLatencySeconds() const {
  std::lock_guard<std::mutex> g(mutex_);
  if (client_.state() != ClientState::Running) return 0.0;
  const DeviceTiming t = client_.deviceTiming();
  return t.sampleRate > 0.0 ? double(t.bufferFrames + t.inputSafetyOffset + t.inputLatency) / t.sampleRate : 0.0;
}

bool Bridge::setInputsEnabled(bool on) {
  std::lock_guard<std::mutex> g(mutex_);
  if (inputsEnabled_ == on || (on && !config_.inputsAllowed)) return false;
  inputsEnabled_ = on;
  if (!runningLocked() || inputsOnLocked() == on) return false;
  restartEngineLocked("inputs", engineDeviceNameLocked(), on ? "inputs on" : "inputs off");   // Task 15c (GD-3)
  return true;
}

bool Bridge::retryInputs() {
  std::lock_guard<std::mutex> g(mutex_);
  if (!inputsEnabled_ || !runningLocked() || inputsOnLocked()) return false;
  restartEngineLocked("inputs", engineDeviceNameLocked(), "inputs retried");   // Task 15c (GD-3)
  return true;
}

bool Bridge::setInputsAllowed(bool allowed, std::string& error) {
  std::lock_guard<std::mutex> g(mutex_);
  error.clear();
  const bool was = config_.inputsAllowed;
  config_.inputsAllowed = allowed;
  switch (store_.saveOutcome(config_)) {
    case ConfigStore::SaveOutcome::Saved: break;
    case ConfigStore::SaveOutcome::Withheld: error = kConfigWithheld; break;   // a refused studio: this session only
    case ConfigStore::SaveOutcome::Failed:   // gate F #4: the disk refused it: nothing changes
      config_.inputsAllowed = was;
      error = saveFailedText(store_);
      return false;
  }
  if (allowed || !inputsEnabled_) return false;
  inputsEnabled_ = false;
  if (!runningLocked() || !inputsOnLocked()) return false;
  restartEngineLocked("inputs", engineDeviceNameLocked(), "inputs not allowed");   // Task 15c (GD-3)
  return true;
}

RoutePublish Bridge::publishRoutes(uint32_t id, const RouteBank& bank, uint32_t* seq) {
  std::lock_guard<std::mutex> g(mutex_);
  return io_.publishRoutes(id, bank, seq);
}

bool Bridge::runningLocked() const { return client_.state() == ClientState::Running || fakeRunning_; }

bool Bridge::inputsOnLocked() const { return fakeRunning_ ? fakeInputsOn_ : client_.inputsOn(); }

DeviceTiming Bridge::timingLocked() const {
  if (!fakeRunning_) return client_.deviceTiming();
  DeviceTiming t;
  t.sampleRate = fakeRate_;
  t.bufferFrames = fakeFrames_;
  t.maxBufferFrames = fakeMaxFrames_;
  return t;
}

// The release fence (Codex B gate): the frames the io thread must render, from the first cycle that saw the fence,
// before the reference's last level has made the round trip. The io thread renders exactly the frames the device
// advances, so the bound is the pipeline's length in device frames: on the output side the cycle written ahead of the
// one playing (two buffers), the safety offset and the latency; on the input side the latency, the safety offset and
// the buffer that captures the level; then the cycle that delivers that buffer. Each buffer term is the length of some
// cycle inside that span, and the HAL never runs a cycle longer than the device's maximum buffer size (the M1 rule the
// cycle-offset guard uses: block_producer.h). Counted with the current buffer instead, a buffer that grows (64 -> 4096,
// same generation, no restart) before the fence settles would let a 4096-frame cycle complete a fence sized for 64
// while the level is still in flight. A maximum the device did not report counts as BlockProducer::kFallbackMaxFrames;
// a buffer above it (impossible, but cheap) as itself. The latencies are the start's (a change of those is the plan's
// known limitation for the trim run). So the fence is safe whatever the buffer size does, at the price of a longer
// release when the buffer is small (4 x the maximum: 341 ms at 4096 frames and 48 kHz).
uint64_t Bridge::roundTripFramesLocked() const {
  if (!runningLocked()) return 0;
  const DeviceTiming t = timingLocked();
  const uint64_t maxBuf = t.maxBufferFrames != 0 ? t.maxBufferFrames : uint64_t(BlockProducer::kFallbackMaxFrames);
  const uint64_t b = std::max<uint64_t>(t.bufferFrames, maxBuf);
  return (2 * b + t.safetyOffset + t.outputLatency) + (b + t.inputSafetyOffset + t.inputLatency) + b;
}

uint64_t Bridge::roundTripFrames() const {
  std::lock_guard<std::mutex> g(mutex_);
  return roundTripFramesLocked();
}

uint32_t Bridge::holdInput(uint32_t id, uint64_t run, int input) {
  std::lock_guard<std::mutex> g(mutex_);
  serviceInputReleaseLocked();
  if (id == 0 || !calibration_ || calibration_->instanceId != id || calibration_->voice != 0 || inputHold_) return 0;
  measurementRun_ = run;   // this run owns the measurement hold now, held input or not (releaseInputWhenClear)
  if (!runningLocked() || generation() == 0 || input < 1 || input > InputBlock::kInputs) return 0;
  InputHold h;
  h.instanceId = id;
  h.run = run;
  h.generation = generation();
  h.input = input;
  inputHold_ = h;
  return io_.setInputHeld(input, true);
}

void Bridge::releaseInputWhenClear(uint32_t id, uint64_t run) {
  std::lock_guard<std::mutex> g(mutex_);
  if (inputHold_) {
    if (inputHold_->instanceId == id && inputHold_->run == run) inputHold_->releasing = true;
    // Anything else (another run's hold, this instance's newer run) is not this call's to touch.
  } else if (calibration_ && calibration_->instanceId == id && calibration_->voice == 0 && measurementRun_ == run) {
    // A stop discarded this run's hold already: nothing to clean, the measurement hold goes back. Only this run's: a
    // newer run of the instance that took the hold again since (measurementRun_ reset or its own) keeps it (batch B).
    calibration_.reset();
  }
  serviceInputReleaseLocked();
}

void Bridge::inputSourceGone(uint32_t id, uint64_t run) {
  std::lock_guard<std::mutex> g(mutex_);
  if (inputHold_ && inputHold_->instanceId == id && inputHold_->run == run && inputHold_->releasing)
    inputHold_->sourceGone = true;
  serviceInputReleaseLocked();
}

void Bridge::dropInputReleaseLocked() {
  if (!inputHold_) return;
  if (inputHold_->releasing && calibration_ && calibration_->instanceId == inputHold_->instanceId) calibration_.reset();
  inputHold_.reset();   // a live run keeps its measurement hold: its instance ends it on the new generation
}

bool Bridge::serviceInputReleaseLocked() {
  if (!inputHold_) return true;
  InputHold& h = *inputHold_;
  // A confirmed stop (reclaim cleared every hold) or a newer generation (prepare cleared them): obsolete. A generation
  // the io thread closed after a rewind (0 while running) waits for the restart, which comes through a stop.
  if (!runningLocked() || (generation() != 0 && generation() != h.generation)) {
    dropInputReleaseLocked();
    return true;
  }
  if (!h.releasing) return true;   // a live run: nothing pending
  if (!h.sourceGone && h.detached && io_.retirementAcknowledged(h.instanceId)) h.sourceGone = true;
  if (!h.sourceGone) return false;
  if (!h.fencePosted) {
    h.fenceLeft = roundTripFramesLocked();
  } else if (!io_.holdSettled(h.fence)) {
    return false;
  } else if (h.fenceLeft == 0) {
    io_.setInputHeld(h.input, false);   // the routes reading it fade back in
    if (calibration_ && calibration_->instanceId == h.instanceId) calibration_.reset();
    inputHold_.reset();
    return true;
  }
  const uint64_t n = std::min<uint64_t>(h.fenceLeft, IoCore::kMaxFenceFrames);   // a longer one goes as several
  h.fence = io_.holdFence(uint32_t(n));
  h.fenceLeft -= n;
  h.fencePosted = true;
  return false;
}

bool Bridge::serviceInputRelease() {
  std::lock_guard<std::mutex> g(mutex_);
  return serviceInputReleaseLocked();
}

bool Bridge::waitInputRelease(std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    {
      std::lock_guard<std::mutex> g(mutex_);
      if (serviceInputReleaseLocked()) return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) return false;   // still pending: the bridge keeps it, and the hold
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

bool Bridge::inputReleasePending() const {
  std::lock_guard<std::mutex> g(mutex_);
  return inputHold_ && inputHold_->releasing;
}

bool Bridge::fakeStart(double rate, uint32_t bufferFrames, uint32_t maxFrames) {
  std::lock_guard<std::mutex> g(mutex_);
  if (!noDevice_ || client_.state() == ClientState::Running || fakeRunning_ || !(rate > 0.0) || bufferFrames == 0) return false;
  fakeRate_ = rate;
  fakeFrames_ = bufferFrames;
  fakeMaxFrames_ = std::max(bufferFrames, maxFrames);
  fakeMode_ = true;
  // Review fix (Opus Tasks 7-9 #6): a refused studio never starts, the fake included. True: the fake mode is on (the later
  // plan's tests rely on it); whether the fake runs is generation() and status().error, as for any start.
  const uint32_t a = beginRestartLocked("start", engineDeviceNameLocked(), "");   // Task 15c (GD-3)
  if (!config_.studioRefused.empty()) error_ = "config.json: studio refused: " + config_.studioRefused;
  else fakeStartLocked();
  endRestartLocked(a);
  return true;
}

void Bridge::fakeAggregate(const std::string& uid, const AggregateFacts& facts) {
  std::lock_guard<std::mutex> g(mutex_);
  fakeAggregates_[uid] = facts;
}

void Bridge::fakeDevices(std::vector<DeviceInfo> devs) {
  std::lock_guard<std::mutex> g(mutex_);
  if (!noDevice_) return;
  devices_ = std::move(devs);
  fakeHalDevices_.reset();      // the cache has caught up with the HAL
  reconcileLiveRetryLocked();   // review #3: as the device list's notification does on main
}

void Bridge::fakeLatencyAtOpen(const std::string& uid, const DeviceLatency& d) { fakeLatencyAtOpenFor(uid, d, 1); }

void Bridge::fakeLatencyAtOpenFor(const std::string& uid, const DeviceLatency& d, int attempts) {
  std::lock_guard<std::mutex> g(mutex_);
  if (attempts > 0) fakeLatencyAtOpen_[uid] = {d, attempts};
  else fakeLatencyAtOpen_.erase(uid);
}

void Bridge::fakeBufferFailure(const std::string& uid, FakeBufferStep step, uint32_t reports) {
  std::lock_guard<std::mutex> g(mutex_);
  if (step == FakeBufferStep::None) fakeBufferFaults_.erase(uid);
  else fakeBufferFaults_[uid] = FakeBufferFault{step, reports};
}

int Bridge::fakeBufferSets(const std::string& uid) const {
  std::lock_guard<std::mutex> g(mutex_);
  const auto it = fakeBufferSets_.find(uid);
  return it == fakeBufferSets_.end() ? 0 : it->second;
}

uint32_t Bridge::fakeBufferLocked(const std::string& uid) const {
  if (const auto it = fakeLatencies_.find(uid); it != fakeLatencies_.end()) return it->second.bufferFrames;
  if (engineInfo_ && engineInfo_->uid == uid) return fakeFrames_;
  if (liveInfo_ && liveInfo_->uid == uid) return liveTiming_.bufferFrames;
  return 0;
}

void Bridge::setFakeBufferLocked(const std::string& uid, uint32_t frames) {
  const auto it = fakeLatencies_.find(uid);
  if (it != fakeLatencies_.end()) it->second.bufferFrames = frames;
  if (engineInfo_ && engineInfo_->uid == uid) {   // the engine's device: what the fake's timing and cycles use
    fakeFrames_ = frames;
    if (frames > fakeMaxFrames_) {
      std::lock_guard<std::mutex> io(fakeIo_);
      fakeMaxFrames_ = frames;
      if (fakeRunning_) {   // a running fake's cycles may now be that long
        for (auto& b : fakeBuf_) b.assign(fakeMaxFrames_, 0.f);
        fakePtrs_.clear();
        for (auto& b : fakeBuf_) fakePtrs_.push_back(b.data());
        for (auto& v : fakeIn_) v.assign(fakeMaxFrames_, 0.f);
      }
    }
  } else if (it == fakeLatencies_.end() && liveInfo_ && liveInfo_->uid == uid) {   // Live's: a record at the new size
    DeviceLatency l;
    l.rate = liveTiming_.sampleRate;
    l.bufferFrames = frames;
    l.streams = {StreamLatency{1, liveInfo_->outputChannels, 0}};
    fakeLatencies_[uid] = l;
  }
}

BufferHal Bridge::fakeBufferHalLocked(const std::string& uid) {
  // Called (synchronously, by requestBufferFrames) under mutex_, like every other fake read of a start.
  const auto fault = [this, uid] {
    const auto it = fakeBufferFaults_.find(uid);
    return it == fakeBufferFaults_.end() ? FakeBufferFault{} : it->second;
  };
  BufferHal h;
  h.range = [fault](uint32_t& lo, uint32_t& hi) {
    if (fault().step == FakeBufferStep::Range) return false;
    lo = uint32_t(StudioConfig::kMinDeviceBufferFrames);
    hi = uint32_t(StudioConfig::kMaxDeviceBufferFrames);
    return true;
  };
  h.set = [this, uid, fault](uint32_t frames) {
    ++fakeBufferSets_[uid];
    if (fault().step == FakeBufferStep::Set) return false;
    setFakeBufferLocked(uid, frames);
    return true;
  };
  h.get = [this, uid, fault](uint32_t& frames) {
    const FakeBufferFault f = fault();
    if (f.step == FakeBufferStep::Get) return false;
    frames = f.step == FakeBufferStep::Reports ? f.reports : fakeBufferLocked(uid);
    return true;
  };
  return h;
}

std::optional<uint32_t> Bridge::requestedBufferLocked(const std::string& device) const {
  const auto it = config_.deviceBufferFrames.find(device);
  return it == config_.deviceBufferFrames.end() ? std::nullopt : std::optional<uint32_t>(it->second);
}

std::string Bridge::requestBufferLocked(const DeviceInfo& dev, uint32_t frames) {
  return requestBufferFrames(noDevice_ ? fakeBufferHalLocked(dev.uid) : deviceBufferHal(dev.id), dev.name, frames);
}

void Bridge::bufferNoticeLocked(const std::string& device, const DeviceInfo& dev) {
  if (requestedBufferLocked(device))
    deviceNotices_.push_back("deviceBufferFrames." + device + " is not applied: '" + dev.name + "' is Live's device, whose buffer Live sets");
}

void Bridge::fakeLatency(const std::string& uid, const DeviceLatency& d) {
  std::lock_guard<std::mutex> g(mutex_);
  if (d.bufferFrames == 0) fakeLatencies_.erase(uid);   // a default record: back to the buffers
  else fakeLatencies_[uid] = d;
}

void Bridge::fakeRateAtOpen(double rate) {
  std::lock_guard<std::mutex> g(mutex_);
  fakeOpenedRate_ = rate;
}

void Bridge::fakeTimingChanged(bool liveDevice, uint32_t bufferFrames) {
  // Phase D fixes (T11-5): through the handlers a real client's or tap's Running event reaches, with their current tokens.
  uint32_t token = 0;
  {
    std::lock_guard<std::mutex> g(mutex_);
    if (!fakeRunning_) return;
    if (liveDevice && !foreign_) return;   // Live's device is the engine's own: its event is the engine's
    if (bufferFrames != 0) {   // Task 15b: the device's buffer moves first (the event announces it)
      const std::optional<DeviceInfo>& d = liveDevice ? liveInfo_ : engineInfo_;
      if (d) setFakeBufferLocked(d->uid, bufferFrames);
    }
    token = liveDevice ? tapToken_.load(std::memory_order_acquire) : startToken_.load(std::memory_order_acquire);
  }
  if (liveDevice) onTapEvent(token, ClientState::Running, "");
  else onClientEvent(token, ClientState::Running, "");
}

std::string Bridge::rateRuleErrorLocked(const std::string& device, const DeviceInfo& dev, double rate) const {
  const std::vector<DeviceFacts> facts{DeviceFacts{device, dev.uid, dev.outputChannels, dev.inputChannels, rate}};
  const std::string e = studioError(config_.studio, facts);
  return e.empty() ? std::string() : "config: " + e;
}

void Bridge::fakeStartLocked(bool retried) {
  disarmLiveRetryLocked();   // Gate F fixes (M2, Note 2): as startLocked (fakeStart comes here directly)
  // M7: with a fake device list, the studio's device and Live's are resolved as with hardware (by UID, else by the name
  // rule), so the tests reach "not connected", the rate rule and a foreign engine; without one, today's "fake-device".
  std::string uid = "fake-device";
  // Phase D fixes (T11-2, T11-1, T14-2): what startLocked's guard and cleanup do for a start that fails: a UID found by
  // the name rule (the studio device's, Live's) is not kept, and nothing of the aggregate's check stays behind.
  struct FailedFakeStart {
    Bridge* bridge;
    StudioDevice* device{nullptr};
    bool found{false};
    bool liveFound{false};
    ~FailedFakeStart() {
      if (bridge->runningLocked()) return;
      if (device && found) device->uid.clear();
      if (liveFound) bridge->config_.studio.liveDevice.uid.clear();
      bridge->deviceNotices_.clear();
      bridge->checkedAggregate_ = AggregateFacts{};
      bridge->engineInfo_.reset();
      bridge->liveInfo_.reset();
      bridge->aggregateToken_.fetch_add(1, std::memory_order_acq_rel);
    }
  } failed{this, nullptr, false, config_.studio.liveDevice.uid.empty()};
  std::optional<uint32_t> deviceInputs;   // Task 16: the fake device's input channels (its input plan below)
  if (!devices_.empty()) {
    const std::string device = ports_->device();
    StudioDevice* sd = nullptr;
    for (StudioDevice& d : config_.studio.devices)
      if (d.id == device) sd = &d;
    if (!sd) { error_ = "config: the studio has no device"; return; }
    const std::optional<DeviceInfo> dev = findDeviceLocked(sd->uid, sd->name);
    if (!dev) { error_ = !sd->uid.empty() ? "'" + sd->name + "' is not connected" : "device '" + sd->name + "' not found"; return; }
    failed.device = sd;
    failed.found = sd->uid.empty();
    if (sd->uid.empty()) sd->uid = dev->uid;
    if (const std::string e = rateRuleErrorLocked(device, *dev, fakeRate_); !e.empty()) { error_ = e; return; }
    // Review round 1: the rate the device opened at, when it moved after the preflight (fakeRateAtOpen): the rule again
    // at the new rate (its text when it refuses), else one retry at that rate, as startLocked does.
    if (fakeOpenedRate_ > 0.0 && fakeOpenedRate_ != fakeRate_) {
      const double opened = fakeOpenedRate_;
      fakeOpenedRate_ = 0.0;
      if (const std::string e = rateRuleErrorLocked(device, *dev, opened); !e.empty()) { error_ = e; return; }
      fakeRate_ = opened;
      if (!retried) { fakeStartLocked(true); return; }
      error_ = kRateMovedAtStart;
      return;
    }
    AggregateFacts aggregate;   // review round 1: the watch, the authoritative read, the check (aggregateGateLocked)
    if (!aggregateGateLocked(device, *dev, aggregate)) return;
    std::optional<DeviceInfo> live;
    if (!resolveLiveLocked(*dev, live)) return;
    if (!fakeUnplugDuringStart_.empty() && fakeUnplugDuringStart_ == live->uid) {   // tests: gone before the tap starts
      std::vector<DeviceInfo> hal;
      for (const DeviceInfo& d : devices_)
        if (d.uid != live->uid) hal.push_back(d);
      fakeHalDevices_ = std::move(hal);
      fakeUnplugDuringStart_.clear();
      error_ = "Live's device '" + live->name + "': device lost";
      return;
    }
    foreign_ = live->uid != dev->uid;
    tapRunning_ = foreign_;   // review round 2: the fake's tap (the test writes its cycles) runs with a foreign engine
    liveDeviceName_ = live->name;
    liveTiming_ = DeviceTiming{};
    liveTiming_.sampleRate = live->nominalRate > 0.0 ? live->nominalRate : 48000.0;
    liveTiming_.bufferFrames = 256;
    engineInfo_ = *dev;   // phase D fixes: what a notification re-reads
    liveInfo_ = *live;
    if (foreign_) {   // the fake's latencies: the buffers, no safety offset, no latency, one stream per device
      // Task 15b: the configured buffer, set (the fake's BufferHal) before the device opens and the preliminary read.
      const std::optional<uint32_t> requested = requestedBufferLocked(device);
      if (requested)
        if (const std::string e = requestBufferLocked(*dev, *requested); !e.empty()) {
          error_ = "config: " + e;
          foreign_ = tapRunning_ = false;
          return;
        }
      DeviceLatency devLat, liveLat;
      readLatencyPairLocked(*dev, *live, devLat, liveLat);
      if (!alignLocked(device, dev->name, devLat, liveLat)) {
        foreign_ = tapRunning_ = false;
        armLiveRetryLocked(*live, liveLat);   // Gate F fixes (M2, Note 2), as startLocked
        return;
      }
      // Review round 2: the device "opens" with the latencies a timing change left (fakeLatencyAtOpen): the authoritative
      // alignment is recomputed from them, as startLocked does after its clients' listeners are in place. Task 15b: in
      // startLocked's two attempts; an accepted buffer that is not the configured size is set once more (the second
      // attempt), and a second such buffer refuses the start.
      bool moved = false;
      const auto atOpen = [this, &moved](const std::string& u, DeviceLatency& lat) {
        const auto it = fakeLatencyAtOpen_.find(u);
        if (it == fakeLatencyAtOpen_.end()) return;
        lat = fakeLatencies_[u] = it->second.first;   // another client left the device so
        moved = true;
        if (--it->second.second <= 0) fakeLatencyAtOpen_.erase(it);
      };
      for (int attempt = 0;; ++attempt) {
        readLatencyPairLocked(*dev, *live, devLat, liveLat);
        atOpen(dev->uid, devLat);
        atOpen(live->uid, liveLat);
        if (requested && devLat.bufferFrames != *requested) {
          const std::string e = attempt == 1 ? bufferSettledText(dev->name, *requested, devLat.bufferFrames)
                                             : requestBufferLocked(*dev, *requested);
          if (e.empty()) continue;
          error_ = "config: " + e;
          fakeLatencyAtOpen_.clear();
          foreign_ = tapRunning_ = false;
          return;
        }
        if (!alignLocked(device, dev->name, devLat, liveLat)) {
          fakeLatencyAtOpen_.clear();
          foreign_ = tapRunning_ = false;
          armLiveRetryLocked(*live, liveLat);   // Gate F fixes (M2, Note 2), as startLocked
          return;
        }
        break;
      }
      fakeLatencyAtOpen_.clear();
      if ((moved || requested) && devLat.bufferFrames > 0) {   // review round 3: the accepted snapshot's buffer opens the epoch
        fakeFrames_ = devLat.bufferFrames;
        fakeMaxFrames_ = std::max(fakeMaxFrames_, fakeFrames_);
      }
    }
    if (!revalidateAggregateLocked(device, *dev, aggregate)) { foreign_ = tapRunning_ = false; return; }   // before the epoch opens
    if (!foreign_) bufferNoticeLocked(device, *dev);   // Task 15b: Live's own device keeps Live's size
    uid = dev->uid;
    deviceInputs = dev->inputChannels;
  }
  DeviceOutputTable table;
  if (const std::string e = deviceOutputTable(config_.studio, ports_->table(), ports_->device(), config_.outputTrims, table); !e.empty()) {
    error_ = "config: " + e;
    return;
  }
  io_.prepare(IoCore::StartParams{fakeRate_, table, 0});
  cutRecordSeen_ = CutRecord{};   // Task 15c fixes (Codex review of 43aee1c #2): a start's record is zero, never the last run's
  sampleRate_ = fakeRate_;
  deviceUid_ = uid;
  applyInputTrimsLocked();
  // Task 16 (T15-1): with a fake device, the client's input decision on it (one float32 stream of its input channels):
  // an input it cannot carry is left out and named (status().inputSkipped). Inputs stay on as before (fakeInputsOn_).
  std::string skipped;
  if (deviceInputs && inputsEnabled_ && !fakeRefuseInputs_) {
    InputChannels channels;
    for (int i = 0; i < InputBlock::kInputs && i < table.inputs; ++i) channels[size_t(i)] = table.inputChannel[size_t(i)];
    if (const InputPlan plan = planInputs({*deviceInputs}, {true}, channels); plan.on) skipped = plan.skipped;
  }
  {
    std::lock_guard<std::mutex> io(fakeIo_);
    fakeBuf_.assign(32, std::vector<float>(fakeMaxFrames_, 0.f));
    fakePtrs_.clear();
    for (auto& b : fakeBuf_) fakePtrs_.push_back(b.data());
    for (auto& v : fakeIn_) v.assign(fakeMaxFrames_, 0.f);
    error_.clear();   // review fix (Opus Tasks 7-9 #6): nothing fails from here: a fake that runs reports no earlier refusal
    fakeInputsOn_ = inputsEnabled_ && !fakeRefuseInputs_;
    fakeInputSkipped_ = std::move(skipped);
    fakeRunning_ = true;
  }
  foreignDelta_.store(foreign_ ? delta_ : kSameDevice, std::memory_order_release);   // before the epoch opens (timeline())
  io_.publishEpoch(++fakeGeneration_, fakeFrames_);
}

bool Bridge::fakeCycle(int frames, const std::array<float, 4>* raw) {
  std::lock_guard<std::mutex> io(fakeIo_);
  if (!fakeRunning_ || frames <= 0 || uint32_t(frames) > fakeMaxFrames_) return false;
  CycleInfo c;
  c.outputSample = fakeSample_;
  c.frames = frames;
  c.timestampValid = false;
  fakeSample_ += frames;
  InputBlock in;
  in.on = fakeInputsOn_;
  in.mapped = fakeInputsOn_ ? 0x0fu : 0u;
  for (int i = 0; raw && fakeInputsOn_ && i < 4; ++i) {
    const float x = (*raw)[size_t(i)];
    if (x != x) continue;   // NaN: not delivered
    std::fill(fakeIn_[size_t(i)].begin(), fakeIn_[size_t(i)].begin() + frames, x);
    in.chans[size_t(i)] = fakeIn_[size_t(i)].data();
    in.valid |= 1u << i;
  }
  io_.render(c, in, fakePtrs_.data(), int(fakePtrs_.size()));
  return true;
}

bool Bridge::fakeRewind() {
  std::lock_guard<std::mutex> io(fakeIo_);
  if (!fakeRunning_) return false;
  CycleInfo c;
  c.frames = int(fakeFrames_);
  c.outputSample = fakeSample_;
  io_.render(c, fakePtrs_.data(), int(fakePtrs_.size()));   // a valid cycle: the io core's last valid sample
  c.outputSample = fakeSample_ - int64_t(fakeFrames_);       // and the device's sample time goes backwards
  io_.render(c, fakePtrs_.data(), int(fakePtrs_.size()));
  return true;
}

void Bridge::fakeStop() {
  std::lock_guard<std::mutex> g(mutex_);
  fakeMode_ = false;
  stopLocked();
}

void Bridge::fakeCutRecordReadFails(bool on) {
  std::lock_guard<std::mutex> g(mutex_);
  fakeCutRecordTorn_ = on;
}

void Bridge::fakeRefuseInputs(bool refuse) {
  std::lock_guard<std::mutex> g(mutex_);
  fakeRefuseInputs_ = refuse;
}

bool Bridge::inputsEnabled() const {
  std::lock_guard<std::mutex> g(mutex_);
  return inputsEnabled_;
}

std::string Bridge::deviceInputNameLocked(int input) const {
  const std::vector<int> ins = ports_->table().deviceInputs(ports_->device());
  if (input < 1 || size_t(input) > ins.size()) return {};
  const TableInput* in = ports_->table().input(ins[size_t(input - 1)]);
  return in ? in->name : std::string();
}

bool Bridge::saveInputTrim(const InputTrim& in, std::string& error) {
  std::lock_guard<std::mutex> g(mutex_);
  // Review fix (Opus Tasks 7-9 #5): a trim measured on the device's input n is stored by the port that input carries
  // (applyInputTrimsLocked applies it by that name), not as es8.in<n>.
  InputTrim t = in;
  if (t.inputPort.empty()) t.inputPort = deviceInputNameLocked(t.input);
  StudioConfig next = config_;
  if (!putInputTrim(next, t)) { error = "trim out of bounds"; return false; }
  const ConfigStore::SaveOutcome saved = store_.saveOutcome(next);
  if (saved == ConfigStore::SaveOutcome::Failed) { error = saveFailedText(store_); return false; }   // gate F #4: not stored
  config_ = std::move(next);
  if (t.deviceUid == deviceUid_) applyInputTrimsLocked();   // M7: by the port's device-local index
  if (saved == ConfigStore::SaveOutcome::Withheld) { error = kConfigWithheld; return false; }   // this session only
  return true;
}

bool Bridge::removeInputTrim(const std::string& deviceUid, int input, std::string& error) {
  std::lock_guard<std::mutex> g(mutex_);
  const std::string port = deviceInputNameLocked(input);   // review fix (Opus Tasks 7-9 #5): by the port, as saved
  StudioConfig next = config_;
  if (port.empty() ? !rackbridge::removeInputTrim(next, deviceUid, input) : !rackbridge::removeInputTrim(next, deviceUid, port)) {
    error = "no trim stored";
    return false;
  }
  const ConfigStore::SaveOutcome saved = store_.saveOutcome(next);
  if (saved == ConfigStore::SaveOutcome::Failed) { error = saveFailedText(store_); return false; }   // gate F #4: kept
  config_ = std::move(next);
  if (deviceUid == deviceUid_) applyInputTrimsLocked();
  if (saved == ConfigStore::SaveOutcome::Withheld) { error = kConfigWithheld; return false; }   // removed for this session
  return true;
}

std::string Bridge::deviceUid() const {
  std::lock_guard<std::mutex> g(mutex_);
  return deviceUid_;
}

void Bridge::applyInputTrimsLocked() {
  // M7: the device's input i (device-local) is the table's input port there; its trim is found by that port's name.
  const std::vector<int> ports = ports_->table().deviceInputs(ports_->device());
  for (int i = 1; i <= InputBlock::kInputs; ++i) {
    const TableInput* in = size_t(i - 1) < ports.size() ? ports_->table().input(ports[size_t(i - 1)]) : nullptr;
    const InputTrim* t = deviceUid_.empty() || !in ? nullptr : findInputTrim(config_, deviceUid_, in->name);
    const AppliedInputTrim a = appliedInputTrim(in ? in->voltsFs : kUntrimmedGain, t);   // Decision 56: the port's volts
    io_.setInputTrim(i, a.gain, a.offset, a.trimmed);
  }
}

StudioConfig Bridge::config() const {
  std::lock_guard<std::mutex> g(mutex_);
  return config_;
}

StudioConfig Bridge::migratedDraft() const {
  std::lock_guard<std::mutex> g(mutex_);
  return store_.migratedDraft(config_);
}

std::string Bridge::setConfig(const StudioConfig& c, bool withInputTrims) {
  std::lock_guard<std::mutex> g(mutex_);
  StudioConfig next = c;
  // The trims are saveInputTrim's and removeInputTrim's (batch B: a stale copy); the recovery's Apply brings its own.
  if (!withInputTrims) next.inputTrims = config_.inputTrims;
  next.inputsAllowed = config_.inputsAllowed;   // the switch is setInputsAllowed's (same reason)
  syncMigratedStudio(next);   // M7, phase B: the editor still edits the v2 fields; a migrated studio follows them
  // Review fix (Opus Tasks 7-9 #1): design §4.2, a refused studio is never applied. An explicit studio's refusal is
  // recomputed from the edited studio (an edit that mends it clears it), and a studio that fails studioError() is
  // never saved (ConfigStore::save, for every caller): config.json keeps the last valid one (a migrated studio's v1/v2
  // file re-migrates at the next launch, as it did in v0.1), and startLocked() refuses it for this session.
  next.studioRefused = studioEditRefusal(next);
  // Gate F #4: a save the file system refuses changes nothing (no stop, no new epoch): the caller reports it and keeps
  // its edit for a retry. A withheld one (a refused studio, or one studioError() refuses) is this session's only.
  if (store_.saveOutcome(next) == ConfigStore::SaveOutcome::Failed) return saveFailedText(store_);
  // Task 15c (GD-3): a new studio epoch restarts a running (or wanted) engine: recorded before it acts.
  const bool acts = runningLocked() || wantHardware_ > 0;
  const uint32_t epochWas = studioEpoch();
  const uint32_t a = acts ? beginRestartLocked("studio", engineDeviceNameLocked(), "") : 0;
  stopLocked();
  config_ = std::move(next);
  rebuildStudioLocked();   // M7: a new studio epoch (design §6.2)
  if (a != 0)
    for (RestartAttempt& r : restarts_)
      if (r.attempt == a) r.detail = "studio epoch " + std::to_string(epochWas) + " -> " + std::to_string(studioEpoch());
  if (wantHardware_ > 0) startLocked();
  if (a != 0) endRestartLocked(a);
  return {};
}

void Bridge::restart() {
  std::lock_guard<std::mutex> g(mutex_);
  restartEngineLocked("restart audio", engineDeviceNameLocked(), "");   // Task 15c (GD-3)
}

bool Bridge::serviceRestart() {
  std::lock_guard<std::mutex> g(mutex_);
  if (!io_.restartRequested()) return false;
  // Task 15c (GD-3): the io thread saw the sample time go backwards; the stop's reclaim() clears the request.
  restartEngineLocked("rewind", engineDeviceNameLocked(), "sample time went backwards");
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
  // Task 15c: dropped, cuts, cutFenced and unanchored from the io core's one coherent cut record (the last good one when
  // a read meets a publication), so a cut and its discards arrive together and the identities hold per status.
  if (CutRecord rec; !fakeCutRecordTorn_ && io_.cutRecord(rec)) cutRecordSeen_ = rec;
  s.cutRecord = cutRecordSeen_;
  s.restarts = restarts_;   // Task 15c (GD-3)
  s.dropped = s.cutRecord.dropped();
  s.unanchored = s.cutRecord.unanchored();
  s.overloads = client_.overloads();
  s.badCycles = client_.badCycles();
  s.cycles = client_.cycles();
  s.pushFailures = pushFailures_.load(std::memory_order_relaxed);
  s.cuts = s.cutRecord.cuts();   // Task 15a (v9.12): since this start; Task 15c: from the cut record
  s.cutFenced = s.cutRecord.cutFenced;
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
  s.inputsEnabled = inputsEnabled_;
  s.inputsOn = inputsOnLocked();
  if (inputsEnabled_ && runningLocked() && !s.inputsOn) s.inputError = fakeRunning_ ? "fake inputs refused" : client_.inputError();
  // Task 16 (T15-1): with inputs on, the client's input error is the first input its plan left out (planInputsLocked).
  if (inputsEnabled_ && runningLocked() && s.inputsOn) s.inputSkipped = fakeRunning_ ? fakeInputSkipped_ : client_.inputError();
  s.inputLost = io.inputLost;
  s.nonFinite = io.nonFinite;
  s.deviceUid = deviceUid_;
  s.liveDevice = !liveDeviceName_.empty() ? liveDeviceName_ : config_.studio.liveDevice.name;
  s.deviceNotices = deviceNotices_;
  s.foreign = foreign_ && runningLocked();
  s.liveError = liveError_;
  if (s.foreign) {
    s.liveRate = liveTiming_.sampleRate;
    s.liveBufferFrames = liveTiming_.bufferFrames;
    s.commonDelayMs = double(commonDelay_) / 1e6;
    s.deltaMs = double(delta_) / 1e6;
    s.liveBlocksHeld = liveBlocksHeld_;
    s.residuals = residuals_;
  }
  s.timelineFilter.liveReanchors = tap_->filterReanchors();   // M7 v9: cumulative, any engine state
  s.timelineFilter.liveOutliers = tap_->filterOutliers();
  s.timelineFilter.liveLargeOutliers = tap_->filterLargeOutliers();   // Task 15a (v9.7)
  s.timelineFilter.tapEarlyStarts = tap_->earlyStarts();
  s.timelineFilter.livePeriodPpm = tap_->filterPeriodPpm();   // Gate D rerun
  s.timelineFilter.liveLastRestart = timelineRestartName(tap_->filterLastRestart());
  s.timelineFilter.deviceReanchors = io.timelineReanchors;
  s.timelineFilter.deviceOutliers = io.timelineOutliers;
  return s;
}

std::shared_ptr<const StudioPortResolver> Bridge::ports() const {
  std::lock_guard<std::mutex> g(mutex_);
  return ports_;
}

void Bridge::applyReservationsLocked() {
  // M7 (design §4.2, §4.4): from the table: a host output carrying an ES-5's data ("ES-5 data", v0.1's text), and an
  // unavailable port ("not mapped"). The ports of absent modules do not exist (v0.1's "ES-5 disabled" goes).
  const StudioTable& t = ports_->table();
  for (int o = 0; o < registry_.size(); ++o) {
    const TableOutput* out = t.output(o);
    const std::string reason = !out ? std::string(kNotMappedReason) : !out->reserved.empty() ? out->reserved
                               : !out->available ? std::string(kNotMappedReason) : std::string();
    if (reason.empty()) {
      registry_.unreserve(PortId(o));
      continue;
    }
    if (std::optional<Claim> ev = registry_.reserve(PortId(o), reason)) {
      ++evicted_;
      lastEviction_ = Eviction{PortId(o), out ? out->name : std::string(), ev->instanceId, ev->label, reason};
    }
  }
}

void Bridge::rebuildStudioLocked() {
  // The old epoch's claims, by name, in instance order (then ordinal order within an instance).
  struct Held { std::string name; Claim claim; };
  std::vector<Held> held;
  if (ports_)
    for (const PortStatus& p : registry_.snapshot())
      if (p.owner)
        if (const TableOutput* t = ports_->table().output(portOrdinal(p.id))) held.push_back(Held{t->name, *p.owner});
  std::stable_sort(held.begin(), held.end(), [](const Held& a, const Held& b) { return a.claim.instanceId < b.claim.instanceId; });
  ports_ = std::make_shared<const StudioPortResolver>(config_.studio, defaultInstanceDevice(config_.studio));
  registry_.reset(int(ports_->table().outputs().size()));
  applyReservationsLocked();
  for (const Held& h : held) {
    // Review fix (Codex B1, Opus Task 6 #2): by the table, not the resolver, so a port that became unavailable (now
    // reserved "not mapped") is an eviction (Decision 15); only a port that is gone, or on another device, is dropped
    // silently (the instance's pass shows its name unresolved).
    const int o = ports_->table().outputOrdinal(h.name);
    const TableOutput* t = ports_->table().output(o);
    if (!t || t->device != ports_->device() || o >= registry_.size()) continue;
    const PortId p(o);
    if (registry_.claim(p, h.claim) == ClaimResult::Reserved) {
      ++evicted_;
      lastEviction_ = Eviction{p, h.name, h.claim.instanceId, h.claim.label, registry_.reservedReason(p).value_or("reserved")};
    }
  }
  studioEpoch_.fetch_add(1, std::memory_order_acq_rel);
}

void Bridge::startLocked(bool retried) {
  if (client_.state() == ClientState::Running || fakeRunning_) return;
  disarmLiveRetryLocked();   // Gate F fixes (M2, Note 2): every start attempt replaces an earlier refusal's retry
  effectiveState_.reset();   // every start attempt replaces the last device event's state; a failure sets error_
  // M7 (design §5.2): a refused studio is never started, the fake included: config.json stays as the user left it.
  if (!config_.studioRefused.empty()) { error_ = "config.json: studio refused: " + config_.studioRefused; return; }
  if (noDevice_) {
    if (fakeMode_) fakeStartLocked(retried);   // tests: the fake device starts where the real one would
    else error_ = kNoDevice;
    return;
  }
  // M7 (design §4.1, §5.2): a refused studio stays stopped; the instances' studio device is found by its UID, and only a
  // record without one by the name rule (exact, then substring, exactly one match), whose UID is then recorded. A
  // device whose UID is known and absent is offline: never replaced by another of the same name.
  const std::string device = ports_->device();
  StudioDevice* sd = nullptr;
  for (StudioDevice& d : config_.studio.devices)
    if (d.id == device) sd = &d;
  if (!sd) { error_ = "config: the studio has no device"; return; }
  const std::optional<DeviceInfo> dev = findDeviceLocked(sd->uid, sd->name);
  if (!dev) {
    error_ = !sd->uid.empty() ? "'" + sd->name + "' is not connected" : "device '" + sd->name + "' not found";
    return;
  }
  // Review fix (Opus Tasks 7-9 #2): a UID found by the name rule stays recorded only if this start succeeds (the device
  // runs when startLocked returns); a failed start leaves the name rule for the next attempt. Phase D fixes (T11-1):
  // Live's device likewise (resolveLiveLocked records its UID found by the name rule).
  struct KeepUidIfRunning {
    Bridge* bridge;
    StudioDevice* device;
    bool found;
    bool liveFound;
    ~KeepUidIfRunning() {
      if (bridge->runningLocked()) return;
      if (found) device->uid.clear();
      if (liveFound) bridge->config_.studio.liveDevice.uid.clear();
    }
  } keepUid{this, sd, sd->uid.empty(), config_.studio.liveDevice.uid.empty()};
  if (sd->uid.empty()) sd->uid = dev->uid;   // saved with the next save: from now on the UID is the identity
  // M7: the studio, checked against the device (channel counts, and the rate its modules allow: design §4.3, §8.7),
  // and what this device's renderer writes.
  double rate = 0;
  if (!readNominalRate(dev->id, rate) || !(rate > 0.0)) {
    error_ = "could not read the sample rate of '" + dev->name + "'";
    return;
  }
  if (const std::string e = rateRuleErrorLocked(device, *dev, rate); !e.empty()) { error_ = e; return; }
  // M7 phase D (design §8.3): Live's device. On it, today's path; elsewhere the timing tap maps Live's blocks.
  std::optional<DeviceInfo> live;
  if (!resolveLiveLocked(*dev, live)) return;
  DeviceOutputTable table;
  if (const std::string e = deviceOutputTable(config_.studio, ports_->table(), device, config_.outputTrims, table); !e.empty()) {
    error_ = "config: " + e;
    return;
  }
  if (!lock_.tryLock()) { error_ = kLockHeld; return; }
  // M7 (design §8.6): an aggregate's encoded data needs its sub-device unresampled; unreadable facts refuse it. Review
  // round 1: its listeners first (a failure refuses encoded data), then the authoritative read and the check; the facts
  // are read again before the epoch opens. A change after the listeners are in place restarts the engine.
  AggregateFacts aggregate;
  if (!aggregateGateLocked(device, *dev, aggregate)) {
    cleanupStoppedLocked();   // the watch goes with it
    return;
  }
  foreign_ = live->uid != dev->uid;
  liveDeviceName_ = live->name;
  engineInfo_ = *dev;   // phase D fixes: what a notification re-reads
  liveInfo_ = *live;
  // Task 15b: config.json's buffer size for the engine's device, set on a foreign engine's device before the client opens
  // it (this process's setting, never restored); Live's own device keeps the size Live sets (a notice says so).
  const std::optional<uint32_t> requested = foreign_ ? requestedBufferLocked(device) : std::nullopt;
  if (foreign_) {
    // The tap first: the engine's alignment needs Live's buffer and latency (Task 13), and a Live timeline that cannot
    // be followed is no reason to drive the rack. Its events come to main like the engine's (onTapEvent).
    const uint32_t tapToken = tapToken_.fetch_add(1, std::memory_order_acq_rel) + 1;
    tap_->onStateChange = [this, tapToken, lifeline = lifeline_](ClientState st) {
      auto* ev = new TapEvent{this, lifeline, tapToken, st, tap_->lastError()};
      dispatch_async_f(dispatch_get_main_queue(), ev, &Bridge::handleTapEvent);
    };
    std::string terr;
    if (!tap_->start(live->id, terr)) {
      error_ = "Live's device '" + live->name + "': " + (terr.empty() ? tap_->lastError() : terr);
      cleanupStoppedLocked();   // phase D fixes (T14-2): the aggregate watch, its notices and its token go too
      return;
    }
    tapRunning_ = true;
    liveTiming_ = tap_->timing();
    liveError_.clear();
    if (requested)   // Task 15b: before the alignment's preliminary read, so the budget is the size in force
      if (const std::string e = requestBufferLocked(*dev, *requested); !e.empty()) {
        error_ = "config: " + e;
        cleanupStoppedLocked();
        return;
      }
    DeviceLatency devLat, liveLat;
    if (!readLatencyPairLocked(*dev, *live, devLat, liveLat)) {
      error_ = "could not read the latencies of '" + dev->name + "' and '" + live->name + "'";
      cleanupStoppedLocked();
      return;
    }
    if (!alignLocked(device, dev->name, devLat, liveLat)) {   // preliminary: refuses before the device is opened
      cleanupStoppedLocked();
      armLiveRetryLocked(*live, liveLat);   // Gate F fixes (M2, Note 2): tried again when Live's rate or buffer changes
      return;
    }
  }

  // Barrier: the client's control queue is serial, so once stop() returns no listener of an earlier run is still
  // executing the onStateChange we replace below. Harmless when stopped (it only bumps the client's generation).
  client_.stop();
  // No IOProc runs: the io-owned objects are ours. Fresh timeline.
  io_.prepare(IoCore::StartParams{rate, table, startTrimFrames(config_.trimMs, rate)});
  cutRecordSeen_ = CutRecord{};   // Task 15c fixes (Codex review of 43aee1c #2): a start's record is zero, never the last run's
  client_.resetCounters();   // stopped just above: no IOProc, no overload listener
  // A render thread may still push: a failure landing between this store and the next read is simply counted in the new run.
  pushFailures_.store(0, std::memory_order_relaxed);
  sampleRate_ = rate;

  // The token is fixed before the start, so an event from this very start carries it; the callback is installed
  // before client_.start(), whose work runs on the control queue, so no event can precede it. It reads no bridge
  // member except the client's error and posts to the main thread.
  const uint32_t token = startToken_.fetch_add(1, std::memory_order_acq_rel) + 1;
  client_.onStateChange = [this, token, lifeline = lifeline_](ClientState st) {
    auto* ev = new ClientEvent{this, lifeline, token, st, client_.lastError()};
    dispatch_async_f(dispatch_get_main_queue(), ev, &Bridge::handleClientEvent);
  };
  deviceUid_ = dev->uid;
  engineDevice_ = dev->id;   // review round 1: the flush latency's reads after a latency change
  applyInputTrimsLocked();   // M4: the trims of this device, before its first cycle
  // Review round 1: the device's rate moved between the preflight read and the client's open (the client re-reads it once
  // its listener is installed): the studio's rule at the new rate decides (its text), else one retry at that rate.
  const std::optional<DeviceInfo> opened = dev;
  const auto rateMoved = [this, retried, device, opened](double now) {
    startToken_.fetch_add(1, std::memory_order_acq_rel);
    client_.stop();
    cleanupStoppedLocked();
    if (!(now > 0.0) && !readNominalRate(opened->id, now)) now = 0.0;
    if (now > 0.0)
      if (const std::string e = rateRuleErrorLocked(device, *opened, now); !e.empty()) { error_ = e; return; }
    if (!retried && now > 0.0) { startLocked(true); return; }
    error_ = kRateMovedAtStart;
  };
  std::string err;
  InputRequest inputs;       // M4: the latch, and where the ES-8 inputs are (config es8InDeviceChannels)
  inputs.on = inputsEnabled_;
  for (int i = 0; i < InputBlock::kInputs && i < table.inputs; ++i) inputs.channels[size_t(i)] = table.inputChannel[size_t(i)];
  if (!client_.start(dev->id, [this](const CycleInfo& c, const InputBlock& in, float* const* chans, int n) { io_.render(c, in, chans, n); },
                     err, inputs)) {
    if (err == kRateMovedAtStart) { rateMoved(0.0); return; }
    error_ = err.empty() ? client_.lastError() : err;
    startToken_.fetch_add(1, std::memory_order_acq_rel);
    client_.stop();
    cleanupStoppedLocked();
    return;
  }
  const DeviceTiming t = client_.deviceTiming();
  if (t.sampleRate != rate) {   // the rate moved between our read and the client's
    rateMoved(t.sampleRate);
    return;
  }
  // Review rounds 2-3: the authoritative timing, now that both clients' listeners are installed: one completed,
  // coherent publication of each client (timingSnapshot: never while a listener's update runs), the latencies read
  // again, Δ and the budget recomputed from them; that same accepted snapshot then sets the flush wait and opens the
  // epoch. An update that began during the read (or one still running) retries once; a second fails the start visibly.
  DeviceTiming accepted = t;
  for (int attempt = 0;; ++attempt) {
    uint64_t seqDev = 0, seqTap = 0;
    DeviceTiming liveNow;
    bool coherent = client_.timingSnapshot(accepted, seqDev) && (!foreign_ || tap_->timingSnapshot(liveNow, seqTap));
    bool resize = false;   // Task 15b: the accepted buffer is not the configured size
    if (coherent && foreign_) {
      DeviceLatency devLat, liveLat;
      const bool read = readLatencyPairLocked(*dev, *live, devLat, liveLat);
      // Phase D fixes (T13-3): the HAL reads must be the accepted snapshots' timing (a change the read saw before its
      // listener published it): otherwise this attempt is not coherent and retries.
      if (read && !(timingAgrees(devLat, accepted) && timingAgrees(liveLat, liveNow))) coherent = false;
      else if (read && requested && accepted.bufferFrames != *requested) resize = true;   // judged before the budget
      else if (!read || !alignLocked(device, dev->name, devLat, liveLat)) {
        if (!read) error_ = "could not read the latencies of '" + dev->name + "' and '" + live->name + "'";
        startToken_.fetch_add(1, std::memory_order_acq_rel);
        client_.stop();
        cleanupStoppedLocked();
        if (read) armLiveRetryLocked(*live, liveLat);   // Gate F fixes (M2, Note 2): the budget refused it
        return;
      } else {
        liveTiming_ = liveNow;
      }
    }
    if (resize) {
      // Task 15b: another client in this process changed the size between the setting and the open: set it once more
      // and take the second attempt (the loop's bound is unchanged); a second such buffer, or a failed re-set, refuses.
      const std::string e = attempt == 1 ? bufferSettledText(dev->name, *requested, accepted.bufferFrames)
                                         : requestBufferLocked(*dev, *requested);
      if (!e.empty()) {
        error_ = "config: " + e;
        startToken_.fetch_add(1, std::memory_order_acq_rel);
        client_.stop();
        cleanupStoppedLocked();
        return;
      }
      // The client's buffer listener publishes the change on its control queue: wait (bounded) for that completed
      // publication, so the second attempt does not read the one in flight.
      for (int i = 0; i < 100; ++i) {
        DeviceTiming now;
        uint64_t seq = 0;
        if (client_.timingSnapshot(now, seq) && now.bufferFrames == *requested) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      continue;
    }
    if (coherent && client_.timingUnchanged(seqDev) && (!foreign_ || tap_->timingUnchanged(seqTap))) break;
    if (attempt == 1) {
      error_ = "the timing of '" + dev->name + "'" + (foreign_ ? " or '" + live->name + "'" : std::string()) +
               " kept changing during the start";
      startToken_.fetch_add(1, std::memory_order_acq_rel);
      client_.stop();
      cleanupStoppedLocked();
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));   // a listener's update in flight: let it complete
  }
  io_.setOutputTiming(accepted.safetyOffset, flushLatencyLocked(device, dev->id, accepted));   // the slowest stream
  foreignDelta_.store(foreign_ ? delta_ : kSameDevice, std::memory_order_release);   // before the epoch opens (timeline())
  error_.clear();
  warning_.clear();   // the outputs are driven again: the last stop's warning no longer applies
  deviceName_ = dev->name;
  // Last: an instance that sees the new epoch may push at once. Every start (and every teardown) gives the client
  // a new generation, so commands stamped before this start are dropped on the io thread.
  // M7 (design §8.6): the aggregate's facts once more before the epoch opens (review round 1); a change after this is
  // reported by the watch installed at the gate and restarts this engine under a new epoch, the checks redone.
  if (!revalidateAggregateLocked(device, *dev, aggregate)) {
    startToken_.fetch_add(1, std::memory_order_acq_rel);
    client_.stop();
    cleanupStoppedLocked();
    return;
  }
  if (!foreign_) bufferNoticeLocked(device, *dev);   // Task 15b: Live's own device keeps Live's size
  io_.publishEpoch(client_.generation(), accepted.bufferFrames);   // review round 3: the accepted snapshot's buffer
}

// A clean stop (the last instance detached, restart, setConfig) clears error_ and effectiveState_: nothing is
// wrong once nobody wants the hardware. onClientEvent sets them again after its stop. With RACKBRIDGE_NO_DEVICE
// the error stays: status keeps saying why there is no hardware.
void Bridge::stopLocked() {
  disarmLiveRetryLocked();   // Gate F fixes (M2, Note 2): a stop (a detach, a restart, a new studio) ends a refusal's retry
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
  if (fakeRunning_) {   // tests: the fake device stops after a cycle in flight, as AudioDeviceStop does
    std::lock_guard<std::mutex> io(fakeIo_);
    fakeRunning_ = false;
  }
  io_.publishEpoch(0, 0);                                  // instances stop pushing
  startToken_.fetch_add(1, std::memory_order_acq_rel);    // events from the client being stopped are now stale
  client_.stop();
  cleanupStoppedLocked();
  effectiveState_.reset();
  if (!noDevice_) error_.clear();
}

void Bridge::cleanupStoppedLocked() {
  // M7: the tap after the engine (its instances already see the closed epoch), and Live's timeline with it.
  tapToken_.fetch_add(1, std::memory_order_acq_rel);
  // Phase D fixes (T11-3): always (idempotent): after a tap failure tapRunning_ is already false, and this stop is the
  // barrier before the next start assigns tap_->onStateChange (the failed tap's control queue may still be in it).
  if (!noDevice_) tap_->stop();
  tapRunning_ = false;
  if (noDevice_ && foreign_) liveAnchor_.invalidate();   // tests: the fake's cycles end with its engine
  foreignDelta_.store(kSameDevice, std::memory_order_release);
  foreign_ = false;
  liveTiming_ = DeviceTiming{};
  liveError_.clear();
  delta_ = commonDelay_ = 0;
  liveBlocksHeld_ = 0;
  residuals_.clear();
  aggregateToken_.fetch_add(1, std::memory_order_acq_rel);   // a change reported for the stopped engine is stale
  if (!noDevice_) aggregateWatch_->stop();
  deviceNotices_.clear();
  fakeWatchedSubs_.clear();
  engineInfo_.reset();
  liveInfo_.reset();
  alignedDev_ = alignedLive_ = DeviceLatency{};
  checkedAggregate_ = AggregateFacts{};
  io_.reclaim();   // epoch 0, renderer and anchor reset, rings cleared, zombies freed
  dropInputReleaseLocked();   // M4: reclaim cleared every hold; a pending release is obsolete
  sampleRate_ = 0.0;
  deviceName_.clear();
  deviceUid_.clear();
  engineDevice_ = kAudioObjectUnknown;
  lock_.unlock();
}

std::optional<DeviceInfo> Bridge::findDeviceLocked(const std::string& uid, const std::string& name) {
  // The pure rule (resolveStudioDevice: by UID, else the name rule with exactly one match); the callers word the error.
  const StudioDevice wanted{"", uid, name};
  std::optional<DeviceInfo> dev = resolveStudioDevice(devices_, wanted).device;
  if (!dev && !noDevice_) {   // the listener may not have caught up (or failed to install): look again
    devices_ = listOutputDevices();
    dev = resolveStudioDevice(devices_, wanted).device;
  }
  return dev;
}

bool Bridge::resolveLiveLocked(const DeviceInfo& engineDevice, std::optional<DeviceInfo>& live) {
  LiveDevice& ld = config_.studio.liveDevice;
  if (ld.uid.empty() && ld.name.empty()) {   // no Live device recorded: Live and the engine share the device (v0.1)
    live = engineDevice;
    return true;
  }
  live = ld.uid == engineDevice.uid && !ld.uid.empty() ? std::optional<DeviceInfo>(engineDevice) : findDeviceLocked(ld.uid, ld.name);
  if (!live) {
    error_ = !ld.uid.empty() ? "Live's device '" + ld.name + "' is not connected" : "Live's device '" + ld.name + "' not found";
    return false;
  }
  if (ld.uid.empty()) ld.uid = live->uid;   // recorded like the studio device's (saved with the next save)
  return true;
}

std::vector<int> Bridge::moduleChannelsLocked(const StudioModule& m) const {
  // The device channels a module writes, in jack order: its mapped outputs, an ES-5's data channels (the right one
  // while headers 4-6 are used). ESX modules write through their ES-5's.
  std::vector<int> v;
  for (int ch : m.outs)
    if (ch > 0) v.push_back(ch);
  if (m.type == ModuleType::Es5) {
    const std::array<int, 2> d = es5DataChannels(config_.studio, m);
    if (d[0] > 0) v.push_back(d[0]);
    if (d[1] > 0 && es5RightUsed(config_.studio, m)) v.push_back(d[1]);
  }
  return v;
}

uint32_t Bridge::flushLatencyLocked(const std::string& device, AudioDeviceID dev, const DeviceTiming& t) const {
  // Review round 1: the stop waits out the latency of the slowest stream the engine writes (an ES-5 or an ESX-8CV on a
  // later stream than the first), not the first stream's (DeviceTiming::outputLatency); that when the streams cannot be
  // read.
  DeviceLatency lat;
  if (noDevice_ || !readDeviceLatency(dev, lat)) return t.outputLatency;
  std::vector<int> chans;
  for (const StudioModule& m : config_.studio.modules)
    if (moduleDevice(config_.studio, m) == device)
      for (int ch : moduleChannelsLocked(m)) chans.push_back(ch);
  return std::max(t.outputLatency, flushLatencyFrames(lat, chans));

}

AggregateFacts Bridge::readAggregateLocked(const DeviceInfo& dev) {
  AggregateFacts f;
  if (noDevice_) {   // tests: the fake's facts, which may change after a number of reads (fakeAggregateChange)
    const auto it = fakeAggregates_.find(dev.uid);
    if (it == fakeAggregates_.end()) return f;
    f = it->second;
    if (const auto n = fakeAggregateNext_.find(dev.uid); n != fakeAggregateNext_.end() && --n->second.reads <= 0) {
      it->second = n->second.facts;
      fakeAggregateNext_.erase(n);
    }
  } else if (!readAggregateFacts(dev.id, f)) {   // the class could not be read: treated as an aggregate whose facts are unknown
    f = AggregateFacts{};
    f.isAggregate = true;
    f.readable = false;
  }
  if (noDevice_ && f.isAggregate && f.outputs < 0) {   // tests: the fake device's current count (phase D fixes B, Codex fixD #4)
    f.outputs = int(dev.outputChannels);
    for (const DeviceInfo& d : devices_)
      if (d.uid == dev.uid) f.outputs = int(d.outputChannels);
  }
  return f;
}

bool Bridge::aggregateGateLocked(const std::string& device, const DeviceInfo& dev, AggregateFacts& facts) {
  facts = readAggregateLocked(dev);
  if (facts.isAggregate) {
    const AggregateFacts listed = facts;   // the fake's model: its first subscription finds the list this read saw
    for (int attempt = 0;; ++attempt) {
      bool watched = !fakeAggregateWatchFails_;
      if (!noDevice_) {
        const uint32_t aggToken = aggregateToken_.load(std::memory_order_acquire);
        watched = aggregateWatch_->start(dev.id, [this, aggToken, lifeline = lifeline_] {
          auto* ev = new AggregateEvent{this, lifeline, aggToken};
          dispatch_async_f(dispatch_get_main_queue(), ev, [](void* ctx) {
            std::unique_ptr<AggregateEvent> e(static_cast<AggregateEvent*>(ctx));
            if (e->lifeline->load(std::memory_order_acquire)) e->bridge->onAggregateEvent(e->token);
          });
        });
      } else {   // tests: a later subscription finds the fake's facts as they stand (no read counted)
        const auto it = fakeAggregates_.find(dev.uid);
        fakeWatchedSubs_ = subDeviceIdentities(attempt == 0 || it == fakeAggregates_.end() ? listed : it->second);
      }
      facts = readAggregateLocked(dev);   // after the subscription: from here on every change is reported
      facts.watched = watched;
      // Phase D fixes B (Codex fixD #5): only facts about the sub-devices the watch listens to are accepted; a list that
      // moved between the subscription and this read subscribes again, once; a list that keeps moving is unwatched.
      if (subDeviceIdentities(facts) == watchedSubsLocked()) break;
      if (attempt == 1) { facts.watched = false; break; }
    }
  }
  return checkAggregateLocked(device, dev.name, facts);
}

SubDeviceIdentities Bridge::watchedSubsLocked() const { return noDevice_ ? fakeWatchedSubs_ : aggregateWatch_->subs(); }

bool Bridge::revalidateAggregateLocked(const std::string& device, const DeviceInfo& dev, const AggregateFacts& checked) {
  if (!checked.isAggregate) return true;
  AggregateFacts now = readAggregateLocked(dev);
  now.watched = checked.watched;
  return now == checked || checkAggregateLocked(device, dev.name, now);   // a change that still passes: its notices
}

void Bridge::fakeAggregateChange(const std::string& uid, const AggregateFacts& facts, int afterReads) {
  std::lock_guard<std::mutex> g(mutex_);
  fakeAggregateNext_[uid] = FakeAggregateNext{facts, afterReads};
}

std::vector<std::string> Bridge::fakeWatchedSubs() const {
  std::lock_guard<std::mutex> g(mutex_);
  std::vector<std::string> uids;
  for (const auto& sub : fakeWatchedSubs_) uids.push_back(sub.first);
  return uids;
}

void Bridge::fakeAggregateEvent() { onAggregateEvent(aggregateToken_.load(std::memory_order_acquire)); }

bool timingAgrees(const DeviceLatency& read, const DeviceTiming& accepted) {
  return read.bufferFrames == accepted.bufferFrames && read.safetyOffset == accepted.safetyOffset;
}

void Bridge::fakeAggregateWatchFails(bool fails) {
  std::lock_guard<std::mutex> g(mutex_);
  fakeAggregateWatchFails_ = fails;
}

bool Bridge::checkAggregateLocked(const std::string& device, const std::string& name, const AggregateFacts& facts) {
  const AggregateCheck c = aggregateCheck(config_.studio, device, name, facts);
  if (!c.error.empty()) { error_ = "config: " + c.error; return false; }
  deviceNotices_ = c.notices;
  checkedAggregate_ = facts;   // phase D fixes (T14-3): what a notification compares against
  return true;
}

std::string Bridge::aggregateChangedLocked() {
  if (!engineInfo_) return "unreadable";
  AggregateFacts now = readAggregateLocked(*engineInfo_);
  now.watched = checkedAggregate_.watched;   // the watch is the start's; its install result is not re-read
  if (now != checkedAggregate_) return aggregateChange(checkedAggregate_, now);   // Task 15c (GD-3): which fact
  // Phase D fixes B (Codex fixD #5): a watch on other sub-devices than the list now is a change (the restart subscribes
  // again), even when the facts equal the accepted ones.
  if (now.isAggregate && subDeviceIdentities(now) != watchedSubsLocked()) {   // C: the objects, not only UIDs
    const SubDeviceIdentities watched = watchedSubsLocked(), ids = subDeviceIdentities(now);
    for (size_t i = 0; i < ids.size() && i < watched.size(); ++i)
      if (ids[i] != watched[i])
        return "sub-device " + now.subs[i].name + " object " + std::to_string(watched[i].second) + " -> " +
               std::to_string(ids[i].second) + " (watched)";
    return "watched sub-devices " + std::to_string(watched.size()) + " -> " + std::to_string(ids.size());
  }
  return {};
}

bool Bridge::readLatencyPairLocked(const DeviceInfo& dev, const DeviceInfo& live, DeviceLatency& devLat, DeviceLatency& liveLat) {
  if (!noDevice_) return readDeviceLatency(dev.id, devLat) && readDeviceLatency(live.id, liveLat);
  // Tests: the fake's latencies (fakeLatency), else its buffers, no safety offset, no latency, one stream per device.
  const auto fake = [this](const DeviceInfo& d, double rate, uint32_t frames) {
    if (const auto it = fakeLatencies_.find(d.uid); it != fakeLatencies_.end()) return it->second;
    DeviceLatency l;
    l.rate = rate;
    l.bufferFrames = frames;
    l.streams = {StreamLatency{1, d.outputChannels, 0}};
    return l;
  };
  devLat = fake(dev, fakeRate_, fakeFrames_);
  liveLat = fake(live, liveTiming_.sampleRate, liveTiming_.bufferFrames);
  return true;
}

FactChange Bridge::foreignTimingChangedLocked(bool liveFirst, std::string& device) {
  DeviceLatency devLat, liveLat;
  if (!engineInfo_ || !liveInfo_ || !readLatencyPairLocked(*engineInfo_, *liveInfo_, devLat, liveLat)) {
    device = liveFirst ? liveDeviceName_ : engineDeviceNameLocked();
    return FactChange{"unreadable", "unreadable"};
  }
  // Task 15c (GD-3): the first fact that differs, the event's own device first.
  const FactChange d = latencyChange(alignedDev_, devLat), l = latencyChange(alignedLive_, liveLat);
  const bool useLive = liveFirst ? l.changed() : (!d.changed() && l.changed());
  device = useLive ? liveInfo_->name : engineInfo_->name;
  return useLive ? l : d;
}

// ---- Gate F fixes (M2, Note 2): a refused start tried again when Live's rate or buffer changes ----

void Bridge::armLiveRetryLocked(const DeviceInfo& live, const DeviceLatency& refusedAt) {
  disarmLiveRetryLocked();
  liveRetry_ = LiveRetry{live, refusedAt};
  watchLiveRetryLocked();
}

void Bridge::watchLiveRetryLocked() {
  if (!liveRetry_) return;
  const uint32_t token = liveRetryToken_.load(std::memory_order_acquire);
  if (noDevice_) {   // tests: the registration is a flag; a change injected here comes with no notification
    if (fakeLiveChangeBeforeWatch_) {
      fakeLatencies_[liveRetry_->live.uid] = *fakeLiveChangeBeforeWatch_;
      fakeLiveChangeBeforeWatch_.reset();
    }
  } else {
    auto* l = new LiveRetryListener;
    l->device = liveRetry_->live.id;
    l->queue = dispatch_queue_create("com.rackbridge.liveretry", DISPATCH_QUEUE_SERIAL);
    Bridge* const self = this;
    const std::shared_ptr<std::atomic<bool>> life = lifeline_;
    AudioObjectPropertyListenerBlock b = ^(UInt32, const AudioObjectPropertyAddress*) {   // the listener's queue: post only
      if (!life->load(std::memory_order_acquire)) return;
      dispatch_async_f(dispatch_get_main_queue(), new LiveRetryEvent{self, life, token}, &Bridge::handleLiveRetryEvent);
    };
    l->block = RB_BLOCK_COPY(b);
    for (const AudioObjectPropertyAddress& a : kLiveRetryProps)
      if (AudioObjectAddPropertyListenerBlock(l->device, &a, l->queue, l->block) == noErr) l->installed.push_back(a);
    // A listener that could not be installed leaves that change unseen: "Restart audio" stays the way back, as before.
    liveRetryListener_ = l;
  }
  liveRetryWatching_ = true;
  // Review #2: the authoritative read after the registration. A change between the refusal's read and the registration
  // sent no notification here: it is found now and queued as one retry (a notification after the registration carries
  // the same token, and the first of the two to run makes the other stale).
  DeviceLatency now;
  if (readLiveLatencyLocked(liveRetry_->live, now) && liveRetryChange(liveRetry_->refusedAt, now).changed()) postLiveRetryLocked(token);
}

void Bridge::unwatchLiveRetryLocked() {
  // Confirmation #1: every retirement of a registration makes its queued work stale (an event its callback posted while
  // the queue drained below, a retry its read queued); the next registration takes the new token.
  liveRetryToken_.fetch_add(1, std::memory_order_acq_rel);
  liveRetryWatching_ = false;
  auto* l = static_cast<LiveRetryListener*>(liveRetryListener_);
  if (!l) return;
  liveRetryListener_ = nullptr;
  for (const AudioObjectPropertyAddress& a : l->installed) AudioObjectRemovePropertyListenerBlock(l->device, &a, l->queue, l->block);
  // Without the mutex's help (the block never takes it): once this returns, no listener block is still running.
  dispatch_sync(l->queue, ^{});
  RB_BLOCK_RELEASE(l->block);
  RB_QUEUE_RELEASE(l->queue);
  delete l;
}

void Bridge::disarmLiveRetryLocked() {
  liveRetryToken_.fetch_add(1, std::memory_order_acq_rel);   // a notification or a queued retry is now stale
  unwatchLiveRetryLocked();
  liveRetry_.reset();
}

void Bridge::reconcileLiveRetryLocked() {
  if (!liveRetry_) return;
  const DeviceInfo* found = nullptr;
  for (const DeviceInfo& d : devices_)
    if (d.uid == liveRetry_->live.uid) found = &d;
  if (!found) {   // Live's device went away: its object (and our listener on it) with it
    unwatchLiveRetryLocked();
    return;
  }
  if (liveRetryWatching_ && found->id == liveRetry_->live.id) return;
  unwatchLiveRetryLocked();   // back (or replaced) under another object: registered there and read again
  liveRetry_->live = *found;
  watchLiveRetryLocked();
}

void Bridge::postLiveRetryLocked(uint32_t token) {
  if (noDevice_) {
    fakeLiveRetryPosts_.push_back(token);
    return;
  }
  dispatch_async_f(dispatch_get_main_queue(), new LiveRetryEvent{this, lifeline_, token}, &Bridge::handleLiveRetryEvent);
}

void Bridge::handleDevicesEvent(void* ctx) {   // main thread
  std::unique_ptr<DevicesEvent> ev(static_cast<DevicesEvent*>(ctx));
  if (!ev->lifeline->load(std::memory_order_acquire)) return;
  ev->bridge->onDevicesChanged();
}

void Bridge::onDevicesChanged() {
  std::lock_guard<std::mutex> g(mutex_);
  reconcileLiveRetryLocked();
}

void Bridge::handleLiveRetryEvent(void* ctx) {   // main thread
  std::unique_ptr<LiveRetryEvent> ev(static_cast<LiveRetryEvent*>(ctx));
  if (!ev->lifeline->load(std::memory_order_acquire)) return;
  ev->bridge->onLiveRetryEvent(ev->token);
}

void Bridge::onLiveRetryEvent(uint32_t token) {
  std::lock_guard<std::mutex> g(mutex_);
  if (token != liveRetryToken_.load(std::memory_order_acquire) || !liveRetry_ || !liveRetryWatching_ || runningLocked() ||
      wantHardware_ == 0)
    return;
  // Confirmation #1: only while the watched object is still Live's device in the current list (never while it is absent:
  // a retry then could only fail and end the watch the replug needs).
  bool present = false;
  for (const DeviceInfo& d : devices_)
    if (d.uid == liveRetry_->live.uid && d.id == liveRetry_->live.id) present = true;
  if (!present) return;
  DeviceLatency now;
  if (!readLiveLatencyLocked(liveRetry_->live, now)) return;   // unreadable: the next notification reads again
  const FactChange c = liveRetryChange(liveRetry_->refusedAt, now);
  if (!c.changed()) return;   // nothing the budget reads changed (re-announced, a latency alone): no attempt
  const std::string device = liveRetry_->live.name;
  const LiveRetry was = *liveRetry_;
  // Once per change: the retry's own start disarms this listener and, refused again, arms one at the new facts.
  restartEngineLocked(c.cause, device, c.detail + " (refused start retried)");
  // Confirmation #1: a retry that found Live's device gone after all (the list moved during its start) keeps the refusal
  // armed, unwatched, so the replug's reconciliation registers on the device again. Confirmation #3: judged from the HAL's
  // list, not the cache: the list's listener waits for this mutex, so devices_ can still name an unplugged device. A
  // device still there after a failed retry is a refusal of another kind: nothing is re-armed (no retry loop).
  if (!runningLocked() && !liveRetry_ && wantHardware_ > 0) {
    devices_ = noDevice_ ? (fakeHalDevices_ ? *fakeHalDevices_ : devices_) : listOutputDevices();
    bool back = false;
    for (const DeviceInfo& d : devices_)
      if (d.uid == was.live.uid) back = true;
    if (!back) liveRetry_ = was;   // unwatched: reconcileLiveRetryLocked registers it when the device returns
  }
}

bool Bridge::readLiveLatencyLocked(const DeviceInfo& live, DeviceLatency& out) {
  if (!noDevice_) return readDeviceLatency(live.id, out);
  // Tests: as readLatencyPairLocked reads Live's device for a fake start (its fakeLatency, else its rate and 256 frames).
  if (const auto it = fakeLatencies_.find(live.uid); it != fakeLatencies_.end()) {
    out = it->second;
    return true;
  }
  out = DeviceLatency{};
  out.rate = live.nominalRate > 0.0 ? live.nominalRate : 48000.0;
  out.bufferFrames = 256;
  out.streams = {StreamLatency{1, live.outputChannels, 0}};
  return true;
}

void Bridge::fakeLiveDeviceChanged() {
  uint32_t token = 0;
  {
    std::lock_guard<std::mutex> g(mutex_);
    if (!liveRetryWatching_) return;   // no listener registered: nothing can arrive
    token = liveRetryToken_.load(std::memory_order_acquire);   // the registered listener's, as its event carries
  }
  onLiveRetryEvent(token);
}

void Bridge::fakeLiveListenerFires() {
  std::lock_guard<std::mutex> g(mutex_);
  if (liveRetryWatching_) fakeLiveRetryPosts_.push_back(liveRetryToken_.load(std::memory_order_acquire));
}

void Bridge::fakeUnplugDuringNextStart(const std::string& uid) {
  std::lock_guard<std::mutex> g(mutex_);
  fakeUnplugDuringStart_ = uid;
}

void Bridge::fakeLiveChangeBeforeWatch(const DeviceLatency& d) {
  std::lock_guard<std::mutex> g(mutex_);
  fakeLiveChangeBeforeWatch_ = d;
}

size_t Bridge::fakeDeliverLiveRetryPosts() {
  std::vector<uint32_t> posts;
  {
    std::lock_guard<std::mutex> g(mutex_);
    posts.swap(fakeLiveRetryPosts_);
  }
  for (uint32_t token : posts) onLiveRetryEvent(token);   // as the main queue would run them, in order
  return posts.size();
}

std::optional<AudioObjectID> Bridge::fakeLiveWatch() const {
  std::lock_guard<std::mutex> g(mutex_);
  if (!liveRetryWatching_ || !liveRetry_) return std::nullopt;
  return liveRetry_->live.id;
}

// ---- Task 15c (GD-3): why an engine restarted ----

namespace {
std::string num(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.10g", v);
  return b;
}
std::string yesNo(bool v) { return v ? "yes" : "no"; }
std::string onOff(bool v) { return v ? "on" : "off"; }
}  // namespace

FactChange liveRetryChange(const DeviceLatency& was, const DeviceLatency& now) {
  if (was.rate != now.rate) return {"rate", "rate " + num(was.rate) + " -> " + num(now.rate)};
  if (was.bufferFrames != now.bufferFrames)
    return {"buffer", "buffer " + std::to_string(was.bufferFrames) + " -> " + std::to_string(now.bufferFrames)};
  return {};
}

FactChange latencyChange(const DeviceLatency& was, const DeviceLatency& now) {
  if (was.rate != now.rate) return {"rate", "rate " + num(was.rate) + " -> " + num(now.rate)};
  if (was.rateScalar != now.rateScalar) return {"rate", "rate scalar " + num(was.rateScalar) + " -> " + num(now.rateScalar)};
  if (was.bufferFrames != now.bufferFrames)
    return {"buffer", "buffer " + std::to_string(was.bufferFrames) + " -> " + std::to_string(now.bufferFrames)};
  if (was.safetyOffset != now.safetyOffset)
    return {"latency", "safety offset " + std::to_string(was.safetyOffset) + " -> " + std::to_string(now.safetyOffset)};
  if (was.deviceLatency != now.deviceLatency)
    return {"latency", "device latency " + std::to_string(was.deviceLatency) + " -> " + std::to_string(now.deviceLatency)};
  if (was.streams.size() != now.streams.size())
    return {"stream layout", "streams " + std::to_string(was.streams.size()) + " -> " + std::to_string(now.streams.size())};
  for (size_t i = 0; i < was.streams.size(); ++i) {
    const StreamLatency &a = was.streams[i], &b = now.streams[i];
    const std::string n = "stream " + std::to_string(i + 1);
    if (a.firstChannel != b.firstChannel)
      return {"stream layout", n + " first channel " + std::to_string(a.firstChannel) + " -> " + std::to_string(b.firstChannel)};
    if (a.channels != b.channels)
      return {"stream layout", n + " channels " + std::to_string(a.channels) + " -> " + std::to_string(b.channels)};
    if (a.latencyFrames != b.latencyFrames)
      return {"latency", n + " latency " + std::to_string(a.latencyFrames) + " -> " + std::to_string(b.latencyFrames)};
  }
  return {};
}

std::string aggregateChange(const AggregateFacts& was, const AggregateFacts& now) {
  if (was == now) return {};
  if (!now.readable) return "unreadable";
  if (was.isAggregate != now.isAggregate) return "aggregate " + yesNo(was.isAggregate) + " -> " + yesNo(now.isAggregate);
  if (was.readable != now.readable) return "readable no -> yes";
  if (was.clockMasterUid != now.clockMasterUid) return "clock master " + was.clockMasterUid + " -> " + now.clockMasterUid;
  if (was.clockDeviceUid != now.clockDeviceUid) return "clock device " + was.clockDeviceUid + " -> " + now.clockDeviceUid;
  if (was.subs.size() != now.subs.size())
    return "sub-devices " + std::to_string(was.subs.size()) + " -> " + std::to_string(now.subs.size());
  for (size_t i = 0; i < was.subs.size(); ++i) {
    const SubDeviceFacts &a = was.subs[i], &b = now.subs[i];
    const std::string n = "sub-device " + (b.name.empty() ? b.uid : b.name);
    if (a.uid != b.uid) return n + " uid " + a.uid + " -> " + b.uid;
    if (a.objectId != b.objectId) return n + " object " + std::to_string(a.objectId) + " -> " + std::to_string(b.objectId);
    if (a.name != b.name) return n + " name " + a.name + " -> " + b.name;
    if (a.outputs != b.outputs) return n + " outputs " + std::to_string(a.outputs) + " -> " + std::to_string(b.outputs);
    if (a.driftCompensation != b.driftCompensation)
      return n + " drift correction " + onOff(a.driftCompensation) + " -> " + onOff(b.driftCompensation);
    if (a.readable != b.readable) return n + " readable " + yesNo(a.readable) + " -> " + yesNo(b.readable);
    if (a.isAggregate != b.isAggregate) return n + " aggregate " + yesNo(a.isAggregate) + " -> " + yesNo(b.isAggregate);
  }
  if (was.watched != now.watched) return "watched " + yesNo(was.watched) + " -> " + yesNo(now.watched);
  if (was.outputs != now.outputs) return "outputs " + std::to_string(was.outputs) + " -> " + std::to_string(now.outputs);
  return "changed";
}

std::string Bridge::engineDeviceNameLocked() const {
  if (!deviceName_.empty()) return deviceName_;
  for (const StudioDevice& d : config_.studio.devices)
    if (d.id == ports_->device()) return d.name;
  return config_.deviceName;
}

uint32_t Bridge::beginRestartLocked(const std::string& cause, const std::string& device, const std::string& detail) {
  RestartAttempt a;
  a.attempt = ++restartSeq_;
  a.cause = cause;
  a.device = device;
  a.detail = detail;
  a.fromGeneration = epoch().generation;
  restarts_.push_back(std::move(a));
  if (restarts_.size() > kRestartsKept) restarts_.erase(restarts_.begin());
  return restartSeq_;
}

void Bridge::endRestartLocked(uint32_t attempt) {
  for (RestartAttempt& a : restarts_) {
    if (a.attempt != attempt) continue;
    a.toGeneration = epoch().generation;
    a.result = a.toGeneration != 0 ? "started" : wantHardware_ == 0 ? "stopped" : "refused: " + (error_.empty() ? std::string("not started") : error_);
  }
}

void Bridge::restartEngineLocked(const std::string& cause, const std::string& device, const std::string& detail) {
  const uint32_t a = beginRestartLocked(cause, device, detail);
  stopLocked();
  if (wantHardware_ > 0) startLocked();
  endRestartLocked(a);
}

void Bridge::onAggregateEvent(uint32_t token) {
  std::lock_guard<std::mutex> g(mutex_);
  if (token != aggregateToken_.load(std::memory_order_acquire) || !runningLocked()) return;
  const std::string changed = aggregateChangedLocked();
  if (changed.empty()) return;   // phase D fixes (T14-3): a notification that changes no checked fact
  restartEngineLocked("aggregate", engineDeviceNameLocked(), changed);   // Task 15c (GD-3)
}

bool Bridge::alignLocked(const std::string& device, const std::string& deviceName, const DeviceLatency& dev, const DeviceLatency& live) {
  // The engine's reference stream: its first mapped output in module order (an ES-5's left data channel counts). Every
  // module's written channels are the residuals' probes (review round 1: each stream, not each module's first output).
  int ref = 0;
  std::string refLabel;
  std::vector<ResidualProbe> probes;
  for (const StudioModule& m : config_.studio.modules) {
    if (moduleDevice(config_.studio, m) != device) continue;
    const std::vector<int> chans = moduleChannelsLocked(m);
    if (chans.empty()) continue;
    if (ref == 0) { ref = chans.front(); refLabel = m.label; }
    probes.push_back(ResidualProbe{m.label, chans});
  }
  if (ref == 0) ref = 1;
  const int liveCh = config_.studio.liveDevice.channel >= 1 ? config_.studio.liveDevice.channel : 1;
  commonDelay_ = commonDelayNanos(live, liveCh, {ForeignEngine{dev, ref}});
  const auto trim = config_.deviceTrimMs.find(device);
  const double deviceTrim = trim == config_.deviceTrimMs.end() ? 0.0 : trim->second;
  const int64_t jackLive = jackLatencyNanos(live, liveCh), jackDev = jackLatencyNanos(dev, ref);
  delta_ = alignmentDelta(jackLive, jackDev, commonDelay_, deviceTrim, StudioConfig::kMaxTrimMs);
  // Review round 2: the budget from every delay a due time carries (commandLeadNanos), not commonDelay alone.
  const int64_t lead = commandLeadNanos(commonDelay_, jackLive, jackDev, deviceTrim, config_.trimMs, StudioConfig::kMaxTrimMs);
  liveBlocksHeld_ = liveBlocksHeld(dev, live, lead);
  if (liveBlocksHeld_ > kMaxLiveBlocksHeld) {
    const int64_t untrimmed = commandLeadNanos(commonDelay_, jackLive, jackDev, 0.0, 0.0, StudioConfig::kMaxTrimMs);
    const double blockMs = live.rate > 0.0 ? double(live.bufferFrames) * 1000.0 / live.rate : 0.0;
    if (liveBlocksHeld(dev, live, commonDelay_) > kMaxLiveBlocksHeld) {   // the buffers themselves (and commonDelay)
      error_ = deviceName + " buffer too large for Live's block (" + std::to_string(dev.bufferFrames) + " frames against " +
               std::to_string(live.bufferFrames) + ")";
    } else if (liveBlocksHeld(dev, live, untrimmed) > kMaxLiveBlocksHeld) {
      // Phase D fixes (T13-4): what exceeds the bound is Live's jack latency beyond the engine's (Δ waits it out).
      char buf[200];
      std::snprintf(buf, sizeof buf,
                    ": Live's output latency holds commands too long for Live's block (Live's jack %.1f ms after the %s's; at most "
                    "%d blocks of %.1f ms)",
                    double(jackLive - jackDev) / 1e6, deviceName.c_str(), kMaxLiveBlocksHeld, blockMs);
      error_ = deviceName + buf;
    } else {
      char buf[160];
      std::snprintf(buf, sizeof buf, ": the trims hold commands too long for Live's block (lead %.1f ms; at most %d blocks of %.1f ms)",
                    double(lead) / 1e6, kMaxLiveBlocksHeld, blockMs);
      error_ = deviceName + buf;
    }
    return false;
  }
  residuals_ = latencyResiduals(dev, refLabel, ref, probes);
  alignedDev_ = dev;   // phase D fixes (T13-2): what a timing notification compares against
  alignedLive_ = live;
  return true;
}

void Bridge::handleTapEvent(void* ctx) {   // main thread
  std::unique_ptr<TapEvent> ev(static_cast<TapEvent*>(ctx));
  if (!ev->lifeline->load(std::memory_order_acquire)) return;
  ev->bridge->onTapEvent(ev->token, ev->state, ev->error);
}

void Bridge::onTapEvent(uint32_t token, ClientState st, const std::string& err) {
  std::lock_guard<std::mutex> g(mutex_);
  if (token != tapToken_.load(std::memory_order_acquire) || !tapRunning_) return;   // from before a restart or stop
  if (st == ClientState::Running) {
    // Live's buffer size changed: the alignment and the budget are the start's (design §8.4: recomputed under a new
    // epoch), so the engine restarts; its instances re-lock on the new timeline. Phase D fixes (T13-2): only when a fact
    // the alignment read changed (a re-announced latency restarts nothing).
    std::string device;
    const FactChange c = foreignTimingChangedLocked(true, device);
    if (!c.changed()) return;
    restartEngineLocked(c.cause == "unreadable" ? "tap" : c.cause, device, c.detail);   // Task 15c (GD-3)
    return;
  }
  tapFailedLocked(st, err);
}

void Bridge::tapFailedLocked(ClientState st, const std::string& err) {
  // Lost or failed: Live's timeline is unknown. The engine keeps running; its instances suspend (their FrameLock sees
  // generation 0) until "Restart audio" (no automatic reconnect, design §8.1). Review round 2: tapRunning_ means "the
  // tap publishes": it goes false here (the client tore itself down), later events of this tap are stale, and the
  // anchor reads generation 0 at once.
  liveError_ = "Live's device '" + liveDeviceName_ + "': " + (!err.empty() ? err : st == ClientState::DeviceLost ? "device lost" : "audio error") +
               "; timing stopped";
  tapRunning_ = false;
  tapToken_.fetch_add(1, std::memory_order_acq_rel);
  liveAnchor_.invalidate();
}

void Bridge::fakeTapFailed() {
  std::lock_guard<std::mutex> g(mutex_);
  if (fakeRunning_ && tapRunning_) tapFailedLocked(ClientState::DeviceLost, "");   // the handler a real tap's event reaches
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
    if (e.generation == 0 || !runningLocked()) return;   // (the fake's events come here too: phase D fixes, T11-5)
    if (foreign_) {   // M7 (design §8.4): a foreign engine's alignment and budget are its start's: a new epoch
      std::string device;   // phase D fixes (T11-4, T13-2): unless nothing it read changed
      const FactChange c = foreignTimingChangedLocked(false, device);
      if (!c.changed()) return;
      restartEngineLocked(c.cause == "unreadable" ? "latency" : c.cause, device, c.detail);   // Task 15c (GD-3)
      return;
    }
    const DeviceTiming t = timingLocked();   // a buffer-size or (review round 1) a latency change (the client's on hardware)
    io_.republishBufferFrames(e.generation, t.bufferFrames);
    io_.setOutputTiming(t.safetyOffset, flushLatencyLocked(ports_->device(), engineDevice_, t));   // the stop's wait follows it
    return;
  }
  // DeviceLost or Error: the client already tore itself down. Clean up (idempotent), then say why.
  const bool rateChange = st == ClientState::Error && err == kRateChanged;
  // Task 15c (GD-3): a rate change restarts the engine: recorded before it acts (a lost device only stops it).
  const uint32_t a = rateChange ? beginRestartLocked("rate", engineDeviceNameLocked(), err) : 0;
  stopLocked();
  effectiveState_ = st;
  error_ = !err.empty() ? err : st == ClientState::DeviceLost ? "device lost" : "audio error";
  if (rateChange && wantHardware_ > 0) startLocked();   // once; the new rate is validated there
  if (a != 0) endRestartLocked(a);
}

}  // namespace rackbridge::bridge
