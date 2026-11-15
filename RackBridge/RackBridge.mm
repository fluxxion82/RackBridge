// Threads
// -------
// main:   constructor, destructor, OnActivate, OnIdle (iPlug2's 20 ms timer), OnMessage (the Swift editor),
//         OpenWindow/CloseWindow, PushSnapshot. Every blocking bridge call lives here: Bridge::shared() (first
//         call in the constructor: file I/O, HAL enumeration), attach, requestHardware, detach, withRegistry,
//         setConfig, restart, serviceRestart (polled every OnIdle); status()/config()/devices() take the bridge's
//         mutex. Some block up to ~600 ms. Main also owns the lease bookkeeping (mLease, mClaimRevision), the
//         settings push (mSettingsSerial, mSettingsDirty, mLastSettings, mHaveLastSettings: the settings ring's
//         single producer), the filled tables (mTables, mTableErrors) and the calibration library (mCalibrations).
// render: ProcessMidiMsg (VST3; on the AU the host's MIDI thread calls it) and ProcessBlock. It touches the bridge
//         through lock-free calls alone: epoch(), cycleStamp() (a bounded seqlock read), renderRing(id).push,
//         countPushFailure, setSuspended, hostNanosNow(); plus iPlug2's parameter and transport reads. The
//         per-block logic is two pure units tested in bridge/: bridge::BlockProducer (cycle offset, Transport and
//         ClockConfig) and bridge::BlockAssembler (mAssembler: the settings ring's single consumer, the MIDI ring's
//         single consumer, the Voice and CV producers, the Silence after a lift). ProcessMidiMsg is the MIDI
//         ring's single producer and touches nothing else (mMidiRing, mMidiOverflow); RackBridge never calls
//         iPlug2's UI-side MIDI entry points, so the AU's render-thread replay of editor MIDI stays empty.
// state:  SerializeState / UnserializeState may run on a host state thread (AU); they take mStateMutex only and
//         leave the bridge work to OnIdle through mPortsDirty. mStateMutex guards mState, mLabelFollowsTrack,
//         mPortErrors and the test level (mTestOut, mTestVolts, mTestDirty); nothing reads or writes them without it.
// capture: the bridge's input-only IOProc (InputCapture, M3): writes the capture ring and the peaks, nothing here.
// worker: CalibrationWorker's serial queue: Calibrator::tick, and CalibrationSink::set, which asks main for each level
//         (OnMain -> PushCalibrationLevel) and waits for it, polling the cancel flag every millisecond; it never takes
//         the bridge mutex (the output latency is read on main into CalibrationLink) and never touches a ring. A level
//         it gives up on (its 2 s deadline) is expired first (CalibrationLevel): main never publishes it afterwards.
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
// After them the assembler (BlockAssembler) adds the Voice and CV roles' SetCv/SetGate, stamped with the revision of
// the settings they were built from, and the Silence owed after a lift or a refused voice command.
// Instance id 0 (a failed attach, or a destructor in progress) is inert everywhere: no ring, no flag, no claim.
// Control ring (main, ApplyPorts/PushLease/PushClockPorts): SetLease (the (signal, port) pairs this instance may
// drive, revision mClaimRevision + 1 per grant: a shrink before the registry frees ports, a grant over what we hold
// after), then ClockPorts with the Clock role's claimed ports, the current rate/pulse width and revision =
// mClaimRevision; OnIdle re-sends it until the renderer reports that revision for our clock entry
// (Bridge::clockRevision). The rings are not ordered against each other across IO cycles, so the render ring's
// ClockConfig is authoritative: the io core replaces a ClockPorts' rate and width with the latest ClockConfig it
// drained from our render ring, and a ClockPorts only bootstraps them before the first ClockConfig (io_core.h).
// Test level (main, PushTestLevel from OnIdle): the Calibrate page's armed output as a raw SetCv (kSetCvRaw: no
// per-output trim) on the control ring, revision = mClaimRevision, once the "test" claim is that output and the lease
// is current (LeaseCurrent); re-sent under every new grant. Disarming (testLevel null, setRole, a state load that
// changes the role, CloseWindow, a new generation) drops "test" from the wants: the pass's shrink zeroes the output, or on a new generation the
// reset renderer does (shrinkFor returns nullopt there and the renderer starts at 0 V).
// Calibration level (main, PushCalibrationLevel / FlushCalibrationLevel, M3 design §5): the calibrator's sweep level as a
// raw SetCv on the voice's own pitch port, revision = mClaimRevision, generation = the one the panel opened under. The
// mute is part of the grant: a change of the calibrating voice (CalibrationFence) is a new grant like a port change
// (ApplyPorts), so the renderer drops this instance's pending commands of the old revision and refuses later ones (M2's
// lease rule): no voice command built before the mute can follow a level. A level is published only once the lease in
// force reports that grant (LeaseCurrent) and the settings pushed under it carry the flag (CalibrationMuteInForce), and
// only while the run is still valid (ValidateCalibration: same generation, role and port, the invalidation epoch
// unmoved, active and not suspended); retried from OnIdle like the test level, and never once the sink that asked for
// it gave up (CalibrationLevel: one CAS decides between main's push and the sink's expiry). It carries
// kSetCvCalibration and two stamps: the slot's suspension count read before those checks (portMask), and the slot's
// calibration invalidation count (invalidationStamp). The io thread discards it for a suspended slot, one suspended
// since the stamp (a level queued before an export or a deactivation never lands behind it, lifted or not), or one
// whose levels an abort invalidated since (AbortCalibration's first step: Cancel never lets a queued level land after
// it). Every end of a panel or a run is AbortCalibration (drop the queued levels, stop the worker and the capture,
// clear the flag, which is a new grant again, give the hold back).
// Settings ring (main -> render, PushRoleSettings): RoleSettings with the claimed ports, the filled tables, the
// generation and mClaimRevision, pushed only on change and only once Bridge::leaseRevision reports the grant
// (LeaseCurrent), so a command built from them never meets an older or an intermediate lease.
// Route bank (M4, main, PushRoutes): the instance's routes and the outputs they reach, built from the settings last
// pushed (their ports, tables and calibrating voice: mLastSettings of the grant in force) and published through
// Bridge::publishRoutes (one SetRoutes on the control ring naming the slot's free bank buffer), only on change and only
// once that grant is reported and no pass or settings push is owed. The renderer adds a bank's routes to an output only
// while the bank's revision leases it. A state load's first bank carries resetState. The bank's fades (design §5) need
// nothing here: a suspended slot (bypass, export, deactivation, or a host that stopped calling us) holds its routes on
// the io thread, a calibrating voice's routes are held through the bank's flag, and the trim run holds its input (Bridge::holdInput).
//
// The Cocoa view controller: ARC is off for this file. OpenWindow's alloc/init returns the controller at +1 and
// CocoaEditorDelegate::CloseWindow only forgets the pointer, so CloseWindow here releases it. CloseWindow is
// idempotent (mEditorOpen). VST3 closes through removed(), the APP on WM_DESTROY; the AUv2 has no close call, so
// the root view's detach (kMsgTagEditorDetached, OnMessage) queues one there.

#include "RackBridge.h"
#include "IPlug_include_in_plug_src.h"

#import <AVFoundation/AVFoundation.h>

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

// Appends "<local time, ms> <json>\n" to ~/Library/Logs/RackBridge/snapshots.log (failures ignored). Any thread: it
// takes no lock and touches no plug-in state (the destructor calls it off main).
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

std::optional<std::string> portString(const PortRef& p)
{
  return p.empty() ? std::nullopt : std::optional<std::string>(p);
}

// An integer JSON number in [lo, hi] (lo >= 0); nullopt for anything else (a float such as 2.5, a bool, a string).
std::optional<int> intIn(const json& v, int lo, int hi)
{
  if (v.is_number_unsigned())
  {
    const uint64_t u = v.get<uint64_t>();
    return u >= uint64_t(lo) && u <= uint64_t(hi) ? std::optional<int>(int(u)) : std::nullopt;
  }
  if (v.is_number_integer())
  {
    const int64_t i = v.get<int64_t>();
    return i >= lo && i <= hi ? std::optional<int>(int(i)) : std::nullopt;
  }
  return std::nullopt;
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

// M4: a route as the snapshot shows it (the state's stable names, config.h).
plugin::SnapshotData::Route snapshotRoute(const Route& r)
{
  plugin::SnapshotData::Route o;
  o.id = r.id;
  o.source = isInputSource(r.source) ? routeInputName(r) : routeSourceName(r.source);   // M7: an input's port name
  o.dest = routeDestName(r.dest);
  o.index = r.index;
  o.mode = pitchModeName(r.mode);
  o.quantize = r.quantize;
  o.on = r.on;
  o.amount = double(r.amount);
  o.offset = double(r.offset);
  o.slewMs = double(r.slewMs);
  return o;
}

std::vector<plugin::SnapshotData::Route> snapshotRoutes(const std::vector<Route>& routes)
{
  std::vector<plugin::SnapshotData::Route> v;
  for (const Route& r : routes)
    v.push_back(snapshotRoute(r));
  return v;
}

// M5 (schema 5): a role's generators as the snapshot shows them (the state's keys and names, config.cpp modJson).
plugin::SnapshotData::Modulators snapshotModulators(const ModSettings& m)
{
  plugin::SnapshotData::Modulators o;
  for (size_t i = 0; i < o.lfo.size(); ++i)
  {
    const LfoSettings& l = m.lfo[i];
    o.lfo[i] = {lfoShapeName(l.shape),          lfoRateModeName(l.rateMode),        double(l.rateHz),
                divisionBaseName(l.division.base), divisionKindName(l.division.kind), double(l.phaseDeg),
                lfoPolarityName(l.polarity),    double(l.widthPct),                 l.resetOnTransport,
                l.resetOnNote};
  }
  for (size_t i = 0; i < o.env.size(); ++i)
  {
    const EnvSettings& e = m.env[i];
    o.env[i] = {envTriggerName(e.trigger),  double(e.attackMs), double(e.decayMs),
                double(e.releaseMs),        double(e.sustainPct), double(e.curve),
                int(e.input),               e.inputPort.str(),    double(e.thresholdV), divisionBaseName(e.division.base),
                divisionKindName(e.division.kind), e.resetOnTransport};
  }
  return o;
}

// A main-thread entry the destructor waits for (OnIdle, OnMessage, OpenWindow, CloseWindow, OnUIOpen): counted in
// `n` for its whole span, the count raised before the caller reads mRetired (both seq_cst; the destructor stores the
// flag, then waits for the count: mInFlight's pattern), so an entry either finishes before the destructor retires the
// calibration or sees the flag and touches nothing else.
struct MainEntry
{
  std::atomic<int>& n;
  explicit MainEntry(std::atomic<int>& a) : n(a) { n.fetch_add(1); }
  ~MainEntry() { n.fetch_sub(1, std::memory_order_release); }
  MainEntry(const MainEntry&) = delete;
  MainEntry& operator=(const MainEntry&) = delete;
};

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

  {
    std::lock_guard<std::mutex> lock(mStateMutex);   // no other thread yet; taken anyway: every mState access is under it
    mState.label = kDefaultLabel;
    mPortsEpoch = Bridge::shared().studioEpoch();   // M7: the studio the names resolve on (before the resolver: never older)
    mPorts = Bridge::shared().ports();
  }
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
  mNoDevice = envFlagSet("RACKBRIDGE_NO_DEVICE");   // the bridge reads the same variable: no hardware, no microphone
  mCalibrations.rescan();   // file I/O, main thread; a failed scan lists nothing (names() stays empty)
}

RackBridge::~RackBridge()
{
  // An editor still open (a host that disposes of the AU before it removes the view) must not keep a controller
  // that points at this plug-in: its view's detach (OnMessage) and its state's sends would reach a deleted object.
  // On main, CloseWindow releases it. Off main (AUv2 kComponentCloseSelect deletes on the caller's thread,
  // IPlugAU.cpp:204-208) AppKit objects are not ours to touch here, so the controller is handed to the main queue,
  // which drops its delegate (dropEditorDelegate: the view and the state send nothing after it) and releases it.
  // Done under the lifeline mutex, so a hop or a queued close (OnMessage) runs wholly before it or does nothing.
  // Left open: a detach AppKit delivers on main between this delete and that block still reaches the old pointer.
  const bool onMain = [NSThread isMainThread];
  // With logging on, one line saying which thread disposes of the plug-in and whether its editor was still open
  // (the M2 checklist's AU close item reads it). Before the hand-off below, which clears mEditorOpen.
  if (mLogSnapshots)
    appendSnapshotLog(std::string("dispose main=") + (onMain ? "1" : "0") + " editorOpen=" + (mEditorOpen.load() ? "1" : "0"));
  if (mEditorOpen.load() && onMain)
  {
    mDisposing = true;   // the close sends nothing: no pending slider edits into a plug-in being destroyed
    CloseWindow();   // on main this also ends a calibration panel (AbortCalibration)
  }
  // The calibration retires before any member is destroyed and before iPlug2's base destructor stops the timer
  // (IPlugAPIBase.cpp:48), in this order (M3 design §7):
  //  1. mRetired, then the wait for mIdleTicks (bounded, below): an OnIdle tick, an editor message (OnMessage:
  //     every command, snapshot request and detach) and an open or close (OpenWindow, its reopen's CloseWindow
  //     included, CloseWindow, OnUIOpen) count themselves before they read the flag (both seq_cst), so
  //     one in flight is counted and finishes first, and a later one finds the flag and touches nothing but the two
  //     atomics. VST3 and the APP destroy the plug-in on main, where the timer fires and the editor sends too, so
  //     nothing of either can be running and the wait returns at once; the AUv2's off-main disposal
  //     (kComponentCloseSelect on the host's thread, the editor possibly still open) is the case it serves;
  //  2. under the lifeline mutex (a hop in flight finishes first; later hops do nothing): AbortCalibration("", true)
  //     on whatever thread this is: the run's queued levels are invalidated (the id is still ours: the exchange
  //     below comes after), the session advances, the worker is stopped and joined (its sink returns once
  //     cancelled, its `done` only queues a hop), the capture this instance started stops (InputCapture's lifecycle
  //     mutex serialises it with another instance's start on main), the hold goes back, the calibrator, its source,
  //     sink and link are destroyed; then alive = false;
  //  3. the slot is retired (detach, below), the members go (mCalWorker's destructor finds its loop stopped), and
  //     ~IPlugAPIBase stops the timer; a tick before that stop returns at 1.
  // On main with the editor open, CloseWindow has already ended the panel and 2 finds it closed. Left open, like
  // the detach above: iPlug2's timer is private to IPlugAPIBase, its Stop() does not wait for a callout already
  // running on main, and OnTimer reads the base's queues before it calls OnIdle, so a tick the run loop starts after
  // this wait and is still inside when the host's thread frees the object is iPlug2's window (M3's share of it: the
  // two atomics).
  mRetired.store(true);
  {
    // Bounded: a tick or a command takes milliseconds (at worst a ports pass, or a bridge restart's silence wait of
    // 0.5 s); one that never returns must not hang the host's disposal, which goes on after 5 s and says so.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (mIdleTicks.load() != 0)
    {
      if (std::chrono::steady_clock::now() > deadline)
      {
        NSLog(@"RackBridge: an OnIdle tick or an editor message still runs 5 s into the disposal; disposing anyway");
        if (mLogSnapshots)
          appendSnapshotLog("fault idleTickWait");
        break;
      }
      std::this_thread::yield();
    }
  }
  {
    std::lock_guard<std::mutex> guard(mLifeline->mutex);   // waits for a hop in flight; later hops do nothing
    AbortCalibration("", true);
    EndTrim("", true);  // M4: the trim run's worker, source, input hold and process hold, as the calibration's
    ++mInputsSession;   // M4: a microphone answer still on its way does nothing
    mLifeline->alive = false;
    if (!onMain && mEditorOpen.load())
    {
      RackBridgeViewController* controller = (RackBridgeViewController*) mViewController;   // +1 from OpenWindow
      mViewController = nullptr;
      mEditorOpen.store(false);
      dispatch_async(dispatch_get_main_queue(), ^{
        [controller dropEditorDelegate];
        [controller release];
      });
    }
  }
  // seq_cst pairs with ProcessBlock's increment-then-load: a block that loaded the old id is counted in
  // mInFlight before this exchange is visible, so the wait below covers it; a later block reads 0.
  const uint32_t id = mInstanceId.exchange(0);
  if (id == 0)
    return;
  plugin::routes::sharedInputReaders().erase(id);   // M4: no longer a reader (the list's mutex: any thread)
  // No timeout: a block in flight finishes within microseconds, and a host never destroys a processor while it
  // renders. After this no command of ours can reach the slot, so detach() can retire it and free it for reuse.
  while (mInFlight.load() != 0)
    std::this_thread::yield();
  mTrimHold.forget(Bridge::shared(), id);   // M4: the detach below is its reference gone (a run still held ends first)
  Bridge::shared().detach(id);   // main thread (VST3 destroys the plug-in there); may block until the io thread acknowledges
  // M4 (Codex rounds 1 and 2): the release is the bridge's. The retirement's acknowledgement is the reference gone; the
  // bridge lifts the input and gives the measurement hold back after a round trip. Bounded: a stalled device leaves the
  // release pending with the bridge (another instance's OnIdle, a resumed device or a stop completes it); this never
  // releases anything itself. The round trip's fence counts every buffer at the device's maximum buffer size
  // (Bridge::roundTripFrames: about 4 x the maximum, 341 ms at 4096 frames and 48 kHz), so on a device whose maximum is
  // larger the wait expires before the fence settles: the release then stays the bridge's, stepped by every other
  // instance's OnIdle (ServiceTrimRelease -> Bridge::serviceInputRelease), or discarded by the stop detach() makes when
  // this was the last instance wanting the device.
  // Gated on the bridge's own record, not this instance's (Task 12 review): a release this instance's run left that
  // ServiceTrimRelease had already reported, or one another path left pending, is waited for the same way.
  if (Bridge::shared().inputReleasePending())
    Bridge::shared().waitInputRelease(std::chrono::milliseconds(500));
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
  in.hostNanos = bridge::hostNanosNow();   // one per block (M7: first, the frame lock places the block by it)
  const bool renderedOffline = GetRenderingOffline();
  // The producer (block_producer.h) owns the cycle offset and the ClockConfig record. A block whose IO cycle
  // identity differs from the previous block's starts a new cycle (offset 0); the same identity is a later block of
  // the same cycle (a loop split): the frames accumulated so far. Our IOProc publishes the identity once per cycle,
  // before or after Live's render call in that cycle, so it changes exactly once per cycle in either order. The
  // sizes (host maximum, the device's maximum buffer from the stamp) only bound the count. Generation-0 blocks push
  // nothing but track the cycle.
  const Bridge::Epoch ep = b.epoch();   // one load per block
  const Bridge::CycleStamp cs = b.cycleStamp();   // one read per block, right after the epoch load
  // M7 phase D (design §8.3): an engine on another device than Live's (foreign) places each block on Live's timeline
  // with the frame lock: S = R + offset, R the real-time frames this instance rendered, the offset confirmed from the
  // timing tap's published cycles. Until it is known (a start, a new Live timeline, a dropout, a stale tap), the
  // instance is suspended exactly as for an offline render (gates low, CVs hold, nothing queued; the producers forget
  // their notes; the lift resynchronises: Silence, CVs resent, ClockConfig resent, the clock re-anchored by the next
  // Transport). Leases and settings stay: the engine did not restart. Read after the epoch: a newer timeline belongs to
  // a newer generation, whose commands the io thread drops.
  // M7 Task 12a (timeline_hold.h): the lock and the gate's decision in one tested helper. A timeline hold owes no
  // lift time; its lift waits for the io thread's echo of the hold (read first: suspendAck), an offline render's still
  // owes offlineLiftFrames (M6 L14).
  const Bridge::Timeline tl = b.timeline();
  const uint32_t ackSeen = b.suspendAck(id);
  LiveCycle read;
  const bool readOk = tl.foreign && !renderedOffline && b.liveCycle(read);
  const bridge::TimelineBlock tb =
      bridge::timelineBlock(mFrameLock, mGate, tl.foreign, renderedOffline, in.resetPending, in.hostNanos, nFrames,
                            readOk ? &read : nullptr,
                            bridge::SuspensionGate::offlineLiftFrames(GetBlockSize(), GetSampleRate()), ackSeen);
  const FrameLock::Result& lock = tb.lock;   // review round 1: stamps use lock.cycle (the record the lock accepted), never a failed read's
  const bool timelineHeld = tb.held;
  // M7 Task 15a fixes 5: one coherent record of this block's timeline for main (the snapshot's timeline, the host line).
  mLossTally.note(mFrameLock);
  if (readOk)
    mTapOrder.note(in.hostNanos, &read);
  mTimelineRec = bridge::timelineRecordOf(mFrameLock, mLossTally, mTapOrder, readOk ? &read : nullptr, mTimelineRec, timelineHeld);
  mTimelineRecord.publish(mTimelineRec);
  in.offline = tb.offline;
  // The suspension gate (suspension_gate.h). An export must never touch the rack: every offline block re-asserts
  // the suspension (one seq_cst store), and the io thread holds a suspended slot's clock stopped. A suspension flag,
  // not a queued stop: a queued stop alone would not cancel running Transports still pending on the io thread.
  // The first real-time block of an activation, or after an offline block, lifts it here and then rechecks that the
  // instance is still active: a concurrent OnActivate(false) stores "inactive" before it suspends, and with both
  // flags seq_cst the deactivation always wins (the ordering argument is in suspension_gate.h). So the clock resumes
  // on the first real-time block after an activation, a bypass or an export (VST3: activation; AU:
  // kAudioUnitProperty_OfflineRender, no activation), before the producer builds this block's commands: a
  // re-activation while Live keeps playing (buffer size, sample rate) holds no Transport. A lifted block also has the
  // assembler push a Silence first (block_assembler.h): a gate pushed before the suspension and still pending is
  // dropped in ring order before this block's commands.
  // M3: an offline block ends a calibration run spanning it (the epoch: two lock-free atomic stores). Before the
  // gate suspends: every suspension IoCore::suspensions counts follows its bump, so main, which stamps a level with
  // that count before it checks the epoch, either sees this bump or stamps a count the io thread finds moved (Task 8).
  if (in.offline)
    InvalidateCalibration(renderedOffline ? plugin::cal::kRenderedOffline : plugin::cal::kTimelineLost);
  // M6 (Phase 0, L14): after an offline block the lift also waits for real-time blocks covering the process watchdog's
  // timeout: Live's freeze calls a frozen track's device a few times in real time after its render and then stops.
  // M7 Task 12a: the gate decided in timelineBlock above; its action is performed here, after the calibration's epoch bump
  // (a held block's suspension, then its hold sequence published for the io thread's echo).
  const bool lifted = bridge::performTimelineAction(b, id, mGate, tb);
  if (!renderedOffline)   // M7: a block held for Live's timeline is still real time (the watchdog counts it)
    mSawRealtime.store(true, std::memory_order_relaxed);
  // M4 fixes (R19): the count the process watchdog watches (OnIdle), and the log's host line.
  (renderedOffline ? mOfflineBlocks : mRealtimeBlocks).fetch_add(1, std::memory_order_relaxed);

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
  in.foreign = tl.foreign;   // M7: offsets from Live's sample, not the cycle identity (stamped below)

  // Phase D fixes E: the cut generation, read once before any producer runs: the resync decision and every command of
  // this block use this value (io_core.h IoCore::cuts: the io thread drops a command of an older one).
  const uint32_t cutGeneration = b.cutsOf(id);
  bridge::BlockOutput out = mProducer.process(in);
  for (int i = 0; i < out.count; ++i) out.commands[i].cutGeneration = uint16_t(cutGeneration);
  if (tl.foreign && lock.locked)   // M7: every timed command due at its Live sample's host time plus Δ
    for (int i = 0; i < out.count; ++i)
      stampAtHost(out.commands[i], lock.cycle, lock.liveSample, tl.deltaNanos);
  mLastCycleOffset.store(out.cycleOffset, std::memory_order_relaxed);
  // out.count is 0 offline or at generation 0 (the io thread would drop anything we push). No early return: the
  // role producers below run every block, so they forget their notes across an export or a stopped device.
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

  // The Voice and CV roles (block_assembler.h, tested in bridge/): the newest RoleSettings from mSettingsRing, this
  // block's MIDI from mMidiRing (bounded, sorted by offset), both producers, a Silence first when owed, the commands
  // on the render ring after the BlockProducer's. Octave, fine, bend range and the CV values are this block's
  // parameter reads (the state loader refuses a non-finite double, so Int() is defined).
  bridge::BlockAssembler::Input ain;
  ain.instanceId = id;
  ain.generation = ep.generation;
  ain.hostNanos = in.hostNanos;
  ain.cycleOffset = out.cycleOffset;
  ain.offline = in.offline;
  ain.resetPending = in.resetPending;
  ain.lifted = lifted;
  ain.held = tb.holding;                    // M7 Task 12b: a timeline hold: the voice producer follows the notes
  ain.resound = lifted && tb.endsHold;      // M7 Task 12b: its lift: the notes still held sound again
  // M7 Task 12b: a gap in this instance's blocks: the held notes are forgotten. MIDI dropped (a bypass, a full ring) starts
  // a new epoch: the assembler discards the events queued before it and forgets the notes once it applies it.
  ain.gap = mBlockGap.note(in.hostNanos, bridge::blockGapNanos(GetBlockSize(), GetSampleRate()));
  ain.midiEpoch = mMidiEpoch.load(std::memory_order_acquire);
  ain.cuts = cutGeneration;   // phase D fixes D, E: the block's one read: a cut owes a Silence and a restating resync
  if (tl.foreign && lock.locked)   // M7: the role producers' commands likewise (block_assembler.h)
  {
    ain.live = &lock.cycle;
    ain.liveSample = lock.liveSample;
    ain.deltaNanos = tl.deltaNanos;
  }
  ain.octave = GetParam(kParamOctave)->Int();
  ain.fineCents = GetParam(kParamFine)->Value();
  ain.bendRange = GetParam(kParamBendRange)->Value();
  for (int i = 0; i < CvSettings::kSlots; ++i)
    ain.cvValues[size_t(i)] = GetParam(int(kParamCv1) + i)->Value() / 100.0;
  const bridge::BlockAssembler::Result ar = mAssembler.process(ain, mSettingsRing, mMidiRing, ring);
  for (int i = 0; i < ar.failed; ++i)
    b.countPushFailure(id);
}

