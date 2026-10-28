// Threads
// -------
// main:   constructor, destructor, OnActivate, OnIdle (iPlug2's 20 ms timer), OnMessage (the Swift editor),
//         OpenWindow/CloseWindow, PushSnapshot. Every blocking bridge call lives here: Bridge::shared() (first
//         call in the constructor: file I/O, HAL enumeration), attach, requestHardware, detach, withRegistry,
//         setConfig, restart, serviceRestart (polled every OnIdle); status()/config()/devices() take the bridge's
//         mutex. Some block up to ~600 ms.
// render: ProcessBlock only. It touches the bridge through lock-free calls alone: epoch(), cycleStamp() (a
//         bounded seqlock read), renderRing(id).push, countPushFailure, setSuspended, hostNanosNow(); plus iPlug2's
//         parameter and transport reads. The per-block logic (cycle offset, which commands) is
//         bridge::BlockProducer, a pure unit tested in bridge/.
// state:  SerializeState / UnserializeState may run on a host state thread (AU); they take mStateMutex only and
//         leave the bridge work to OnIdle through mPortsDirty.
// OnReset may run on any thread (VST3 setupProcessing, setProcessing(false), possibly the audio thread): it only
// raises mResetPending, which ProcessBlock consumes first thing (cycle offset and identity cleared, ClockConfig resent), so the
// render-only fields have a single writer.
//
// Commands
// --------
// Render ring (ProcessBlock): Transport every block, ClockConfig when the rate or pulse width changed or a new
// device generation started. Each carries instanceId = our id, the generation of the block's single epoch() load,
// hostNanos = one hostNanosNow() per block and cycleOffset = this block's first frame within Live's IO cycle
// (blocks with the same IO cycle identity, one Bridge::cycleStamp() read per block, share a cycle and accumulate;
// see block_producer.h); the bridge maps a Transport's hostNanos + cycleOffset onto the device timeline once and
// applies a ClockConfig when it drains it (io_core.h). Nothing is pushed while the generation is 0. A configuration counts as
// sent for a generation only after a successful push; a failed push is counted (countPushFailure) and retried
// (next block / next OnIdle).
// Instance id 0 (a failed attach, or a destructor in progress) is inert everywhere: no ring, no flag, no claim.
// Control ring (main, ApplyPorts/PushClockPorts): ClockPorts with the ports this instance holds in the registry,
// the current rate/pulse width and revision = mClaimRevision; OnIdle re-sends it until the renderer reports that
// revision for our clock entry (Bridge::clockRevision). The rings are not ordered against each other across IO
// cycles, so the render ring's ClockConfig is authoritative: the io core replaces a ClockPorts' rate and width with
// the latest ClockConfig it drained from our render ring, and a ClockPorts only bootstraps them before the first
// ClockConfig (io_core.h).
//
// The Cocoa view controller: ARC is off for this file. OpenWindow's alloc/init returns the controller at +1 and
// CocoaEditorDelegate::CloseWindow only forgets the pointer, so CloseWindow here releases it.

#include "RackBridge.h"
#include "IPlug_include_in_plug_src.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <thread>

#include "nlohmann/json.hpp"
#include "rackbridge/bridge/config_store.h"
#include "rackbridge/bridge/timing.h"
#include "rackbridge/port_registry.h"

#ifdef FRAMEWORK_BUILD
#import <AUv3Framework/RackBridge-Swift.h>
#import <AUv3Framework/RackBridge-Shared.h>
#else
#import <RackBridge-Swift.h>
#import "RackBridge-Shared.h"
#endif

using namespace rackbridge;
using rackbridge::bridge::Bridge;
using json = nlohmann::json;

namespace {

constexpr const char* kDefaultLabel = "Clock";
constexpr const char* kSignals[3] = {"clock", "run", "reset"};
constexpr auto kSnapshotInterval = std::chrono::milliseconds(250);
constexpr auto kStatusPollInterval = std::chrono::milliseconds(250);
constexpr auto kClockRetryInterval = std::chrono::milliseconds(500);
constexpr auto kLogInterval = std::chrono::seconds(1);
constexpr size_t kMaxLabelBytes = 64;

ClockRate rateFromIndex(int i)
{
  static const ClockRate k[] = {ClockRate::Quarter, ClockRate::Eighth, ClockRate::Sixteenth,
                                ClockRate::ThirtySecond, ClockRate::Ppqn24, ClockRate::Ppqn48};
  return k[std::clamp(i, 0, 5)];
}

bool envFlagSet(const char* name)
{
  const char* v = std::getenv(name);
  return v && *v && std::string(v) != "0";
}

// Appends "<local time, ms> <json>\n" to ~/Library/Logs/RackBridge/snapshots.log (main thread; failures ignored).
void appendSnapshotLog(const std::string& json)
{
  @autoreleasepool
  {
    NSString* home = NSHomeDirectory();
    if (home == nil)
      return;
    NSString* dir = [home stringByAppendingPathComponent:@"Library/Logs/RackBridge"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    const auto nowSys = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(nowSys);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(nowSys.time_since_epoch()).count() % 1000;
    std::tm tmLocal{};
    localtime_r(&t, &tmLocal);
    char stamp[48];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%S", &tmLocal);
    char tz[16];
    std::strftime(tz, sizeof tz, "%z", &tmLocal);
    char line[96];
    std::snprintf(line, sizeof line, "%s.%03d%s ", stamp, static_cast<int>(ms), tz);
    const std::string path = std::string([dir UTF8String]) + "/snapshots.log";
    std::ofstream out(path, std::ios::app);
    if (out)
    {
      out << line << json << '\n';
      out.close();
    }
  }
}

// At most maxBytes bytes, cut at a UTF-8 code-point boundary (never inside a multi-byte sequence).
std::string truncateLabel(std::string s, size_t maxBytes = kMaxLabelBytes)
{
  if (s.size() <= maxBytes)
    return s;
  size_t cut = maxBytes;
  while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80)   // s[cut] continues the code point before it
    --cut;
  s.resize(cut);
  return s;
}

std::optional<std::string> portString(const std::optional<PortId>& p)
{
  return p ? std::optional<std::string>(portName(*p)) : std::nullopt;
}

const char* claimError(ClaimResult r)
{
  switch (r)
  {
    case ClaimResult::Ok: return "";
    case ClaimResult::Taken: return "taken";
    case ClaimResult::Reserved: return "reserved";
    case ClaimResult::Invalid: return "invalid port";
  }
  return "?";
}

}  // namespace

