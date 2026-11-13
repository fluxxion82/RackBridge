// The capture hub (design §9.3): the layout, the proc's body with hand-built buffer lists, and the hub's lifecycle on a
// fake HAL (permission, refusals, listeners' late notifications, facts that change while it runs). No device is opened
// here: the hub either has no HAL (RACKBRIDGE_NO_DEVICE) or the fake below.
#include "doctest/doctest.h"
#include "rackbridge/bridge/capture_hub.h"
#include <Block.h>
#include <dispatch/dispatch.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>
using namespace rackbridge::bridge;

namespace {
// An AudioBufferList of `channels[b]` interleaved channels and `frames` frames per buffer; buffer b, channel c, frame f
// holds 1000 b + 100 c + f. Each buffer's data is its own allocation of exactly mDataByteSize bytes (ASan sees a read
// past it). `nullBuffers` get no data; `bytes` overrides a buffer's byte count (and allocation).
struct List {
  std::vector<std::max_align_t> raw;
  std::vector<std::unique_ptr<float[]>> data;
  AudioBufferList* get() { return reinterpret_cast<AudioBufferList*>(raw.data()); }
  List(const std::vector<uint32_t>& channels, uint32_t frames, std::vector<uint32_t> nullBuffers = {},
       std::vector<std::pair<uint32_t, uint32_t>> bytes = {}) {
    const size_t size = offsetof(AudioBufferList, mBuffers) + channels.size() * sizeof(AudioBuffer);
    raw.assign((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t), std::max_align_t{});
    get()->mNumberBuffers = UInt32(channels.size());
    for (size_t b = 0; b < channels.size(); ++b) {
      uint32_t n = frames * channels[b] * uint32_t(sizeof(float));
      for (const auto& [buffer, count] : bytes)
        if (buffer == b) n = count;
      data.emplace_back(n ? new float[(n + sizeof(float) - 1) / sizeof(float)] : nullptr);
      for (uint32_t i = 0; i < n / sizeof(float); ++i) {
        const uint32_t f = i / std::max(channels[b], 1u), c = i % std::max(channels[b], 1u);
        data[b][i] = float(1000 * b + 100 * c + f);
      }
      AudioBuffer& ab = get()->mBuffers[b];
      ab.mNumberChannels = channels[b];
      ab.mDataByteSize = n;
      const bool isNull = std::find(nullBuffers.begin(), nullBuffers.end(), uint32_t(b)) != nullBuffers.end();
      ab.mData = isNull ? nullptr : (n ? static_cast<void*>(data[b].get()) : static_cast<void*>(&ab));   // non-null, 0 bytes
    }
  }
};

// The fake HAL: one device "ES8-UID" whose facts a test changes; it records the calls and keeps the sink it was given
// (also after unsubscribe: a late notification). Thread-safe (a sink may run on another thread).
struct FakeHal final : CaptureHal {
  std::mutex m;
  CapturePermission perm{CapturePermission::Authorized};
  CaptureDeviceFacts dev;
  std::atomic<int> procs{0}, starts{0}, destroys{0}, subscribes{0}, unsubscribes{0}, requests{0}, factReads{0};
  std::function<void(CaptureEvent)> sink, retained;
  std::function<void()> onSubscribe;   // runs inside subscribe(): a change while the listeners go in
  std::function<void()> onFacts;       // runs at the start of every facts() read, without the lock
  AudioDeviceIOProc proc{nullptr};
  void* context{nullptr};
  FakeHal() {
    dev.found = true;
    dev.device = 42;
    dev.streamChannels = {12};
    dev.streamIds = {100};
    dev.float32 = true;
    dev.rate = 48000.0;
    dev.bufferFrames = 256;
    dev.inputLatencySeconds = 0.006;
  }
  template <class F> void change(F f) { std::lock_guard<std::mutex> g(m); f(dev); }
  void fire(CaptureEvent e) {
    std::function<void(CaptureEvent)> s;
    { std::lock_guard<std::mutex> g(m); s = sink; }
    if (s) s(e);
  }
  CapturePermission permission() override { std::lock_guard<std::mutex> g(m); return perm; }
  void requestPermission() override { ++requests; }   // macOS's prompt (for the host); the answer: permission()
  void setPermission(CapturePermission p) { std::lock_guard<std::mutex> g(m); perm = p; }
  CaptureDeviceFacts facts(const std::string& uid) override {
    ++factReads;
    std::function<void()> hook;
    { std::lock_guard<std::mutex> g(m); hook = onFacts; }
    if (hook) hook();
    std::lock_guard<std::mutex> g(m);
    return uid == "ES8-UID" ? dev : CaptureDeviceFacts{};
  }
  std::string createProc(const CaptureDeviceFacts&, AudioDeviceIOProc p, void* ctx, AudioDeviceIOProcID& id) override {
    ++procs;
    proc = p;
    context = ctx;
    id = reinterpret_cast<AudioDeviceIOProcID>(0x1);
    return {};
  }
  std::string start(AudioObjectID, AudioDeviceIOProcID) override { ++starts; return {}; }
  void destroyProc(AudioObjectID, AudioDeviceIOProcID) override { ++destroys; }
  void* subscribe(const CaptureDeviceFacts&, std::function<void(CaptureEvent)> s) override {
    ++subscribes;
    { std::lock_guard<std::mutex> g(m); sink = s; retained = s; }
    if (onSubscribe) onSubscribe();
    return this;
  }
  void unsubscribe(void*) override { ++unsubscribes; std::lock_guard<std::mutex> g(m); sink = nullptr; }
  // The device delivers one cycle of `frames` frames on every channel (value 0.5).
  void cycle(uint32_t frames) {
    std::vector<float> data(size_t(frames) * 12, 0.5f);
    AudioBufferList list{};
    list.mNumberBuffers = 1;
    list.mBuffers[0].mNumberChannels = 12;
    list.mBuffers[0].mDataByteSize = UInt32(data.size() * sizeof(float));
    list.mBuffers[0].mData = data.data();
    AudioTimeStamp t{};
    AudioBufferList out{};
    proc(42, &t, &list, &t, &out, &t, context);
  }
};
struct Rig {
  FakeHal* hal = new FakeHal;
  CaptureHub hub{std::unique_ptr<CaptureHal>(hal)};
};

// CoreAudio's listener registry under the CoreAudio CaptureHal's own subscribe()/unsubscribe() (I-D3). Like CoreAudio it
// keeps its own copy of every block and a retain on its queue, also after a removal: a notification it had begun
// before the removal still reaches the block afterwards ("late"). It delivers as CoreAudio does, dispatch_sync onto the
// listener's queue from the delivering thread (HALObject::PropertiesChanged), from a snapshot taken under its lock. A
// dead object refuses the removal (kAudioHardwareBadObjectError) and keeps the entry.
struct FakeListenerCalls final : CaptureListenerCalls {
  struct Entry {
    AudioObjectID object;
    AudioObjectPropertyAddress address;
    dispatch_queue_t queue;
    AudioObjectPropertyListenerBlock block;
    bool installed;
  };
  std::mutex m;
  std::vector<Entry> entries;
  std::vector<AudioObjectID> dead;
  std::function<void()> onRemove;   // runs (once) inside the first removal of an unsubscribe, without the lock
  std::atomic<int> adds{0}, removes{0}, refused{0};
  ~FakeListenerCalls() override {
    for (Entry& e : entries) {
      Block_release(e.block);
      dispatch_release(e.queue);
    }
  }
  OSStatus add(AudioObjectID object, const AudioObjectPropertyAddress& address, void* queue, void* block) override {
    ++adds;
    auto* q = static_cast<dispatch_queue_t>(queue);
    dispatch_retain(q);
    std::lock_guard<std::mutex> g(m);
    entries.push_back({object, address, q, Block_copy(reinterpret_cast<AudioObjectPropertyListenerBlock>(block)), true});
    return noErr;
  }
  OSStatus remove(AudioObjectID object, const AudioObjectPropertyAddress& address, void* queue, void* block) override {
    ++removes;
    std::function<void()> hook;
    { std::lock_guard<std::mutex> g(m); hook = std::move(onRemove); onRemove = nullptr; }
    if (hook) hook();
    std::lock_guard<std::mutex> g(m);
    if (std::find(dead.begin(), dead.end(), object) != dead.end()) {
      ++refused;
      return kAudioHardwareBadObjectError;
    }
    for (Entry& e : entries)
      if (e.installed && e.object == object && e.address.mSelector == address.mSelector && e.address.mScope == address.mScope &&
          e.queue == static_cast<dispatch_queue_t>(queue) && e.block == reinterpret_cast<AudioObjectPropertyListenerBlock>(block)) {
        e.installed = false;
        return noErr;
      }
    return kAudioHardwareUnknownPropertyError;
  }
  int installed() {
    std::lock_guard<std::mutex> g(m);
    return int(std::count_if(entries.begin(), entries.end(), [](const Entry& e) { return e.installed; }));
  }
  void kill(AudioObjectID object) { std::lock_guard<std::mutex> g(m); dead.push_back(object); }
  // One notification of `selector` on `object`: every installed listener of it, and with `late` every removed one too.
  // Returns how many blocks it called.
  int deliver(AudioObjectID object, AudioObjectPropertySelector selector, bool late = false) {
    std::vector<Entry> snapshot;
    {
      std::lock_guard<std::mutex> g(m);
      for (const Entry& e : entries)
        if (e.object == object && e.address.mSelector == selector && (e.installed || late)) {
          snapshot.push_back(e);
          Block_copy(e.block);
          dispatch_retain(e.queue);
        }
    }
    for (Entry& e : snapshot) {
      AudioObjectPropertyListenerBlock b = e.block;
      const AudioObjectPropertyAddress a = e.address;
      dispatch_sync(e.queue, ^{ b(1, &a); });
      Block_release(e.block);
      dispatch_release(e.queue);
    }
    return int(snapshot.size());
  }
  // The device's teardown (HALDevice::Teardown): every property of the device and of its streams changes, on another
  // thread, while the caller goes on.
  int teardown(AudioObjectID device, const std::vector<AudioObjectID>& streams, bool late = false) {
    int n = 0;
    for (const AudioObjectPropertySelector sel : std::initializer_list<AudioObjectPropertySelector>{kAudioDevicePropertyDeviceIsAlive, kAudioDevicePropertyNominalSampleRate,
                                                  kAudioDevicePropertyBufferFrameSize, kAudioDevicePropertyStreamConfiguration,
                                                  kAudioDevicePropertyStreams, kAudioDevicePropertyHogMode})
      n += deliver(device, sel, late);
    for (const AudioObjectID st : streams) n += deliver(st, kAudioStreamPropertyVirtualFormat, late);
    return n;
  }
};

// Overwrites the stack below the caller's frame, where a function the caller called and that returned had its frame.
[[gnu::noinline]] void scribbleStack() {
  volatile unsigned char junk[32768];
  for (size_t i = 0; i < sizeof(junk); ++i) junk[i] = 0;
}

// The fake HAL's device, proc and permission, with the CoreAudio CaptureHal's listeners on FakeListenerCalls.
struct HybridHal final : CaptureHal {
  FakeHal* fake;
  std::unique_ptr<CaptureHal> owned;
  std::unique_ptr<CaptureHal> coreAudio;
  HybridHal(FakeHal* f, std::shared_ptr<CaptureListenerCalls> calls) : fake(f), owned(f), coreAudio(makeCoreAudioCaptureHal(std::move(calls))) {}
  CapturePermission permission() override { return fake->permission(); }
  void requestPermission() override { fake->requestPermission(); }
  CaptureDeviceFacts facts(const std::string& uid) override { return fake->facts(uid); }
  std::string createProc(const CaptureDeviceFacts& f, AudioDeviceIOProc p, void* ctx, AudioDeviceIOProcID& id) override {
    return fake->createProc(f, p, ctx, id);
  }
  std::string start(AudioObjectID d, AudioDeviceIOProcID id) override { return fake->start(d, id); }
  void destroyProc(AudioObjectID d, AudioDeviceIOProcID id) override { fake->destroyProc(d, id); }
  void* subscribe(const CaptureDeviceFacts& f, std::function<void(CaptureEvent)> sink) override {
    ++fake->subscribes;
    return coreAudio->subscribe(f, std::move(sink));
  }
  void unsubscribe(void* s) override {
    ++fake->unsubscribes;
    coreAudio->unsubscribe(s);
  }
};
struct ListenerRig {
  std::shared_ptr<FakeListenerCalls> calls = std::make_shared<FakeListenerCalls>();   // outlives the hub
  FakeHal* fake = new FakeHal;
  CaptureHub hub{std::make_unique<HybridHal>(fake, calls)};
};
const auto kLater = std::chrono::steady_clock::now() + std::chrono::hours(1);
}  // namespace