void RackBridge::ProcessMidiMsg(const IMidiMsg& msg)
{
  // The MIDI ring's single producer (RackBridge.h): VST3 render thread, AU the host's MIDI thread. No allocation,
  // no lock; a full ring is counted (the snapshot's producer.overflow).
  // While the host bypasses us the wrappers keep delivering MIDI but skip ProcessBlock: the AU's
  // kAudioUnitProperty_BypassEffect (IPlugAU::SetProperty calls SetBypassed; DoMIDIEvent still calls us, the render
  // callback passes through) and the VST3's kIsBypass parameter (ProcessParameterChanges calls SetBypassed before
  // ProcessMidiIn in the same process(); ProcessAudio then passes through. An instrument's controller declares no
  // bypass parameter, so Live never sends it; Live's device activator stops calling process() instead, and OnIdle's
  // process watchdog suspends us). Queued, those events would pile up in the ring and replay in the
  // first block after the bypass (gate blips, a 64-command block cut, voices stuck once the ring is full): drop them
  // here. The ring itself is never discarded on the lift: the lift block's own events play. GetBypassed() is the
  // plain flag iPlug2's own render paths read on the audio thread; an event queued just before the bypass and not
  // yet consumed still plays in the lift block, unless the bypass dropped an event (M7 Task 12b: a new epoch).
  // M7 Task 12b: a dropped event may be a note-off: the held notes are forgotten, and the events still queued from before
  // the drop are discarded (a new epoch): one of them could raise a note whose note-off is among the dropped.
  const auto dropped = [this] { mMidiEpoch.store(mMidiEpoch.load(std::memory_order_relaxed) + 1, std::memory_order_release); };
  if (GetBypassed())
  {
    dropped();
    return;
  }
  const bridge::MidiEvent e{msg.mOffset, msg.mStatus, msg.mData1, msg.mData2, mMidiEpoch.load(std::memory_order_relaxed)};
  if (!mMidiRing.push(e))
  {
    mMidiOverflow.fetch_add(1, std::memory_order_relaxed);
    dropped();
  }
}

void RackBridge::OnReset()
{
  mResets.fetch_add(1, std::memory_order_relaxed);   // M4 fixes (R19): the log's host line
  mResetPending.store(true, std::memory_order_release);
}

#if defined VST3_API
Steinberg::tresult PLUGIN_API RackBridge::setProcessing(Steinberg::TBool state)
{
  // M4 fixes (R19): diagnostics only. Whether Live calls this around its device activator or a freeze is what the
  // log's host line shows; the suspension does not depend on it (the process watchdog sees the calls stop).
  (state ? mProcessingOn : mProcessingOff).fetch_add(1, std::memory_order_relaxed);
  return Plugin::setProcessing(state);
}
#endif

void RackBridge::OnActivate(bool active)
{
  // The gate records the state; a deactivation suspends at once. An activation never lifts: Live's export is
  // setActive(false) -> setupProcessing(kOffline) -> setActive(true), so a lift here would run the clock on the
  // last transport until the first offline block. The first real-time block of the activation lifts on the render
  // thread (suspension_gate.h). Order matters: onActivate(false) stores "inactive" (seq_cst) before setSuspended
  // stores the suspension (seq_cst), so a lift racing this deactivation sees "inactive" and re-suspends, or its
  // store is overwritten by ours.
  // M3: a deactivation ends a calibration run spanning it, reactivated or not. First, before the gate records it: a
  // lift that reads "inactive" and suspends again, and the suspension below, both count after this bump (Task 8).
  (active ? mActivations : mDeactivations).fetch_add(1, std::memory_order_relaxed);   // M4 fixes (R19): the host line
  if (!active)
    InvalidateCalibration(plugin::cal::kSuspended);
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
  // iPlug2's timer calls this on main until ~IPlugAPIBase stops it (IPlugAPIBase.cpp:48), after our destructor and
  // our members; the AUv2 may destroy the plug-in on the host's thread meanwhile. The tick counts itself, then reads
  // the disposed flag (both seq_cst; the destructor stores the flag, then waits for the count: mInFlight's pattern),
  // so a tick either finishes before the destructor retires the calibration (the capture's peaks, the calibrator's
  // progress, a level's completion: none of it meets the off-main stop) or touches nothing but these two atomics.
  const MainEntry tick(mIdleTicks);
  if (mRetired.load())
    return;
  if (!mEditorOpen.load())
    ApplyEditorSize();   // fix H3: a size the AUv2 loaded on its state thread, for the next open
  const auto now = SteadyClock::now();
  const uint32_t id = mInstanceId.load();
  // M7 (design §6.2): a new studio epoch: the names resolve on the new table (the bridge re-took our claims by name);
  // the pass re-reads every want. Review fixes: first, for every instance, attached or not (Opus Task 6 #5: nothing
  // below resolves a name with the previous epoch's resolver), and the meters and clip counts cached from the old
  // epoch go, since they are indexed by its ordinals (Codex B2; the epoch's restart publishes fresh ones).
  if (const uint32_t epoch = Bridge::shared().studioEpoch(); epoch != mPortsEpoch)
  {
    std::shared_ptr<const StudioPortResolver> ports = Bridge::shared().ports();
    {
      std::lock_guard<std::mutex> lock(mStateMutex);
      mPortsEpoch = epoch;
      mPorts = std::move(ports);
    }
    mInputsSnap = bridge::InputsSnapshot{};
    mPortsDirty.store(true);
  }
  if (id != 0)
  {
    Bridge& b = Bridge::shared();
    // A sample-time rewind closed the epoch on the io thread and asked for a restart: do it here (main thread),
    // before reading the generation, so the new generation is handled below in this same tick.
    b.serviceRestart();
    // M4 fixes (R19): the process watchdog (process_watchdog.h). Live's device activator and a frozen track stop
    // calling process() without a deactivation, and the io thread would go on rendering our routes from the inputs.
    // Once the real-time block count has not moved for the timeout, suspend as OnActivate(false) does, in its order:
    // the calibration's epoch first (Task 8's stamp rule), then the suspension, then the gate's arm (suspend, then arm:
    // suspension_gate.h), so the next real-time block lifts and a block racing this never leaves us suspended. Once per
    // stall; before ValidateCalibration and ServiceTrim, so a run ends in this tick. observeAt reads the count, then
    // the clock, then the count again: the restart above may have taken half a second, and `now` (read before it)
    // must not stamp a count read after it; a count that moved during the clock read rebases instead of firing. The stall changes no transport state (process_watchdog.h's invariant): mGate stays active.
    SteadyClock::time_point watchedAt{};
    if (mWatchdog.observeAt(mRealtimeBlocks, [] { return SteadyClock::now(); },
                            bridge::ProcessWatchdog::timeout(GetBlockSize(), GetSampleRate()), watchedAt))
    {
      InvalidateCalibration(plugin::cal::kSuspended);
      mGate.suspendAfterStall([&] { b.setSuspended(id, true); });   // suspend, then arm
      if (mLogSnapshots)
        appendSnapshotLog(HostLine("stall", watchedAt));
    }
    // The device opens only for an instance that really renders in real time: auval, the smoke test and an
    // offline export never get here. With RACKBRIDGE_NO_DEVICE the bridge reports an error and opens nothing.
    if (!mHardwareRequested && mSawRealtime.load(std::memory_order_relaxed))
    {
      mHardwareRequested = true;
      b.requestHardware(id);
    }
    // M4 (design §4): the first route that reads an input turns the inputs on (the microphone first). Before the
    // generation is read, like serviceRestart: the restart it may cause is handled in this same tick.
    ServiceInputs();
    // A new generation (start, restart, config change, automatic rate restart) began with a fresh renderer: the
    // claims are checked again (a reservation may have evicted them) and ClockPorts is re-sent. ProcessBlock
    // resends ClockConfig on its own when it sees the new generation.
    const uint32_t gen = b.generation();
    if (gen != mSeenGeneration)
    {
      mSeenGeneration = gen;
      {
        // The rack restarted at 0 V: an armed test level is released, and the user re-arms it.
        std::lock_guard<std::mutex> lock(mStateMutex);
        mTestOut.clear();
        mTestDirty = false;
      }
      mPortsDirty.store(true);
      mLastSnapshotPush = {};
      // A new generation restarted the device (a restart, a device or rate change): the rack restarted at 0 V and
      // the grant is new. The run is over; nothing was written (design §8).
      InvalidateCalibration(plugin::cal::kDeviceRestarted);
      if (mCal.held)
        AbortCalibration(plugin::cal::kDeviceRestarted, false);
      if (mTrim.held)
        EndTrim(plugin::cal::kDeviceRestarted, false);   // M4: the trim run too (a restart for the inputs included)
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
      if (mCal.held && st.state != bridge::ClientState::Running)
        AbortCalibration(plugin::cal::kBridgeStopped, false);   // lost, stopped or in error between two generations
      if (mTrim.held && st.state != bridge::ClientState::Running)
        EndTrim(plugin::cal::kBridgeStopped, false);
      if (st.registryRevision != mAppliedRegistryRevision)
      {
        std::lock_guard<std::mutex> lock(mStateMutex);
        if (!mPortErrors.empty())
          mPortsDirty.store(true);
      }
      PollInputs();   // M4: meters, clip counts and lights, the readers list
    }
    // The host names the track through the VST3 channel context or the AU context name (HostTrackName): the
    // label follows every rename while mLabelFollowsTrack is set (until the user types a label).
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
    // The calibration run, before the ports pass (an end clears the mute, which that pass then grants): the
    // generation, the role and the voice's pitch port unchanged (a setRole, setPort, setVoice or a state load ends it),
    // the invalidation epoch unmoved (an export, a freeze, an AU bypass, a state load since the open, even one undone
    // since), the instance active and not suspended. The bridge's state is the status poll's above.
    ValidateCalibration(false);
    const bool portsPass = mPortsDirty.exchange(false);
    if (portsPass)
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
    // Settings retry (a pass just ran pushes them itself): the lease was not yet reported or the settings ring was
    // full (at generation 0 nothing is owed: the next generation's pass pushes them). PushRoleSettings pushes only
    // once the lease in force is current, and only a change.
    if (!portsPass && mSettingsDirty)
      PushRoleSettings();
    // M6: a removed route leaves the bank once the io thread rendered its fade (Codex gate 2 #2: counted by the io core,
    // not in time from the push); a refused Trigger push is retried.
    if (mFading.expire([&b, id](uint32_t seq) { return b.routeFadeSettled(id, seq); }))
      mRoutesDirty = true;
    if (mTriggerDirty)
      PushTrigger();
    // M4: the route bank owed (a route edit, new settings, a recall; a pass publishes its own), once the settings are.
    if (!portsPass && mRoutesDirty)
      PushRoutes();
    // The armed test level, once the lease covers it (it returns at once while nothing is owed).
    PushTestLevel();
    // M4 (Codex round 1 #10): the mute once the io thread acknowledged the voice's routes faded out (TakeCalibration
    // held its output): the mute's grant then fences a bank that adds nothing, and the first level follows the mute.
    if (mCal.held && mCal.muteOwed && Bridge::shared().holdSettled(mCal.routeHold))
    {
      mCal.muteOwed = false;
      mCal.muted = true;
      mPortsDirty.store(true);
    }
    // The level the calibration worker is waiting for, once the lease and the mute allow it.
    FlushCalibrationLevel();
    // M4: the trim run: its checks, its start once the reference is claimed, its owed level.
    ServiceTrim();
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
    // M4 fixes (R19): the host's calls, the watchdog, the bank. A fresh time, not `now` (read before serviceRestart,
    // which may have taken half a second): the watchdog stamped its last move with a later clock (observeAt).
    appendSnapshotLog(HostLine("host", SteadyClock::now()));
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

// M4 fixes (R19): one line for the snapshots log ("host" once a second, "stall" when the watchdog suspends): what the
// host called (real-time and offline blocks, activations, resets, VST3 setProcessing on/off), the watchdog's view, the
// slot's suspension and the route bank against the grant (bank generation/revision, the claim revision, the lease the io
// thread reports, a bank still owed), for "the route stayed silent until its On box was toggled". Main thread.
std::string RackBridge::HostLine(const char* tag, SteadyClock::time_point now)
{
  const uint32_t id = mInstanceId.load();
  Bridge& b = Bridge::shared();
  std::string label;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    label = mState.label;
  }
  const long long idleMs =
      (long long) std::chrono::duration_cast<std::chrono::milliseconds>(mWatchdog.idleFor(now)).count();
  char line[640];
  std::snprintf(line, sizeof line,
                "%s id=%u label=\"%s\" rt=%llu off=%llu act=%u deact=%u reset=%u proc=%u/%u idleMs=%lld stalled=%d "
                "stalls=%u active=%d suspended=%d bank=%u/%u claim=%u lease=%u routesDirty=%d",
                tag, id, label.c_str(), (unsigned long long) mRealtimeBlocks.load(std::memory_order_relaxed),
                (unsigned long long) mOfflineBlocks.load(std::memory_order_relaxed),
                mActivations.load(std::memory_order_relaxed), mDeactivations.load(std::memory_order_relaxed),
                mResets.load(std::memory_order_relaxed), mProcessingOn.load(std::memory_order_relaxed),
                mProcessingOff.load(std::memory_order_relaxed), idleMs, mWatchdog.stalled() ? 1 : 0, mWatchdog.stalls(),
                mGate.active() ? 1 : 0, b.suspended(id) ? 1 : 0,
                mHavePublishedBank ? mPublishedBank.generation : 0u, mHavePublishedBank ? mPublishedBank.revision : 0u,
                mClaimRevision, b.leaseRevision(id), mRoutesDirty ? 1 : 0);
  std::string out = line;
  // M7 Task 12a: Live's timeline as this instance sees it (a foreign engine only; zeros otherwise): FrameLock's cumulative
  // locks and losses, the last loss's reason and the losses per reason (no record, new timeline, rewind, stale, dropout,
  // mismatch), whether this block is held, the tap's side of Live's IOProc (blocks that read their own cycle's record /
  // an older one), the newest record's break count and generation (a loss is corroborated as a genuine break by one of
  // them moving) and its timestamp-gap count (logged, never a corroboration). For the real-Live smoke after Task 12a; the snapshot gains them in Task 15a.
  // Task 15a (v9.12, Decision 61): cuts, the instance's cut generation (IoCore::cuts: one per cut of this instance).
  // Task 15c (S12-B): the engine's cut record after it (bridge-wide, one coherent publication): eligible cuts (destination
  // breaks), failing cuts, the undecided gauges (cuts/discards) and the eligible events.
  {
    (void) mTimelineRecord.read(mTimelineSeen);   // false: a publication in flight throughout; the last record read stands
    const bridge::TimelineRecord& tr = mTimelineSeen;
    const bridge::BridgeStatus bst = b.status();
    const bridge::CutRecord& cr = bst.cutRecord;
    char tl[512];
    std::snprintf(tl, sizeof tl, " tlLocks=%u tlLosses=%u tlLast=\"%s\" tlBy=%u,%u,%u,%u,%u,%u tlHeld=%d tapBefore=%u tapAfter=%u"
                  " tapBreaks=%u tapGen=%u tapGaps=%u cuts=%u cutsElig=%u cutsFail=%u undecided=%u/%u events=%u untracked=%u",
                  tr.locks, tr.losses, frameLockUnlockName(FrameLock::Unlock(tr.lastLoss)), tr.lossesBy[1], tr.lossesBy[2],
                  tr.lossesBy[3], tr.lossesBy[4], tr.lossesBy[5], tr.lossesBy[6], tr.held ? 1 : 0, tr.tapBefore, tr.tapAfter,
                  tr.liveBreaks, tr.liveGeneration, tr.liveGaps, b.cutsOf(id), cr.eligibleCuts, cr.failingCuts,
                  cr.undecidedCuts, cr.undecidedDiscards, cr.events, cr.untrackedCuts);
    out += tl;
    // Task 15c (GD-3): in the line where the engine's generation changes, the newest restart attempt that explains it
    // ("<attempt>:<cause>:<device>:<detail>": the newest attempt whose toGeneration is the new generation; "none" when
    // no attempt reached it, e.g. a device-loss stop: never an unrelated older one).
    if (mHostGenerationSeen && bst.generation != mHostGeneration) {
      std::string why = "none";
      for (auto it = bst.restarts.rbegin(); it != bst.restarts.rend(); ++it) {
        if (it->toGeneration == bst.generation) {
          why = std::to_string(it->attempt) + ":" + it->cause + ":" + it->device + ":" + it->detail;
          break;
        }
        if (it->result == "started") break;   // an attempt before the latest successful start explains nothing later
      }
      out += " gen=" + std::to_string(bst.generation) + " restart=\"" + why + "\"";
    }
    mHostGeneration = bst.generation;
    mHostGenerationSeen = true;
  }
  // M7 Task 12d: for the smoke (Step 12s), a Clock instance's clock by cause: its starts, jumps (with the newest phase
  // step in beats), stops from a stop Transport and stops from the liveness window. The io thread publishes them one cycle
  // behind as one coherent snapshot (a read that keeps meeting a publication keeps the last one); zeros without a clock.
  {
    ClockTally ct;
    if (b.clockTally(id, ct)) mHostClockTally = ct;
    char rs[160];
    std::snprintf(rs, sizeof rs, " clkStarts=%u clkJumps=%u clkJumpBeats=%.3f clkStops=%u clkTimeouts=%u", mHostClockTally.starts,
                  mHostClockTally.jumps, mHostClockTally.lastJumpBeats, mHostClockTally.stops, mHostClockTally.timeouts);
    out += rs;
  }
  // C18 diagnostics: an instance Live never disposes of (set reload, New Live Set). The editor flag and whether its
  // view is still in a window (a VST3 host closes the view through removed(), which clears the flag), and on the
  // VST3 the component's reference count: Live's own references plus one per IPlugView not yet released.
  out += std::string(" editor=") + (mEditorOpen.load() ? "1" : "0");
  if (mEditorOpen.load())
    out += std::string(" inWindow=") + ([[(RackBridgeViewController*) mViewController view] window] != nil ? "1" : "0");
#if defined VST3_API
  out += " refs=" + std::to_string(getRefCount());
#endif
  return out;
}

// The order on the control ring, for one pass: a SetLease that shrinks the lease to the (signal, port) pairs we keep
// (before the registry frees the others, so the renderer has zeroed what we set there and fenced our stragglers
// before anyone can claim them), the registry work, a SetLease over everything we hold now when the (signal, port)
// set or the generation changed (a signal moving to a port we already held is a new grant too), the ClockPorts,
// then the settings, which PushRoleSettings holds until the renderer reports the grant. A failed SetLease or
// ClockPorts push returns false and OnIdle retries the whole pass (a failed settings push is retried on its own:
// mSettingsDirty); the lease bookkeeping (mLease) advances only on a successful push, so a retry is idempotent, and
// LeaseCurrent() stays false until a pass completes for the wants in hand (a shrink refused on
// the way to new wants records nothing, so a test level requested for a new output can never go to the port still
// claimed for the old one: tests/lease_book_test.cpp).
bool RackBridge::ApplyPorts()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return true;
  Bridge& b = Bridge::shared();
  const uint32_t gen = b.generation();
  std::vector<Held> want;
  std::vector<std::pair<std::string, std::string>> errors;   // published under mStateMutex once the pass is through the registry
  std::string label, role;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    plugin::Wants w = WantedPorts();   // pure (wants.h): the role's (signal, port) pairs in signal order; duplicates and ES-5 levels already refused
    want = std::move(w.ports);         // recorded as is in mLease: the publishers compare the WantedPorts().ports they capture against it
    errors = std::move(w.errors);
    label = mState.label;
    role = roleName(mState.role);
  }
  // 1. Shrink the lease to what we hold and still want (by signal and port), before the registry frees the rest. A
  //    refused push returns with nothing recorded: the wants in hand differ from the ones mLease applied, so
  //    LeaseCurrent() is false until the retry completes a pass.
  if (const auto keep = mLease.shrinkFor(want, gen))
    if (!PushLease(*keep, gen))
      return false;   // mPortErrors keeps the previous pass's list until a pass gets through the registry
  // 2. The registry: release what we hold and no longer want, claim what we want (a re-claim of an unchanged port
  //    changes nothing, so a pass that changes nothing leaves the registry revision alone and two waiting instances
  //    cannot wake each other for ever). Outside mStateMutex (M1 held it across the registry): the AU's state thread
  //    may take the mutex and clear mPortErrors meanwhile, so nothing here touches the member; the errors are
  //    collected locally and published under the mutex below. A failed port stays in the instance state: it is not
  //    claimed, its error is shown, and the next pass tries it again.
  std::vector<Held> claimed;
  b.withRegistry([&](PortRegistry& reg) {
    for (int k = 0; k < reg.size(); ++k)   // M7: the registry's ports, in ordinal order
    {
      const PortId p(k);
      const auto o = reg.owner(p);
      if (!o || o->instanceId != id)
        continue;
      const bool wanted = std::any_of(want.begin(), want.end(), [&](const Held& h) { return h.second == p; });
      if (!wanted)
        reg.release(p, id);
    }
    for (const auto& [signal, p] : want)
    {
      // M4: the trim run's reference claims as "calibrate" too (wants.h: signal "reference", role "calibrate").
      const bool calibrate = signal == "test" || signal == "reference";
      const ClaimResult r = reg.claim(p, Claim{id, label, calibrate ? std::string("calibrate") : role, signal});
      if (r == ClaimResult::Ok)
      {
        claimed.push_back({signal, p});
        continue;
      }
      std::string reason = claimError(r);
      if (r == ClaimResult::Taken)
        if (const auto o = reg.owner(p))
          reason = "taken by " + o->label + " (" + o->signal + ")";
      if (r == ClaimResult::Reserved)
        reason = reg.reservedReason(p).value_or("reserved");
      errors.emplace_back(signal, reason);
    }
    mAppliedRegistryRevision = reg.revision();   // under the bridge mutex: includes our own changes above
  });
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mPortErrors = std::move(errors);   // the wants' refusals and the registry's, once per pass (PushRoleSettings adds the table errors)
  }
  const std::vector<Held> heldBefore = mLease.claimed();
  mLease.applied(want, std::move(claimed));
  // The invalidation epoch (M3 design §13): a pass that changes the role or the instance's voice ports (the pitch and
  // gate pairs, velocity, mod) ends a calibration run spanning it, even one that a later change restores before the
  // run is looked at again. The Output-trim Test claim (signal "test", same Calibrate page) is not one of them:
  // arming or releasing Test during a run must not abort it (the new grant's revision fences the old commands, and
  // FlushCalibrationLevel reads mClaimRevision fresh).
  if (role != mAppliedRole || plugin::LeaseBook::voicePortsDiffer(mLease.claimed(), heldBefore))
  {
    // The text names what changed: portLost only when the calibrated voice's own pitch claim did (its eviction, a
    // refused re-claim); another voice's claim, the velocity's or the mod's is voicesChanged.
    const std::string pitchSignal = "pitch" + std::to_string(CalibrationFence());
    InvalidateCalibration(role != mAppliedRole ? plugin::cal::kRoleChanged
                          : plugin::LeaseBook::claimOf(mLease.claimed(), pitchSignal) !=
                                plugin::LeaseBook::claimOf(heldBefore, pitchSignal)
                              ? plugin::cal::kPortLost
                              : plugin::cal::kVoicesChanged);
  }
  mAppliedRole = role;
  // 3. The lease over what we hold now: a new grant when the pairs or the generation changed.
  //    The calibrating voice is part of the grant (CalibrationFence): muting or unmuting it is a new grant even with
  //    the same ports, so every command built before the change carries an older revision and is fenced.
  if (mLease.grantDue(gen, CalibrationFence()))
    if (!PushLease(mLease.claimed(), gen))
      return false;
  const bool clockOk = PushClockPorts();   // Clock role: its claimed clock/run/reset, stamped mClaimRevision; other roles: flags 0 (frees an entry)
  // Pushed once the renderer reports the lease. Its result does not fail the pass: a full settings ring (counted in
  // mSettingsPushFailures) leaves mSettingsDirty set and OnIdle's settings retry pushes them, where a failed pass
  // would re-run every tick and re-send ClockPorts (for the Clock role, lowering the entry's gates each time).
  PushRoleSettings();
  // M4: the bank under the new grant and settings (an empty one for Clock: a role change drops the old role's routes).
  // A refused publication leaves mRoutesDirty for OnIdle; it does not fail the pass either.
  mRoutesDirty = true;
  PushRoutes();
  return clockOk;
}