RackBridge::RackBridge(const InstanceInfo& info)
: Plugin(info, MakeConfig(kNumParams, kNumPresets))
{
  // The union of every role's parameters (iPlug2 fixes them at load), prefixed so Live's chooser reads well.
  GetParam(kParamRate)->InitEnum("Clock: Rate", 4, {"1/4", "1/8", "1/16", "1/32", "24 PPQN", "48 PPQN"});
  GetParam(kParamPulseWidthMs)->InitDouble("Clock: Pulse width", 5.0, 1.0, 50.0, 0.1, "ms");
  GetParam(kParamOctave)->InitInt("Voice: Octave", 0, -4, 4);
  GetParam(kParamFine)->InitDouble("Voice: Fine", 0.0, -100.0, 100.0, 1.0, "cents", IParam::kFlagStepped);
  GetParam(kParamBendRange)->InitDouble("Voice: Bend range", 2.0, 0.0, 24.0, 1.0, "st", IParam::kFlagStepped);
  for (int i = 0; i < 8; ++i)
    GetParam(kParamCv1 + i)->InitDouble(("CV " + std::to_string(i + 1)).c_str(), 0.0, 0.0, 100.0, 0.1, "%");
  MakeDefaultPreset();

  mState.label = kDefaultLabel;
  // Snapshot logging (one line a second from OnIdle: NSLog, and ~/Library/Logs/RackBridge/snapshots.log): on with
  // RACKBRIDGE_LOG in the environment, or with an (empty) file <config dir>/log-snapshots. The file works where the
  // host's environment cannot be set (Live launched from the Finder). Both are read once, here: instances loaded
  // before the flag appeared stay quiet. The log has no rotation (about one line a second per instance): delete the
  // flag file when done. Main thread, like the other file I/O here.
  mLogSnapshots = envFlagSet("RACKBRIDGE_LOG");
  if (!mLogSnapshots)
  {
    std::error_code ec;
    mLogSnapshots = std::filesystem::exists(rackbridge::bridge::ConfigStore::defaultDir() / "log-snapshots", ec);
  }
  // First touch of the process-wide bridge: reads the studio config, enumerates devices (main thread). attach()
  // only registers the instance; the device opens once OnIdle sees a real-time block. 0 = no free slot: this
  // instance renders silence, claims nothing and shows the bridge's error.
  mInstanceId.store(Bridge::shared().attach());
  mCalibrations.rescan();   // file I/O, main thread; a failed scan lists nothing (names() stays empty)
}

RackBridge::~RackBridge()
{
  {
    std::lock_guard<std::mutex> guard(mLifeline->mutex);   // waits for a hop in flight; later hops do nothing
    mLifeline->alive = false;
  }
  // seq_cst pairs with ProcessBlock's increment-then-load: a block that loaded the old id is counted in
  // mInFlight before this exchange is visible, so the wait below covers it; a later block reads 0.
  const uint32_t id = mInstanceId.exchange(0);
  if (id == 0)
    return;
  // No timeout: a block in flight finishes within microseconds, and a host never destroys a processor while it
  // renders. After this no command of ours can reach the slot, so detach() can retire it and free it for reuse.
  while (mInFlight.load() != 0)
    std::this_thread::yield();
  Bridge::shared().detach(id);   // main thread (VST3 destroys the plug-in there); may block until the io thread acknowledges
}

// ---------------------------------------------------------------------------------------------------------
// Render thread