TEST_CASE("capture hub: the layout numbers every input channel across the streams") {
  const auto l = captureLayout({2, 8, 8});
  REQUIRE(l);
  CHECK(l->streams == 3);
  CHECK(l->channels == 18);
  CHECK(l->first[1] == 2);
  CHECK(l->first[2] == 10);
  CHECK(l->count[2] == 8);
  CHECK_FALSE(captureLayout({}));
  CHECK_FALSE(captureLayout({2, 0}));
  CHECK_FALSE(captureLayout(std::vector<uint32_t>(kMaxCaptureStreams + 1, 1)));
}

TEST_CASE("capture hub: a cycle of one buffer per stream lands every channel at its device channel") {
  CaptureRing ring(1024);
  const auto l = captureLayout({2, 3});
  ring.open(l->channels, 48000.0, 64);
  List list({2, 3}, 64);
  CHECK(captureCycle(list.get(), *l, ring));
  CHECK(ring.written() == 64);
  CHECK(ring.at(0, 0) == 0.f);        // stream 0, channel 0, frame 0
  CHECK(ring.at(5, 1) == 105.f);      // stream 0, channel 1, frame 5
  CHECK(ring.at(7, 2) == 1007.f);     // stream 1, channel 0 = device channel 2
  CHECK(ring.at(63, 4) == 1263.f);    // stream 1, channel 2 = device channel 4
  CHECK(ring.badCycles() == 0);
}