bool RackBridge::PushLease(const std::vector<Held>& covered, uint32_t gen)
{
  const uint32_t id = mInstanceId.load();
  Bridge& b = Bridge::shared();
  // Phase D fixes E: the grant's gate identity first, same revision (command.h SetGatePorts): every discard cleanup
  // lowers those ports. Its push failing leaves nothing changed (the pass retries), so a grant never lands without it.
  Command g{};
  g.type = CommandType::SetGatePorts;
  g.instanceId = id;
  g.generation = gen;
  g.ports = plugin::LeaseBook::gateMaskOf(covered);
  g.revision = mClaimRevision + 1;
  if (!b.controlRing(id).push(g))
  {
    b.countPushFailure(id);
    return false;
  }
  Command c{};
  c.type = CommandType::SetLease;
  c.instanceId = id;
  c.generation = gen;
  c.ports = plugin::LeaseBook::maskOf(covered);
  c.revision = mClaimRevision + 1;
  if (!b.controlRing(id).push(c))
  {
    b.countPushFailure(id);
    return false;
  }
  ++mClaimRevision;
  mLease.granted(covered, gen, mClaimRevision, CalibrationFence());
  mSettingsDirty = true;   // the settings carry the new revision: PushRoleSettings pushes them once the grant is reported
  {
    // An armed test level is pushed again under the new grant (its SetCv carries the revision). PushLease runs
    // outside mStateMutex (ApplyPorts), so the test fields take it here.
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (!mTestOut.empty())
      mTestDirty = true;
  }
  return true;
}

bool RackBridge::LeaseCurrent(const std::vector<Held>& wanted)
{
  // The lease in force covers exactly what we hold, the pass that produced it applied `wanted`, and the renderer
  // reports the grant (lease_book.h). `wanted` is WantedPorts().ports as the caller captured it, under mStateMutex,
  // in the same scope that read the settings or the test level it is about to publish: the AU's state thread may
  // replace mState between that scope and this call (twice, even, restoring the old state), and a re-read here
  // would validate one state's wants for another state's settings (CV 1's range from the loaded state on the port
  // the completed pass claimed). Until an ApplyPorts pass completes for these wants, neither the settings nor the
  // test level (Task 16) is published: not against an intermediate grant (the shrink acknowledged, the final grant
  // refused), and not for wants a refused shrink never applied (a test level re-armed on another output while the
  // old port is still claimed). Called outside mStateMutex; reads nothing under it.
  Bridge& b = Bridge::shared();
  return mLease.current(wanted, b.generation(), b.leaseRevision(mInstanceId.load()), CalibrationFence());
}

std::optional<PortId> RackBridge::Claimed(const std::string& signal) const
{
  for (const Held& h : mLease.claimed())
    if (h.first == signal)
      return h.second;
  return std::nullopt;
}

bool RackBridge::PushRoleSettings()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return true;   // a failed attach is inert
  Bridge& b = Bridge::shared();
  // One mStateMutex scope for both the settings and the wants they are validated with: the AU's state thread may
  // replace mState between two scopes (and restore it), so settings built from one state must never be checked
  // against another state's wants. The ports are the ones this instance HOLDS (Claimed(), main-only like mLease):
  // a failed claim is "no port".
  bridge::RoleSettings built{};
  std::vector<Held> wanted;
  std::array<std::string, VoiceSettings::kMaxVoices> tableNames{};   // the active voices' tables ("" = Linear)
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    wanted = WantedPorts().ports;
    built.generation = b.generation();
    built.revision = mClaimRevision;
    built.role = mState.role;
    const VoiceSettings& vs = mState.voice;
    built.voices = vs.voices;
    built.mode = vs.mode;
    built.legato = vs.legato;
    for (int v = 0; v < VoiceSettings::kMaxVoices; ++v)
    {
      bridge::RoleSettings::Voice& bv = built.voice[size_t(v)];
      bv.pitchPort = Claimed("pitch" + std::to_string(v + 1));
      bv.gatePort = Claimed("gate" + std::to_string(v + 1));
      bv.auxPort = Claimed("aux" + std::to_string(v + 1));   // M5: only the route bank reads it (buildBank)
      // The calibration panel's voice (mCal: main-only, like this function): the VoiceProducer emits nothing for it
      // while the calibrator drives its pitch port, and resyncs it when the flag clears (M3 design §4.3).
      bv.calibrating = mCal.muted && mCal.voice == v + 1;
      if (mState.role == Role::Voice && v < vs.voices)
        tableNames[size_t(v)] = vs.slots[size_t(v)].table;
    }
    built.velocityPort = Claimed("velocity");
    built.velocityRange = vs.velocityRange;
    built.modPort = Claimed("mod");
    built.modSource = vs.modSource;
    for (int i = 0; i < CvSettings::kSlots; ++i)
    {
      const CvSlot& cs = mState.cv.slots[size_t(i)];
      bridge::RoleSettings::Cv& bc = built.cv[size_t(i)];
      bc.port = Claimed("cv" + std::to_string(i + 1));
      bc.range = cs.range;
      bc.slewMs = cs.slewMs;
    }
  }
  // The tables, by the names captured above: mTables holds the filled ones (main-only); a miss loads the file
  // (outside mStateMutex: file I/O must not hold up the AU's state thread). A load failure shows on the voice's row
  // ("table<n>") and the voice plays Linear; mTableErrors remembers it by name, so a missing or unparsable table is
  // read and parsed once, not on every pass while its error shows (cleared with mTables).
  std::vector<std::pair<std::string, std::string>> tableErrors;
  for (int v = 0; v < VoiceSettings::kMaxVoices; ++v)
  {
    const std::string& name = tableNames[size_t(v)];
    if (name.empty())
      continue;
    auto it = mTables.find(name);
    if (it == mTables.end())
    {
      const auto failed = mTableErrors.find(name);
      if (failed != mTableErrors.end())
      {
        tableErrors.emplace_back("table" + std::to_string(v + 1), failed->second);
        continue;
      }
      std::string err;
      if (const auto t = mCalibrations.load(name, err))
        it = mTables.emplace(name, t->filled().cv).first;
      else
      {
        tableErrors.emplace_back("table" + std::to_string(v + 1), err);
        mTableErrors.emplace(name, std::move(err));
        continue;
      }
    }
    built.voice[size_t(v)].useTable = true;
    built.voice[size_t(v)].table = it->second;
  }
  {
    // A second mStateMutex scope: a state load between the capture above and this write can show the old state's
    // table errors for one tick (the load sets mPortsDirty; the next pass rebuilds the list from the new state).
    std::lock_guard<std::mutex> lock(mStateMutex);
    // The previous table entries go first, so a retry never duplicates them.
    mPortErrors.erase(std::remove_if(mPortErrors.begin(), mPortErrors.end(),
                                     [](const auto& e) { return e.first.rfind("table", 0) == 0; }),
                      mPortErrors.end());
    mPortErrors.insert(mPortErrors.end(), tableErrors.begin(), tableErrors.end());
  }
  if (built.generation == 0)
  {
    // Nothing to say while the device is stopped, and nothing owed: the generation change sets mPortsDirty, that
    // pass grants a new lease (PushLease sets mSettingsDirty) and pushes the settings itself. Owing them here would
    // re-run this (and its table loads) on every OnIdle tick of a stopped device.
    mSettingsDirty = false;
    return true;
  }
  if (!LeaseCurrent(wanted))
  {
    // The lease in force does not yet cover exactly what we hold, the pass that produced it applied other wants
    // than this snapshot's, or the renderer has not reported it: the next OnIdle, within a cycle, retries. A
    // command built from these settings must never meet a previous or an intermediate grant.
    mSettingsDirty = true;
    return true;
  }
  if (mHaveLastSettings && bridge::sameSettings(built, mLastSettings))
  {
    // Pushed only on change: a label edit, a claim retry or a snapshot-driven pass never resyncs the producers,
    // which would gate every voice off. sameSettings compares generation and revision too: a restart or a new
    // grant always pushes.
    mSettingsDirty = false;
    return true;
  }
  built.serial = mSettingsSerial + 1;
  if (!mSettingsRing.push(built))
  {
    mSettingsPushFailures.fetch_add(1, std::memory_order_relaxed);
    mSettingsDirty = true;
    return false;
  }
  ++mSettingsSerial;
  mLastSettings = built;
  mHaveLastSettings = true;
  mSettingsDirty = false;
  mRoutesDirty = true;   // M4: the bank follows the settings (ports, tables, the calibrating voice)
  return true;
}

bool RackBridge::PushRoutes()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return true;   // a failed attach is inert
  Bridge& b = Bridge::shared();
  // One mStateMutex scope for the routes and the wants they are validated with (PushRoleSettings' rule).
  // The load count with them (route_commands.h captureRoutes): a load after this scope is never served by this bank.
  std::vector<Held> wanted;
  std::array<PortRef, kMixerOutputs> slots{};   // the Mixer's output names, read with the routes
  const plugin::routes::RouteCapture captured =
      plugin::routes::captureRoutes(mStateMutex, mRoutesRecalls, [&](plugin::routes::RouteCapture& c) {
        wanted = WantedPorts().ports;
        slots = mState.mixer.outputPorts;
        c.routes = roleRoutes(mState);
        c.mod = roleMod(mState);   // M5: the generators ride in the bank (setModulator republishes through sameBank)
      });
  const uint32_t gen = b.generation();
  if (gen == 0)
  {
    mRoutesDirty = false;   // the generation's pass publishes (as PushRoleSettings at generation 0)
    return true;
  }
  // The settings the render thread holds are this grant's, and nothing is owed before them: a pass (mPortsDirty: an
  // edit or a state load sets it under mStateMutex before its state is visible, so routes captured from it above
  // always see it here; only main's pass clears it), a settings push, the grant's report.
  if (mPortsDirty.load() || mSettingsDirty || !mHaveLastSettings || mLastSettings.generation != gen ||
      mLastSettings.revision != mClaimRevision || !LeaseCurrent(wanted))
  {
    mRoutesDirty = true;
    return true;
  }
  // M7: per slot, the port ordinal this instance holds as "mix<slot>"; a slot whose name does not resolve is
  // unresolved (its routes inactive, not dropped: buildBank, review fix Opus Tasks 4-5 #4).
  std::array<int16_t, kMixerOutputs> mixerClaims{};
  const StudioPortResolver& resolver = Ports();
  for (int i = 0; i < MixerSettings::kOutputs; ++i)
  {
    const std::optional<PortId> p = Claimed(plugin::mixerSignal(i + 1));
    const bool unresolved = !p && !slots[size_t(i)].empty() && !resolver.output(slots[size_t(i)]);
    mixerClaims[size_t(i)] = p ? int16_t(portOrdinal(*p)) : unresolved ? plugin::routes::kUnresolvedMixerSlot : int16_t(-1);
  }
  const bool recall = mRecalls.owed(captured);
  if (recall)
    mFading.clear();   // M6: a state load: nothing of the old routes fades on
  int dropped = 0;
  // M6: the fading routes keep their place; a route the last bank did not carry waits for room (Codex plan round 1 #7).
  const std::vector<Route> carried = mHavePublishedBank ? plugin::routes::bankRoutes(mPublishedBank) : std::vector<Route>{};
  const RouteBank bank = plugin::routes::buildBank(mLastSettings, mFading.withFading(captured.routes, mLastSettings.role, carried),
                                                   captured.mod, mixerClaims, recall, Ports(), dropped);
  mBankDropped = dropped;   // the bank built, whether or not it is published below (Busy, the same bank)
  // M6 (Codex gate 2 #1): the same bank as published: the routes retired since wait on it (bankOwed).
  if (!plugin::routes::bankOwed(mFading, bank, mHavePublishedBank ? &mPublishedBank : nullptr, mPublishedSeq, recall))
  {
    mRoutesDirty = false;
    return true;
  }
  uint32_t seq = 0;
  switch (b.publishRoutes(id, bank, &seq))
  {
    case bridge::RoutePublish::Pushed:
      mPublishedBank = bank;
      mPublishedSeq = seq;
      mHavePublishedBank = true;
      mFading.published(seq);   // M6: the fading routes wait on their first bank's fade (Bridge::routeFadeSettled)
      mRecalls.pushed(captured);   // exactly the load these routes came from; a later one is served by the next bank
      if (recall && mTrigger.held != 0)
        mTriggerDirty = true;   // M6: the bank let the buttons go; one pressed under the loaded state is pushed again
      mRoutesDirty = false;
      return true;
    case bridge::RoutePublish::Busy:   // the previous bank not acknowledged yet: routine, within a cycle
      mRoutesDirty = true;
      return false;
    case bridge::RoutePublish::Full:   // the control ring full: counted like every refused push
      b.countPushFailure(id);
      mRoutesDirty = true;
      return false;
    case bridge::RoutePublish::Stale:   // the generation moved since the read: its pass publishes
      mRoutesDirty = true;
      return true;
    case bridge::RoutePublish::NotLive:
      mRoutesDirty = false;
      return true;
  }
  return true;
}