void RackBridge::ProcessBlock(sample**, sample** outputs, int nFrames)
{
  for (int c = 0; c < NOutChansConnected(); ++c)
    std::fill(outputs[c], outputs[c] + nFrames, 0.0);
  if (nFrames <= 0)
    return;
  mLastBlockFrames.store(nFrames, std::memory_order_relaxed);

  struct InFlight
  {
    std::atomic<int>& n;
    explicit InFlight(std::atomic<int>& a) : n(a) { n.fetch_add(1); }   // seq_cst: see the destructor
    ~InFlight() { n.fetch_sub(1, std::memory_order_release); }
  } guard(mInFlight);
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return;   // not attached (failed attach, or the destructor began): inert, never touches a ring

  Bridge& b = Bridge::shared();   // constructed by our constructor: no initialisation work here
  bridge::BlockInput in;
  in.instanceId = id;
  in.resetPending = mResetPending.exchange(false, std::memory_order_acq_rel);
  in.offline = GetRenderingOffline();
  // The suspension gate (suspension_gate.h). An export must never touch the rack: every offline block re-asserts
  // the suspension (one seq_cst store), and the io thread holds a suspended slot's clock stopped. A suspension flag,
  // not a queued stop: a queued stop alone would not cancel running Transports still pending on the io thread.
  // The first real-time block of an activation, or after an offline block, lifts it here and then rechecks that the
  // instance is still active: a concurrent OnActivate(false) stores "inactive" before it suspends, and with both
  // flags seq_cst the deactivation always wins (the ordering argument is in suspension_gate.h). So the clock resumes
  // on the first real-time block after an activation, a bypass or an export (VST3: activation; AU:
  // kAudioUnitProperty_OfflineRender, no activation), before the producer builds this block's commands: a
  // re-activation while Live keeps playing (buffer size, sample rate) holds no Transport.
  switch (mGate.onBlock(in.offline))
  {
    case bridge::SuspensionGate::Action::Suspend:
      b.setSuspended(id, true);
      break;
    case bridge::SuspensionGate::Action::Lift:
      b.setSuspended(id, false);
      if (!mGate.active())
        b.setSuspended(id, true);
      break;
    case bridge::SuspensionGate::Action::None:
      break;
  }
  if (!in.offline)
    mSawRealtime.store(true, std::memory_order_relaxed);

  // The producer (block_producer.h) owns the cycle offset and the ClockConfig record. A block whose IO cycle
  // identity differs from the previous block's starts a new cycle (offset 0); the same identity is a later block of
  // the same cycle (a loop split): the frames accumulated so far. Our IOProc publishes the identity once per cycle,
  // before or after Live's render call in that cycle, so it changes exactly once per cycle in either order. The
  // sizes (host maximum, the device's maximum buffer from the stamp) only bound the count. Generation-0 blocks push
  // nothing but track the cycle.
  const Bridge::Epoch ep = b.epoch();   // one load per block
  const Bridge::CycleStamp cs = b.cycleStamp();   // one read per block, right after the epoch load
  in.generation = ep.generation;
  in.cycleReadOk = cs.readOk;   // false: torn read (same cycle); ok but invalid: no cycle (stamp 0, count cleared)
  in.cycleValid = cs.valid;
  in.cycleGeneration = cs.generation;
  in.cycleSample = cs.sampleTime;
  in.deviceMaxFrames = cs.maxFrames;
  in.hostBlockSize = GetBlockSize();
  in.nFrames = nFrames;
  in.playing = GetTransportIsRunning();
  in.active = mGate.active();
  in.ppq = GetPPQPos();
  in.tempo = GetTempo();
  in.rate = rateFromIndex(GetParam(kParamRate)->Int());
  in.pulseWidthMs = GetParam(kParamPulseWidthMs)->Value();
  in.hostNanos = bridge::hostNanosNow();   // one per block; the bridge maps it + cycleOffset onto the cycle's output sample

  const bridge::BlockOutput out = mProducer.process(in);
  mLastCycleOffset.store(out.cycleOffset, std::memory_order_relaxed);
  if (out.count == 0)
    return;   // offline or generation 0: the io thread would drop anything we push
  bridge::RenderRing& ring = b.renderRing(id);
  for (int i = 0; i < out.count; ++i)
  {
    if (ring.push(out.commands[i]))
    {
      if (i == out.configIndex)   // "sent for generation g" only after a successful push; a failure retries next block
        mProducer.configSent(out.commands[i]);
    }
    else
      b.countPushFailure(id);
  }
}

void RackBridge::OnReset()
{
  mResetPending.store(true, std::memory_order_release);
}

void RackBridge::OnActivate(bool active)
{
  // The gate records the state; a deactivation suspends at once. An activation never lifts: Live's export is
  // setActive(false) -> setupProcessing(kOffline) -> setActive(true), so a lift here would run the clock on the
  // last transport until the first offline block. The first real-time block of the activation lifts on the render
  // thread (suspension_gate.h). Order matters: onActivate(false) stores "inactive" (seq_cst) before setSuspended
  // stores the suspension (seq_cst), so a lift racing this deactivation sees "inactive" and re-suspends, or its
  // store is overwritten by ours.
  const bridge::SuspensionGate::Action act = mGate.onActivate(active);
  if (active)
    mResetPending.store(true, std::memory_order_release);
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return;   // a failed attach is inert: no slot, no ring, no flag
  // Suspension is a flag the io thread honours every cycle, not a queued command: a running Transport pushed just
  // before the deactivation cannot restart the clock.
  if (act == bridge::SuspensionGate::Action::Suspend)
    Bridge::shared().setSuspended(id, true);
}

// ---------------------------------------------------------------------------------------------------------
// Main thread: idle work, ports, snapshot