TEST_CASE("capture hub: one buffer per channel, a null buffer, and the shapes it refuses before writing anything") {
  CaptureRing ring(1024);
  const auto l = captureLayout({4});
  ring.open(l->channels, 48000.0, 32);
  List perChannel({1, 1, 1, 1}, 32, {2});   // non-interleaved; channel 2's buffer has no data
  CHECK(captureCycle(perChannel.get(), *l, ring));
  CHECK(ring.at(3, 1) == 1003.f);
  CHECK(ring.at(3, 2) == 0.f);
  CHECK(ring.at(3, 3) == 3003.f);
  List wrong({2, 2}, 32);                    // two buffers of two for a single 4-channel stream
  CHECK_FALSE(captureCycle(wrong.get(), *l, ring));
  List none({4}, 32, {0});                   // no data at all
  CHECK_FALSE(captureCycle(none.get(), *l, ring));
  List huge({4}, kMaxCaptureCycle + 1);      // past the cycle the ring takes
  CHECK_FALSE(captureCycle(huge.get(), *l, ring));
  CHECK_FALSE(captureCycle(nullptr, *l, ring));
  // A non-null, zero-length first buffer beside full ones: refused (never read as 32 frames). And a short one.
  List emptyFirst({1, 1, 1, 1}, 32, {}, {{0, 0}});
  CHECK_FALSE(captureCycle(emptyFirst.get(), *l, ring));
  List shortFirst({1, 1, 1, 1}, 32, {}, {{0, 8}});
  CHECK_FALSE(captureCycle(shortFirst.get(), *l, ring));
  // A partial frame (bytes not a multiple of the stream's width).
  List partial({4}, 32, {}, {{0, 32 * 16 + 4}});
  CHECK_FALSE(captureCycle(partial.get(), *l, ring));
  CHECK(ring.badCycles() == 7);
  CHECK(ring.written() == 32);               // the refused cycles wrote nothing
}