bool RackBridge::PushTestLevel()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return true;   // a failed attach is inert
  Bridge& b = Bridge::shared();
  // One mStateMutex scope for what we publish (out, volts, dirty) and the wants it is validated with: the AU's state
  // thread may disarm the level or replace mState between two scopes (LeaseCurrent's comment).
  std::string out;
  double volts = 0;
  std::vector<Held> wanted;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (!mTestDirty || mTestOut.empty())
      return true;   // nothing owed: no allocation on an idle tick
    out = mTestOut;
    volts = mTestVolts;
    wanted = WantedPorts().ports;
  }
  // Published only once the claimed test port is the armed output and the lease in force is current for these
  // wants: a push against an intermediate grant would go into the ring, be fenced by the renderer and clear the flag
  // for good, and a push before a refused shrink's retry would reach the output armed before. Until then the flag
  // stays and OnIdle tries again (the snapshot shows the level as pending).
  const std::optional<PortId> port = Claimed("test");
  if (!port || port != Ports().output(out) || !LeaseCurrent(wanted))
    return true;
  Command c{};
  c.type = CommandType::SetCv;
  c.flags = kSetCvRaw;   // the per-output trim must not apply to its own measurement
  c.instanceId = id;
  c.generation = b.generation();
  c.revision = mClaimRevision;
  c.port = *port;
  c.value = float(volts * kFsPerVolt);   // nominal (Decision 56): the port's gain makes it volts at the jack
  c.slewMs = 0.0;                  // a step
  if (!b.controlRing(id).push(c))
  {
    b.countPushFailure(id);   // the flag stays: OnIdle retries
    return false;
  }
  {
    // Acknowledges the push and publishes nothing: a level re-armed on another output or disarmed meanwhile is a
    // new request and keeps its flag.
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (mTestOut == out)
      mTestDirty = false;
  }
  return true;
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
  bool clockRole = false;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    clockRole = mState.role == Role::Clock;
  }
  if (clockRole)
  {
    PortId* slots[3] = {&c.port, &c.port2, &c.port3};
    for (int i = 0; i < 3; ++i)
      if (const auto p = Claimed(kSignals[i]))
      {
        *slots[i] = *p;
        c.flags |= uint8_t(1u << i);
      }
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
  bool clockRole = false;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    clockRole = mState.role == Role::Clock;
  }
  return clockRole && (Claimed("clock") || Claimed("run") || Claimed("reset"));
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
  bool clockRole = false;
  std::array<std::string, VoiceSettings::kMaxVoices> tables{};   // the slots' table names, for tableOutput below
  // M6: the state-load count with the state, in one mStateMutex scope (route_commands.h readWithRecalls): the editor
  // ends its undo history and its drafts when it moves.
  d.stateLoads = plugin::routes::readWithRecalls(mStateMutex, mRoutesRecalls, [&] {
    // ClockWanted() inline: it takes mStateMutex itself. Claimed() reads mLease (main-only, no mutex).
    d.restoreSerial = mRestoreSerial;   // M6: with the state the restore left
    clockWanted = mState.role == Role::Clock && (Claimed("clock") || Claimed("run") || Claimed("reset"));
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
    {
      v.slots[i] = {portString(vs.slots[i].pitchPort), portString(vs.slots[i].gatePort), vs.slots[i].table, std::nullopt,
                    10.0 /* tableVoltsFs: from the table's sidecar below */, portString(vs.slots[i].auxPort)};
      tables[i] = vs.slots[i].table;
    }
    v.velocityPort = portString(vs.velocityPort);
    v.velocityRange = velocityRangeName(vs.velocityRange);
    v.modPort = portString(vs.modPort);
    v.modSource = modSourceName(vs.modSource);
    for (size_t i = 0; i < d.instance.cv.size(); ++i)
    {
      const CvSlot& c = mState.cv.slots[i];
      d.instance.cv[i] = {portString(c.port), cvRangeName(c.range), c.slewMs};
    }
    // M4 (schema 4): every role's routes and the Mixer's outputs, as the state keeps them.
    v.routes = snapshotRoutes(vs.routes);
    d.instance.cvRoutes = snapshotRoutes(mState.cv.routes);
    for (size_t i = 0; i < d.instance.mixer.outputPorts.size(); ++i)   // schema 7: each slot's port by name
      d.instance.mixer.outputPorts[i] = mState.mixer.outputPorts[i];
    d.instance.mixer.routes = snapshotRoutes(mState.mixer.routes);
    // M5 (schema 5): every role's generators, as the state keeps them.
    v.mod = snapshotModulators(vs.mod);
    d.instance.cvMod = snapshotModulators(mState.cv.mod);
    d.instance.mixer.mod = snapshotModulators(mState.mixer.mod);
    clockRole = mState.role == Role::Clock;
    d.portErrors = mPortErrors;
    // Armed (requested), whether or not it has reached the rack yet: pending while the push is owed (the lease not
    // current, the claim refused, the ring full), so the page can always switch it off.
    if (!mTestOut.empty())   // schema 7: by name
      d.test = plugin::SnapshotData::Test{mTestOut, mTestVolts, mTestDirty};
    d.studio.unresolved = UnresolvedNames();   // schema 7: this instance's references that do not resolve
  });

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
  // M7 Task 15a: the timing fields Gate D's HIL case and the owner read (additively in schema 6).
  bd.foreign = st.foreign;
  bd.commonDelayMs = st.commonDelayMs;
  bd.deltaMs = st.deltaMs;
  bd.liveBlocksHeld = st.liveBlocksHeld;
  bd.cuts = st.cuts;
  bd.cutFenced = st.cutFenced;
  {   // Task 15c: the cut record, as status() read it (one coherent publication)
    const bridge::CutRecord& r = st.cutRecord;
    plugin::SnapshotData::Bridge::CutRecord& o = bd.cutRecord;
    o.eligibleCuts = r.eligibleCuts;
    o.eligibleDiscards = r.eligibleDiscards;
    o.events = r.events;
    o.failingCuts = r.failingCuts;
    o.failingDiscards = r.failingDiscards;
    o.failingBy = {r.failingBy.invalidContinuous, r.failingBy.invalidTimeout, r.failingBy.continuousReanchor,
                   r.failingBy.pendingFull,       r.failingBy.unplaceable,    r.failingBy.overBound};
    o.overBound = r.overBound;
    o.unanchoredOther = r.unanchoredOther;
    o.cutFenced = r.cutFenced;
    o.rendererDropped = r.rendererDropped;
    o.mismatched = r.mismatched;
    o.rewindDropped = r.rewindDropped;
    o.undecidedCuts = r.undecidedCuts;
    o.undecidedDiscards = r.undecidedDiscards;
    o.untrackedCuts = r.untrackedCuts;
    o.untrackedDiscards = r.untrackedDiscards;
    bd.unanchored = st.unanchored;
  }
  for (const bridge::RestartAttempt& r : st.restarts)   // Task 15c (GD-3)
    bd.restarts.push_back({r.attempt, r.cause, r.device, r.detail, r.fromGeneration, r.toGeneration, r.result});
  bd.liveDevice = st.liveDevice;   // schema 7 (Decision 37)
  bd.liveError = st.liveError;
  bd.liveRate = st.liveRate;
  bd.liveBufferFrames = st.liveBufferFrames;
  bd.residuals = st.residuals;
  bd.deviceNotices = st.deviceNotices;
  {
    plugin::SnapshotData::Timeline& t = d.timeline;
    (void) mTimelineRecord.read(mTimelineSeen);   // one coherent record (Task 15a fixes 5); else the last one read
    const bridge::TimelineRecord& tr = mTimelineSeen;
    t.held = tr.held;
    t.reason = frameLockUnlockName(FrameLock::Unlock(tr.reason));
    t.locks = tr.locks;
    t.losses = tr.losses;
    t.maxBlocksPerCycle = tr.maxBlocksPerCycle;
    t.lastLoss = frameLockUnlockName(FrameLock::Unlock(tr.lastLoss));
    const auto by = [&](FrameLock::Unlock u) { return tr.lossesBy[size_t(u)]; };
    t.lossesBy = {by(FrameLock::Unlock::NoRecord), by(FrameLock::Unlock::NewTimeline), by(FrameLock::Unlock::Rewind),
                  by(FrameLock::Unlock::Stale),    by(FrameLock::Unlock::Dropout),     by(FrameLock::Unlock::Mismatch)};
    t.tap = {tr.tapBefore, tr.tapAfter};
    t.liveBreaks = tr.liveBreaks;
    t.liveGeneration = tr.liveGeneration;
    t.liveGaps = tr.liveGaps;
    t.filter = {st.timelineFilter.liveReanchors,   st.timelineFilter.liveOutliers,      st.timelineFilter.deviceReanchors,
                st.timelineFilter.deviceOutliers,  st.timelineFilter.liveLargeOutliers, st.timelineFilter.tapEarlyStarts,
                st.timelineFilter.livePeriodPpm,   st.timelineFilter.liveLastRestart};   // Gate D rerun
  }
  if (st.lastEviction)
    bd.lastEviction = plugin::SnapshotData::Eviction{st.lastEviction->portName, st.lastEviction->instanceId,
                                                     st.lastEviction->label, st.lastEviction->reason};

  const StudioConfig cfg = b.config();
  d.config.trimMs = cfg.trimMs;
  for (const auto& [port, trim] : cfg.outputTrims)   // schema 7: by port name
    d.config.outputTrims.emplace_back(port, std::make_pair(trim.scale, trim.offset));
  for (const auto& [device, ms] : cfg.deviceTrimMs)
    d.config.deviceTrimMs.emplace_back(device, ms);
  for (const auto& [device, frames] : cfg.deviceBufferFrames)   // M7 Task 18: the Hardware page's buffer sizes
    d.config.deviceBufferFrames.emplace_back(device, frames);
  // The render thread's counters (atomics): MIDI events ProcessMidiMsg's ring or a block could not hold and
  // commands a block could not fit, summed into one overflow field; the settings pushes the ring refused.
  d.producer.overflow = mAssembler.midiOverflow() + mMidiOverflow.load(std::memory_order_relaxed) + mAssembler.overflow();
  d.producer.activeVoices = mAssembler.activeVoices();
  d.producer.settingsPushFailures = mSettingsPushFailures.load(std::memory_order_relaxed);
  d.calibrations = mCalibrations.names();
  // Schema 3: the output each slot's table was measured on (its sidecar; file I/O once per name, outside mStateMutex),
  // only for a table the voice can play: listed in the library and not failed to load (mTableErrors: the voice plays
  // Linear). A table whose .txt is gone (a lone sidecar) or does not parse has no measured output to warn about.
  for (size_t i = 0; i < tables.size(); ++i)
    if (!tables[i].empty() && mTableErrors.count(tables[i]) == 0 &&
        std::find(d.calibrations.begin(), d.calibrations.end(), tables[i]) != d.calibrations.end())
      if (const CalibrationSidecar* sc = SidecarOf(tables[i]))
      {
        if (!sc->outputPortName.empty())   // M7: the port's name (a v0.1 sidecar's number reads as es8.out<n>)
          d.instance.voice.slots[i].tableOutput = sc->outputPortName;
        d.instance.voice.slots[i].tableVoltsFs = sc->voltsFs;   // M7 Task 17a: the port's volts it was measured at (10 when older)
      }
  FillCalibrationSnapshot(d, st);   // the holder (any instance's run: the other Voice rows' caption), the panel, the library curve
  FillInputsSnapshot(d, st, cfg);   // M4: the inputs, the route and output clip lights
  // M5 (design §8, schema 5): the generators' values for the value bars, from the io thread's last cycle; none while the
  // bridge holds no bank for this instance (no slot, the device stopped) and never for the Clock role (no routes).
  // M6 (schema 6): from the same publication, where each generator is (the shape panels' dots and cursors).
  bridge::ModFrame mf;
  if (!clockRole && b.modulatorFrame(d.instanceId, mf))
  {
    static constexpr const char* kStages[] = {"idle", "attack", "decay", "sustain", "release"};
    const auto stage = [](uint8_t s) { return std::string(s < 5 ? kStages[s] : "idle"); };
    d.mod.values = std::array<double, 4>{{double(mf.volts[0]), double(mf.volts[1]), double(mf.volts[2]), double(mf.volts[3])}};
    d.mod.phases = std::array<double, 4>{{double(mf.phase[0]), double(mf.phase[1]), double(mf.phase[2]), double(mf.phase[3])}};
    d.mod.stages = std::array<std::string, 2>{{stage(mf.stage[0]), stage(mf.stage[1])}};
    d.mod.rates = std::array<double, 2>{{double(mf.rate[0]), double(mf.rate[1])}};   // the panels' cursor speed
    d.mod.seq = mf.seq;   // the publication: a stalled io thread repeats it
  }
  // M6 (schema 6): the outputs' volts at the io thread's last cycle (PollInputs' meters); none before a cycle. Schema 7:
  // every level or Cv12 output of the instance's device, by name (its ordinal in mInputsSnap; NaN is null).
  {
    const StudioTable& table = Ports().table();
    for (size_t o = 0; o < table.outputs().size(); ++o)
    {
      const TableOutput& t = table.outputs()[o];
      if (t.device != Ports().device() || t.kind == JackKind::Gate)
        continue;
      std::optional<double> volts;
      if (mInputsSnap.generation != 0 && o < mInputsSnap.outputVolts.size() && std::isfinite(mInputsSnap.outputVolts[o]))
        volts = double(mInputsSnap.outputVolts[o]);
      d.mod.outputVolts.emplace_back(t.name, volts);
    }
  }
  FillTrimSnapshot(d);              // M4: the trim run

  // M7 (schema 7, Decision 37): the studio. Its ports: the bridge's table with the registry's claims and reservations,
  // under one lock (names and ordinals of one epoch; the table and cfg.studio are main's, so they belong together).
  d.studio.json = plugin::studio::shownStudioJson(cfg);   // Task 18: a reader-refused studio as written (studioAsRead)
  d.studio.refused = cfg.studioRefused;
  d.studio.check = mStudioCheck;   // Task 18: the last checkStudio's answer
  if (!cfg.studioRefused.empty())
    d.studio.recovery = mRecovery;   // Task 18: draftFromMigrated's draft, while the studio it recovers from is refused
  std::pair<StudioTable, std::vector<PortStatus>> held = b.withStudio([](PortRegistry& reg, const StudioPortResolver& ports) {
    return std::make_pair(ports.table(), reg.snapshot());
  });
  d.studio.ports = plugin::studioPorts(cfg.studio, held.first);
  for (const PortStatus& p : held.second)
  {
    const size_t o = size_t(portOrdinal(p.id));
    if (o >= held.first.outputs().size())
      continue;
    plugin::SnapshotData::Port& e = d.studio.ports[o];
    if (p.owner)
      e.owner = plugin::SnapshotData::Owner{p.owner->instanceId, p.owner->label, p.owner->role, p.owner->signal};
    if (p.reserved)
      e.reserved = p.reserved;
  }
  d.instanceDevice = Ports().device();
  d.liveDevice = {cfg.studio.liveDevice.uid, cfg.studio.liveDevice.name, cfg.studio.liveDevice.channel};
  const std::vector<bridge::DeviceInfo> detected = b.devices();
  for (const StudioDevice& dev : cfg.studio.devices)
  {
    plugin::SnapshotData::StudioDevice e{dev.id, dev.uid, dev.name, "stopped", ""};
    if (!st.deviceUid.empty() && st.deviceUid == dev.uid)
      e.status = "running";
    else if (!bridge::resolveStudioDevice(detected, dev).device)
      e.status = "offline";
    else if (dev.id == d.instanceDevice && !st.error.empty())
    {
      e.status = "error";
      e.error = st.error;
    }
    d.studio.devices.push_back(std::move(e));
  }
  for (const bridge::DeviceInfo& dev : detected)
    d.devices.push_back({dev.uid, dev.name, dev.outputChannels, dev.inputChannels, dev.nominalRate, dev.channelNames, dev.inputChannelNames});
  return d;
}

// M7 (schema 7, Task 16 Step 3): every name the state refers to (each role's output ports, the Mixer's slots, the input
// routes' sources, the Input envelopes' inputs) that this instance's resolver cannot place, with the resolver's reason
// ("not in this studio", "on ES-9; this instance plays on ES-8", "not mapped", ...), each name once. Main, under
// mStateMutex.
std::vector<std::pair<std::string, std::string>> RackBridge::UnresolvedNames() const
{
  std::vector<std::pair<std::string, std::string>> out;
  const auto seen = [&out](const std::string& n) {
    return std::any_of(out.begin(), out.end(), [&n](const auto& e) { return e.first == n; });
  };
  const auto output = [&](const std::string& name) {
    std::string why;
    if (!name.empty() && !seen(name) && !Ports().output(name, &why))
      out.emplace_back(name, why);
  };
  const auto input = [&](const std::string& name) {
    if (name.empty() || seen(name))
      return;
    if (const std::string why = Ports().inputReason(name); !why.empty())
      out.emplace_back(name, why);
  };
  output(mState.clock.clockPort);
  output(mState.clock.runPort);
  output(mState.clock.resetPort);
  for (const VoiceSlot& v : mState.voice.slots)
  {
    output(v.pitchPort);
    output(v.gatePort);
    output(v.auxPort);
  }
  output(mState.voice.velocityPort);
  output(mState.voice.modPort);
  for (const CvSlot& c : mState.cv.slots)
    output(c.port);
  for (const PortRef& p : mState.mixer.outputPorts)
    output(p);
  for (const std::vector<Route>* routes : {&mState.voice.routes, &mState.cv.routes, &mState.mixer.routes})
    for (const Route& r : *routes)
      if (isInputSource(r.source))
        input(routeInputName(r));
  for (const ModSettings* m : {&mState.voice.mod, &mState.cv.mod, &mState.mixer.mod})
    for (const EnvSettings& e : m->env)
      if (e.trigger == EnvTrigger::Input)
        input(e.inputPort.str());
  return out;
}

std::string RackBridge::SnapshotJson() { return plugin::snapshotJson(BuildSnapshot()); }

std::vector<plugin::studio::Detected> RackBridge::DetectedDevices()
{
  std::vector<plugin::studio::Detected> out;
  for (const bridge::DeviceInfo& d : Bridge::shared().devices())
    out.push_back({d.uid, d.name, d.outputChannels, d.inputChannels, d.nominalRate});
  return out;
}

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

const CalibrationSidecar* RackBridge::SidecarOf(const std::string& name)
{
  auto it = mSidecars.find(name);
  if (it == mSidecars.end())
  {
    std::string err;   // "no sidecar" for an imported table; any other error reads the same: no curve
    it = mSidecars.emplace(name, mCalibrations.sidecar(name, err)).first;
  }
  return it->second ? &*it->second : nullptr;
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
  // VST3: the channel context name; AU: mTrackName, which kAudioUnitProperty_ContextName sets (IPlugAU.cpp:1260).
  // A host that never sets it leaves this empty and the label stays as typed (or "Clock").
  WDL_String s;
  const_cast<RackBridge*>(this)->GetTrackName(s);
  return std::string(s.Get());
}