void RackBridge::OnIdle()
{
  const auto now = SteadyClock::now();
  const uint32_t id = mInstanceId.load();
  if (id != 0)
  {
    Bridge& b = Bridge::shared();
    // A sample-time rewind closed the epoch on the io thread and asked for a restart: do it here (main thread),
    // before reading the generation, so the new generation is handled below in this same tick.
    b.serviceRestart();
    // The device opens only for an instance that really renders in real time: auval, the smoke test and an
    // offline export never get here. With RACKBRIDGE_NO_DEVICE the bridge reports an error and opens nothing.
    if (!mHardwareRequested && mSawRealtime.load(std::memory_order_relaxed))
    {
      mHardwareRequested = true;
      b.requestHardware(id);
    }
    // A new generation (start, restart, config change, automatic rate restart) began with a fresh renderer: the
    // claims are checked again (a reservation may have evicted them) and ClockPorts is re-sent. ProcessBlock
    // resends ClockConfig on its own when it sees the new generation.
    const uint32_t gen = b.generation();
    if (gen != mSeenGeneration)
    {
      mSeenGeneration = gen;
      mPortsDirty.store(true);
      mLastSnapshotPush = {};
    }
    // A reservation can also evict a claim while the device is stopped (setConfig with no generation change), and
    // another instance arriving or leaving may take or free a port this one wants: both re-try the claims. While a
    // claim of ours failed, any other registry change does too (the holder may have picked another port, or None,
    // without leaving: no generation, instance or eviction change). An instance whose claims all succeeded never
    // re-applies on others' changes, and our own ApplyPorts records the revision it leaves, so nobody loops.
    if (now - mLastStatusPoll >= kStatusPollInterval)
    {
      mLastStatusPoll = now;
      const bridge::BridgeStatus st = b.status();
      if (st.evicted != mSeenEvicted || st.instances != mSeenInstances)
      {
        mSeenEvicted = st.evicted;
        mSeenInstances = st.instances;
        mPortsDirty.store(true);
      }
      if (st.registryRevision != mAppliedRegistryRevision)
      {
        std::lock_guard<std::mutex> lock(mStateMutex);
        if (!mPortErrors.empty())
          mPortsDirty.store(true);
      }
    }
    // Live names the track through the VST3 channel context: the label follows every rename while
    // mLabelFollowsTrack is set (until the user types a label).
    const std::string track = truncateLabel(HostTrackName());
    if (!track.empty())
    {
      std::lock_guard<std::mutex> lock(mStateMutex);
      if (mLabelFollowsTrack && track != mState.label)
      {
        mState.label = track;
        mPortsDirty.store(true);   // the registry shows the label
      }
    }
    if (mPortsDirty.exchange(false))
    {
      if (!ApplyPorts())
        mPortsDirty.store(true);
    }
    else if (gen != 0 && mPortsSentGeneration != gen)
    {
      PushClockPorts();   // the last push for this generation failed (ring full): retry; counted in pushFailures
    }
    else if (gen != 0 && now - mLastPortsPush >= kClockRetryInterval && ClockWanted()
             && b.clockRevision(id) != mClaimRevision)
    {
      // Clock retry: our ClockPorts was refused (a stale entry still held a port: a collision in the same cycle as
      // the previous holder's shrink) or lost to a full control ring, so the renderer's entry does not carry the
      // current revision, whether or not an older entry exists. Re-send every half second until it does; the
      // editor shows the state (bridge.clockActive).
      PushClockPorts();
    }
  }
  if (mEditorOpen.load() && now - mLastSnapshotPush >= kSnapshotInterval)
  {
    mLastSnapshotPush = now;
    PushSnapshot();
  }
  // Once a second with logging on: the status snapshot, then (editor open) one "editor" line with the view frames
  // and window geometry. Both go to NSLog and ~/Library/Logs/RackBridge/snapshots.log.
  if (mLogSnapshots && now - mLastLog >= kLogInterval)
  {
    mLastLog = now;
    const std::string s = SnapshotJson();
    @autoreleasepool
    {
      NSLog(@"RackBridge snapshot %@", [NSString stringWithUTF8String:s.c_str()]);
    }
    appendSnapshotLog(s);
    // Editor line: the view hierarchy and window geometry as the host left them (main thread only, like OnIdle).
    if (mEditorOpen.load() && mViewController != nullptr)
    {
      @autoreleasepool
      {
        // layoutReport returns an autoreleased NSString (ARC is off): copy it out before the pool drains.
        const std::string report = std::string([[(RackBridgeViewController*) mViewController layoutReport] UTF8String]);
        NSLog(@"RackBridge editor %s", report.c_str());
        appendSnapshotLog("editor " + report);
      }
    }
  }
}