TEST_CASE("capture hub: channels past kCaptureChannels are not kept") {
  CaptureRing ring(1024);
  const auto l = captureLayout({40});
  ring.open(l->channels, 48000.0, 16);
  CHECK(ring.channels() == kCaptureChannels);
  List list({40}, 16);
  CHECK(captureCycle(list.get(), *l, ring));
  CHECK(ring.at(4, kCaptureChannels - 1) == float(100 * (kCaptureChannels - 1) + 4));
}

TEST_CASE("capture hub: disabled (RACKBRIDGE_NO_DEVICE), it hands out rings and has no HAL to call") {
  CaptureHub hub(nullptr);
  CHECK(hub.disabled());
  const CaptureRing* a = hub.acquire("ES8-UID", "ES-8");
  REQUIRE(a != nullptr);
  CHECK(a->state() == RingState::Closed);
  CHECK(hub.acquire("ES8-UID", "ES-8") == a);   // one ring per UID, two references
  CaptureDeviceStatus s = hub.status("ES8-UID");
  CHECK(s.state == CaptureDeviceState::Disabled);
  CHECK(s.error == "direct capture disabled by RACKBRIDGE_NO_DEVICE");
  CHECK(s.refs == 2);
  hub.service(kLater);   // no retry either
  hub.release("ES8-UID");
  CHECK(hub.status("ES8-UID").refs == 1);
  hub.release("ES8-UID");
  CHECK(hub.status("ES8-UID").refs == 0);
  CHECK(hub.status("ES8-UID").state == CaptureDeviceState::Closed);
  hub.release("ES8-UID");   // one too many: ignored
}

TEST_CASE("capture hub: the image's hub reads RACKBRIDGE_NO_DEVICE") {
  // The bridge suite runs with RACKBRIDGE_NO_DEVICE=1 (Conventions); set it here too, before the first shared().
  setenv("RACKBRIDGE_NO_DEVICE", "1", 1);
  CaptureHub& hub = CaptureHub::shared();
  CHECK(hub.disabled());   // no HAL object exists: nothing can reach CoreAudio
  hub.acquire("X-UID", "X");
  CHECK(hub.status("X-UID").state == CaptureDeviceState::Disabled);
  hub.release("X-UID");
}

TEST_CASE("capture hub: open, capture, close on the fake HAL") {
  Rig r;
  const CaptureRing* ring = r.hub.acquire("ES8-UID", "ES-8");
  CaptureDeviceStatus s = r.hub.status("ES8-UID");
  CHECK(s.state == CaptureDeviceState::Running);
  CHECK(s.channels == 12);
  CHECK(s.rate == 48000.0);
  CHECK(ring->state() == RingState::Running);
  CHECK(ring->channels() == 12);
  CHECK(r.hal->starts == 1);
  r.hal->cycle(256);
  CHECK(ring->written() == 256);
  CHECK(ring->at(10, 11) == 0.5f);
  CHECK(r.hub.acquire("ES8-UID", "ES-8") == ring);   // a second instance: no second proc
  CHECK(r.hal->procs == 1);
  r.hub.release("ES8-UID");
  CHECK(r.hal->destroys == 0);
  r.hub.release("ES8-UID");
  CHECK(r.hal->destroys == 1);
  CHECK(r.hal->unsubscribes == 1);
  // A missing device, then the device appears: retried every 2 s.
  r.hal->change([](CaptureDeviceFacts& d) { d.found = false; });
  r.hub.acquire("ES8-UID", "ES-8");
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Missing);
  CHECK(r.hub.status("ES8-UID").error == "'ES-8' is not connected");
  r.hal->change([](CaptureDeviceFacts& d) { d.found = true; });
  r.hub.service(std::chrono::steady_clock::now());   // under 2 s since the attempt: not yet
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Missing);
  r.hub.service(kLater);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  // Hogged by another process: refused, nothing left behind.
  r.hub.release("ES8-UID");
  r.hal->change([](CaptureDeviceFacts& d) { d.hogPid = getpid() + 1; });
  const int procs = r.hal->procs;
  r.hub.acquire("ES8-UID", "ES-8");
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Refused);
  CHECK(r.hal->procs == procs);
  r.hub.release("ES8-UID");
}

TEST_CASE("capture hub: denied microphone access is a state of its own, with no proc; authorized later, it opens") {
  Rig r;
  r.hal->perm = CapturePermission::Denied;
  r.hub.acquire("ES8-UID", "ES-8");
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Denied);
  CHECK(r.hub.status("ES8-UID").error == kMicrophoneDenied);
  CHECK(std::string(kMicrophoneDenied) ==
        "microphone access for Live is denied or restricted: allow Live in System Settings > Privacy & Security > Microphone");
  CHECK(r.hal->procs == 0);
  CHECK(r.hal->requests == 0);   // denied: nothing to ask, macOS would not show a prompt anyway
  r.hal->perm = CapturePermission::Restricted;
  r.hub.service(kLater);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Denied);
  r.hal->perm = CapturePermission::NotDetermined;   // reset (tccutil): asked again, nothing started
  r.hub.service(kLater + std::chrono::hours(1));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Asking);
  CHECK(r.hal->requests == 1);
  CHECK(r.hal->starts == 0);
  r.hal->perm = CapturePermission::Authorized;
  r.hub.service(kLater + std::chrono::hours(2));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(r.hal->starts == 1);
  r.hub.release("ES8-UID");
}