PortRef* RackBridge::PortSlot(const std::string& signal)
{
  if (signal == "clock")
    return &mState.clock.clockPort;
  if (signal == "run")
    return &mState.clock.runPort;
  if (signal == "reset")
    return &mState.clock.resetPort;
  if (signal == "velocity")
    return &mState.voice.velocityPort;
  if (signal == "mod")
    return &mState.voice.modPort;
  // "<prefix><n>" with n a single digit 1..count, else 0.
  const auto numbered = [&signal](const std::string& prefix, int count) {
    if (signal.size() != prefix.size() + 1 || signal.compare(0, prefix.size(), prefix) != 0)
      return 0;
    const int n = signal.back() - '0';
    return n >= 1 && n <= count ? n : 0;
  };
  if (const int v = numbered("pitch", VoiceSettings::kMaxVoices))
    return &mState.voice.slots[size_t(v - 1)].pitchPort;
  if (const int v = numbered("gate", VoiceSettings::kMaxVoices))
    return &mState.voice.slots[size_t(v - 1)].gatePort;
  if (const int v = numbered("aux", VoiceSettings::kMaxVoices))   // M5: a voice's Aux output (an ES-8 output: wants.h)
    return &mState.voice.slots[size_t(v - 1)].auxPort;
  if (const int i = numbered("cv", CvSettings::kSlots))
    return &mState.cv.slots[size_t(i - 1)].port;
  return nullptr;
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
  // Every branch validates its whole payload before it changes anything: a refused command changes nothing. Instance
  // state changes (mState, the test level) happen under mStateMutex and end with mPortsDirty: OnIdle's pass claims,
  // grants the lease and pushes the settings and the test level from there.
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
  else if (cmd == "setRole")
  {
    if (!j.contains("role") || !j["role"].is_string())
      return "setRole: \"role\" must be a string";
    const std::string name = j["role"].get<std::string>();
    const std::optional<Role> role = roleFromName(name);
    if (!role)
      return "setRole: unknown role \"" + name + "\"";
    std::lock_guard<std::mutex> lock(mStateMutex);
    // M3 (design §13): the epoch moves at the edit itself, so Voice -> Clock -> Voice between two passes still ends
    // a calibration run, though the pass after it sees the role it began with.
    if (const char* cause = plugin::cal::roleEditCause(mState.role, *role))
      InvalidateCalibration(cause);
    mState.role = *role;
    // A role change releases the test level (design §6): the pass that follows drops "test" from the wants, and its
    // shrink zeroes the output before the registry frees it.
    mTestOut.clear();
    mTestDirty = false;
    mPortsDirty.store(true);
    // M6: nothing of the old role's routes fades on, and its Trigger buttons let go (OnIdle pushes the release).
    mFading.clear();
    if (mTrigger.held != 0)
    {
      mTrigger.held = 0;
      mTriggerDirty = true;
    }
  }
  else if (cmd == "setPort")
  {
    if (!j.contains("signal") || !j["signal"].is_string() || !j.contains("port"))
      return "setPort: needs \"signal\" (string) and \"port\" (string or null)";
    const std::string signal = j["signal"].get<std::string>();
    PortRef port;
    std::optional<PortId> resolved;
    if (j["port"].is_string())
    {
      // M7: the state keeps the name; the editor picks from the studio's ports, so a name this studio cannot resolve
      // is refused here (a loaded state may still carry one: wants.h shows it unresolved).
      port = j["port"].get<std::string>();
      resolved = Ports().output(port);
      if (!resolved)
        return "setPort: unknown port \"" + port + "\"";
    }
    else if (!j["port"].is_null())
      return "setPort: \"port\" must be a string or null";
    std::lock_guard<std::mutex> lock(mStateMutex);
    // Any signal may be set whatever the active role: the state keeps every role's settings.
    PortRef* slot = PortSlot(signal);
    if (!slot)
      return "setPort: unknown signal \"" + signal + "\"";
    // A gate carries 0 or 5 V only (wants.h refuses a loaded state's too; the editor hides those rows).
    if (resolved && !Ports().carriesLevels(*resolved) && plugin::continuousSignal(signal))
      return "setPort: " + signal + " needs an ES-8 output";
    // M3 (design §13): a voice port's change moves the epoch at the edit itself, so A -> B -> A between two passes
    // still ends a calibration run (clock, run, reset and the CV slots are no voice's).
    if (const char* cause = plugin::cal::portEditCause(signal, *slot, port, CalibrationFence()))
      InvalidateCalibration(cause);
    *slot = port;
    mPortsDirty.store(true);
  }
  else if (cmd == "setVoice")
  {
    // Every key optional; a bad value names its key and changes nothing.
    std::optional<VoiceMode> mode;
    std::optional<bool> legato;
    std::optional<int> voices;
    std::optional<VelocityRange> velocityRange;
    std::optional<ModSource> modSource;
    if (j.contains("mode"))
    {
      if (j["mode"].is_string())
        mode = voiceModeFromName(j["mode"].get<std::string>());
      if (!mode)
        return "setVoice: \"mode\" must be \"mono\" or \"poly\"";
    }
    if (j.contains("legato"))
    {
      if (!j["legato"].is_boolean())
        return "setVoice: \"legato\" must be a boolean";
      legato = j["legato"].get<bool>();
    }
    if (j.contains("voices"))
    {
      voices = intIn(j["voices"], 1, VoiceSettings::kMaxVoices);
      if (!voices)
        return "setVoice: \"voices\" must be an integer 1-4";
    }
    if (j.contains("velocityRange"))
    {
      if (j["velocityRange"].is_string())
        velocityRange = velocityRangeFromName(j["velocityRange"].get<std::string>());
      if (!velocityRange)
        return "setVoice: \"velocityRange\" must be \"5v\" or \"8v\"";
    }
    if (j.contains("modSource"))
    {
      if (j["modSource"].is_string())
        modSource = modSourceFromName(j["modSource"].get<std::string>());
      if (!modSource)
        return "setVoice: \"modSource\" must be \"modwheel\" or \"aftertouch\"";
    }
    std::lock_guard<std::mutex> lock(mStateMutex);
    VoiceSettings& vs = mState.voice;
    // M3 (design §13): the voice count moves the epoch at the edit itself, so Voices 2 -> 1 -> 2 between two passes
    // still ends a run on voice 2 (the only setVoice field that can make a voice inactive).
    if (voices)
      if (const char* cause = plugin::cal::voiceCountEditCause(vs.voices, *voices, CalibrationFence()))
        InvalidateCalibration(cause);
    if (mode)
      vs.mode = *mode;
    if (legato)
      vs.legato = *legato;
    if (voices)
      vs.voices = *voices;
    if (velocityRange)
      vs.velocityRange = *velocityRange;
    if (modSource)
      vs.modSource = *modSource;
    mPortsDirty.store(true);
  }
  else if (cmd == "setTable")
  {
    const std::optional<int> voice = j.contains("voice") ? intIn(j["voice"], 1, VoiceSettings::kMaxVoices) : std::nullopt;
    if (!voice)
      return "setTable: \"voice\" must be an integer 1-4";
    if (!j.contains("name") || !j["name"].is_string())
      return "setTable: \"name\" must be a string";
    // "" = Linear. A name the library does not list is stored all the same: the voice row shows PushRoleSettings'
    // load error and the voice plays Linear until the table appears or another is chosen.
    std::string name = j["name"].get<std::string>();
    if (!name.empty() && !rackbridge::bridge::CalibrationLibrary::validName(name))
      return "setTable: invalid table name";
    std::lock_guard<std::mutex> lock(mStateMutex);
    mState.voice.slots[size_t(*voice - 1)].table = std::move(name);
    mPortsDirty.store(true);
  }
  else if (cmd == "setCvSlot")
  {
    const std::optional<int> slot = j.contains("slot") ? intIn(j["slot"], 1, CvSettings::kSlots) : std::nullopt;
    if (!slot)
      return "setCvSlot: \"slot\" must be an integer 1-8";
    std::optional<CvRangeMode> range;
    std::optional<double> slewMs;
    if (j.contains("range"))
    {
      if (j["range"].is_string())
        range = cvRangeFromName(j["range"].get<std::string>());
      if (!range)
        return "setCvSlot: \"range\" must be \"pm5\", \"0to5\", \"0to10\" or \"pm10\"";
    }
    if (j.contains("slewMs"))
    {
      if (!j["slewMs"].is_number())
        return "setCvSlot: \"slewMs\" must be a number";
      const double v = j["slewMs"].get<double>();
      if (!std::isfinite(v))
        return "setCvSlot: \"slewMs\" must be finite";
      slewMs = std::clamp(v, 0.0, CvSettings::kMaxSlewMs);
    }
    std::lock_guard<std::mutex> lock(mStateMutex);
    CvSlot& cs = mState.cv.slots[size_t(*slot - 1)];
    if (range)
      cs.range = *range;
    if (slewMs)
      cs.slewMs = *slewMs;
    mPortsDirty.store(true);
  }
  else if (cmd == "testLevel")
  {
    // M7 Task 17a: {port, volts}; v0.1's {out: n} is es8.out<n> (Decision 38).
    std::string err;
    const std::optional<plugin::routes::TestLevelArgs> a = plugin::routes::parseTestLevel(j, err);
    if (!a)
      return err;
    std::optional<double> volts;
    if (a->volts)
    {
      // Decision 56: +-min(10, the port's volts at full scale); T17a-1: never a gate (the renderer drops a SetCv on one),
      // an ESX-8CV output clamped to its range.
      const plugin::routes::TestLevelArm arm = plugin::routes::armTestLevel(Ports(), b.config().studio, a->port, *a->volts);
      if (!arm.error.empty())
        return arm.error;
      volts = arm.volts;
    }
    // null disarms; a number arms that output (another output re-arms). The pass that follows claims the output as
    // "test" (role "calibrate") or, disarmed, shrinks the lease, which zeroes it; PushTestLevel (OnIdle) sends the
    // level once the lease covers it.
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (volts)
    {
      mTestOut = a->port;
      mTestVolts = *volts;
    }
    else
      mTestOut.clear();
    mTestDirty = true;
    mPortsDirty.store(true);
  }
  else if (cmd == "importCalibration" || cmd == "deleteCalibration" || cmd == "rescanCalibrations")
  {
    // The library (main-only, like mTables) rescans itself on a successful import or remove, so the next snapshot's
    // calibrations list is current. The filled tables and the remembered load failures go with the old listing, as
    // in OpenWindow, and the settings are rebuilt: PushRoleSettings reloads by name and pushes only a change.
    std::string err;
    if (cmd == "importCalibration")
    {
      if (!j.contains("path") || !j["path"].is_string() || !j.contains("name") || !j["name"].is_string())
        return "importCalibration: needs \"path\" and \"name\" (strings)";
      if (!std::filesystem::path(j["path"].get<std::string>()).is_absolute())
        return "importCalibration: \"path\" must be absolute";
      if (!mCalibrations.import(j["path"].get<std::string>(), j["name"].get<std::string>(), err))
        return "importCalibration: " + err;
    }
    else if (cmd == "deleteCalibration")
    {
      if (!j.contains("name") || !j["name"].is_string())
        return "deleteCalibration: \"name\" must be a string";
      if (!mCalibrations.remove(j["name"].get<std::string>(), err))
        return "deleteCalibration: " + err;
    }
    else if (!mCalibrations.rescan(err))
      return "rescanCalibrations: " + err;   // the previous listing stays (calibration_library.h)
    mTables.clear();
    mTableErrors.clear();
    mSidecars.clear();
    mSettingsDirty = true;
    mPortsDirty.store(true);
  }
  else if (cmd == "openCalibration")
  {
    // Validated in full before anything changes (TakeCalibration: openRefusal's checks, then a panel already open
    // closes, the hold is taken, the voice muted and the inputs listed: property queries only, no prompt here).
    std::string err;
    const std::optional<int> voice = plugin::cal::parseOpen(j, err);
    if (!voice)
      return err;
    if (const std::string refusal = TakeCalibration(*voice); !refusal.empty())
      return "openCalibration: " + refusal;
  }
  else if (cmd == "setListenInput")
  {
    std::string err;
    const std::optional<plugin::cal::ListenArgs> a = plugin::cal::parseListen(j, err);
    if (!a)
      return err;
    if (mCal.voice == 0)
      return "setListenInput: no calibration is open";
    // A run that something ended since the last tick (a state load, a restart, a deactivation, an export) stays
    // ended: refused with that reason, which the panel shows.
    if (mCal.held && !ValidateCalibration(true))
      return "setListenInput: " + mCal.error;
    // A held panel whose sweep was accepted (mCal.name) never listens again: the sweep may not have begun yet (the
    // calibrator still reads Listen until its next tick), or it may have ended with its Result or its reason still in
    // the hop to OnCalibrationOver; either would be lost.
    if (CalibrationSweeping() || mCal.outcome || (mCal.held && !mCal.name.empty()))
      return "setListenInput: a sweep is running or waiting to be saved";
    if (mCal.asking)
      return "setListenInput: waiting for the microphone permission";
    if (!mCal.held)
    {
      // An aborted panel (Cancel, or any other end) listens again only when everything holds before anything is
      // taken: the input among the inputs there are now, then TakeCalibration (openCalibration's checks, the
      // activation state included: a deactivated or suspended instance stays aborted), which closes the aborted
      // panel, takes the hold and the mute and lists the inputs again.
      if (const std::string refusal = plugin::cal::listenRefusal(CalibrationInputs(), *a); !refusal.empty())
        return "setListenInput: " + refusal;
      if (const std::string refusal = TakeCalibration(mCal.voice); !refusal.empty())
        return "setListenInput: " + refusal;
    }
    else if (const std::string refusal = plugin::cal::listenRefusal(mCal.inputs, *a); !refusal.empty())
      return "setListenInput: " + refusal;
    RequestMicrophoneThenListen(a->uid, a->channel);
  }
  else if (cmd == "startCalibration")
  {
    std::string err;
    const std::optional<plugin::cal::StartArgs> a = plugin::cal::parseStart(j, err);
    if (!a)
      return err;
    if (mCal.held && !ValidateCalibration(true))   // a state load or a restart since the last tick ends the run
      return "startCalibration: " + mCal.error;
    // The prompt is up (a status that went back to not determined while a listen ran, e.g. a TCC reset): the answer
    // restarts the listen (StartListening) or ends the run, and no sweep may start on a capture the grant may not cover.
    if (mCal.asking)
      return "startCalibration: waiting for the microphone permission";
    // An earlier Start accepted: its calibrator may still read listen until the worker's next window.
    if (CalibrationSweeping())
      return "startCalibration: a sweep is running";
    if (!mCal.held || !mCalibrator || mCal.aborted || mCal.outcome || mCalibrator->progress().phase != bridge::CalPhase::Listen)
      return "startCalibration: not listening";
    // Signal validity, as the editor's Start: a steady tone, or a clipping one (the calibrator reads clipping only
    // for a measured tone, design §8).
    if (!plugin::cal::listenAllowsStart(bridge::listenStateName(mCalibrator->progress().listen)))
      return "startCalibration: the input is not a steady tone";
    if (!bridge::CalibrationLibrary::validName(a->name))
      return "startCalibration: invalid table name";
    const std::vector<std::string> names = mCalibrations.names();
    if (std::find(names.begin(), names.end(), a->name) != names.end())
      return "startCalibration: a table named \"" + a->name + "\" exists";
    // The mute in force: the grant made with it is reported and the settings pushed under it carry the flag, so no
    // voice command can reach the port between two of the sweep's levels (CalibrationMuteInForce).
    std::vector<Held> wanted;
    {
      std::lock_guard<std::mutex> lock(mStateMutex);
      wanted = WantedPorts().ports;
    }
    if (!CalibrationMuteInForce(wanted))
      return "startCalibration: the voice is not muted yet; try again";
    bridge::CalibrationRequest r{a->a4, a->lo, a->hi};
    // M7 Task 17a (Decision 56): the sweep stays within 90 % of the pitch port's volts at full scale.
    const TableOutput* calOut = Ports().table().output(portOrdinal(mCal.port));
    r.portVolts = calOut ? calOut->voltsFs : 0.0;
    if (!bridge::normaliseRequest(r, err) || !mCalibrator->start(r, err))
      return "startCalibration: " + err;
    mCal.name = a->name;
    mCal.request = r;
    mCal.runUid = mCal.listenUid;
    mCal.runChannel = mCal.listenChannel;
  }
  else if (cmd == "cancelCalibration")
  {
    // Design §5, §7: Cancel ends the run through the one abort path: the run's queued levels are invalidated, the
    // worker stops at once (the sink returns within a millisecond), the capture stops, the mute clears (the voice
    // plays again), the hold goes back. The panel stays open, aborted with "cancelled"; Start listening takes the hold
    // and the mute again (setListenInput). A run something ended since the last tick (a state load, a restart, an
    // export) ends with that reason, not "cancelled".
    if (mCal.held && !ValidateCalibration(true))
      return "cancelCalibration: " + mCal.error;
    if (!CalibrationSweeping())
      return "cancelCalibration: no sweep is running";
    AbortCalibration(bridge::abortReasonName(bridge::AbortReason::Cancelled), false);
  }
  else if (cmd == "saveCalibration")
  {
    std::string err;
    const std::optional<plugin::cal::SaveArgs> a = plugin::cal::parseSave(j, err);
    if (!a)
      return err;
    if (!mCal.outcome || !mCal.held)
      return "saveCalibration: no result to save";
    // A state load (the AU's state thread), a restart or a port change since the last tick makes the result obsolete:
    // the run ends here and nothing is written.
    if (!ValidateCalibration(true))
      return "saveCalibration: " + mCal.error;
    const bridge::CalibrationOutcome& o = *mCal.outcome;
    if (!o.result.ok)
      return "saveCalibration: " + o.result.error;
    // The name Start was given, or another one (startCalibration's rules): an import or another instance's save may
    // have taken the name since Start ("name in use"); the result stays on screen and is saved under a new name.
    std::string name = mCal.name;
    if (a->name && *a->name != name)
    {
      if (!bridge::CalibrationLibrary::validName(*a->name))
        return "saveCalibration: invalid table name";
      const std::vector<std::string> names = mCalibrations.names();
      if (std::find(names.begin(), names.end(), *a->name) != names.end())
        return "saveCalibration: a table named \"" + *a->name + "\" exists";
      name = *a->name;
    }
    CalibrationSidecar sc = sidecarFrom(o.result, mCal.request.a4, mCal.request.lo, mCal.request.hi);
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    sc.date = plugin::cal::sidecarDate(local);
    // The output the table was measured on: its name (M7, design §5.4) and, for an ES-8 output, v0.1's number (1..8).
    if (const TableOutput* t = Ports().table().output(portOrdinal(mCal.port)))
    {
      sc.outputPortName = t->name;
      sc.voltsFs = mCal.request.portVolts;   // M7 Task 17a: the port's volts at full scale the table was measured at
    }
    for (int n = 1; n <= kEs8Outs; ++n)
      if (Es8Out(n) == mCal.port)
        sc.outputPort = n;
    for (const auto& in : mCal.inputs)
      if (in.uid == mCal.runUid)
        sc.inputDevice = in.device;
    sc.inputUid = mCal.runUid;
    sc.inputChannel = mCal.runChannel;
    sc.warnings = bridge::warningNames(o.warnings);
    // Both files are written to temporaries first, outside any lock (the slow part). The commit point, the two
    // exclusive renames and, with `use`, the table's assignment (the setTable path), runs under mStateMutex after the
    // epoch check: a state load (the AU's state thread replaces mState under this mutex and bumps the epoch inside
    // it) lands wholly before the commit (the check fails, nothing is placed) or wholly after it (it loads over a
    // result that was valid when it was saved). Main-thread changes cannot interleave: this is main.
    bridge::CalibrationLibrary::PreparedSave prepared;
    if (!mCalibrations.prepare(name, o.result.table, sc, prepared, err))
      return "saveCalibration: " + err;   // nothing written; the result stays on screen
    bool stale = false;
    bool placed = false;
    {
      std::lock_guard<std::mutex> lock(mStateMutex);
      // The epoch (main's edits, the state thread's loads, the render thread's suspensions) and the device: the
      // panel's generation must still be the bridge's (main publishes it), and the output client must not have begun
      // a teardown since the open (its control queue moves the token first thing at a device loss or a rate change,
      // before it blocks in AudioDeviceStop and before main's event stops the bridge; Bridge::clientInvalidations,
      // Task 8).
      stale = mCalEpoch.load(std::memory_order_acquire) != mCal.epoch || b.generation() != mCal.generation ||
              b.clientInvalidations() != mCal.clientInvalidations;
      if (!stale)
      {
        placed = mCalibrations.commit(prepared, err);
        if (placed && a->use)
          mState.voice.slots[size_t(mCal.voice - 1)].table = name;   // the voice plays it once the mute clears
      }
    }
    if (stale)
    {
      mCalibrations.discard(prepared);
      // Nothing was written. The run ends with the epoch's reason or deviceRestarted; an output client tearing itself
      // down, whose event main has not run yet, reads as the bridge stopped.
      if (ValidateCalibration(true))
        AbortCalibration(plugin::cal::kBridgeStopped, false);
      return "saveCalibration: " + mCal.error;
    }
    if (!placed)
      return "saveCalibration: " + err;   // both files create-exclusive: nothing left behind; the result stays on screen
    mCalibrations.rescan();
    mTables.clear();
    mTableErrors.clear();
    mSidecars.clear();
    mShownTable = name;
    mPortsDirty.store(true);
    AbortCalibration("", true);
  }
  else if (cmd == "closeCalibration")
    AbortCalibration("", true);   // Discard, leaving the Calibrate page; nothing open: nothing to do
  else if (cmd == "selectCalibration")
  {
    std::string err;
    const std::optional<std::optional<std::string>> name = plugin::cal::parseSelect(j, err);
    if (!name)
      return err;
    mShownTable = *name;
  }
  else if (cmd == "addRoute" || cmd == "editRoute" || cmd == "removeRoute")
  {
    // M4 (route_commands.h): the active role's routes, validated in full before anything changes. The bank follows from
    // OnIdle (PushRoutes); a route that reads an input asks for the inputs there (ServiceInputs).
    std::string err;
    std::optional<plugin::routes::RouteFields> add;
    std::optional<plugin::routes::EditArgs> edit;
    std::optional<uint16_t> remove;
    if (cmd == "addRoute" && !(add = plugin::routes::parseAddRoute(j, err)))
      return err;
    if (cmd == "editRoute" && !(edit = plugin::routes::parseEditRoute(j, err)))
      return err;
    if (cmd == "removeRoute" && !(remove = plugin::routes::parseRemoveRoute(j, err)))
      return err;
    std::lock_guard<std::mutex> lock(mStateMutex);
    // M6: an edit made against a state since loaded over (the editor had not seen the load) is refused here, in the
    // scope that edits (Codex plan round 2 #1).
    if (const std::string why = plugin::routes::staleEdit(j, mState.role, mRoutesRecalls.load(std::memory_order_acquire)); !why.empty())
      return cmd + ": " + why;
    // M6 (owner decision 5): a removed route fades out in the bank first (FadingRoutes).
    std::optional<Route> gone;
    if (remove)
      for (const Route& r : roleRoutes(mState))
        if (r.id == *remove)
          gone = r;
    uint16_t added = 0;
    const std::string why = add      ? plugin::routes::addRoute(mState, *add, added, mFading.ids())
                            : edit   ? plugin::routes::editRoute(mState, *edit)
                                     : plugin::routes::removeRoute(mState, *remove);
    if (!why.empty())
      return cmd + ": " + why;
    if (remove)
      mClips.forgetRoute(*remove);   // its clip light goes with it (main, as PollInputs)
    if (gone)
      mFading.retire(*gone, mHavePublishedBank ? plugin::routes::bankRoutes(mPublishedBank) : std::vector<Route>{});   // only a route a bank carried fades
    mRoutesDirty = true;
  }
  else if (cmd == "setModulator")
  {
    // M5 (route_commands.h setModulator): the active role's LFO or envelope, validated in full before anything changes.
    // The bank carries the generators (PushRoutes from OnIdle; sameBank compares them), so an edit keeps the phase and
    // the stage (design §4, §7); an Input envelope a route reads asks for the inputs there (ServiceInputs, inputsRead).
    std::string err;
    const std::optional<plugin::routes::ModulatorArgs> a = plugin::routes::parseSetModulator(j, err);
    if (!a)
      return err;
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (const std::string why = plugin::routes::staleEdit(j, mState.role, mRoutesRecalls.load(std::memory_order_acquire)); !why.empty())
      return "setModulator: " + why;   // M6: made against a state since loaded over (Codex plan round 2 #1)
    if (const std::string why = plugin::routes::setModulator(mState, *a); !why.empty())
      return "setModulator: " + why;
    mRoutesDirty = true;
  }
  else if (cmd == "restoreModulation")
  {
    // M6 (fable round 1 #3, round 3): the editor's undo and redo: the active role's generators and routes as a whole,
    // stamped like an edit (a state loaded since refuses it). Routes it no longer has fade out (FadingRoutes); one it
    // leaves out (a released Mixer output) is named in commandError, the rest applied.
    std::string err;
    const std::optional<plugin::routes::RestoreArgs> a = plugin::routes::parseRestoreModulation(j, err);
    if (!a)
      return err;
    std::lock_guard<std::mutex> lock(mStateMutex);
    // Codex plan round 3 #1: the editor's serial, applied or refused; the snapshot gives it back with the state the restore
    // left (read in the same mStateMutex scope), and the editor takes that state, whatever was left out or renumbered.
    mRestoreSerial = a->serial;
    if (const std::string why = plugin::routes::staleEdit(j, mState.role, mRoutesRecalls.load(std::memory_order_acquire)); !why.empty())
      return "restoreModulation: " + why;
    std::vector<Route> removed;
    std::string note;
    if (const std::string why = plugin::routes::restoreModulation(mState, *a, mFading.ids(), removed, note); !why.empty())
      return "restoreModulation: " + why;
    const std::vector<Route> carried = mHavePublishedBank ? plugin::routes::bankRoutes(mPublishedBank) : std::vector<Route>{};
    for (const Route& r : removed)
    {
      mClips.forgetRoute(r.id);
      mFading.retire(r, carried);   // only a route a bank carried fades (Codex plan round 3 #2)
    }
    mRoutesDirty = true;
    if (!note.empty())
      return "restoreModulation: " + note;   // applied; the routes it names were left out
  }
  else if (cmd == "triggerEnvelope")
  {
    // M6 (owner decision 8): the Trigger button, momentary: the whole mask goes to the io thread (control ring), which
    // holds the envelope's gate (every voice copy of a Gate envelope) or its input high while the button is held.
    std::string err;
    const std::optional<plugin::routes::TriggerArgs> a = plugin::routes::parseTriggerEnvelope(j, err);
    if (!a)
      return err;
    {
      std::lock_guard<std::mutex> lock(mStateMutex);
      mTrigger.mask(mRoutesRecalls.load(std::memory_order_acquire));   // a load since the presses let them go
      if (const std::string why = plugin::routes::triggerEnvelope(mState, *a, mTrigger.held); !why.empty())
        return "triggerEnvelope: " + why;
    }
    PushTrigger();   // a refused push stays owed: OnIdle retries
  }
  else if (cmd == "setMixerOutput")
  {
    // A claim (the pass that follows: signal "mix<slot>", role "mixer") or its release with the routes onto it. M7 Task
    // 17a: {slot, port|null}; v0.1's {out, on} is slot n with es8.out<n> (Decision 38). A name, as setPort's: one this
    // studio resolves to a level output (the editor offers only those; a loaded state may still carry another).
    std::string err;
    const std::optional<plugin::routes::MixerOutputArgs> a = plugin::routes::parseMixerOutput(j, err);
    if (!a)
      return err;
    if (!a->port.empty() && j.contains("port"))
    {
      const std::optional<PortId> p = Ports().output(a->port);
      if (!p)
        return "setMixerOutput: unknown port \"" + a->port + "\"";
      if (!Ports().carriesLevels(*p))
        return "setMixerOutput: " + a->port + " cannot carry a level";
    }
    std::lock_guard<std::mutex> lock(mStateMutex);
    // T17a-3: the numeric form acts on slot n only while it is empty or holds es8.out<n>.
    if (const std::string refusal = plugin::routes::mixerOutputRefusal(mState, *a); !refusal.empty())
      return refusal;
    plugin::routes::setMixerSlot(mState, a->slot, a->port);
    mPortsDirty.store(true);
    mRoutesDirty = true;
  }
  else if (cmd == "setInputs")
  {
    // The Device page's switch (design §4): saved in config.json without a restart; off turns the latch off (one
    // restart when the device reads the inputs). On, the next route that reads an input turns them on (ServiceInputs).
    std::string err;
    const std::optional<bool> on = plugin::routes::parseSetInputs(j, err);
    if (!on)
      return err;
    b.setInputsAllowed(*on, err);
    if (!*on && !b.config().inputsAllowed)   // gate F #4: a refused save leaves the switch (and the request) on
      mInputsRequested = false;   // a Retry or Turn on of this instance ends with the switch (the next press asks again)
    if (!err.empty())
      return "setInputs: " + err;   // unchanged (kConfigSaveFailed), or held for this session (kConfigWithheld)
  }
  else if (cmd == "startInputTrim")
  {
    // Design §7: validated in full before anything is taken (TakeTrim: route_commands.h trimRefusal), then the hold, the
    // input and the reference's want; OnIdle starts the run once the reference is claimed.
    std::string err;
    const std::optional<plugin::routes::TrimArgs> a = plugin::routes::parseStartTrim(j, err, Ports());   // M7 Task 17a: by name
    if (!a)
      return err;
    if (const std::string refusal = TakeTrim(a->inputPort, a->referencePort); !refusal.empty())
      return "startInputTrim: " + refusal;
  }
  else if (cmd == "cancelInputTrim")
  {
    if (!mTrim.held)
      return "cancelInputTrim: no input trim is running";
    EndTrim(trimRefusalName(TrimRefusal::Cancelled), false);
  }
  else if (cmd == "closeInputTrim")
    EndTrim("", true);   // leaving the Calibrate page: ends a run, clears what it showed
  else if (cmd == "requestInputs")
  {
    // Design §9's Retry after "Inputs need microphone access", and "Turn on" before any route reads an input (a trim
    // run reads the duplex input, so it needs them on): this instance asks for the inputs until the latch is on; the
    // next OnIdle reads the permission again (a grant made in System Settings is seen; one still refused shows the
    // notice again). The switch off refuses it.
    if (!b.config().inputsAllowed)
    {
      mInputsRequested = false;   // nothing of this instance's stays asking behind the switch
      return "requestInputs: the inputs are switched off on the Device page";
    }
    // Requested is not active (Codex round 1 #8): the latch on, the device running, no input read (the client started
    // output-only: status().inputError) is Retry's other case: one restart per press (Bridge::retryInputs), never a loop.
    const bridge::BridgeStatus st = b.status();
    if (plugin::routes::inputsRequest(st.inputsEnabled, st.state == bridge::ClientState::Running, st.inputsOn) ==
        plugin::routes::InputsRequest::Restart)
    {
      b.retryInputs();
      return {};
    }
    // While this instance's prompt is up, the press only joins it: its answer is still awaited (no second
    // requestAccessForMediaType:, the session kept), and mInputsRequested keeps every input wanted until the latch.
    if (mInputsAsking)
    {
      mInputsRequested = true;
      return {};
    }
    // Otherwise a stale answer still on its way is dropped (the session moves): the next ServiceInputs reads the status
    // again and asks again if it is still undetermined, so the press is never left waiting on an answer it ignores.
    ++mInputsSession;
    mInputsAsking = false;
    mInputsDenied = false;
    mInputsRequested = true;
  }
  else if (cmd == "checkStudio")
  {
    // M7 Task 18 (Decision 40): the Hardware page's draft against the engine's rules and the devices present; the answer
    // waits in the snapshot (studio.check) for the page's serial. Never touches the bridge.
    std::string err;
    const std::optional<plugin::studio::CheckArgs> a = plugin::studio::parseCheckStudio(j, err);
    if (!a)
      return err;
    mStudioCheck = std::make_pair(a->serial, plugin::studio::checkStudioError(a->studio, DetectedDevices()));
  }
  else if (cmd == "setStudio")
  {
    // M7 Task 18: the draft applied (studioApplied: the reader, studioError against the devices present, the trims and
    // buffer sizes by device and port), refused whole with its text, nothing changed; then, when an instance holds a port
    // the new studio drops, only with "confirm" (the page listed them); then setConfig (saved, a new epoch, audio restarts).
    std::string err;
    const std::optional<plugin::studio::SetStudioArgs> a = plugin::studio::parseSetStudio(j, err);
    if (!a)
      return err;
    const std::optional<Studio> draft = studioFromJson(a->studio, err);
    if (!draft)
      return "setStudio: " + err;
    const std::optional<StudioConfig> next =
        studioApplied(b.config(), a->studio, a->deviceTrimMs, a->outputTrims,
                      plugin::studio::presentFacts(*draft, DetectedDevices()), err, a->deviceBufferFrames);
    if (!next)
      return "setStudio: " + err;
    if (!a->confirm)
    {
      std::vector<plugin::studio::Held> held = b.withStudio([](PortRegistry& reg, const StudioPortResolver& ports) {
        std::vector<plugin::studio::Held> out;
        for (const PortStatus& p : reg.snapshot())
          if (p.owner)
            if (const TableOutput* t = ports.table().output(portOrdinal(p.id)))
              out.push_back(plugin::studio::Held{t->name, *p.owner});
        return out;
      });
      if (const std::string loss = plugin::studio::lossText(next->studio, held); !loss.empty())
        return "setStudio: " + loss;
    }
    // Gate F fixes (H6, Note 6): the Apply of the recovery draft (the page sends outputTrims only from it, Commands.swift)
    // while the studio is refused carries the draft's input trims too: config.v2.json's, as the migration keeps them.
    const bool recovery = a->outputTrims.has_value() && !b.config().studioRefused.empty();
    StudioConfig applied = *next;
    if (recovery)
      applied.inputTrims = plugin::studio::recoveredInputTrims(b.config(), b.migratedDraft().inputTrims, applied.studio);
    // Saves, stops, remaps, restarts: the new generation makes OnIdle re-check the claims. Gate F #4: a save the file
    // system refuses changes nothing and refuses the command (the Hardware page keeps its draft for a retry).
    if (const std::string e = b.setConfig(applied, recovery); !e.empty())
      return "setStudio: " + e;
    mRecovery.reset();
    mStudioCheck.reset();
  }
  else if (cmd == "draftFromMigrated")
  {
    // M7 Task 18 (v8, F4): the refused studio's one recovery: a fresh migrated studio (config.v2.json's v2 keys; Phase G:
    // else an empty setup) with the backup's output trims, as a draft the page opens from studio.recovery; nothing is
    // applied.
    if (b.config().studioRefused.empty())
      return "draftFromMigrated: the studio is not refused";
    mRecovery = plugin::studio::recoveryJson(b.migratedDraft());
  }
  else if (cmd == "setTrimMs" || cmd == "setOutputTrim")
  {
    StudioConfig c = b.config();
    if (cmd == "setTrimMs")
    {
      if (!j.contains("value") || !j["value"].is_number())
        return "setTrimMs: \"value\" must be a number";
      const double v = j["value"].get<double>();
      if (!std::isfinite(v))
        return "setTrimMs: \"value\" must be finite";
      c.trimMs = std::clamp(v, -StudioConfig::kMaxTrimMs, StudioConfig::kMaxTrimMs);
    }
    else if (cmd == "setOutputTrim")
    {
      // M7 Task 17a: {port, scale, offset}; v0.1's {out: n} is es8.out<n> (Decision 38). Design §10: a level or Cv12
      // output of the studio (a gate has no trim).
      std::string err;
      const std::optional<plugin::routes::OutputTrimArgs> a = plugin::routes::parseSetOutputTrim(j, err);
      if (!a)
        return err;
      const StudioTable table(c.studio);
      const TableOutput* t = table.output(table.outputOrdinal(a->port));
      if (!t || t->kind == JackKind::Gate)
        return "setOutputTrim: " + a->port + " is not a level output of this studio";
      setStudioOutputTrim(c, a->port, a->scale, a->offset);   // by port name (clamped there)
    }
    // M7 review fix (Opus Tasks 7-9 #1): an edit that would break a valid explicit studio is refused with its text (the
    // bridge would keep it unsaved and stopped); a studio already refused takes any edit, since one may mend it.
    if (c.studioRefused.empty())
      if (const std::string e = studioEditRefusal(c); !e.empty())
        return cmd + ": " + e;
    // Saves, stops, remaps, restarts: the new generation makes OnIdle re-check the claims; a refused save changes nothing.
    if (const std::string e = b.setConfig(c); !e.empty())
      return cmd + ": " + e;
  }
  else if (cmd == "restart")
    b.restart();
  else
    return "unknown command \"" + cmd + "\"";
  return {};
}