bool RackBridge::ApplyPorts()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return true;
  Bridge& b = Bridge::shared();
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mPortErrors.clear();
    Ports want = {mState.clock.clockPort, mState.clock.runPort, mState.clock.resetPort};
    // A failed port stays in the instance state: it is not claimed and not sent, its error is shown, and the next
    // ApplyPorts tries it again (a change of status().instances or evictions, a new generation, a state load or a
    // command marks the ports dirty).
    auto fail = [&](int i, std::string reason) {
      mPortErrors.emplace_back(kSignals[i], std::move(reason));
      want[size_t(i)].reset();
    };
    for (int i = 1; i < 3; ++i)
      for (int j = 0; j < i; ++j)
        if (want[size_t(i)] && want[size_t(j)] && *want[size_t(i)] == *want[size_t(j)])
        {
          fail(i, std::string("same port as ") + kSignals[j]);
          break;
        }
    const std::string label = mState.label;
    b.withRegistry([&](PortRegistry& reg) {
      // Release only the ports this instance holds and no longer wants, then claim the wanted ones (a re-claim of
      // an unchanged port changes nothing). So an ApplyPorts that changes nothing leaves the registry revision
      // alone, and two waiting instances cannot wake each other for ever.
      for (const PortId p : allPorts())
      {
        const auto o = reg.owner(p);
        if (!o || o->instanceId != id)
          continue;
        const bool wanted = std::any_of(want.begin(), want.end(), [&](const auto& w) { return w && *w == p; });
        if (!wanted)
          reg.release(p, id);
      }
      for (int i = 0; i < 3; ++i)
      {
        if (!want[size_t(i)])
          continue;
        const PortId p = *want[size_t(i)];
        const ClaimResult r = reg.claim(p, Claim{id, label, "clock", kSignals[i]});
        if (r == ClaimResult::Ok)
          continue;
        std::string reason = claimError(r);
        if (r == ClaimResult::Taken)
          if (const auto o = reg.owner(p))
            reason = "taken by " + o->label + " (" + o->signal + ")";
        if (r == ClaimResult::Reserved)
          reason = reg.reservedReason(p).value_or("reserved");
        fail(i, reason);
      }
      mAppliedRegistryRevision = reg.revision();   // under the bridge mutex: includes our own changes above
    });
    // Every port change is a new claim with a new revision: the renderer refuses a colliding ClockPorts and leaves
    // the sender's entry at its old revision, so clockRevision(id) != mClaimRevision until a retry lands.
    if (want != mClaimed)
      ++mClaimRevision;
    mClaimed = want;
  }
  return PushClockPorts();
}

bool RackBridge::PushClockPorts()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return true;   // a failed attach is inert: never touch a ring
  Bridge& b = Bridge::shared();
  Command c{};
  c.type = CommandType::ClockPorts;
  c.instanceId = id;
  c.generation = b.generation();
  if (c.generation == 0)
    return true;   // the io thread drops everything while stopped; the next generation re-sends
  PortId* slots[3] = {&c.port, &c.port2, &c.port3};
  for (int i = 0; i < 3; ++i)
    if (mClaimed[size_t(i)])
    {
      *slots[i] = *mClaimed[size_t(i)];
      c.flags |= uint8_t(1u << i);
    }
  c.rate = rateFromIndex(GetParam(kParamRate)->Int());
  c.pulseWidthMs = GetParam(kParamPulseWidthMs)->Value();
  c.revision = mClaimRevision;   // clockRevision(id) reports it once the renderer accepted this claim
  if (!b.controlRing(id).push(c))
  {
    b.countPushFailure(id);
    return false;
  }
  mLastPortsPush = SteadyClock::now();
  mPortsSentGeneration = c.generation;   // "sent for generation g" only after a successful push
  return true;
}

bool RackBridge::ClockWanted() const
{
  std::lock_guard<std::mutex> lock(mStateMutex);
  return mState.role == Role::Clock && std::any_of(mClaimed.begin(), mClaimed.end(), [](const auto& p) { return p.has_value(); });
}