TEST_CASE("capture hub: not determined, it asks macOS once and starts nothing until authorized (19a-R2)") {
  // While macOS's prompt is up the HAL would deliver zeros, which the trim turns into its offset: the capture is not
  // started at all. The hub asks (requestAccessForMediaType:, macOS's prompt attributed to the host), the device reads
  // Asking (its ring never Running: render plays literal 0 V), and service() opens it at the first check after the grant.
  using std::chrono::milliseconds;
  Rig r;
  r.hal->perm = CapturePermission::NotDetermined;
  const CaptureRing* ring = r.hub.acquire("ES8-UID", "ES-8");
  CaptureDeviceStatus s = r.hub.status("ES8-UID");
  CHECK(s.state == CaptureDeviceState::Asking);
  CHECK(s.error == kMicrophoneAsking);
  CHECK(std::string(kMicrophoneAsking) == "asking for microphone access for Live (answer macOS's prompt)");
  CHECK(r.hal->requests == 1);
  CHECK(r.hal->procs == 0);
  CHECK(r.hal->starts == 0);
  CHECK(ring->state() != RingState::Running);
  // The prompt stays up: still asking, asked once, whatever the ticks and retries (a second instance too).
  CHECK(r.hub.acquire("ES8-UID", "ES-8") == ring);
  for (int i = 1; i <= 10; ++i) r.hub.service(kLater + std::chrono::seconds(i));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Asking);
  CHECK(r.hal->requests == 1);
  CHECK(r.hal->procs == 0);
  // "Allow": opened at the next check (within kPermissionCheck), not at the next 2 s retry.
  r.hal->setPermission(CapturePermission::Authorized);
  r.hub.service(kLater + std::chrono::seconds(11));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(r.hal->starts == 1);
  CHECK(ring->state() == RingState::Running);
  r.hub.release("ES8-UID");
  r.hub.release("ES8-UID");
  // "Don't Allow": Denied with how to allow it, at the next check.
  Rig d;
  d.hal->perm = CapturePermission::NotDetermined;
  d.hub.acquire("ES8-UID", "ES-8");
  d.hal->setPermission(CapturePermission::Denied);
  d.hub.service(kLater);
  CHECK(d.hub.status("ES8-UID").state == CaptureDeviceState::Denied);
  CHECK(d.hub.status("ES8-UID").error == kMicrophoneDenied);
  CHECK(d.hal->procs == 0);
  d.hub.release("ES8-UID");
}

TEST_CASE("capture hub: a buffer that grows past 4096 while the listeners go in is caught by the same check") {
  Rig r;
  r.hal->onSubscribe = [&] { r.hal->change([](CaptureDeviceFacts& d) { d.bufferFrames = 8192; }); };
  const CaptureRing* ring = r.hub.acquire("ES8-UID", "ES-8");
  CaptureDeviceStatus s = r.hub.status("ES8-UID");
  CHECK(s.state == CaptureDeviceState::Lost);
  CHECK(s.error == "the buffer of 'ES-8' is 8192 frames (direct capture takes 1 to 4096)");
  CHECK(r.hal->starts == 0);              // never started
  CHECK(r.hal->destroys == 1);            // nothing left behind
  CHECK(ring->state() != RingState::Running);
  r.hal->onSubscribe = nullptr;
  r.hub.service(kLater);                  // still 8192: refused, retried
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Refused);
  r.hal->change([](CaptureDeviceFacts& d) { d.bufferFrames = 512; });
  r.hub.service(kLater + std::chrono::hours(1));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(ring->bufferFrames() == 512);
  // The same check on a notification: an unreadable buffer turns it Lost; a good change updates buffer and latency.
  r.hal->change([](CaptureDeviceFacts& d) { d.bufferFrames = 128; d.inputLatencySeconds = 0.004; });
  r.hal->fire(CaptureEvent::Buffer);
  CHECK(ring->bufferFrames() == 128);
  CHECK(r.hub.status("ES8-UID").inputLatencySeconds == 0.004);
  r.hal->change([](CaptureDeviceFacts& d) { d.bufferFrames = 0; });
  r.hal->fire(CaptureEvent::Buffer);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(ring->state() == RingState::Lost);
  r.hub.release("ES8-UID");
}