plugin::routes::SavedStamp RackBridge::SavedState(std::string* lastLoad) const
{
  std::lock_guard<std::mutex> lock(mStateMutex);
  if (lastLoad)
    *lastLoad = mLastLoadSaved;
  return {plugin::routes::savedState(mState, mLabelFollowsTrack), mRoutesRecalls.load(std::memory_order_acquire)};
}

void RackBridge::MarkStateDirty()
{
#if defined VST3_API
  // iPlug2 has no call for this (it reports parameter edits only): the component handler's IComponentHandler2.
  if (Steinberg::Vst::IComponentHandler* handler = GetComponentHandler())
  {
    Steinberg::FUnknownPtr<Steinberg::Vst::IComponentHandler2> handler2(handler);
    if (handler2)
      handler2->setDirty(true);
  }
#elif defined AU_API
  // iPlug2's only public AUv2 notification of a state change: kAudioUnitProperty_PresentPreset's listeners. Whether Live
  // marks the set changed from it is checklist item C1's (M6 design §9).
  InformHostOfPresetChange();
#endif
}

bool RackBridge::PushTrigger()
{
  const uint32_t id = mInstanceId.load();
  Bridge& b = Bridge::shared();
  const uint32_t gen = b.generation();
  if (id == 0 || gen == 0)
  {
    mTriggerDirty = false;   // no timeline: the renderer's entry for the next one starts released
    return true;
  }
  Command c{};
  c.type = CommandType::ModTrigger;
  c.instanceId = id;
  c.generation = gen;
  c.flags = mTrigger.mask(mRoutesRecalls.load(std::memory_order_acquire));   // none once a state load let them go
  if (!b.controlRing(id).push(c))
  {
    b.countPushFailure(id);
    mTriggerDirty = true;   // OnIdle retries
    return false;
  }
  mTriggerDirty = false;
  return true;
}

bool RackBridge::OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData)
{
  // Counted like an OnIdle tick (mIdleTicks): the AUv2's off-main disposal runs AbortCalibration on the host's thread
  // while the editor may still be open, and a command (closeCalibration, openCalibration: a second AbortCalibration
  // and worker stop; a snapshot request reading the calibrator's progress while it is reset) must not run beside it.
  // A message in flight finishes before the destructor's abort; one that starts after the flag does nothing.
  const MainEntry entry(mIdleTicks);
  if (mRetired.load())
    return true;
  if (msgTag == kMsgTagCommand)
  {
    // A refused command sets commandError for the snapshots that follow; the next valid command clears it. M6: when the
    // saved state moved, whichever command moved it, the host is told (it then asks to save a set changed only here).
    // A state load between the two reads is not the command's (route_commands.h commandMovedState).
    const plugin::routes::SavedStamp before = SavedState();
    mCommandError = (pData && dataSize > 0) ? HandleCommand(std::string(static_cast<const char*>(pData), size_t(dataSize)))
                                            : std::string("malformed command: empty payload");
    std::string lastLoad;
    const plugin::routes::SavedStamp after = SavedState(&lastLoad);
    if (plugin::routes::commandMovedState(before, after, lastLoad))
      MarkStateDirty();
    PushSnapshot();
    return true;
  }
  if (msgTag == kMsgTagRequestSnapshot)
  {
    PushSnapshot();
    return true;
  }
  if (msgTag == kMsgTagEditorDetached)
  {
#if defined AU_API
    // The AUv2 never calls CloseWindow (IPlugAU_view_factory.mm:58-62 returns OpenWindow's view, nothing more), so
    // the editor closes when its root view leaves its superview or window, as iPlug2's own views do under AU_API
    // (IPlugWebViewEditorDelegate.mm:77-84; IGraphicsMac_view.mm:1057-1067). Not inside that AppKit call, though:
    // CloseWindow releases the controller whose view is being removed, so the close runs on a later turn of the
    // main queue, queued once per open (mCloseQueuedFor) and done only for the open that queued it (mEditorSerial).
    // Known limit, shared with iPlug2's IGraphics and WebView views: a view the host detaches and re-attaches on a
    // later turn of the main queue (after this close ran) comes back inert until the host asks for a new view.
    if (mEditorOpen.load() && mCloseQueuedFor != mEditorSerial)
    {
      const uint64_t serial = mEditorSerial;
      mCloseQueuedFor = serial;
      const std::shared_ptr<Lifeline> lifeline = mLifeline;
      dispatch_async(dispatch_get_main_queue(), ^{
        std::lock_guard<std::mutex> guard(lifeline->mutex);
        if (!lifeline->alive)
          return;
        if (mCloseQueuedFor == serial)
          mCloseQueuedFor = 0;
        if (serial != mEditorSerial || !mEditorOpen.load())
          return;   // reopened since (the new editor stays) or closed already
        if ([[(RackBridgeViewController*) mViewController view] window] != nil)
          return;   // the host put the view back in a window: still shown; a later detach queues again
        CloseWindow();
      });
    }
#endif
    return true;   // VST3 and the APP close through the host (removed()) and the app (WM_DESTROY)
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
      // Fix H3: the editor's size, both halves from one load (mEditorSize).
      const plugin::routes::EditorSize size = plugin::routes::unpackEditorSize(mEditorSize.load());
      j["editorSize"] = json::array({size.width, size.height});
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
#if defined AU_API
  // M6 (review 6-12 #3): the AUv2's dirty notification is kAudioUnitProperty_PresentPreset (MarkStateDirty), and iPlug2
  // answers a write of that property, and SetState's first step, with RestorePreset: the one factory preset, the state
  // MakeDefaultPreset recorded at construction. A host that wrote the property back after each editor edit would reset
  // the instance every time. That preset's chunk is refused here (0: RestorePreset reports failure and changes nothing
  // else); a saved set still loads, from SetState's own chunk right after. Choosing "Empty" from an AU preset menu no
  // longer resets the instance.
  if (const IPreset* preset = GetPreset(0); preset && &chunk == &preset->mChunk)
    return 0;
#endif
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
  std::optional<plugin::routes::EditorSize> loadedSize;   // fix H3: nullopt (legacy or junk): the default size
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
      loadedSize = plugin::routes::editorSizeFromJson(j, EditorSizeLimits());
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
  const bool accepted = loaded.has_value();   // fix H3: read after the commit below moves the state out
  if (accepted)
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    // A preset or an undo that changes the role releases the test level, as setRole does; the pass mPortsDirty runs
    // drops it from the wants and its shrink zeroes the output. A load that keeps the role keeps the level (if the
    // new ports use that output, wantedPorts() refuses "test" and the same shrink releases it).
    if (loaded->role != mState.role)
    {
      mTestOut.clear();
      mTestDirty = false;
    }
    mState = std::move(*loaded);
    mLabelFollowsTrack = follows;
    mLastLoadSaved = plugin::routes::savedState(mState, mLabelFollowsTrack);   // M6: a command's dirty check compares with it
    mPortErrors.clear();
    // M4 (design §3): the loaded routes restart (slew, quantizer) and fade in; the pass mPortsDirty runs publishes them.
    mRoutesRecalls.fetch_add(1, std::memory_order_release);
    // Under the mutex Save's commit takes (M3 design §13): a calibration result is placed wholly before this load or
    // refused after it.
    InvalidateCalibration(plugin::cal::kStateLoaded);
    // OnIdle claims the loaded ports and re-sends ClockPorts. Raised inside this scope, before the unlock exposes the
    // loaded state (Codex fix E2): on the AUv2 this runs on a host state thread, and a PushRoutes retry on main that
    // captures these routes and the bumped recall count under mStateMutex then always sees the flag and defers to the
    // pass, never publishing them with the old mLastSettings (and spending the recall's resetState on that bank).
    // VST3 and APP load on main, between OnIdle ticks: the order is moot there, and kept the same.
    mPortsDirty.store(true);
    // Fix H3: the set's editor size (the default for a state saved without one); only with an accepted payload.
    mEditorSize.store(plugin::routes::packEditorSize(loadedSize.value_or(plugin::routes::EditorSize{PLUG_WIDTH, PLUG_HEIGHT})));
  }
  // The VST3's setState: in iPlug2's size before the host's getSize on the next attach. Not while an editor is open (review
  // m1): its window keeps its size, and getSize keeps reporting it; CloseEditor applies the loaded size for the next open.
  if (accepted && [NSThread isMainThread] && !mEditorOpen.load())
    ApplyEditorSize();
  if (!accepted)
  {
    // The parameters alone were loaded (the instance state refused, or of an unknown version): still a state load,
    // which always ends a run (design §13), under the same mutex.
    std::lock_guard<std::mutex> lock(mStateMutex);
    InvalidateCalibration(plugin::cal::kStateLoaded);
    mPortsDirty.store(true);   // as above
  }
  return pos;
}

// ---------------------------------------------------------------------------------------------------------
// Editor

void* RackBridge::OpenWindow(void* pParent)
{
  // Counted for the whole call (mIdleTicks, as OnMessage): a reopen ends the panel through CloseWindow ->
  // AbortCalibration, and the AUv2's off-main disposal runs its own abort on the host's thread. Counted before the
  // flag is read, so the destructor waits for this open to finish, or this open sees the flag and opens nothing (no
  // view for a plug-in being disposed of).
  const MainEntry entry(mIdleTicks);
  if (mRetired.load())
    return nullptr;
  // A host that asks for a second view while one is open (an AU host may re-query kAudioUnitProperty_CocoaUI, or
  // close the view and create a new one before the queued close in OnMessage runs) gets the old controller
  // released first: its weak references turn nil, so the old view can no longer send detaches (or commands) that
  // would close this new editor. VST3 pairs attached()/removed(), so it never gets here with an editor open. As a
  // side effect the test level is disarmed on reopen (CloseWindow), as the M2 checklist expects. CloseEditor, not
  // CloseWindow: this entry is already counted and admitted, so the close runs whole even when the AUv2's off-main
  // disposal sets mRetired meanwhile (CloseWindow would return at its retired check and the assignment below would
  // leak the old controller with its delegate pointing here). The disposal waits for this entry, so its own abort
  // and controller hand-off come after.
  if (mEditorOpen.load())
    CloseEditor();
  // Retired during the close: open nothing (the disposal hands off only a controller that is open when it runs).
  if (mRetired.load())
    return nullptr;
  // Each instance owns its library: rescan here so a table another instance imported shows up (main thread, before
  // the first snapshot). The filled tables and the remembered load failures go with it, and the settings are
  // rebuilt: a table missing before may be there now (PushRoleSettings reloads by name and pushes only a change).
  mCalibrations.rescan();
  mTables.clear();
  mTableErrors.clear();
  mSidecars.clear();
  mSettingsDirty = true;
  PLATFORM_VIEW* platformParent = (PLATFORM_VIEW*) pParent;
  auto* vc = [[RackBridgeViewController alloc] initWithEditorDelegateAndBundleID: this : GetBundleID()];
  mViewController = vc;
#if defined AU_API
  ++mEditorSerial;   // a close queued for an earlier open no longer matches (OnMessage, kMsgTagEditorDetached)
#endif
  // Open before the first vc.view access: that loads the view, and viewDidLoad sends kMsgTagRequestSnapshot, which
  // PushSnapshot would drop while mEditorOpen is false.
  mEditorOpen.store(true);
  ApplyEditorSize();   // fix H3: a size loaded on the AUv2's state thread since the last idle tick
  vc.view.frame = MAKERECT(0.f, 0.f, (float) GetEditorWidth(), (float) GetEditorHeight());
  [platformParent addSubview:vc.view];

  OnUIOpen();
  if (mLogSnapshots)
    appendSnapshotLog(HostLine("open", SteadyClock::now()));   // C18 diagnostics

  return vc.view;
}

void RackBridge::CloseWindow()
{
  // Idempotent: the paths that close the editor (VST3 removed(), the APP's WM_DESTROY, the AUv2 detach queued in
  // OnMessage, the destructor) may meet one that already did; the first releases the controller, the others return.
  if (!mEditorOpen.load())
    return;
  // Counted like every main entry that reaches the calibration (OnIdle, OnMessage, OpenWindow, OnUIOpen). The
  // destructor's own close on main comes before mRetired; after the flag, an AUv2 close (the queued one) leaves the
  // editor to the destructor, which hands the controller to the main queue.
  const MainEntry entry(mIdleTicks);
  if (mRetired.load())
    return;
  if (mLogSnapshots)
    appendSnapshotLog(HostLine("close", SteadyClock::now()));   // C18 diagnostics: the host closed the view
  CloseEditor();
}

void RackBridge::CloseEditor()
{
  if (!mEditorOpen.load())
    return;
  // Closing the editor ends the calibration panel (design §6): nothing would show the run. Every host's close comes
  // through here: VST3 removed(), the APP's WM_DESTROY, the AUv2's queued close after the view's detach
  // (kMsgTagEditorDetached, OnMessage), the destructor on main (all via CloseWindow) and a reopen (OpenWindow).
  RackBridgeViewController* controller = (RackBridgeViewController*) mViewController;   // +1 from OpenWindow
  // Codex review (M4 fixes): first the editor's pending edits, while its delegate still reaches us: a slider's typed,
  // unsubmitted draft and an open drag (PendingDrafts, RackBridgeState.flushPendingEdits). On VST3 removed() this
  // comes before the views disappear, so their onDisappear apply would send into the dropped delegate below. Not on
  // the destructor's close (mDisposing): nothing is sent into a plug-in being destroyed.
  if (!mDisposing)
    [controller flushPendingEdits];
  if (!mDisposing && mTrigger.held != 0)
  {
    mTrigger.held = 0;   // M6: nothing would show a held Trigger button: let go of it
    PushTrigger();
  }
  AbortCalibration("", true);
  EndTrim("", true);   // M4: nothing would show the trim run either
  CocoaEditorDelegate::CloseWindow();      // forgets mViewController
  mEditorOpen.store(false);
  ApplyEditorSize();   // fix H3: a size loaded while the editor was open is the next open's (and the next getSize's)
  // Dropped before the release, as the off-main dispose does: a controller something else still holds sends
  // nothing to this plug-in once it is closed (or freed).
  [controller dropEditorDelegate];
  [controller release];
  {
    // Closing the editor releases the test level: nothing would show it is armed.
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (!mTestOut.empty())
    {
      mTestOut.clear();
      mTestDirty = false;
      mPortsDirty.store(true);   // the pass drops "test" from the wants; its shrink zeroes the output
    }
  }
}

void RackBridge::OnParentWindowResize(int width, int height)
{
  // Fix H3 (the Live checklist, E18 step 4): iPlug2's VST3 onSize only calls this, so the size was never kept. Clamped to
  // the limits the view's checkSizeConstraint gave the host (config.h's, ConstrainEditorResize), it becomes iPlug2's size
  // (the next getSize) and the one the next save writes.
  ConstrainEditorResize(width, height);
  SetEditorSize(width, height);
  mEditorSize.store(plugin::routes::packEditorSize({width, height}));
  auto* vc = (RackBridgeViewController*) mViewController;
  vc.view.frame = MAKERECT(0.f, 0.f, (float) width, (float) height);
}

void RackBridge::ApplyEditorSize()
{
  const plugin::routes::EditorSize size = plugin::routes::unpackEditorSize(mEditorSize.load());
  if (size.width != GetEditorWidth() || size.height != GetEditorHeight())
    SetEditorSize(size.width, size.height);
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
  const MainEntry entry(mIdleTicks);   // the editor's first snapshot reads the calibration: as OnMessage
  if (mRetired.load())
    return;
  Plugin::OnUIOpen();   // sends the parameter values (onParamChangeUI)
  PushSnapshot();
}

// ---------------------------------------------------------------------------------------------------------
// Calibration (M3 design §5, §7, §8). Main thread, except CalibrationSink::set (worker) and the AUv2's off-main
// disposal (the destructor's AbortCalibration, under the lifeline mutex, after the last OnIdle tick and editor message).

// Shared by the worker's sink and main. `latencySeconds` is Bridge::outputLatencySeconds(), read on main right before
// each level is published (a buffer-size change keeps the generation, so the run must follow it) and stored before
// that level's state reads Published: the worker reads it after it saw its level published and never takes the
// bridge mutex.
struct RackBridge::CalibrationLink
{
  std::atomic<double> latencySeconds{0.0};
};

// One level the sink asked for (the Codex interleaving review's timed-out request): shared by the sink (worker), its
// hop to main and the panel's owed level (mCal.level). Its state leaves Pending once: main moves it to Claimed just
// before the control-ring push, then to Published (or back to Pending when the ring is full: still owed); the sink
// moves it to Expired when it gives up (its deadline, or the cancel). Both moves out of Pending are one CAS, so a
// level the sink reported as failed (the run then ends SinkFailed) is never published later, by its hop or by
// OnIdle's retry of an owed level, and a level main published is never reported as failed. Claimed lasts one push on
// main (microseconds): the sink past its deadline polls on until it is Published or Pending again.
struct RackBridge::CalibrationLevel
{
  enum : int { kPending, kClaimed, kPublished, kExpired };
  explicit CalibrationLevel(double v) : volts(v) {}
  const double volts;
  std::atomic<int> state{kPending};
  bool pending() const { return state.load(std::memory_order_acquire) == kPending; }
  // Main: Pending -> Claimed right before the push; false once the sink gave up on it.
  bool claim()
  {
    int expected = kPending;
    return state.compare_exchange_strong(expected, kClaimed, std::memory_order_acq_rel);
  }
  // Any thread: Pending -> Expired; false while main pushes it (Claimed) or once it is Published.
  bool expire()
  {
    int expected = kPending;
    return state.compare_exchange_strong(expected, kExpired, std::memory_order_acq_rel);
  }
};