plugin::SnapshotData RackBridge::BuildSnapshot()
{
  static_assert(VoiceSettings::kMaxVoices == std::tuple_size<decltype(plugin::SnapshotData::Instance::Voice::slots)>::value,
                "the snapshot's voice slots follow VoiceSettings::kMaxVoices");
  static_assert(CvSettings::kSlots == std::tuple_size<decltype(plugin::SnapshotData::Instance::cv)>::value,
                "the snapshot's CV slots follow CvSettings::kSlots");
  Bridge& b = Bridge::shared();
  plugin::SnapshotData d;
  d.instanceId = mInstanceId.load();
  d.hostSampleRate = GetSampleRate();
  d.hostBlockSize = GetBlockSize();                                       // VST3 maxSamplesPerBlock
  d.lastBlockFrames = mLastBlockFrames.load(std::memory_order_relaxed);   // nFrames of the last ProcessBlock (0 before the first)
  d.lastCycleOffset = mLastCycleOffset.load(std::memory_order_relaxed);   // the cycle offset the last block was stamped with
  d.commandError = mCommandError;
  bool clockWanted = false;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    clockWanted = mState.role == Role::Clock && std::any_of(mClaimed.begin(), mClaimed.end(), [](const auto& p) { return p.has_value(); });
    d.instance.version = mState.version;
    d.instance.role = roleName(mState.role);
    d.instance.label = mState.label;
    d.instance.labelFollowsTrack = mLabelFollowsTrack;
    d.instance.clockPort = portString(mState.clock.clockPort);
    d.instance.runPort = portString(mState.clock.runPort);
    d.instance.resetPort = portString(mState.clock.resetPort);
    plugin::SnapshotData::Instance::Voice& v = d.instance.voice;
    const VoiceSettings& vs = mState.voice;
    v.mode = voiceModeName(vs.mode);
    v.legato = vs.legato;
    v.voices = vs.voices;
    for (size_t i = 0; i < v.slots.size(); ++i)
      v.slots[i] = {portString(vs.slots[i].pitchPort), portString(vs.slots[i].gatePort), vs.slots[i].table};
    v.velocityPort = portString(vs.velocityPort);
    v.velocityRange = velocityRangeName(vs.velocityRange);
    v.modPort = portString(vs.modPort);
    v.modSource = modSourceName(vs.modSource);
    for (size_t i = 0; i < d.instance.cv.size(); ++i)
    {
      const CvSlot& c = mState.cv.slots[i];
      d.instance.cv[i] = {portString(c.port), cvRangeName(c.range), c.slewMs};
    }
    d.portErrors = mPortErrors;
  }

  const bridge::BridgeStatus st = b.status();
  plugin::SnapshotData::Bridge& bd = d.bridge;
  bd.state = bridge::clientStateName(st.state);
  bd.device = st.deviceName;
  bd.error = st.error;
  bd.warning = st.warning;
  bd.sampleRate = st.sampleRate;
  bd.bufferFrames = st.bufferFrames;
  bd.generation = st.generation;
  bd.instances = st.instances;
  bd.clocks = st.clocks;
  bd.renderOrder = bridge::renderOrderName(st.renderOrder);
  bd.late = st.late;
  bd.lateAnchors = st.lateAnchors;
  bd.dropped = st.dropped;
  bd.overloads = st.overloads;
  bd.badCycles = st.badCycles;
  bd.pushFailures = st.pushFailures;
  bd.zombies = st.zombies;
  bd.cycles = st.cycles;
  bd.rejected = st.rejected;
  bd.refused = st.refused;
  bd.fenced = st.fenced;
  // Active: we want a clock entry and the renderer's entry carries the current claim's revision (0 = no entry).
  bd.clockActive = clockWanted && b.clockRevision(d.instanceId) == mClaimRevision;
  bd.evicted = st.evicted;
  bd.restartRequested = st.restartRequested;
  bd.rewinds = st.rewinds;
  bd.registryRevision = st.registryRevision;
  if (st.lastEviction)
    bd.lastEviction = plugin::SnapshotData::Eviction{portName(st.lastEviction->port), st.lastEviction->instanceId,
                                                     st.lastEviction->label, st.lastEviction->reason};

  const StudioConfig cfg = b.config();
  d.config.deviceName = cfg.deviceName;
  d.config.es5Enabled = cfg.es5Enabled;
  d.config.trimMs = cfg.trimMs;
  d.config.es8OutScale = cfg.es8OutScale;
  d.config.es8OutOffset = cfg.es8OutOffset;
  // d.producer stays zero until the render thread runs the Voice and CV producers (Task 15); d.test stays null
  // until the Calibrate page's test level exists (Task 16).
  d.calibrations = mCalibrations.names();

  for (const PortStatus& p : b.withRegistry([](PortRegistry& reg) { return reg.snapshot(); }))
  {
    plugin::SnapshotData::Port e;
    e.id = portName(p.id);
    if (p.owner)
      e.owner = plugin::SnapshotData::Owner{p.owner->instanceId, p.owner->label, p.owner->role, p.owner->signal};
    e.reserved = p.reserved;
    d.ports.push_back(std::move(e));
  }

  for (const auto& dev : b.devices())
    d.devices.push_back(dev.name);
  return d;
}

std::string RackBridge::SnapshotJson() { return plugin::snapshotJson(BuildSnapshot()); }

void RackBridge::OnMain(std::function<void()> fn)
{
  if ([NSThread isMainThread])
  {
    fn();
    return;
  }
  const std::shared_ptr<Lifeline> lifeline = mLifeline;
  dispatch_async(dispatch_get_main_queue(), ^{
    std::lock_guard<std::mutex> guard(lifeline->mutex);
    if (lifeline->alive)
      fn();
  });
}

void RackBridge::PushSnapshot()
{
  OnMain([this] {
    if (!mEditorOpen.load())   // no listener: nothing to serialise
      return;
    const std::string s = SnapshotJson();
    SendArbitraryMsgFromDelegate((int) kMsgTagSnapshot, (int) s.size(), s.data());
  });
}

std::string RackBridge::HostTrackName() const
{
#if defined(VST3_API)
  return std::string(mChannelName.Get());
#else
  return {};
#endif
}