TEST_CASE("capture hub: an input layout or format change at the same rate turns it Lost; service reopens or refuses") {
  Rig r;
  const CaptureRing* ring = r.hub.acquire("ES8-UID", "ES-8");
  const uint32_t g0 = ring->generation();
  r.hal->change([](CaptureDeviceFacts& d) { d.streamChannels = {14}; });   // an ES-8 firmware or link change: 14 inputs
  r.hal->fire(CaptureEvent::Streams);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(r.hub.status("ES8-UID").error == "the inputs of 'ES-8' changed");
  CHECK(ring->state() == RingState::Lost);
  r.hub.service(kLater);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(ring->channels() == 14);
  CHECK(ring->generation() != g0);   // readers rejoin the new stream
  r.hal->change([](CaptureDeviceFacts& d) { d.float32 = false; });
  r.hal->fire(CaptureEvent::Format);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(r.hub.status("ES8-UID").error == "the input format of 'ES-8' changed (float32 only)");
  r.hub.service(kLater + std::chrono::hours(1));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Refused);
  CHECK(r.hub.status("ES8-UID").error == "unsupported input format on 'ES-8' (float32 only)");
  r.hal->change([](CaptureDeviceFacts& d) { d.float32 = true; d.rate = 96000.0; });   // and a rate change
  r.hub.service(kLater + std::chrono::hours(2));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  r.hal->change([](CaptureDeviceFacts& d) { d.rate = 48000.0; });
  r.hal->fire(CaptureEvent::Rate);
  CHECK(r.hub.status("ES8-UID").error == "the sample rate of 'ES-8' changed");
  r.hal->change([](CaptureDeviceFacts& d) { d.found = false; });
  r.hal->fire(CaptureEvent::Alive);   // already Lost: the first reason stays
  CHECK(r.hub.status("ES8-UID").error == "the sample rate of 'ES-8' changed");
  r.hub.release("ES8-UID");
}

TEST_CASE("capture hub: a late notification after the last release touches nothing (also from another thread)") {
  Rig r;
  r.hub.acquire("ES8-UID", "ES-8");
  std::function<void(CaptureEvent)> late = r.hal->retained;
  r.hub.release("ES8-UID");   // the device entry, its ring and its guard's target are gone
  r.hal->change([](CaptureDeviceFacts& d) { d.found = false; });
  late(CaptureEvent::Alive);  // CoreAudio delivers one more: ASan would see the freed Device
  late(CaptureEvent::Buffer);
  // A release on another thread (the AUv2's off-main disposal) while notifications keep coming.
  for (int round = 0; round < 50; ++round) {
    r.hal->change([](CaptureDeviceFacts& d) { d.found = true; });
    r.hub.acquire("ES8-UID", "ES-8");
    std::function<void(CaptureEvent)> sink = r.hal->retained;
    std::atomic<bool> done{false};
    std::thread releaser([&] { r.hub.release("ES8-UID"); done = true; });
    while (!done) sink(CaptureEvent::Buffer);
    releaser.join();
    sink(CaptureEvent::Rate);
  }
  CHECK(r.hub.status("ES8-UID").refs == 0);
}

TEST_CASE("capture hub: a replaced device or replaced input streams with the same facts turn it Lost and rebuild it") {
  Rig r;
  const CaptureRing* ring = r.hub.acquire("ES8-UID", "ES-8");
  uint32_t g = ring->generation();
  // The same UID now names another object (the ES-8 re-enumerated), every other fact equal.
  r.hal->change([](CaptureDeviceFacts& d) { d.device = 43; });
  r.hal->fire(CaptureEvent::Alive);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(r.hub.status("ES8-UID").error == "'ES-8' was replaced");
  CHECK(ring->state() == RingState::Lost);
  r.hub.service(kLater);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(r.hal->procs == 2);              // a new proc on the new object, new listeners
  CHECK(r.hal->subscribes == 2);
  CHECK(ring->generation() != g);
  g = ring->generation();
  // New stream objects with the same channel counts, rate and format.
  r.hal->change([](CaptureDeviceFacts& d) { d.streamIds = {101}; });
  r.hal->fire(CaptureEvent::Streams);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(r.hub.status("ES8-UID").error == "the inputs of 'ES-8' changed");
  r.hub.service(kLater + std::chrono::hours(1));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(r.hal->subscribes == 3);
  CHECK(ring->generation() != g);
  r.hub.release("ES8-UID");
  // A replacement while the listeners go in: caught by the post-subscription check, never started.
  const int starts = r.hal->starts;
  r.hal->onSubscribe = [&] { r.hal->change([](CaptureDeviceFacts& d) { d.device = 44; }); };
  r.hub.acquire("ES8-UID", "ES-8");
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(r.hal->starts == starts);
  r.hal->onSubscribe = nullptr;
  r.hub.release("ES8-UID");
}

TEST_CASE("capture hub: a running device that stops delivering turns Lost ('no input from'), reopens, and runs again") {
  // 19a-R3: the proc is no longer called (hog mode, a USB stream that stops, HAL I/O stopped) while every property
  // still reads fine. service()'s watchdog on the ring's write position: Lost after kCaptureStall without a write
  // (kCaptureStartGrace before the first one of an open), retried as any Lost device.
  using std::chrono::milliseconds;
  Rig r;
  const CaptureRing* ring = r.hub.acquire("ES8-UID", "ES-8");
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  // Starting: nothing written yet, within the start grace.
  r.hub.service(t0 + milliseconds(1500));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  // Delivering: cycles between ticks keep it running, whatever the time between ticks.
  r.hal->cycle(256);
  r.hub.service(t0 + milliseconds(1600));
  r.hal->cycle(256);
  r.hub.service(t0 + milliseconds(3000));   // a main thread that stalled 1.4 s: written moved, nothing is wrong
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  r.hub.service(t0 + milliseconds(3400));   // 400 ms without a write: not yet
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  r.hub.service(t0 + milliseconds(3600));   // past 500 ms: Lost
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(r.hub.status("ES8-UID").error == "no input from 'ES-8'");
  CHECK(ring->state() == RingState::Lost);   // render plays 0 V from its next block
  const uint32_t g = ring->generation();
  r.hub.service(t0 + milliseconds(4000));   // retried after kCaptureRetry, not at once
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  r.hub.service(t0 + milliseconds(5700));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(r.hal->procs == 2);
  CHECK(ring->generation() != g);   // readers rejoin the new stream
  r.hal->cycle(256);
  r.hub.service(t0 + milliseconds(5800));
  r.hal->cycle(256);
  r.hub.service(t0 + milliseconds(6200));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(ring->written() == 4 * 256);
  // A reopened device that never delivers: Lost once the start grace has passed.
  r.hub.release("ES8-UID");
  ring = r.hub.acquire("ES8-UID", "ES-8");
  const auto t1 = std::chrono::steady_clock::now();
  r.hub.service(t1 + milliseconds(1900));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  r.hub.service(t1 + milliseconds(2100));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(r.hub.status("ES8-UID").error == "no input from 'ES-8'");
  r.hub.release("ES8-UID");
}