// The calibrator's LevelSink. set() runs on the worker: it hops to main with a new CalibrationLevel
// (PushCalibrationLevel) and waits until main reports it on the control ring, polling the cancel flag every
// millisecond: AbortCalibration's mCalWorker.stop() on main sets it and waits for the loop, so the sink must return
// without main. A level main cannot publish within kTimeoutSeconds (the lease never current, the ring full every tick)
// is expired, then the run ends as sinkFailed; the expiry and main's publication exclude each other (CalibrationLevel).
class RackBridge::CalibrationSink final : public bridge::LevelSink
{
public:
  static constexpr double kTimeoutSeconds = 2.0;
  // trim (M4): the input trim run's sink: the same wait, its levels go to PushTrimLevel.
  CalibrationSink(RackBridge& plugin, std::shared_ptr<CalibrationLink> link, uint64_t session, bool trim = false)
  : mPlugin(plugin), mLink(std::move(link)), mSession(session), mTrim(trim)
  {
  }
  bool set(double volts, const std::atomic<bool>& cancelled) override
  {
    const auto level = std::make_shared<CalibrationLevel>(volts);
    RackBridge* plugin = &mPlugin;
    const uint64_t session = mSession;
    if (mTrim)
      mPlugin.OnMain([plugin, level, session] { plugin->PushTrimLevel(level, session); });
    else
      mPlugin.OnMain([plugin, level, session] { plugin->PushCalibrationLevel(level, session); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(kTimeoutSeconds);
    for (;;)
    {
      if (level->state.load(std::memory_order_acquire) == CalibrationLevel::kPublished)
        return true;
      if (cancelled.load(std::memory_order_acquire))
      {
        // The abort that cancelled the run has advanced the session and invalidated the slot's queued levels before
        // it stopped this worker: the hop does nothing. Expired anyway, so the level's own state says it too.
        level->expire();
        return false;
      }
      if (std::chrono::steady_clock::now() > deadline && level->expire())
        return false;   // given up: its hop, or OnIdle's retry, finds it expired and publishes nothing
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  double latencySeconds() const override { return mLink->latencySeconds.load(std::memory_order_acquire); }

private:
  RackBridge& mPlugin;
  std::shared_ptr<CalibrationLink> mLink;
  const uint64_t mSession;
  const bool mTrim;
};

bool RackBridge::CalibrationSweeping() const
{
  // Main's own record, not the calibrator's phase: an accepted Start reads listen until the worker finishes the
  // window it is in, and a finished run reads its end until OnCalibrationOver runs (plugin::cal::sweepActive).
  plugin::cal::SweepFacts f;
  f.calibrator = mCalibrator != nullptr;
  f.held = mCal.held;
  f.aborted = mCal.aborted;
  f.result = mCal.outcome.has_value();
  f.accepted = !mCal.name.empty();
  return plugin::cal::sweepActive(f);
}

void RackBridge::AbortCalibration(const std::string& reason, bool close)
{
  if (mCal.voice == 0)
    return;   // no panel: nothing to end (closeCalibration with nothing open, CloseWindow)
  // Every calibration level of this run already on the control ring is dropped at the io thread's pop (its
  // invalidation stamp is now stale): Cancel never lets a queued level land after the abort. First, before the
  // session advances and the worker is joined, so a level drained during the join is dropped too. (Id 0, a failed
  // attach, is inert; the destructor's call comes before its mInstanceId exchange, so the id is still live there.)
  Bridge::shared().invalidateCalibrationLevels(mInstanceId.load());
  ++mCal.session;     // queued hops (levels, the worker's end, the permission answer) now do nothing
  mCalWorker.stop();  // cancel, then wait for the loop and its `done`; the sink returns within a millisecond
  Bridge& b = Bridge::shared();
  // M4 (Codex round 3 #2): the output hold goes before the measurement hold is given back, so no other run's hold
  // change follows it (its routes fade back in once a bank without the flag binds); an unacknowledged mute too.
  mCal.muteOwed = false;
  if (mCal.routeHeldOut)
  {
    b.setOutputHeld(*mCal.routeHeldOut, false);
    mCal.routeHeldOut.reset();
  }
  if (mCal.held)
  {
    b.inputCapture().stop();
    b.endCalibration(mInstanceId.load());
    mCal.held = false;
  }
  mCal.listenUid.clear();
  mCal.listenChannel = 0;
  mCal.asking = false;
  if (mCal.level)
    mCal.level->expire();   // an owed level is never published after the abort
  mCal.level.reset();
  mCal.levelOwed = false;
  if (mCal.muted)
  {
    // The flag clears: a new grant (CalibrationFence changes), then the settings without it once the renderer reports
    // that grant (the next ports pass, from OnIdle). The VoiceProducer resyncs the voice at its note, replacing the
    // calibrator's last level; a level of this run still on the control ring carries a stale invalidation stamp and
    // is dropped at its pop; one already applied is replaced by the resync.
    mCal.muted = false;
    mPortsDirty.store(true);
  }
  if (close)
  {
    mCalibrator.reset();
    mCalSource.reset();
    mCalSink.reset();
    mCalLink.reset();
    const uint64_t session = mCal.session;
    mCal = CalibrationPanel{};
    mCal.session = session;
    return;
  }
  mCal.aborted = true;
  mCal.outcome.reset();
  mCal.error = reason;
  mCal.errorDetail.clear();
}

void RackBridge::CheckCalibrationRun()
{
  if (!mCal.held)
    return;
  bool voiceRole = false;
  int voices = 0;
  std::optional<PortId> chosen;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    voiceRole = mState.role == Role::Voice;
    voices = mState.voice.voices;
    chosen = Ports().output(mState.voice.slots[size_t(mCal.voice - 1)].pitchPort);   // M7: the name, resolved
  }
  const std::optional<PortId> claimed = Claimed("pitch" + std::to_string(mCal.voice));
  if (const char* code = plugin::cal::runCheck(voiceRole, voices, mCal.voice, chosen, claimed, mCal.port))
    AbortCalibration(code, false);
}

void RackBridge::RequestMicrophoneThenListen(const std::string& uid, int channel)
{
  // The host owns the prompt and the grant (TCC is per responsible process: Live; the APP is its own). Asked here, at
  // the first Start listening, never at load: the constructor, the output proc and openCalibration never touch
  // AVCaptureDevice (M3's only use; setListenInput its only caller). M4's two: ServiceInputs (OnIdle, only after
  // inputsNeedMic) and RequestMicrophoneForInputs (decision 16).
  switch (plugin::cal::micAction((long) [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]))
  {
    case plugin::cal::MicAction::Start:
      StartListening(uid, channel);
      return;
    case plugin::cal::MicAction::Refuse:
      // Denied or restricted: no capture may run. The one abort path stops an earlier listen's worker and capture,
      // clears the mute and gives the hold back before the panel shows permissionDenied; Retry takes the voice again.
      AbortCalibration(plugin::cal::kPermissionDenied, false);
      return;
    case plugin::cal::MicAction::Ask:
      break;
  }
  mCal.asking = true;
  mCal.error.clear();
  mCal.errorDetail.clear();
  const uint64_t session = mCal.session;
  const std::shared_ptr<Lifeline> lifeline = mLifeline;
  const std::string device = uid;   // copied into the blocks (ARC is off; a C++ object in a block is copied with it)
  [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
    // Any thread (TCC's): the answer goes to main, always through the queue (never inline, even if TCC answers on
    // main), where the panel lives; a panel closed, aborted or reopened meanwhile, or a plug-in disposed of (VST3 and
    // the APP on main, the AUv2 possibly on the host's thread: the destructor advances the session and clears
    // `alive` under this mutex), has another session or is gone, and the answer does nothing.
    dispatch_async(dispatch_get_main_queue(), ^{
      std::lock_guard<std::mutex> guard(lifeline->mutex);
      if (!lifeline->alive || session != mCal.session)
        return;
      mCal.asking = false;
      // The answer can take minutes: a state load, a restart or an export meanwhile has ended the run (aborted, the
      // hold given back), and nothing starts.
      if (!ValidateCalibration(true))
      {
        PushSnapshot();
        return;
      }
      if (granted)
        StartListening(device, channel);
      else
        AbortCalibration(plugin::cal::kPermissionDenied, false);   // as the Refuse branch above
      PushSnapshot();
    });
  }];
}

bool RackBridge::ValidateCalibration(bool withStatus)
{
  if (!mCal.held)
    return false;
  Bridge& b = Bridge::shared();
  if (b.generation() != mCal.generation)
  {
    AbortCalibration(plugin::cal::kDeviceRestarted, false);
    return false;
  }
  CheckCalibrationRun();   // the role and the voice's pitch port as they are now: roleChanged, portLost
  if (!mCal.held)
    return false;
  const char* why = nullptr;
  if (mCalEpoch.load(std::memory_order_acquire) != mCal.epoch)
  {
    // Something that ends a run happened since TakeCalibration, even if it was undone before this check (a state
    // load and back, a deactivation and a reactivation, an export, a port moved and back): its reason.
    why = mCalEpochCause.load(std::memory_order_relaxed);
    if (!why)
      why = plugin::cal::kStateLoaded;
  }
  else if (!mGate.active() || b.suspended(mInstanceId.load()))
    why = plugin::cal::kSuspended;         // deactivated (the AU's bypass calls OnActivate(false)), or still suspended
  else if (withStatus && b.status().state != bridge::ClientState::Running)
    why = plugin::cal::kBridgeStopped;
  if (why)
  {
    AbortCalibration(why, false);
    return false;
  }
  return true;
}

void RackBridge::InvalidateCalibration(const char* cause) noexcept
{
  // Any thread (render, the AU's state thread, main): two lock-free atomic stores. The reason first, so a reader that
  // sees the new epoch (acquire) sees this reason or a later one.
  mCalEpochCause.store(cause, std::memory_order_relaxed);
  mCalEpoch.fetch_add(1, std::memory_order_release);
}

int RackBridge::CalibrationFence() const
{
  return mCal.muted ? mCal.voice : 0;
}

bool RackBridge::CalibrationMuteInForce(const std::vector<Held>& wanted)
{
  return mCal.muted && LeaseCurrent(wanted) && mHaveLastSettings && mLastSettings.generation == mCal.generation
         && mLastSettings.revision == mClaimRevision && mLastSettings.voice[size_t(mCal.voice - 1)].calibrating;
}

std::string RackBridge::TakeCalibration(int voice)
{
  Bridge& b = Bridge::shared();
  const uint32_t id = mInstanceId.load();
  plugin::cal::OpenFacts f;
  f.noDevice = mNoDevice;
  f.instanceId = id;
  f.voice = voice;
  // The output client's token before the facts (the bridge's status among them): a teardown that begins after this
  // read refuses Save's commit (Bridge::clientInvalidations).
  const uint32_t clientToken = b.clientInvalidations();
  std::optional<PortId> chosen;   // M7: the state's pitch port, resolved
  std::string label;
  uint64_t epoch;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    // The epoch inside the lock, with the state it goes with: a state load (UnserializeState bumps under this mutex)
    // lands wholly before this read or wholly after it, so a concurrent AU state load cannot leave the panel on the
    // loaded state with the pre-load epoch (a spurious stateLoaded abort). Anything that invalidates the facts read
    // below bumps it after this load, and the run's first check ends it.
    epoch = mCalEpoch.load(std::memory_order_acquire);
    f.voiceRole = mState.role == Role::Voice;
    f.voices = mState.voice.voices;
    chosen = Ports().output(mState.voice.slots[size_t(voice - 1)].pitchPort);
    label = mState.label;
  }
  const std::optional<PortId> claimed = Claimed("pitch" + std::to_string(voice));
  f.pitchClaimed = claimed && claimed == chosen && Ports().carriesLevels(*claimed);
  if (f.pitchClaimed)   // M7 Task 17a (design §10): a Cv12 port is no calibration target
    if (const TableOutput* t = Ports().table().output(portOrdinal(*claimed)); t && t->kind == JackKind::Cv12)
      f.pitchCv12 = t->name;
  if (id != 0 && !mNoDevice)
  {
    const bridge::BridgeStatus st = b.status();
    f.bridgeRunning = st.state == bridge::ClientState::Running;
    if (st.calibration)
      f.holder = plugin::cal::Hold{st.calibration->instanceId, st.calibration->voice, st.calibration->label};
  }
  f.active = mGate.active() && !b.suspended(id);   // deactivated, bypassed, or an offline render's suspension not yet lifted
  f.sweepingVoice = CalibrationSweeping() ? mCal.voice : 0;
  // OnIdle has caught up with every edit and generation: a run opened before a pending ports pass (another voice's
  // port edited, an AU state load) or a generation OnIdle has not handled yet would end on the next tick
  // (voicesChanged, deviceRestarted) right after Calibrate. Refused instead; the pass is at most a tick away.
  f.settled = !mPortsDirty.load() && b.generation() == mSeenGeneration;
  if (std::string refusal = plugin::cal::openRefusal(f); !refusal.empty())
    return refusal;
  AbortCalibration("", true);   // a panel already open (listening, an unsaved result, aborted) closes
  bridge::CalibrationHold holder;
  if (!b.tryBeginCalibration(id, voice, label, &holder))   // another instance took it since the status above, or no live slot
    return plugin::cal::beginRefusal({holder.instanceId, holder.voice, holder.label});
  mCal.voice = voice;
  mCal.port = *claimed;
  mCal.generation = b.generation();
  mCal.clientInvalidations = clientToken;
  mCal.epoch = epoch;
  mCal.held = true;
  // M4 (design §5, Codex round 1 #10): the voice's routes fade out first. Its pitch output is held (the io thread fades
  // every route reaching it); OnIdle sets the mute once the io thread acknowledged that, so the mute's grant (which
  // fences the old bank) and every calibration level (which needs the mute in force) come after the fade.
  mCal.routeHeldOut = mCal.port;
  mCal.routeHold = b.setOutputHeld(mCal.port, true);
  mCal.muteOwed = true;
  ++mCal.session;
  mCal.inputs = CalibrationInputs();
  // The mute is a new grant (CalibrationFence): the ports pass after OnIdle sets it pushes it, then the settings with
  // the flag once the renderer reports it.
  mPortsDirty.store(true);
  return {};
}

std::vector<plugin::SnapshotData::Calibration::Input> RackBridge::CalibrationInputs() const
{
  // Property queries only: no microphone prompt.
  std::vector<plugin::SnapshotData::Calibration::Input> inputs;
  for (const bridge::InputDeviceInfo& in : Bridge::shared().inputDevices())
    inputs.push_back({in.name, in.uid, in.channelNames});
  return inputs;
}

void RackBridge::StartListening(const std::string& uid, int channel)
{
  Bridge& b = Bridge::shared();
  // As AbortCalibration's first step: a worker is stopped and replaced here outside the one abort path, so every
  // calibration level of the slot still on the control ring is dropped at its pop (its invalidation stamp is now
  // stale), before the worker is joined and before the new run's first level is stamped (it carries the new count).
  b.invalidateCalibrationLevels(mInstanceId.load());
  mCalWorker.stop();   // the previous listen loop (setListenInput refuses a held panel with an accepted sweep)
  mCalibrator.reset();
  mCalSource.reset();
  mCalSink.reset();
  ++mCal.session;      // the stopped worker's `done` hop and its level hops do nothing
  mCal.aborted = false;
  mCal.outcome.reset();
  mCal.error.clear();
  mCal.errorDetail.clear();
  if (mCal.level)
    mCal.level->expire();
  mCal.level.reset();
  mCal.levelOwed = false;
  std::string err;
  if (!b.inputCapture().start(uid, uint32_t(channel), err))   // stops a running capture first
  {
    mCal.listenUid.clear();
    mCal.listenChannel = 0;
    mCal.error = plugin::cal::kCaptureFailed;
    mCal.errorDetail = err;
    return;
  }
  mCal.listenUid = uid;
  mCal.listenChannel = channel;
  mCalLink = std::make_shared<CalibrationLink>();
  mCalLink->latencySeconds.store(b.outputLatencySeconds(), std::memory_order_release);
  mCalSink = std::make_unique<CalibrationSink>(*this, mCalLink, mCal.session);
  mCalSource = std::make_unique<bridge::CaptureSource>(b.inputCapture());
  mCalibrator = std::make_unique<bridge::Calibrator>(*mCalSink, *mCalSource, mCalClock);
  const uint64_t session = mCal.session;
  // `done` runs on the worker queue: it only queues a hop (never waits on main: stop() may be waiting there).
  mCalWorker.run(*mCalibrator, [this, session] { OnMain([this, session] { OnCalibrationOver(session); }); });
}

void RackBridge::OnCalibrationOver(uint64_t session)
{
  if (session != mCal.session || !mCalibrator)
    return;   // the run was ended from main (abort, cancel, a new input): already handled
  // The worker's loop is over: no level of it is published after this point. A level its sink gave up on is expired
  // already (its hop, queued before this one, did nothing); one still owed is dropped here.
  if (mCal.level)
    mCal.level->expire();
  mCal.level.reset();
  mCal.levelOwed = false;
  // The worker ended before this hop ran: a state load, an export, a restart or a port change in between has ended the
  // run (design §13: every continuation checks), and no obsolete Result or reason is published over it.
  if (!ValidateCalibration(true))
  {
    PushSnapshot();
    return;
  }
  const bridge::CalibrationProgress p = mCalibrator->progress();
  if (p.phase == bridge::CalPhase::Result)
  {
    // Nothing more to hear: the capture stops. The hold and the mute stay until Save or Discard. As at every stop
    // outside AbortCalibration, the slot's queued calibration levels are invalidated first (the loop is over: none of
    // them is still needed; the voice stays muted until Save or Discard, whose abort resyncs it).
    mCal.outcome = mCalibrator->outcome();
    Bridge::shared().invalidateCalibrationLevels(mInstanceId.load());
    Bridge::shared().inputCapture().stop();
    mCal.listenUid.clear();
    mCal.listenChannel = 0;
    PushSnapshot();
    return;
  }
  // The calibrator's own end: noSignal, unsteady, notTracking, drifting, driftReference, overruns, sinkFailed,
  // tooFewNotes, unsupportedRate, or inputLost (the capture's device lost or its rate changed).
  const char* why = bridge::abortReasonName(p.abort);
  AbortCalibration(*why ? why : "inputLost", false);
  PushSnapshot();
}

void RackBridge::PushCalibrationLevel(std::shared_ptr<CalibrationLevel> level, uint64_t session)
{
  if (session != mCal.session || !mCal.held)
    return;   // a level from a worker that was stopped: never pushed
  if (!level->pending())
    return;   // its sink gave up on it (expired): never pushed; the run ends sinkFailed (OnCalibrationOver)
  mCal.level = std::move(level);
  mCal.levelOwed = true;
  FlushCalibrationLevel();
}

bool RackBridge::FlushCalibrationLevel()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0 || !mCal.levelOwed || !mCal.held || !mCalLink || !mCal.level)
    return true;   // nothing owed: no allocation on an idle tick
  if (!mCal.level->pending())
  {
    // The sink gave up on it while it was owed (the lease not current, the ring full for 2 s): never published.
    mCal.level.reset();
    mCal.levelOwed = false;
    return true;
  }
  // The level's stamp first (Task 8): the slot's suspension count, read before the checks. Every suspension counts
  // after its epoch bump (an offline block bumps before the gate suspends, OnActivate(false) before it records the
  // deactivation), so a count that includes one comes with its bump and the check below ends the run; a later
  // suspension, lifted before the io thread drains or not, moves the count off this stamp and the level is discarded.
  Bridge& b = Bridge::shared();
  const uint16_t stamp = uint16_t(b.suspensions(id));
  // Every publication checks what OnIdle checks first: this hop may run between an offline block (or a deactivation,
  // an AU bypass) and OnIdle's next tick, and a suspended instance's control levels would still reach the rack. A
  // new generation, a role or port change end the run here too (a level asked for before a restart never lands
  // under the new grant).
  if (!ValidateCalibration(false))
    return true;
  std::vector<Held> wanted;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    wanted = WantedPorts().ports;
  }
  // PushTestLevel's rules (the claimed port is the run's, the lease in force current for these wants), plus the mute
  // in force (CalibrationMuteInForce: the grant made with it reported, the settings under it carrying it). Until then
  // the level stays owed and OnIdle retries.
  const uint32_t gen = b.generation();
  const std::optional<PortId> port = Claimed("pitch" + std::to_string(mCal.voice));
  if (!port || *port != mCal.port || !CalibrationMuteInForce(wanted))
    return true;
  Command c{};
  c.type = CommandType::SetCv;
  // Raw: the table is measured on the raw output, the trim never applies to a calibration level. Calibration: the io
  // thread discards it if it pops it for a suspended slot (an export or a deactivation after this check), or after an
  // abort invalidated the slot's calibration levels (AbortCalibration's first step).
  c.flags = kSetCvRaw | kSetCvCalibration;
  c.portMask = stamp;   // kSetCvCalibration's suspension stamp (command.h)
  c.invalidationStamp = b.calibrationInvalidations(id);   // dropped at its pop if an abort came after this push
  c.instanceId = id;
  c.generation = gen;
  c.revision = mClaimRevision;
  c.port = *port;
  c.value = float(mCal.level->volts * kFsPerVolt);
  c.slewMs = 0.0;
  // The sink may give up on the level at any moment: one CAS decides. Claimed, it is main's until it is published or
  // handed back below; expired, it is never pushed.
  if (!mCal.level->claim())
  {
    mCal.level.reset();
    mCal.levelOwed = false;
    return true;
  }
  if (!b.controlRing(id).push(c))
  {
    mCal.level->state.store(CalibrationLevel::kPending, std::memory_order_release);   // still owed: OnIdle retries
    b.countPushFailure(id);
    return false;
  }
  mCal.levelOwed = false;
  // The timing in force now (Task 8's accessor; a buffer-size change keeps the generation), before Published: the
  // worker computes this step's settle from it once it sees the level published.
  mCalLink->latencySeconds.store(b.outputLatencySeconds(), std::memory_order_release);
  mCal.level->state.store(CalibrationLevel::kPublished, std::memory_order_release);
  mCal.level.reset();
  return true;
}

void RackBridge::FillCalibrationSnapshot(plugin::SnapshotData& d, const bridge::BridgeStatus& st)
{
  using Cal = plugin::SnapshotData::Calibration;
  Cal& c = d.calibration;
  if (st.calibration)   // any instance's run in this process (Task 8): the other Voice rows' caption
    c.holder = Cal::Holder{st.calibration->instanceId, st.calibration->voice, st.calibration->label};
  if (mShownTable)
  {
    const std::vector<std::string> names = mCalibrations.names();
    if (std::find(names.begin(), names.end(), *mShownTable) != names.end())
    {
      Cal::Library l;
      l.name = *mShownTable;
      if (const CalibrationSidecar* sc = SidecarOf(l.name))
      {
        l.imported = false;
        l.outputPort = sc->outputPortName.empty() ? std::nullopt : std::optional<std::string>(sc->outputPortName);
        l.date = sc->date;
        l.a4 = sc->a4;
        l.trackedLo = sc->trackedLo;
        l.trackedHi = sc->trackedHi;
        l.driftCents = sc->driftCents;
        l.absent = int(sc->absent.size());
        l.warnings = sc->warnings;
        std::vector<std::pair<double, double>> voltsHz;
        for (const CalibrationSidecar::Point& p : sc->points)
        {
          voltsHz.emplace_back(p.volts, p.hz);
          l.worstCents = std::max(l.worstCents, std::fabs(p.residualCents));
        }
        l.points = plugin::cal::sidecarCurve(voltsHz, sc->a4);
      }
      c.library = std::move(l);
    }
  }
  if (mCal.voice == 0)
    return;
  c.voice = mCal.voice;
  c.asking = mCal.asking;
  c.inputs = mCal.inputs;
  c.error = mCal.error;
  c.errorDetail = mCal.errorDetail;
  std::optional<bridge::CalibrationProgress> p;
  if (mCalibrator)
    p = mCalibrator->progress();
  c.phase = plugin::cal::shownPhase(mCal.aborted, p ? bridge::calPhaseName(p->phase) : nullptr, CalibrationSweeping());
  if (!mCal.listenUid.empty())
  {
    Cal::Listen l;
    l.uid = mCal.listenUid;
    l.channel = mCal.listenChannel;
    if (p)
    {
      l.level = p->level;
      l.hz = p->hz;
      l.clarity = p->clarity;
      l.state = bridge::listenStateName(p->listen);
    }
    // Since the last snapshot (the logging line, once a second, takes them too and shortens one meter window).
    for (const float peak : Bridge::shared().inputCapture().core().takePeaks())
      l.peaks.push_back(double(peak));
    c.listen = std::move(l);
  }
  if (p && p->of > 0)
    c.sweep = Cal::Sweep{p->step, p->of, p->volts, p->sweepHz, plugin::cal::thinPoints(p->points, plugin::cal::kMaxCurvePoints),
                         p->driftCents};
  if (mCal.outcome)
  {
    const CalibrationResult& r = mCal.outcome->result;
    Cal::Result res;
    res.firstNote = r.firstNote;
    res.lastNote = r.lastNote;
    res.worstCents = r.worstResidualCents;
    res.driftCents = r.driftCents;
    res.trackedLo = r.trackedLo;
    res.trackedHi = r.trackedHi;
    for (const AbsentNote& a : r.absent)
      res.absent.push_back({a.note, absentReasonName(a.reason), a.volts});
    res.warnings = bridge::warningNames(mCal.outcome->warnings);
    c.result = std::move(res);
  }
}

// ---------------------------------------------------------------------------------------------------------
// M4: the inputs (design §4, §8). Main thread.