std::string RackBridge::HandleCommand(const std::string& text)
{
  const json j = json::parse(text, nullptr, false);
  if (j.is_discarded())
    return "malformed command: not JSON";
  if (!j.is_object() || !j.contains("cmd") || !j["cmd"].is_string())
    return "malformed command: no \"cmd\" string";
  const std::string cmd = j["cmd"].get<std::string>();
  Bridge& b = Bridge::shared();
  if (cmd == "setLabel")
  {
    if (!j.contains("label") || !j["label"].is_string())
      return "setLabel: \"label\" must be a string";
    std::string label = truncateLabel(j["label"].get<std::string>());
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (label.empty())
    {
      // An empty label hands the label back to the track: the current track name, or "Clock" without one.
      mLabelFollowsTrack = true;
      label = truncateLabel(HostTrackName());
      if (label.empty())
        label = kDefaultLabel;
    }
    else
      mLabelFollowsTrack = false;
    mState.label = std::move(label);
    mPortsDirty.store(true);
  }
  else if (cmd == "setPort")
  {
    if (!j.contains("signal") || !j["signal"].is_string() || !j.contains("port"))
      return "setPort: needs \"signal\" (string) and \"port\" (string or null)";
    const std::string signal = j["signal"].get<std::string>();
    std::optional<PortId> port;
    if (j["port"].is_string())
    {
      port = parsePort(j["port"].get<std::string>());
      if (!port)
        return "setPort: unknown port \"" + j["port"].get<std::string>() + "\"";
    }
    else if (!j["port"].is_null())
      return "setPort: \"port\" must be a string or null";
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (signal == "clock")
      mState.clock.clockPort = port;
    else if (signal == "run")
      mState.clock.runPort = port;
    else if (signal == "reset")
      mState.clock.resetPort = port;
    else
      return "setPort: unknown signal \"" + signal + "\"";
    mPortsDirty.store(true);
  }
  else if (cmd == "setDevice" || cmd == "setTrimMs" || cmd == "setEs5")
  {
    StudioConfig c = b.config();
    if (cmd == "setDevice")
    {
      if (!j.contains("name") || !j["name"].is_string())
        return "setDevice: \"name\" must be a string";
      c.deviceName = j["name"].get<std::string>();
    }
    else if (cmd == "setTrimMs")
    {
      if (!j.contains("value") || !j["value"].is_number())
        return "setTrimMs: \"value\" must be a number";
      const double v = j["value"].get<double>();
      if (!std::isfinite(v))
        return "setTrimMs: \"value\" must be finite";
      c.trimMs = std::clamp(v, -StudioConfig::kMaxTrimMs, StudioConfig::kMaxTrimMs);
    }
    else
    {
      if (!j.contains("enabled") || !j["enabled"].is_boolean())
        return "setEs5: \"enabled\" must be a boolean";
      c.es5Enabled = j["enabled"].get<bool>();
    }
    b.setConfig(c);   // saves, stops, remaps, restarts: the new generation makes OnIdle re-check the claims
  }
  else if (cmd == "restart")
    b.restart();
  else
    return "unknown command \"" + cmd + "\"";
  return {};
}

bool RackBridge::OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData)
{
  if (msgTag == kMsgTagCommand)
  {
    // A refused command sets commandError for the snapshots that follow; the next valid command clears it.
    mCommandError = (pData && dataSize > 0) ? HandleCommand(std::string(static_cast<const char*>(pData), size_t(dataSize)))
                                            : std::string("malformed command: empty payload");
    PushSnapshot();
    return true;
  }
  if (msgTag == kMsgTagRequestSnapshot)
  {
    PushSnapshot();
    return true;
  }
  return CocoaEditorDelegate::OnMessage(msgTag, ctrlTag, dataSize, pData);
}

// ---------------------------------------------------------------------------------------------------------
// State

bool RackBridge::SerializeState(IByteChunk& chunk) const
{
  // Envelope: u8 version, i32 payload length, payload, then iPlug2's params.
  chunk.Put(&kStateVersion);
  std::string payload;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    payload = toJson(mState);
    // labelFollowsTrack rides in the same JSON object (the engine's InstanceState parser ignores unknown keys).
    json j = json::parse(payload, nullptr, false);
    if (j.is_object())
    {
      j["labelFollowsTrack"] = mLabelFollowsTrack;
      payload = j.dump(-1, ' ', false, json::error_handler_t::replace);
    }
  }
  const int32_t len = (int32_t) payload.size();
  chunk.Put(&len);
  chunk.PutBytes(payload.data(), len);
  return SerializeParams(chunk);
}

int RackBridge::ParamsInChunk(uint8_t version)
{
  switch (version)
  {
    case 1: return 2;   // M1: rate, pulse width
    case 2: return kNumParams;
    default: return -1;
  }
}