TEST_CASE("capture hub: another process taking hog mode while it runs turns it Lost (a listener); refused until released") {
  Rig r;
  const CaptureRing* ring = r.hub.acquire("ES8-UID", "ES-8");
  REQUIRE(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  const pid_t other = getpid() + 1;
  r.hal->change([&](CaptureDeviceFacts& d) { d.hogPid = other; });
  r.hal->fire(CaptureEvent::Hog);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Lost);
  CHECK(r.hub.status("ES8-UID").error == "'ES-8' is hogged by pid " + std::to_string(other));
  CHECK(ring->state() == RingState::Lost);
  r.hub.service(kLater);   // still hogged: refused, nothing left behind
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Refused);
  CHECK(r.hal->procs == 1);
  r.hal->change([](CaptureDeviceFacts& d) { d.hogPid = -1; });
  r.hub.service(kLater + std::chrono::hours(1));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  // Our own process's hog (the host's own device settings) is not another process's.
  r.hal->change([](CaptureDeviceFacts& d) { d.hogPid = getpid(); });
  r.hal->fire(CaptureEvent::Hog);
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  r.hub.release("ES8-UID");
}

TEST_CASE("capture hub: a permission withdrawn after a start closes the capture as Denied; granted again, it reopens") {
  // Revoked in System Settings, restricted by a profile, or reset to not determined (tccutil): the running capture is
  // gated and closed; reset, it is Asking (asked again), never left running on the zeros macOS then delivers.
  for (const CapturePermission withdrawn :
       {CapturePermission::Denied, CapturePermission::Restricted, CapturePermission::NotDetermined}) {
    Rig r;
    const CaptureRing* ring = r.hub.acquire("ES8-UID", "ES-8");
    REQUIRE(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
    const uint32_t g = ring->generation();
    r.hal->setPermission(withdrawn);
    r.hub.service(kLater);
    const bool reset = withdrawn == CapturePermission::NotDetermined;
    CHECK(r.hub.status("ES8-UID").state == (reset ? CaptureDeviceState::Asking : CaptureDeviceState::Denied));
    CHECK(r.hub.status("ES8-UID").error == (reset ? kMicrophoneAsking : kMicrophoneDenied));
    CHECK(r.hal->requests == (reset ? 1 : 0));
    CHECK(ring->state() != RingState::Running);   // gated: render plays 0 V
    CHECK(r.hal->destroys == 1);
    r.hub.service(kLater + std::chrono::seconds(3));   // still withdrawn: retried, refused before any proc
    CHECK(r.hub.status("ES8-UID").state == (reset ? CaptureDeviceState::Asking : CaptureDeviceState::Denied));
    CHECK(r.hal->procs == 1);
    { std::lock_guard<std::mutex> l(r.hal->m); r.hal->perm = CapturePermission::Authorized; }
    r.hub.service(kLater + std::chrono::seconds(6));
    CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
    CHECK(ring->generation() != g);   // readers re-prime on the new stream
    r.hub.release("ES8-UID");
  }
}

TEST_CASE("capture hub CoreAudio listeners: each block keeps the sink alive after subscribe() returned (I-D3)") {
  // I-D3: Live crashed (SIGSEGV at 0x18) when the ES-8 was unplugged during a direct capture. The listener block was
  // built inside a lambda that captured subscribe()'s shared sink by reference, and clang then captures that
  // reference, not a copy: once subscribe() returned, every block pointed at its dead stack frame.
  auto calls = std::make_shared<FakeListenerCalls>();
  std::unique_ptr<CaptureHal> hal = makeCoreAudioCaptureHal(calls);
  CaptureDeviceFacts f;
  f.found = true;
  f.device = 42;
  f.streamIds = {100, 101};
  std::mutex m;
  std::vector<CaptureEvent> seen;
  void* sub = hal->subscribe(f, [&](CaptureEvent e) { std::lock_guard<std::mutex> g(m); seen.push_back(e); });
  REQUIRE(sub != nullptr);
  CHECK(calls->installed() == 8);   // six on the device, the format on each of the two streams
  scribbleStack();                  // whatever subscribe() left on the stack is gone
  CHECK(calls->deliver(42, kAudioDevicePropertyDeviceIsAlive) == 1);
  CHECK(calls->deliver(101, kAudioStreamPropertyVirtualFormat) == 1);
  std::thread halThread([&] { calls->deliver(42, kAudioDevicePropertyHogMode); });   // CoreAudio's own thread
  halThread.join();
  {
    std::lock_guard<std::mutex> g(m);
    CHECK(seen == std::vector<CaptureEvent>{CaptureEvent::Alive, CaptureEvent::Format, CaptureEvent::Hog});
  }
  // A notification while unsubscribe() removes the listeners (another thread, before the drain), one after it returned
  // (CoreAudio's snapshot from before the removal), one on a dead object whose removal CoreAudio refused.
  calls->onRemove = [&] {
    std::thread t([&] { calls->deliver(42, kAudioDevicePropertyNominalSampleRate); });
    t.join();
  };
  calls->kill(100);
  hal->unsubscribe(sub);
  CHECK(calls->installed() == 1);   // the dead stream's
  CHECK(calls->refused == 1);
  scribbleStack();
  CHECK(calls->deliver(42, kAudioDevicePropertyBufferFrameSize, true) == 1);
  CHECK(calls->deliver(100, kAudioStreamPropertyVirtualFormat, true) == 1);
  std::lock_guard<std::mutex> g(m);
  CHECK(seen == std::vector<CaptureEvent>{CaptureEvent::Alive, CaptureEvent::Format, CaptureEvent::Hog, CaptureEvent::Rate,
                                          CaptureEvent::Buffer, CaptureEvent::Format});
}

TEST_CASE("capture hub CoreAudio listeners: the ES-8 unplugged under two readers, then plugged back (I-D3)") {
  using std::chrono::milliseconds;
  ListenerRig r;
  const CaptureRing* a = r.hub.acquire("ES8-UID", "ES-8");   // two RackBridge Input instances on ES-8 inputs
  const CaptureRing* b = r.hub.acquire("ES8-UID", "ES-8");
  REQUIRE(a == b);
  REQUIRE(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(r.calls->installed() == 7);
  r.fake->cycle(256);
  scribbleStack();
  // Unplugged: the HAL's teardown notifies every listener from its own thread while the device is already gone.
  r.fake->change([](CaptureDeviceFacts& d) { d.found = false; });
  std::thread teardown([&] { r.calls->teardown(42, {100}); });
  teardown.join();
  CaptureDeviceStatus s = r.hub.status("ES8-UID");
  CHECK(s.state == CaptureDeviceState::Lost);
  CHECK(s.error == "'ES-8' was lost");   // RackBridge Input: "0 V: 'ES-8' was lost (retrying)"
  CHECK(a->state() == RingState::Lost);   // render plays 0 V from its next block, no service() needed
  // The retry: the close removes the listeners of an object that no longer exists (refused) while the teardown is
  // still delivering on another thread; then the open finds no device.
  r.calls->kill(42);
  r.calls->kill(100);
  std::atomic<bool> stop{false};
  std::thread stillTearingDown([&] {
    while (!stop) r.calls->teardown(42, {100}, true);
  });
  const auto t0 = std::chrono::steady_clock::now();
  r.hub.service(t0 + milliseconds(2100));
  stop = true;
  stillTearingDown.join();
  s = r.hub.status("ES8-UID");
  CHECK(s.state == CaptureDeviceState::Missing);
  CHECK(s.error == "'ES-8' is not connected");   // "0 V: 'ES-8' is not connected (retrying)"
  CHECK(s.refs == 2);
  CHECK(r.calls->teardown(42, {100}, true) == 7);   // the old blocks, long after their subscription: they reach nothing
  // Plugged back, under a new object id and stream: the next retry runs it again, the ring's count going on.
  r.fake->change([](CaptureDeviceFacts& d) {
    d.found = true;
    d.device = 43;
    d.streamIds = {110};
  });
  r.hub.service(t0 + milliseconds(4200));
  CHECK(r.hub.status("ES8-UID").state == CaptureDeviceState::Running);
  CHECK(a->state() == RingState::Running);
  r.fake->cycle(256);
  CHECK(a->written() == 512);
  // The new listeners work; a notification that re-enters the hub from its own facts read (a second notification and
  // the last release on other threads while the first is being handled) is safe too.
  scribbleStack();
  r.fake->change([](CaptureDeviceFacts& d) { d.bufferFrames = 128; });
  CHECK(r.calls->deliver(43, kAudioDevicePropertyBufferFrameSize) == 1);
  CHECK(a->bufferFrames() == 128);
  std::thread second, releaser;
  std::atomic<bool> armed{true};
  r.fake->change([](CaptureDeviceFacts& d) { d.bufferFrames = 256; });
  { std::lock_guard<std::mutex> g(r.fake->m); r.fake->onFacts = [&] {
      if (!armed.exchange(false)) return;   // the sink's read: a second notification and the last release meanwhile
      second = std::thread([&] { r.calls->deliver(43, kAudioDevicePropertyHogMode, true); });
      releaser = std::thread([&] {
        r.hub.release("ES8-UID");
        r.hub.release("ES8-UID");
      });
    };
  }
  std::thread halThread([&] { r.calls->deliver(43, kAudioDevicePropertyBufferFrameSize); });
  halThread.join();
  second.join();
  releaser.join();
  { std::lock_guard<std::mutex> g(r.fake->m); r.fake->onFacts = nullptr; }
  CHECK(r.hub.status("ES8-UID").refs == 0);
  CHECK(r.calls->installed() == 7);   // only the dead device's, whose removal CoreAudio refused
  CHECK(r.calls->teardown(43, {110}, true) == 7);   // and late ones after the last release
}