void RackBridge::ServiceInputs()
{
  Bridge& b = Bridge::shared();
  plugin::routes::InputsFacts f;
  f.noDevice = mNoDevice;
  f.hardwareRequested = mHardwareRequested;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    f.wanted = plugin::routes::inputsRead(mState, Ports());
  }
  if (mInputsRequested)
    f.wanted |= 0x0Fu;   // requestInputs: every input, until the latch is on
  f.asking = mInputsAsking;
  f.denied = mInputsDenied;
  if (f.wanted == 0 || f.noDevice || !f.hardwareRequested || f.asking || f.denied)
    return;   // nothing asks: no bridge read on an idle tick
  f.latchOn = b.inputsEnabled();
  if (f.latchOn)
  {
    mInputsRequested = false;   // served (by this instance or another)
    return;
  }
  f.allowed = b.config().inputsAllowed;
  if (!f.allowed)
    mInputsRequested = false;   // the switch went off (here or in another instance): the request ends with it
  if (!plugin::routes::inputsNeedMic(f))
    return;
  // The host owns the prompt and the grant (TCC is per responsible process: Live). Read only here, when a route asks
  // for an input and nothing else stands in the way: never at load, under auval or in the smoke test.
  f.micStatus = (long) [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
  switch (plugin::routes::inputsStep(f))
  {
    case plugin::routes::InputsStep::Enable:
      // Restarts a running device with the inputs (a new generation: every instance re-sends its configuration; a
      // calibration or trim run ends on it, as at any restart). Refused (false, nothing changes) if the switch went off.
      b.setInputsEnabled(true);
      break;
    case plugin::routes::InputsStep::Ask:
      RequestMicrophoneForInputs();
      break;
    case plugin::routes::InputsStep::Deny:
      mInputsDenied = true;   // the notice and Retry (snapshot inputs.notice)
      break;
    case plugin::routes::InputsStep::None:
      break;
  }
}

void RackBridge::RequestMicrophoneForInputs()
{
  mInputsAsking = true;
  const uint64_t session = ++mInputsSession;
  const std::shared_ptr<Lifeline> lifeline = mLifeline;
  [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
    // Any thread (TCC's): to main, always through the queue, under the lifeline (M3's permission hop): a plug-in
    // disposed of meanwhile (alive false) or a Retry since (another session) does nothing.
    dispatch_async(dispatch_get_main_queue(), ^{
      std::lock_guard<std::mutex> guard(lifeline->mutex);
      if (!lifeline->alive || session != mInputsSession)
        return;
      mInputsAsking = false;
      if (!granted)
        mInputsDenied = true;   // granted: the next OnIdle's ServiceInputs reads the status again and enables
      PushSnapshot();
    });
  }];
}

void RackBridge::PollInputs()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0)
    return;
  Bridge& b = Bridge::shared();
  bridge::InputsSnapshot snap;
  if (b.readInputs(snap))   // false: a write was in flight every spin; keep the last one
    mInputsSnap = snap;
  std::array<uint32_t, kMaxDeviceInputs> inputClips{};   // M7 (schema 7): per device-local input
  for (size_t i = 0; i < inputClips.size() && i < mInputsSnap.in.size(); ++i)
    inputClips[i] = mInputsSnap.in[i].clips;
  // The route clip bits are positions in the bank the io thread used; the bank last pushed is that one or the next
  // (one publication in flight at most): a light may land on a neighbour for one poll after an edit.
  const uint32_t bits = b.takeRouteClips(id);
  // M7 (schema 7): per output ordinal, as published (the snapshot names them by the table).
  mClips.update(mInputsSnap.generation, inputClips, mInputsSnap.outputClips,
                plugin::routes::clippedIds(mPublishedBank, bits), ClipNow());
  // Gate F #9: by port name, every device-local input the routes read (es9.in11 too, not only inputs 1-4).
  std::vector<std::string> ports;
  std::string label;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    const StudioTable& table = Ports().table();
    std::vector<std::string> names;
    for (const int o : table.deviceInputs(Ports().device()))
    {
      const TableInput* p = table.input(o);
      names.push_back(p ? p->name : std::string());
    }
    ports = plugin::routes::inputPortNames(plugin::routes::inputsRead(mState, Ports()), names);
    label = mState.label;
  }
  if (ports != mReadersPorts || label != mReadersLabel)
  {
    plugin::routes::sharedInputReaders().set(id, label, ports);
    mReadersPorts = std::move(ports);
    mReadersLabel = label;
  }
}

void RackBridge::FillInputsSnapshot(plugin::SnapshotData& d, const bridge::BridgeStatus& st, const StudioConfig& cfg)
{
  plugin::SnapshotData::Inputs& in = d.inputs;
  in.allowed = cfg.inputsAllowed;
  in.enabled = st.inputsEnabled;
  in.on = st.inputsOn;
  in.error = st.inputError;
  // The notice only while it can be acted on: the switch on and something of this instance asking for an input.
  uint32_t wanted = mInputsRequested ? 0x0Fu : 0u;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    wanted |= plugin::routes::inputsRead(mState, Ports());
  }
  in.notice = mInputsDenied && cfg.inputsAllowed && wanted != 0 ? plugin::routes::kMicNotice : "";
  in.asking = mInputsAsking;
  in.skipped = st.inputSkipped;   // schema 7 (T15-1): the first input the plan left out, while inputs are on
  in.lost = st.inputLost;
  in.nonFinite = st.nonFinite;
  const double now = ClipNow();
  const auto readers = plugin::routes::sharedInputReaders().byPort();   // gate F #9: every input, by port name
  // Schema 7: the device's input ports in table order (device-local index i: mInputsSnap.in[i]).
  const StudioTable& table = Ports().table();
  const std::vector<int> ins = table.deviceInputs(Ports().device());
  for (size_t i = 0; i < ins.size() && i < mInputsSnap.in.size(); ++i)
  {
    const TableInput* p = table.input(ins[i]);
    if (!p)
      continue;
    const bridge::InputMeter& m = mInputsSnap.in[i];
    plugin::SnapshotData::Inputs::InputPort e;
    e.name = p->name;
    e.label = p->label;
    e.channel = p->channel;
    const auto r = readers.find(p->name);
    e.meter = {double(m.peakVolts), double(m.volts), mClips.input(int(i), now), m.delivered, m.trimmed,
               r != readers.end() ? r->second : std::vector<std::string>{}};
    // By the input's port (batch B); phase D fixes (T15-3): only while it is applied (it fits the port's volts).
    if (const InputTrim* t = plugin::routes::appliedDeviceInputTrim(cfg, st.deviceUid, Ports(), int(i)))
      e.trim = plugin::SnapshotData::Inputs::Trim{t->gain, t->offset, t->reference, t->date, t->checkMv};
    in.ports.push_back(std::move(e));
  }
  for (const uint16_t rid : mClips.routes(now))
    d.mod.routeClips.push_back(rid);
  for (size_t o = 0; o < table.outputs().size(); ++o)   // schema 7: by name, every output of the instance's device
    if (table.outputs()[o].device == Ports().device() && mClips.output(int(o), now))
      d.mod.outputClips.push_back(table.outputs()[o].name);
  d.mod.dropped = mBankDropped;
}

// ---------------------------------------------------------------------------------------------------------
// M4: the input trim run (design §7). Main thread, except the sink (worker) and the AUv2's off-main disposal (the
// destructor's EndTrim, under the lifeline mutex, after the last OnIdle tick and editor message).

std::string RackBridge::TakeTrim(const std::string& inputPort, const std::string& referencePort)
{
  Bridge& b = Bridge::shared();
  const uint32_t id = mInstanceId.load();
  // The output client's token before the facts (TakeCalibration's rule): a teardown that begins after this read
  // refuses the result's commit (OnTrimOver).
  const uint32_t clientToken = b.clientInvalidations();
  plugin::routes::TrimFacts f;
  f.noDevice = mNoDevice;
  f.instanceId = id;
  std::string label;
  uint64_t epoch;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    epoch = mCalEpoch.load(std::memory_order_acquire);   // with the state it goes with (TakeCalibration's rule)
    label = mState.label;
  }
  // M7 Task 17a: the two ports by name on this instance's studio, the reference's DMM trim from the output trims.
  const StudioConfig cfg = b.config();
  plugin::routes::trimPortFacts(f, Ports(), cfg.outputTrims, inputPort, referencePort);
  const int input = Ports().input(inputPort) + 1;   // the device's input 1..4 the run measures (checked by the facts)
  if (id != 0 && !mNoDevice)
  {
    const bridge::BridgeStatus st = b.status();
    f.bridgeRunning = st.state == bridge::ClientState::Running;
    f.inputsOn = st.inputsOn;
    if (st.calibration)
      f.holder = plugin::cal::Hold{st.calibration->instanceId, st.calibration->voice, st.calibration->label};
  }
  f.active = mGate.active() && !b.suspended(id);
  f.panelOpen = mCal.voice != 0;
  f.trimming = mTrim.held || mTrimHold.releasing();   // an ended run's reference not yet reported gone counts (the bridge refuses while its release is pending)
  f.settled = !mPortsDirty.load() && b.generation() == mSeenGeneration;
  if (std::string refusal = plugin::routes::trimRefusal(f); !refusal.empty())
    return refusal;
  EndTrim("", true);   // a finished run still shown closes
  bridge::CalibrationHold holder;
  if (!b.tryBeginCalibration(id, 0, label, &holder))   // another instance took it since the status above, or no live slot
    return plugin::cal::beginRefusal({holder.instanceId, holder.voice, holder.label});
  const uint64_t session = mTrim.session + 1;
  mTrim = TrimPanel{};
  mTrim.input = input;
  mTrim.inputPort = inputPort;
  mTrim.referencePort = referencePort;
  mTrim.generation = b.generation();
  mTrim.epoch = epoch;
  mTrim.clientInvalidations = clientToken;
  mTrim.session = session;
  // Routes reading it fade to zero for the run (design §7 step 6); no test level before the io thread acknowledged it.
  // The hold is the run's (instance, run token = the take's session, the generation): only this run's end releases
  // it, with that token (mTrimHold keeps it apart from mTrim.session, which every end advances first).
  mTrim.holdTicket = mTrimHold.take(b, id, session, input, mTrim.generation);
  if (mTrim.holdTicket == 0)
  {
    b.endCalibration(id);   // stopped since the facts were read
    const uint64_t s = mTrim.session;
    mTrim = TrimPanel{};
    mTrim.session = s;
    return "bridge stopped";
  }
  mTrim.held = true;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mTrimRef = referencePort;
  }
  mPortsDirty.store(true);   // the next pass claims the reference ("reference", role "calibrate") and grants it
  return {};
}

bool RackBridge::ValidateTrim(bool withStatus)
{
  if (!mTrim.held)
    return false;
  Bridge& b = Bridge::shared();
  const char* why = nullptr;
  if (b.generation() != mTrim.generation)
    why = plugin::cal::kDeviceRestarted;
  else if (mCalEpoch.load(std::memory_order_acquire) != mTrim.epoch)
  {
    why = mCalEpochCause.load(std::memory_order_relaxed);
    if (!why)
      why = plugin::cal::kStateLoaded;
  }
  else if (!mGate.active() || b.suspended(mInstanceId.load()))
    why = plugin::cal::kSuspended;
  else if (withStatus)
  {
    const bridge::BridgeStatus st = b.status();
    if (st.state != bridge::ClientState::Running)
      why = plugin::cal::kBridgeStopped;
    else if (!st.inputsOn)
      why = trimRefusalName(TrimRefusal::InputLost);
  }
  if (why)
  {
    EndTrim(why, false);
    return false;
  }
  return true;
}

void RackBridge::ServiceTrim()
{
  ServiceTrimRelease();
  if (!mTrim.held || !ValidateTrim(false))
    return;
  std::vector<Held> wanted;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    wanted = WantedPorts().ports;
  }
  // The pass for these wants completed and is reported: the reference is ours, or it never will be (taken by another
  // instance, reserved, the same port as one of this instance's signals: its port error says which).
  if (!LeaseCurrent(wanted))
    return;
  const std::optional<PortId> ref = Claimed("reference");
  if (!ref || ref != Ports().output(mTrim.referencePort))
  {
    std::string detail;
    {
      std::lock_guard<std::mutex> lock(mStateMutex);
      for (const auto& [signal, reason] : mPortErrors)
        if (signal == "reference")
          detail = reason;
    }
    EndTrim(plugin::routes::kReferenceLost, false);
    mTrim.errorDetail = detail;
    return;
  }
  if (!mTrim.started)
  {
    Bridge& b = Bridge::shared();
    // Codex round 1 #7: the first test level only once the io thread acknowledged the hold (every route reading the
    // input faded to zero); the reference is claimed under a reported grant (checked above).
    plugin::routes::TrimHoldFacts hold;
    hold.entrySettled = b.holdSettled(mTrim.holdTicket);
    hold.referenceClaimed = hold.leaseCurrent = true;
    if (plugin::routes::trimHoldStep(hold) != plugin::routes::TrimHoldStep::Start)
      return;
    // As StartListening: the slot's queued calibration levels are dropped before the first one of this run is stamped.
    b.invalidateCalibrationLevels(mInstanceId.load());
    mTrimLink = std::make_shared<CalibrationLink>();
    mTrimLink->latencySeconds.store(b.outputLatencySeconds(), std::memory_order_release);
    mTrimSink = std::make_unique<CalibrationSink>(*this, mTrimLink, mTrim.session, true);
    mTrimSource = std::make_unique<bridge::BridgeStatsSource>(b, mTrim.input);   // arms the input's statistics
    // M7 Task 17a (Decision 56): the levels scale to the narrower port; the fit and the thresholds by the input's volts.
    const StudioTable& table = Ports().table();
    const TableInput* in = table.input(table.inputOrdinal(mTrim.inputPort));
    const TableOutput* out = table.output(portOrdinal(*ref));
    const double inputVolts = in ? in->voltsFs : kUntrimmedGain;
    const double referenceVolts = out && out->voltsFs > 0.0 ? out->voltsFs : kUntrimmedGain;
    mTrimmer = std::make_unique<bridge::InputTrimmer>(*mTrimSink, *mTrimSource, mCalClock, mTrim.input, inputVolts, referenceVolts);
    std::string err;
    if (!mTrimmer->start(err))
    {
      EndTrim(trimRefusalName(TrimRefusal::SinkFailed), false);
      mTrim.errorDetail = err;
      return;
    }
    mTrim.started = true;
    const uint64_t session = mTrim.session;
    // `done` runs on the worker queue: it only queues a hop (never waits on main: stop() may be waiting there).
    mTrimWorker.run(*mTrimmer, [this, session] { OnMain([this, session] { OnTrimOver(session); }); });
  }
  FlushTrimLevel();
}

void RackBridge::EndTrim(const std::string& reason, bool close)
{
  if (mTrim.input == 0)
    return;   // no run shown: nothing to end
  Bridge& b = Bridge::shared();
  if (mTrim.held)
    b.invalidateCalibrationLevels(mInstanceId.load());   // first, as AbortCalibration: no queued level lands after the end
  ++mTrim.session;   // queued hops (levels, the worker's end) now do nothing
  mTrimWorker.stop();   // cancel, then wait for the loop and its `done`; the sink returns within a millisecond
  if (mTrimmer)
    mTrim.last = mTrimmer->progress();
  mTrimmer.reset();
  mTrimSource.reset();   // after the worker stopped: disarms the input's statistics
  mTrimSink.reset();
  mTrimLink.reset();
  if (mTrim.level)
    mTrim.level->expire();   // an owed level is never published after the end
  mTrim.level.reset();
  mTrim.levelOwed = false;
  if (mTrim.held)
  {
    // Codex rounds 1-3: the reference goes first (the pass drops "reference": its shrink zeroes the output before the
    // registry frees it); the input's release is the bridge's from here, keyed by the take's token (mTrimHold; not
    // mTrim.session, advanced above), and the measurement hold stays taken until it completes. ServiceTrimRelease
    // reports the reference gone once the shrink is granted.
    mTrimHold.end(b, mInstanceId.load());
    mTrim.held = false;
    {
      std::lock_guard<std::mutex> lock(mStateMutex);
      mTrimRef.clear();
    }
    mPortsDirty.store(true);
  }
  mTrim.started = false;
  if (close)
  {
    const uint64_t session = mTrim.session;
    mTrim = TrimPanel{};
    mTrim.session = session;
    return;
  }
  if (!reason.empty())
  {
    mTrim.phase = "aborted";
    mTrim.error = reason;
    mTrim.errorDetail.clear();
  }
}

void RackBridge::ServiceTrimRelease()
{
  Bridge& b = Bridge::shared();
  if (mTrimHold.releasing())
  {
    // A stop or a restart: the bridge discarded the release (every hold was cleared). Forgotten only once the bridge
    // has no release pending: a restart racing TakeTrim (between its generation read and holdInput's) leaves the hold
    // stamped with the newer generation, and that release still needs its reference reported gone. The report is
    // keyed by the run (Bridge::inputSourceGone checks instance and run), so for a discarded hold it does nothing.
    if (b.generation() != mTrimHold.generation() && !b.inputReleasePending())
      mTrimHold.forget(b, mInstanceId.load());
    else
    {
      std::vector<Held> wanted;
      {
        std::lock_guard<std::mutex> lock(mStateMutex);
        wanted = WantedPorts().ports;
      }
      plugin::routes::TrimHoldFacts f;
      f.releasing = true;
      f.referenceClaimed = Claimed("reference").has_value();
      f.leaseCurrent = LeaseCurrent(wanted);
      if (plugin::routes::trimHoldStep(f) == plugin::routes::TrimHoldStep::SourceGone)
      {
        // The grant without the reference is reported: its output reads 0 V from that cycle. The bridge fences one
        // round trip, then lifts the input and the measurement hold.
        mTrimHold.sourceGone(b, mInstanceId.load());
      }
    }
  }
  // Any instance steps the bridge's pending release (another instance's, one left by a disposal included).
  b.serviceInputRelease();
}

void RackBridge::OnTrimOver(uint64_t session)
{
  if (session != mTrim.session || !mTrimmer)
    return;   // ended from main already
  if (mTrim.level)
    mTrim.level->expire();
  mTrim.level.reset();
  mTrim.levelOwed = false;
  // The worker ended before this hop ran: a restart, a state load or an export in between ends the run here and nothing
  // is stored (design §7: a result measured across one of them is not trusted).
  if (!ValidateTrim(true))
  {
    PushSnapshot();
    return;
  }
  const bridge::TrimProgress p = mTrimmer->progress();
  const std::optional<bridge::TrimOutcome> o = mTrimmer->outcome();
  Bridge& b = Bridge::shared();
  if (p.phase == bridge::TrimPhase::Result && o)
  {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    // Prepared outside the lock (the record), committed under mStateMutex after the take's tokens are compared again
    // (M3's save protocol, Codex round 1 #3): an AU state load, a suspension or a client teardown between the check
    // above and here lands wholly before the commit (nothing stored) or wholly after it. The commit is the bridge's
    // config.json write (small; the AU's state thread waits for it at most once per run).
    const InputTrim t = plugin::routes::makeInputTrim(b.deviceUid(), mTrim.input, o->fit, mTrim.referencePort,
                                                      b.config().outputTrims, o->checkMv, local);
    std::string err;
    bool saved = false;
    const char* stale = nullptr;
    {
      std::lock_guard<std::mutex> lock(mStateMutex);
      stale = plugin::routes::trimCommitStale(
          plugin::routes::TrimTokens{mTrim.epoch, mTrim.generation, mTrim.clientInvalidations},
          plugin::routes::TrimTokens{mCalEpoch.load(std::memory_order_acquire), b.generation(), b.clientInvalidations()},
          mCalEpochCause.load(std::memory_order_relaxed));
      if (!stale)
        saved = b.saveInputTrim(t, err);
    }
    if (stale)
    {
      EndTrim(stale, false);   // nothing stored
      mTrim.last = p;
      PushSnapshot();
      return;
    }
    EndTrim("", false);   // the reference goes back, then the input and the hold (ServiceTrimRelease); the panel shows the result
    mTrim.last = p;
    if (saved)
    {
      mTrim.phase = "result";
      mTrim.result = plugin::SnapshotData::TrimRun::Result{t.gain, t.offset, t.checkMv};
    }
    else
    {
      mTrim.phase = "aborted";
      mTrim.error = plugin::routes::kSaveFailed;
      mTrim.errorDetail = err;   // kConfigSaveFailed: not stored (nothing changed); kConfigWithheld: this session only
    }
    PushSnapshot();
    return;
  }
  // The trimmer's own end: clipping, unstable, noSignal, checkFailed, inputLost, sinkFailed.
  EndTrim("", false);
  mTrim.last = p;
  mTrim.phase = "refused";
  mTrim.error = trimRefusalName(p.refusal);
  if (mTrim.error.empty())
    mTrim.error = trimRefusalName(TrimRefusal::InputLost);
  PushSnapshot();
}

void RackBridge::PushTrimLevel(std::shared_ptr<CalibrationLevel> level, uint64_t session)
{
  if (session != mTrim.session || !mTrim.held)
    return;   // a level from a worker that was stopped: never pushed
  if (!level->pending())
    return;   // its sink gave up on it: never pushed; the run ends sinkFailed (OnTrimOver)
  mTrim.level = std::move(level);
  mTrim.levelOwed = true;
  FlushTrimLevel();
}

bool RackBridge::FlushTrimLevel()
{
  const uint32_t id = mInstanceId.load();
  if (id == 0 || !mTrim.levelOwed || !mTrim.held || !mTrimLink || !mTrim.level)
    return true;   // nothing owed
  if (!mTrim.level->pending())
  {
    mTrim.level.reset();
    mTrim.levelOwed = false;
    return true;
  }
  Bridge& b = Bridge::shared();
  // FlushCalibrationLevel's order: the suspension stamp first, then the checks.
  const uint16_t stamp = uint16_t(b.suspensions(id));
  if (!ValidateTrim(false))
    return true;
  std::vector<Held> wanted;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    wanted = WantedPorts().ports;
  }
  const std::optional<PortId> port = Claimed("reference");
  if (!port || port != Ports().output(mTrim.referencePort) || !LeaseCurrent(wanted))
    return true;
  Command c{};
  c.type = CommandType::SetCv;
  // Not raw: the reference's own DMM trim applies (design §7: a trimmed output is the reference). Calibration: the io
  // thread discards it for a suspended slot, one suspended since the stamp, or after an end invalidated the levels.
  c.flags = kSetCvCalibration;
  c.portMask = stamp;
  c.invalidationStamp = b.calibrationInvalidations(id);
  c.instanceId = id;
  c.generation = mTrim.generation;
  c.revision = mClaimRevision;
  c.port = *port;
  c.value = float(mTrim.level->volts * kFsPerVolt);
  c.slewMs = 0.0;
  if (!mTrim.level->claim())
  {
    mTrim.level.reset();
    mTrim.levelOwed = false;
    return true;
  }
  if (!b.controlRing(id).push(c))
  {
    mTrim.level->state.store(CalibrationLevel::kPending, std::memory_order_release);   // still owed: OnIdle retries
    b.countPushFailure(id);
    return false;
  }
  mTrim.levelOwed = false;
  mTrimLink->latencySeconds.store(b.outputLatencySeconds(), std::memory_order_release);
  mTrim.level->state.store(CalibrationLevel::kPublished, std::memory_order_release);
  mTrim.level.reset();
  return true;
}

void RackBridge::FillTrimSnapshot(plugin::SnapshotData& d)
{
  plugin::SnapshotData::TrimRun& t = d.trim;
  if (mTrim.input == 0)
    return;
  // Schema 7: by name (M7 Task 17a: the names startInputTrim gave).
  t.inputPort = mTrim.inputPort;
  t.referencePort = mTrim.referencePort;
  const bridge::TrimProgress p = mTrimmer ? mTrimmer->progress() : mTrim.last;
  t.step = p.step;
  t.of = p.of;
  t.volts = p.volts;
  t.atVolts = p.refusedAtVolts;
  t.residualMv = p.residualMv;
  if (mTrim.held)
    t.phase = mTrim.started ? "measuring" : "waiting";
  else
    t.phase = mTrim.phase;
  t.error = mTrim.error;
  t.errorDetail = mTrim.errorDetail;
  t.result = mTrim.result;
}