int RackBridge::UnserializeState(const IByteChunk& chunk, int startPos)
{
  // On malformed input return chunk.Size(), never -1: iPlug2's VST3 SetState seeks to the returned position
  // unchecked, and a negative seek reads out of bounds.
  // The whole payload (envelope and parameter trailer) is validated before anything is committed: a valid JSON
  // envelope followed by a truncated trailer changes neither the instance state, the parameters nor the ports
  // (UnserializeParams would set the parameters it can read and stop half way).
  const int fail = chunk.Size();
  uint8_t version = 0;
  int pos = chunk.Get(&version, startPos);
  if (pos < 0)
    return fail;
  int32_t len = 0;
  pos = chunk.Get(&len, pos);
  if (pos < 0 || len < 0 || len > chunk.Size() - pos)
    return fail;
  const int trailer = pos + len;   // a rejected or unknown payload is skipped so the parameter trailer still lines up
  // A known version carries the doubles it implies; an unknown one is read as M1 did: as many as there are now.
  const int known = ParamsInChunk(version);
  const int nTrailer = known >= 0 ? known : NParams();
  // On the VST3 the chunk handed in includes the wrapper's 4-byte bypass word, so a trailer cut short by up to 4
  // bytes plus the bypass word passes this size check and the last double is built from the tail plus the bypass
  // word; the loader cannot distinguish it (iPlug2 limit).
  if (int64_t(chunk.Size()) - int64_t(trailer) < int64_t(nTrailer) * int64_t(sizeof(double)))
  {
    DBGMSG("RackBridge: state trailer truncated, keeping the current state\n");
    return fail;
  }
  // Every trailer double must be finite: IParam::Set's clip lets NaN through and GetParam(...)->Int() on NaN is
  // undefined behaviour (the render thread reads these parameters).
  for (int i = 0; i < nTrailer; ++i)
  {
    double v = 0.0;
    std::memcpy(&v, chunk.GetData() + trailer + i * (int) sizeof(double), sizeof v);
    if (!std::isfinite(v))
    {
      DBGMSG("RackBridge: state parameter %d is not finite, keeping the current state\n", i);
      return fail;
    }
  }

  // Parse without committing.
  std::optional<InstanceState> loaded;
  bool follows = true;
  // Versions 1 and 2 both carry an InstanceState JSON: instanceStateFromJson accepts both and normalises the
  // version, so a v1 set keeps its ports and label and the next save writes v2.
  if (known >= 0)
  {
    const std::string payload((const char*) chunk.GetData() + pos, (size_t) len);
    std::string error;
    loaded = instanceStateFromJson(payload, error);
    if (loaded)
    {
      loaded->label = truncateLabel(std::move(loaded->label));
      if (loaded->label.empty())
        loaded->label = kDefaultLabel;
      // A state saved before labelFollowsTrack existed follows the track only while its label is the default.
      follows = loaded->label == kDefaultLabel;
      const json j = json::parse(payload, nullptr, false);
      if (j.is_object() && j.contains("labelFollowsTrack") && j["labelFollowsTrack"].is_boolean())
        follows = j["labelFollowsTrack"].get<bool>();
    }
    else
      DBGMSG("RackBridge: state payload rejected, keeping the current state: %s\n", error.c_str());
  }
  else
    DBGMSG("RackBridge: state version %d is unknown (this build writes %d), keeping the current state\n", (int) version,
           (int) kStateVersion);

  // Commit: the trailer holds the doubles the version implies (checked above), so UnserializeParams cannot stop half
  // way. A version-1 trailer has two: they are read from a copy padded with the defaults of the parameters added
  // since, which therefore reset, and the returned position is just past the chunk's own two.
  if (known >= 0 && known < NParams())
  {
    IByteChunk padded;
    padded.PutBytes(chunk.GetData() + trailer, known * (int) sizeof(double));
    for (int i = known; i < NParams(); ++i)
    {
      const double v = GetParam(i)->GetDefault();
      padded.Put(&v);
    }
    if (UnserializeParams(padded, 0) < 0)
      return fail;   // unreachable: the copy holds every parameter
    pos = trailer + known * (int) sizeof(double);
  }
  else
  {
    pos = UnserializeParams(chunk, trailer);
    if (pos < 0)
      return fail;   // unreachable after the length check; nothing of the instance state was committed
  }
  if (loaded)
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mState = std::move(*loaded);
    mLabelFollowsTrack = follows;
    mPortErrors.clear();
  }
  mPortsDirty.store(true);   // OnIdle claims the loaded ports and re-sends ClockPorts
  return pos;
}

// ---------------------------------------------------------------------------------------------------------
// Editor

void* RackBridge::OpenWindow(void* pParent)
{
  // Each instance owns its library: rescan here so a table another instance imported shows up (main thread, before
  // the first snapshot).
  mCalibrations.rescan();
  PLATFORM_VIEW* platformParent = (PLATFORM_VIEW*) pParent;
  auto* vc = [[RackBridgeViewController alloc] initWithEditorDelegateAndBundleID: this : GetBundleID()];
  mViewController = vc;
  // Open before the first vc.view access: that loads the view, and viewDidLoad sends kMsgTagRequestSnapshot, which
  // PushSnapshot would drop while mEditorOpen is false.
  mEditorOpen.store(true);
  vc.view.frame = MAKERECT(0.f, 0.f, (float) GetEditorWidth(), (float) GetEditorHeight());
  [platformParent addSubview:vc.view];

  OnUIOpen();

  return vc.view;
}

void RackBridge::CloseWindow()
{
  id controller = (id) mViewController;   // +1 from OpenWindow's alloc/init
  CocoaEditorDelegate::CloseWindow();      // forgets mViewController
  mEditorOpen.store(false);
  [controller release];
}

void RackBridge::OnParentWindowResize(int width, int height)
{
  auto* vc = (RackBridgeViewController*) mViewController;
  vc.view.frame = MAKERECT(0.f, 0.f, (float) width, (float) height);
}

// AUv3 only
bool RackBridge::OnHostRequestingSupportedViewConfiguration(int width, int height)
{
#ifdef OS_MAC
  // Logic/GB offer one option with 0w, 0h, and if we allow that, our AUv3 has "our" size as its 100% setting
  return ((width + height) == 0);
#else
  return true;
#endif
}

void RackBridge::OnUIOpen()
{
  Plugin::OnUIOpen();   // sends the parameter values (onParamChangeUI)
  PushSnapshot();
}
