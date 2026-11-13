#pragma once

#include "IPlug_include_in_plug_hdr.h"

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rackbridge/bridge/block_assembler.h"
#include "rackbridge/bridge/block_producer.h"
#include "rackbridge/bridge/bridge.h"
#include "rackbridge/bridge/calibration_library.h"
#include "rackbridge/bridge/calibration_worker.h"
#include "rackbridge/bridge/calibrator.h"
#include "rackbridge/bridge/input_trimmer.h"
#include "rackbridge/bridge/process_watchdog.h"
#include "rackbridge/bridge/suspension_gate.h"
#include "rackbridge/bridge/timeline_hold.h"
#include "rackbridge/command.h"
#include "rackbridge/config.h"
#include "rackbridge/pitch.h"
#include "rackbridge/ports.h"
#include "calibration_commands.h"
#include "lease_book.h"
#include "route_commands.h"
#include "snapshot_json.h"
#include "studio_commands.h"
#include "wants.h"

using namespace iplug;

// One instance plays one role. Clock: Live's transport, tempo and position go to the bridge's clock generator, which
// drives the chosen ES-5 gates / ES-8 outputs on the io thread. Voice: MIDI notes to pitch, gate, velocity and mod
// CV. CV: eight host parameters to levels. Mixer (M4): ES-8 outputs that carry the sum of their routes. Voice, CV and
// Mixer add routes from the ES-8 inputs (route_commands.h). Threads and the rules each method follows: RackBridge.mm.
class RackBridge final : public Plugin
{
public:
  explicit RackBridge(const InstanceInfo& info);
  ~RackBridge() override;

  void ProcessBlock(sample** inputs, sample** outputs, int nFrames) override;   // render
  void OnReset() override;                 // any thread (VST3: setupProcessing, setProcessing(false)): flags a config resend
  void OnActivate(bool active) override;   // main: host (de)activated us -> bridge suspension
#if defined VST3_API
  // M4 fixes (R19), diagnostics only: counts the host's calls for the log's host line, then runs iPlug2's (which calls
  // OnReset on false). Whatever thread the host calls it on.
  Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool state) override;
#endif
  // VST3: render thread, inside process(); AU: the host's MIDI thread (IPlugAU::DoMIDIEvent). Pushes the event on
  // mMidiRing (the ring's single producer) and nothing else; drops it while the host bypasses us (GetBypassed()).
  void ProcessMidiMsg(const IMidiMsg& msg) override;

  void* OpenWindow(void* pParent) override;
  void CloseWindow() override;   // main; idempotent (mEditorOpen). AUv2: queued by the view's detach (OnMessage)
  void OnParentWindowResize(int width, int height) override;
  bool OnHostRequestingSupportedViewConfiguration(int width, int height) override;
  void OnUIOpen() override;

  void OnIdle() override;
  bool OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData) override;

  // Versioned state chunk: u8 version, i32 payload length, instance-state JSON, then iPlug2's params (as many
  // doubles as the version implies: ParamsInChunk).
  bool SerializeState(IByteChunk& chunk) const override;
  int UnserializeState(const IByteChunk& chunk, int startPos) override;

private:
  // CloseWindow's body for a caller that is already an admitted main entry (counted in mIdleTicks and past its own
  // mRetired check): CloseWindow and OpenWindow's reopen. No second retired check, so a reopen always releases the
  // old controller and drops its delegate before it replaces mViewController (the destructor waits for that entry).
  void CloseEditor();
  // Version 1 (M1): two parameter doubles (rate, pulse width). Version 2: all kNumParams.
  static constexpr uint8_t kStateVersion = 2;
  // The parameter doubles a chunk of this version carries: 2 for version 1, kNumParams for 2, -1 for an unknown one.
  static int ParamsInChunk(uint8_t version);

  // Main thread. One pass over the active role's (signal, port) wants: shrink the lease to what we keep, release
  // and claim in the registry, grant the lease over what we hold, then ClockPorts and the settings (the order and
  // why: RackBridge.mm). false when a SetLease or ClockPorts push failed (ring full): OnIdle retries the whole
  // pass. A failed settings push does not fail it: mSettingsDirty and OnIdle's settings retry cover it.
  bool ApplyPorts();
  // Main thread. ClockPorts on this instance's control ring: the Clock role's claimed clock, run and reset
  // (Claimed()), other roles flags 0 (frees the clock); revision mClaimRevision. Nothing is pushed while the
  // device is stopped (generation 0): the io thread would drop it, and the next generation re-sends. false only
  // when the push failed. Takes mStateMutex for the role: never call it holding the mutex.
  bool PushClockPorts();
  // Main thread. The Clock role (mStateMutex for the role) with at least one of clock, run and reset claimed
  // (Claimed()): this instance wants a clock entry in the renderer, so OnIdle retries ClockPorts until
  // clockRevision(id) reports mClaimRevision, and the snapshot's bridge.clockActive says whether it does. Takes
  // mStateMutex: never call it holding the mutex.
  bool ClockWanted() const;
  void PushSnapshot();                  // main (hops there otherwise): sends kMsgTagSnapshot when an editor is open
  rackbridge::plugin::SnapshotData BuildSnapshot();   // main: the instance, bridge status, config, registry and devices
  std::string SnapshotJson();           // main: snapshotJson(BuildSnapshot()) (snapshot_json.h)
  std::string HostTrackName() const;    // main; the host's track name (VST3 channel name, AUv2 context name), else ""
  // main: a kMsgTagCommand payload. Returns "" when it was a valid command, else why not (commandError).
  std::string HandleCommand(const std::string& json);
  // Under mStateMutex: the mState field a setPort signal id names (clock, run, reset, pitch1-4, gate1-4, velocity,
  // mod, cv1-8), whatever the active role; nullptr for any other id.
  rackbridge::PortRef* PortSlot(const std::string& signal);   // M7: the state's name for that signal
  void OnMain(std::function<void()> fn);         // runs fn on the main thread; dropped once the plug-in is gone
  // Main: the table's sidecar, read once and cached in mSidecars (cleared wherever mTables is); nullptr for an
  // imported table, a missing one or one whose sidecar does not parse.
  const rackbridge::CalibrationSidecar* SidecarOf(const std::string& name);

  // ---- shared between threads ----
  std::atomic<uint32_t> mInstanceId{0};   // 0 before attach, after a failed attach and once the destructor began
  std::atomic<int> mInFlight{0};          // ProcessBlocks inside the bridge path; the destructor waits for 0
  // OnIdle and OnMessage against the AUv2's off-main disposal (M3): iPlug2's timer runs until ~IPlugAPIBase stops it,
  // after our destructor, and an editor still open sends on main until its delegate is dropped. A tick or a message
  // counts itself in mIdleTicks, then returns at once when mRetired is set; the destructor sets it, then waits for the
  // count (mInFlight's pattern, bounded). One that starts after that wait touches only these two, which live as long as
  // the object's storage (iPlug2's own timer window and the editor's detach window: ~RackBridge).
  std::atomic<bool> mRetired{false};
  std::atomic<int> mIdleTicks{0};
  mutable std::mutex mStateMutex;         // guards mState, mLabelFollowsTrack, mPortErrors and mTest* (main + the host's state threads)
  rackbridge::InstanceState mState;
  // The label follows the host's track name (VST3 and AU) while true; persisted next to mState in the state payload.
  // An explicit non-empty setLabel clears it, an empty setLabel sets it again.
  bool mLabelFollowsTrack{true};
  // Fix H3: the editor's size, kept with the set ("editorSize" in the state JSON). Both halves in one word
  // (route_commands.h packEditorSize), so a save never pairs a new width with an old height: written by
  // OnParentWindowResize (main) and a state load (any thread), read by SerializeState (any thread). iPlug2's own width
  // and height (GetEditorWidth, which the VST3 view's getSize reports before the host attaches it) follow it on main only
  // (ApplyEditorSize): OnParentWindowResize, a state load on main with no editor open (the VST3's setState), CloseEditor,
  // OnIdle while no editor is open and OpenWindow (the AUv2 loads its state on a host thread). A load while an editor is
  // open does not resize it, nor iPlug2's size (getSize keeps the window's): the loaded size is the next open's, and a
  // save meanwhile writes the loaded size.
  std::atomic<uint64_t> mEditorSize{rackbridge::plugin::routes::packEditorSize({PLUG_WIDTH, PLUG_HEIGHT})};
  rackbridge::plugin::routes::EditorLimits EditorSizeLimits() const
  {
    return {GetMinWidth(), GetMaxWidth(), GetMinHeight(), GetMaxHeight()};   // config.h's, as checkSizeConstraint's
  }
  void ApplyEditorSize();   // main: iPlug2's size from mEditorSize
  // {signal, reason}; recomputed by every ApplyPorts (which retries the claims), so an error lasts exactly as long
  // as the port stays unavailable; PushRoleSettings adds a voice's table error ("table<n>"). Failed ports stay in
  // mState.
  std::vector<std::pair<std::string, std::string>> mPortErrors;
  std::atomic<bool> mPortsDirty{true};
  std::atomic<bool> mSawRealtime{false};  // set by every real-time ProcessBlock; OnIdle then asks for the hardware
  // When to suspend and lift this instance's clock (suspension_gate.h): OnActivate (main), ProcessBlock (render).
  // An activation never lifts; the first real-time block lifts on the render thread and rechecks that it is active.
  rackbridge::bridge::SuspensionGate mGate;
  std::atomic<bool> mResetPending{true};  // OnReset -> ProcessBlock: resend ClockConfig, clear the cycle offset and identity
  std::atomic<bool> mEditorOpen{false};
  // Main only. Set by the destructor's on-main close: CloseEditor then drops the editor without applying its pending
  // edits (flushPendingEdits), which would send parameter changes into a plug-in being destroyed.
  bool mDisposing{false};
  std::atomic<int> mLastBlockFrames{0};   // render writes (relaxed) the last nFrames; the snapshot reads it
  std::atomic<int> mLastCycleOffset{0};   // render writes (relaxed) the last block's cycle offset; the snapshot reads it
  // M4 fixes (R19): ProcessBlock's real-time and offline block counts (nFrames > 0; relaxed), read by the process
  // watchdog (OnIdle) and the log's host line, and the host's lifecycle calls, counted for that line (relaxed).
  std::atomic<uint64_t> mRealtimeBlocks{0};
  std::atomic<uint64_t> mOfflineBlocks{0};
  std::atomic<uint32_t> mActivations{0}, mDeactivations{0}, mResets{0}, mProcessingOn{0}, mProcessingOff{0};

  // ---- main thread ----
  using SteadyClock = std::chrono::steady_clock;
  bool mHardwareRequested{false};
  bool mLogSnapshots{false};               // $RACKBRIDGE_LOG set at construction
  uint32_t mSeenGeneration{0};
  uint32_t mPortsSentGeneration{0};        // generation of the last successful ClockPorts push
  uint32_t mSeenEvicted{0};
  int mSeenInstances{-1};                  // status().instances at the last poll: a change re-tries the claims
  // The registry revision right after this instance's last ApplyPorts (read under the bridge mutex there). While a
  // claim failed (mPortErrors not empty), a poll that sees another revision re-tries the claims: the holder may have
  // moved to another port without leaving. Our own ApplyPorts never changes it after this record.
  uint64_t mAppliedRegistryRevision{0};
  std::string mCommandError;               // why the last command was refused; "" after a valid one (snapshot: null)
  // M7 Task 18 (the Hardware page; main thread): the last checkStudio's {serial, error} (snapshot studio.check), and the
  // recovery draft draftFromMigrated made (snapshot studio.recovery, shown only while config.json's studio is refused).
  std::optional<std::pair<uint32_t, std::string>> mStudioCheck;
  std::optional<std::string> mRecovery;
  // The revision of the lease in force (Command::revision): every SetLease carries mClaimRevision + 1 and PushLease
  // advances it once the ring took the grant; ClockPorts and the settings carry it, and leaseRevision(id) /
  // clockRevision(id) report it once the renderer applied them. It starts at 1: the bridge reads 0 for "no entry"
  // and "no grant", so a refused or lost claim never reads as current by accident (the first grant is 2).
  uint32_t mClaimRevision{1};
  // The calibration library (names for the snapshot; tables for the Voice role). Each instance owns its own and
  // rescans it when the editor opens, so another instance's import shows up.
  rackbridge::bridge::CalibrationLibrary mCalibrations{rackbridge::bridge::CalibrationLibrary::defaultDir()};
  std::map<std::string, std::optional<rackbridge::CalibrationSidecar>> mSidecars;   // SidecarOf's cache (main)
  SteadyClock::time_point mLastPortsPush{};
  SteadyClock::time_point mLastSnapshotPush{};
  SteadyClock::time_point mLastStatusPoll{};
  SteadyClock::time_point mLastLog{};
  rackbridge::bridge::ProcessWatchdog mWatchdog;   // M4 fixes (R19): the host stopped calling process() (OnIdle)
#if defined AU_API
  // The AUv2 editor close (OnMessage, kMsgTagEditorDetached): OpenWindow numbers each open; a queued close carries
  // the number of the open it is for and does nothing once another open began; mCloseQueuedFor is the open whose
  // close is queued (0: none), so a second detach of the same open queues nothing.
  uint64_t mEditorSerial{0};
  uint64_t mCloseQueuedFor{0};
#endif

  uint32_t mSettingsSerial{0};
  bool mSettingsDirty{false};                   // settings to push: changed, unacknowledged lease, or a failed push (OnIdle retries)
  rackbridge::bridge::RoleSettings mLastSettings{};   // the last settings pushed; PushRoleSettings pushes only on change (sameSettings)
  bool mHaveLastSettings{false};
  using Held = rackbridge::plugin::LeaseBook::Held;   // (signal id, port)
  // The lease (command.h SetLease): the ports the renderer lets this instance drive, and the revision of that grant.
  // Every command the render thread builds carries the revision of the settings it used; ClockPorts and the test
  // level carry mClaimRevision. A new revision whenever the (signal, port) set or the generation changes.
  // mClaimRevision (above) starts at 1; PushLease advances it on every grant. The bookkeeping (what the renderer
  // was told, what the registry gave, the wants the last completed pass applied) is the pure LeaseBook
  // (lease_book.h, tests/lease_book_test.cpp); ApplyPorts drives it.
  rackbridge::plugin::LeaseBook mLease;
  bool PushLease(const std::vector<Held>& covered, uint32_t gen);   // main: SetLease with mClaimRevision + 1, recorded in mLease; false on a full ring
  bool LeaseCurrent(const std::vector<Held>& wanted);   // main: mLease.current() with the wants the caller captured, under mStateMutex, in the scope that read what it publishes
  // The Calibrate page's test level (testLevel, PushTestLevel; the wants carry mTestOut from here): the armed output
  // ("" off; M7 Task 17a: by name), its volts, and whether the push is still owed. Under mStateMutex like mState: the AU's
  // state thread disarms it on a role change (UnserializeState).
  std::string mTestOut;
  double mTestVolts{0};
  bool mTestDirty{false};
  std::map<std::string, std::array<float, rackbridge::kTableNotes>> mTables;   // filled tables by name; cleared by import/delete/rescan
  std::map<std::string, std::string> mTableErrors;   // tables that failed to load, by name -> the error; cleared wherever mTables is
  // M4: the input trim run's reference output (signal "reference"; M7 Task 17a: by name), "" when none: set by TakeTrim,
  // cleared by EndTrim. Under mStateMutex like the test level (WantedPorts reads both).
  std::string mTrimRef;
  // Under mStateMutex; pure (wants.h): the active role's (signal, port) wants and the refusals.
  rackbridge::plugin::Wants WantedPorts() const { return rackbridge::plugin::wantedPorts(mState, Ports(), mTestOut, mTrimRef); }
  // M7: how this instance resolves the state's port names on the current studio (main thread): the bridge's resolver of
  // the studio epoch mPortsEpoch, refreshed by OnIdle when the epoch moves (then a ports pass runs).
  const rackbridge::StudioPortResolver& Ports() const { return *mPorts; }
  std::shared_ptr<const rackbridge::StudioPortResolver> mPorts;
  uint32_t mPortsEpoch{0};
  // M7: v0.1's ES-8 output n (the editor's wire numbers 1..8) as this studio's port, if it has one.
  std::optional<rackbridge::PortId> Es8Out(int n) const { return Ports().output("es8.out" + std::to_string(n)); }
  std::optional<rackbridge::PortId> Claimed(const std::string& signal) const;    // main: from mLease.claimed()
  bool PushRoleSettings();                      // main: builds RoleSettings from mState + mLease.claimed() + mTables, pushes it
  // main (OnIdle): the armed test level as a raw SetCv on the control ring, once the claimed test port is the armed
  // output and the lease is current for the wants captured with it; false only when the ring refused the push.
  bool PushTestLevel();

  // ---- the calibration panel (M3 design §5 and §7; main thread unless a comment says otherwise) ----
  // One panel per instance, open for one voice. The run's pieces: the hold (Bridge::tryBeginCalibration), the mute
  // (RoleSettings::Voice::calibrating, pushed by PushRoleSettings under a grant of its own: CalibrationFence), the
  // capture (Bridge::inputCapture(), started by StartListening), the Calibrator with its CaptureSource and
  // CalibrationSink, and the worker. TakeCalibration takes the hold and the mute (openCalibration, and Start listening
  // on an aborted panel); AbortCalibration is the one function every end converges on; ValidateCalibration makes the
  // end checks wherever a command, a hop or OnIdle acts on the run, the invalidation epoch (mCalEpoch) included.
  struct CalibrationLink;      // shared by the sink (worker) and main: the output latency main read last
  struct CalibrationLevel;     // one level the sink asked for: its volts and its state (pending, published, expired)
  class CalibrationSink;       // the calibrator's LevelSink (RackBridge.mm)
  struct CalibrationPanel
  {
    int voice{0};                            // 1-based; 0 = closed
    rackbridge::PortId port{};               // the pitch port the run drives: Claimed("pitch<voice>") at open
    uint32_t generation{0};                  // the bridge generation at open; a level is never pushed under another
    uint32_t clientInvalidations{0};         // Bridge::clientInvalidations() at open: Save's commit point compares it
    uint64_t epoch{0};                       // mCalEpoch when TakeCalibration took the voice (design §13)
    uint64_t session{0};                     // advanced by every open, listen start and abort: a stale hop compares it
    bool held{false};                        // this instance holds Bridge::calibrating (and so may run the capture)
    bool muted{false};                       // PushRoleSettings sets calibrating on the voice; part of the grant
    // M4 (Codex round 1 #10): the voice's pitch output is held at the open (Bridge::setOutputHeld: its routes fade out);
    // the mute (muted, a new grant) waits for the io thread's acknowledgement, and every calibration level waits for the mute.
    bool muteOwed{false};
    std::optional<rackbridge::PortId> routeHeldOut;   // the output held (mCal.port), none: nothing held (M7: a port)
    uint32_t routeHold{0};                   // its ticket
    bool aborted{false};                     // the snapshot's phase reads "aborted" (error says why)
    bool asking{false};                      // requestAccessForMediaType: is pending
    std::string error, errorDetail;          // calibration.error / errorDetail
    std::vector<rackbridge::plugin::SnapshotData::Calibration::Input> inputs;   // Bridge::inputDevices() at open
    std::string listenUid;                   // the capture's device; "" = not listening
    int listenChannel{0};
    std::string name;                        // startCalibration's table name
    std::string runUid;                      // the input the sweep listened on (startCalibration), for the sidecar:
    int runChannel{0};                       // the capture stops at Result and clears listenUid
    rackbridge::bridge::CalibrationRequest request;   // normalised
    std::optional<rackbridge::bridge::CalibrationOutcome> outcome;   // the finished run, until Save or Discard
    // The level the worker asked for (PushCalibrationLevel), shared with the sink that waits for it: published at
    // most once, and never once the sink gave up on it (CalibrationLevel's state, RackBridge.mm).
    std::shared_ptr<CalibrationLevel> level;
    bool levelOwed{false};                   // not yet on the control ring: FlushCalibrationLevel retries from OnIdle
  };
  CalibrationPanel mCal;
  std::shared_ptr<CalibrationLink> mCalLink;
  std::unique_ptr<CalibrationSink> mCalSink;
  std::unique_ptr<rackbridge::bridge::CaptureSource> mCalSource;
  std::unique_ptr<rackbridge::bridge::Calibrator> mCalibrator;   // kept after an abort (the last curve stays shown)
  rackbridge::bridge::SteadyClock mCalClock;
  // Declared after the calibrator, sink and source: destroyed before them (its destructor stops the loop).
  rackbridge::bridge::CalibrationWorker mCalWorker;
  // The invalidation epoch (design §13), per instance: every event that may end a run bumps it, with its reason
  // (InvalidateCalibration, lock-free, any thread): a role, voice-port or voice-count edit, at the edit (setRole,
  // setPort, setVoice: main, under mStateMutex), a pass whose claims change the role or the voice ports, the Test claim
  // excluded (ApplyPorts, main), every state load (UnserializeState, under mStateMutex: the AU's state thread), a new
  // generation (OnIdle), a deactivation (OnActivate(false)) and every offline block (render). A device change is a new
  // generation or a stopped bridge. TakeCalibration records the epoch before it reads anything; ValidateCalibration
  // compares it at every continuation (OnIdle, each command, the permission's answer, the worker's end, each level),
  // Save's commit under mStateMutex.
  std::atomic<uint64_t> mCalEpoch{0};
  std::atomic<const char*> mCalEpochCause{nullptr};   // the last bump's reason, a calibration.error code
  void InvalidateCalibration(const char* cause) noexcept;
  std::string mAppliedRole;                  // ApplyPorts (main): the role its last pass applied
  bool mNoDevice{false};                     // RACKBRIDGE_NO_DEVICE at construction: openCalibration says "device disabled"
  std::optional<std::string> mShownTable;    // selectCalibration: the library table whose curve the Calibrate page shows
  // Main (and the AUv2's off-main disposal, under the lifeline mutex). Every end of a panel or a run (design §7):
  // drop the run's levels still on the control ring (Bridge::invalidateCalibrationLevels), stop the worker and the
  // capture, clear the mute and push the settings, give the hold back, then either close the panel (reason "", close
  // true: closeCalibration, Save, Discard, CloseWindow, a new open) or keep it showing "aborted" with `reason` (a
  // calibration.error code).
  void AbortCalibration(const std::string& reason, bool close);
  bool CalibrationSweeping() const;          // main: an accepted Start not yet seen ending (plugin::cal::sweepActive)
  void CheckCalibrationRun();                // main: aborts when the role or the voice's pitch port changed
  void RequestMicrophoneThenListen(const std::string& uid, int channel);   // main: AVCaptureDevice, then StartListening
  // Main. The end checks of design §8 and §13, wherever the run is acted on (OnIdle, every calibration command, the
  // permission's answer, the worker's end, each level's publication; Save repeats the epoch's and the device's
  // under mStateMutex): a new generation, the role or the voice's pitch port changed, the epoch moved since
  // TakeCalibration (its reason: an offline render, a deactivation, a state load, a role or port edit, even one undone
  // since), the instance deactivated or its slot still suspended (the AU's bypass included), the bridge stopped
  // (withStatus: one status() read). Aborts with the first that applies; true while the run still holds the voice.
  bool ValidateCalibration(bool withStatus);
  // Main. The calibrating voice as part of the lease grant (LeaseBook's fence): mCal.voice while muted, else 0.
  int CalibrationFence() const;
  // Main. The mute in force: the grant made with it reported (LeaseCurrent for `wanted`) and the settings pushed under
  // it (mLastSettings, revision mClaimRevision, the panel's generation) carry the flag. Gates Start and every level.
  bool CalibrationMuteInForce(const std::vector<Held>& wanted);
  // Main. The epoch recorded first, then openRefusal's checks (the activation state included: no run starts while the
  // instance is deactivated or its slot suspended), then any open panel closes, the hold is taken, the voice muted
  // (mPortsDirty: the next pass grants it) and the inputs listed. "" on success, else the refusal (without a command's
  // prefix); a refusal changes nothing.
  std::string TakeCalibration(int voice);
  std::vector<rackbridge::plugin::SnapshotData::Calibration::Input> CalibrationInputs() const;   // main: Bridge::inputDevices()
  // Main: the slot's queued calibration levels invalidated (as AbortCalibration's first step), then the capture, sink,
  // calibrator and worker replaced (setListenInput, directly or from the permission's answer).
  void StartListening(const std::string& uid, int channel);
  void OnCalibrationOver(uint64_t session);  // main, hopped from the worker's `done`: Result or the calibrator's abort
  // Main, hopped from the sink: the level becomes the owed one, unless its session ended or the sink gave up on it.
  void PushCalibrationLevel(std::shared_ptr<CalibrationLevel> level, uint64_t session);
  bool FlushCalibrationLevel();              // main (and OnIdle): the owed level as a raw SetCv; false on a full ring
  void FillCalibrationSnapshot(rackbridge::plugin::SnapshotData& d, const rackbridge::bridge::BridgeStatus& st);   // main

  // ---- M4: the routes and the inputs (design §3, §4, §8; main thread unless a comment says otherwise) ----
  // Main. The bank for the settings the render thread holds (route_commands.h buildBank: mLastSettings of the grant in
  // force, the active role's routes, the Mixer's claims), published (Bridge::publishRoutes) when it differs from the
  // last one the io core took or a recall is owed. Held while a ports pass or a settings push is owed, the lease in
  // force is not reported for the wants captured with the routes (LeaseCurrent), or the settings last pushed are not
  // this grant's: a bank never pairs routes with another grant's ports or tables. Busy or Full: mRoutesDirty stays and
  // OnIdle retries; Stale (a generation change between the reads): the new generation's pass publishes. Always true
  // but for a refused push (Busy, Full).
  bool PushRoutes();
  std::string HostLine(const char* tag, SteadyClock::time_point now);   // M4 fixes (R19): the snapshots log's host line
  // Main (OnIdle, before the generation is read). The inputs' enable decision (route_commands.h inputsStep): the
  // first route that reads an input, the Device page's switch on, the instance rendering in real time: the
  // microphone's status, then Bridge::setInputsEnabled(true) (a restart: every instance sees the new generation), the
  // prompt (RequestMicrophoneForInputs), or the refusal's notice until Retry.
  void ServiceInputs();
  // Main. requestAccessForMediaType: for the inputs; the answer hops to main under the lifeline (mInputsSession, as M3's
  // permission hop): granted, the next ServiceInputs enables; refused, the notice.
  void RequestMicrophoneForInputs();
  // Main (OnIdle's status poll). The meters and clip counts (Bridge::readInputs), this instance's route clips
  // (takeRouteClips, by the ids of the bank last published), the clip lights' hold, and this instance's entry in the
  // process-wide readers list (route_commands.h sharedInputReaders).
  void PollInputs();
  void FillInputsSnapshot(rackbridge::plugin::SnapshotData& d, const rackbridge::bridge::BridgeStatus& st,
                          const rackbridge::StudioConfig& cfg);   // main
  // Schema 7 (studio.unresolved): the state's names this instance's resolver cannot place, with why. Main, under mStateMutex.
  std::vector<std::pair<std::string, std::string>> UnresolvedNames() const;
  // M7 Task 18: the CoreAudio devices present, as the Hardware page's checks see them (studio_commands.h).
  static std::vector<rackbridge::plugin::studio::Detected> DetectedDevices();
  double ClipNow() const { return std::chrono::duration<double>(SteadyClock::now() - mClipEpoch).count(); }
  bool mRoutesDirty{false};                          // a route edit, a new grant or new settings: a bank is owed
  // A state load (UnserializeState, any thread) or a preset counts one; the next bank published carries resetState
  // (design §3: every route restarts its slew and quantizer and fades in) and records the count it served.
  std::atomic<uint32_t> mRoutesRecalls{0};
  rackbridge::plugin::routes::RecallBook mRecalls;   // the count the last pushed bank served (read with its routes)
  rackbridge::RouteBank mPublishedBank{};            // the last bank the io core took (Pushed): the compare, the clip ids
  bool mHavePublishedBank{false};
  uint32_t mPublishedSeq{0};                          // M6: its sequence (Bridge::publishRoutes): the fading routes wait on it
  int mBankDropped{0};                               // buildBank's count for the last bank built (snapshot mod.dropped)
  // M6 (owner decision 5): removed routes the bank keeps, switched off, while they fade (main: HandleCommand, PushRoutes,
  // OnIdle; a recall's bank clears them).
  rackbridge::plugin::routes::FadingRoutes mFading;
  // M6 (owner decision 8): the editor's Trigger buttons (bit n: Env n+1) with the state-load count they were pressed
  // under, main; PushTrigger sends the whole mask as a ModTrigger on the control ring, and OnIdle retries a refused push
  // (mTriggerDirty). A state load lets them go (TriggerButtons::mask; Codex plan round 1 #4).
  rackbridge::plugin::routes::TriggerButtons mTrigger;
  bool mTriggerDirty{false};
  bool PushTrigger();
  // M6 (owner decision 9): tells the host the instance state changed (VST3 IComponentHandler2::setDirty; AUv2 the
  // PresentPreset notification). Main, after a command that moved the saved state (SavedState before and after it).
  void MarkStateDirty();
  // Main: plugin::routes::savedState and the load count under mStateMutex; `lastLoad` (if given): mLastLoadSaved.
  rackbridge::plugin::routes::SavedStamp SavedState(std::string* lastLoad = nullptr) const;
  uint32_t mRestoreSerial{0};   // under mStateMutex: the last restoreModulation's serial, applied or refused (snapshot restoreSerial)
  std::string mLastLoadSaved;   // under mStateMutex: the saved state the last state load left (Codex plan round 2 #6)
  bool mInputsAsking{false};                         // the inputs' microphone prompt is up
  bool mInputsDenied{false};                         // refused: the notice "Inputs need microphone access" until Retry
  bool mInputsRequested{false};                      // requestInputs (Retry, Turn on): wanted until the latch is on
  uint64_t mInputsSession{0};                        // advanced by every request, Retry and the destructor
  std::vector<std::string> mReadersPorts;             // what this instance last told sharedInputReaders() (port names)
  std::string mReadersLabel;
  rackbridge::bridge::InputsSnapshot mInputsSnap{};  // PollInputs' last readInputs
  rackbridge::plugin::routes::ClipHold mClips;
  SteadyClock::time_point mClipEpoch{SteadyClock::now()};

  // ---- M4: the input trim run (design §7; main thread, and the AUv2's off-main disposal under the lifeline mutex) ----
  // One run per instance, under the process-wide hold M3's calibration takes (Bridge::tryBeginCalibration, voice 0):
  // a trim refuses while a calibration runs anywhere and the reverse. TakeTrim takes the hold and the input
  // (Bridge::holdInput, the run's identity: routes reading it fade to zero) and wants the reference output (mTrimRef); ServiceTrim (OnIdle)
  // starts the InputTrimmer on mTrimWorker once the reference is claimed under a reported grant and the io thread
  // acknowledged the hold's fade; its sink asks main for each level (PushTrimLevel, FlushTrimLevel: a trimmed SetCv,
  // kSetCvCalibration's stamps); OnTrimOver commits the result (Bridge::saveInputTrim under mStateMutex, the take's
  // tokens compared: M3's save protocol) or shows the refusal. EndTrim is the one function every end converges on; it
  // drops the reference and hands the input's release to the bridge (Bridge::releaseInputWhenClear: the bridge keeps
  // the input and the measurement hold until the reference's 0 V made the round trip); ServiceTrimRelease reports the
  // reference gone once its shrink is granted (route_commands.h trimHoldStep); the destructor's detach confirms it
  // instead, and its bounded wait never releases anything itself.
  struct TrimPanel
  {
    int input{0};                   // the device's input 1..4 the run measures (inputPort's device-local index + 1); 0: no run shown
    std::string inputPort;          // M7 Task 17a: the input and the reference output by name (TakeTrim)
    std::string referencePort;
    uint32_t generation{0};         // the bridge generation at the take: a level is never pushed under another
    uint64_t epoch{0};              // mCalEpoch at the take (M3's invalidation epoch: a state load, an export, a
                                    // deactivation, a role or port change, a new generation end the run)
    uint64_t session{0};            // advanced by every take and end: a stale hop compares it
    uint32_t clientInvalidations{0};   // Bridge::clientInvalidations() at the take, before the facts: the commit compares it
    uint32_t holdTicket{0};         // Bridge::holdInput's ticket (mTrimHold): the run starts once it settled
    bool held{false};               // this instance holds the process's hold and the input
    bool started{false};            // the trimmer runs on mTrimWorker
    std::string phase{"idle"};      // the shown phase once the run ended: result, refused, aborted
    std::string error, errorDetail;
    rackbridge::bridge::TrimProgress last;                  // the trimmer's progress as last read
    std::optional<rackbridge::plugin::SnapshotData::TrimRun::Result> result;
    std::shared_ptr<CalibrationLevel> level;                // the level the worker waits for (CalibrationLevel's CAS)
    bool levelOwed{false};
  };
  TrimPanel mTrim;
  // The run's hold identity (route_commands.h TrimHold, Codex round 3 #1): the take's token, kept apart from
  // mTrim.session, until the run's reference is reported gone (Bridge::inputSourceGone). The release is the bridge's.
  rackbridge::plugin::routes::TrimHold<rackbridge::bridge::Bridge> mTrimHold;
  std::shared_ptr<CalibrationLink> mTrimLink;
  std::unique_ptr<CalibrationSink> mTrimSink;
  std::unique_ptr<rackbridge::bridge::BridgeStatsSource> mTrimSource;   // armed while it lives (destroyed after the worker stopped)
  std::unique_ptr<rackbridge::bridge::InputTrimmer> mTrimmer;
  // Declared after the trimmer, sink and source: destroyed before them (its destructor stops the loop).
  rackbridge::bridge::CalibrationWorker mTrimWorker;
  // Main. The facts (route_commands.h trimRefusal, the epoch first), then the hold, the input, the reference's want.
  // "" on success, else the refusal (without the command's prefix); a refusal changes nothing.
  std::string TakeTrim(const std::string& inputPort, const std::string& referencePort);
  // Main (OnIdle, each level, the worker's end). A new generation, the epoch moved, the instance inactive or
  // suspended, the bridge stopped (withStatus), the inputs off, the reference not claimed once a pass completed for
  // the wants: EndTrim with the reason; true while the run still holds.
  bool ValidateTrim(bool withStatus);
  void ServiceTrim();                        // main (OnIdle): the release, ValidateTrim, the start once the reference is held and the hold settled, the owed level
  void ServiceTrimRelease();                 // main (OnIdle): the reference reported gone once its shrink is granted; the bridge's release stepped
  void EndTrim(const std::string& reason, bool close);   // main: every end; close clears the panel, else it shows `reason`
  void OnTrimOver(uint64_t session);         // main, hopped from the worker's `done`
  void PushTrimLevel(std::shared_ptr<CalibrationLevel> level, uint64_t session);   // main, hopped from the sink
  bool FlushTrimLevel();                     // main (and OnIdle): the owed level on the reference; false on a full ring
  void FillTrimSnapshot(rackbridge::plugin::SnapshotData& d);   // main

  // ---- render thread only ----
  rackbridge::bridge::BlockProducer mProducer;   // the cycle offset and identity, the ClockConfig last sent (block_producer.h)
  rackbridge::bridge::BlockAssembler mAssembler;   // the settings consumer, this block's MIDI, both role producers (block_assembler.h)
  // M7 phase D (design §8.3): this instance's place on Live's timeline while its engine is foreign (Bridge::timeline());
  // reset by an offline block and a reset. Read by main only through the two atomics below (the snapshot).
  rackbridge::FrameLock mFrameLock;
  // M7 Task 15a fixes 5: the timeline as one coherent record (bridge/timeline_hold.h TimelineRecord): the render thread
  // builds it each block (mTimelineRec, render thread only) and publishes it under mTimelineRecord's sequence lock; main
  // reads it with TimelineRecordLock::read and keeps the last good one (mTimelineSeen, main only) when a read meets a
  // publication in flight. Its fields: held, the last unlock, locks, losses, the most blocks per cycle (FrameLock), the
  // losses by reason and the last loss (mLossTally), the tap-order tally (mTapOrder) and the tap's breaks, generation and
  // gaps from the LiveCycle the block read.
  rackbridge::bridge::TimelineLossTally mLossTally;   // render thread
  rackbridge::bridge::TapOrderTally mTapOrder;        // render thread
  rackbridge::bridge::TimelineRecord mTimelineRec;    // render thread
  rackbridge::bridge::TimelineRecordLock mTimelineRecord;
  rackbridge::bridge::TimelineRecord mTimelineSeen;   // main thread

  // ---- rings between threads ----
  // MIDI: single producer ProcessMidiMsg, consumer ProcessBlock. VST3 calls ProcessMidiMsg inside process() on the
  // render thread; AU calls it from the host's MIDI thread (IPlugAU::DoMIDIEvent) and, on the render thread, for
  // every message in mMidiMsgsFromEditor, which stays empty because RackBridge never calls iPlug2's `SendMidiMsgFromUI`
  // or `SendMidiMsgsFromUI` (the reviewer greps for a call: `grep -rnE 'SendMidiMsgs?FromUI[[:space:]]*\(' RackBridge/`
  // prints nothing). A fixed ring instead of iPlug2's IMidiQueue (which allocates); a full ring counts.
  rackbridge::bridge::MidiRing mMidiRing;
  std::atomic<uint64_t> mMidiEpoch{0};   // M7 Task 12b: bumped by each event ProcessMidiMsg drops (its only writer; never wraps)
  rackbridge::bridge::BlockGap mBlockGap;            // M7 Task 12b: render thread
  rackbridge::ClockTally mHostClockTally{};          // M7 Task 12d: main: the last coherent clock tally read
  // M7 Task 15c (GD-3): main: the engine generation the last host line saw (its restart= names the attempt when it moves)
  uint32_t mHostGeneration{0};
  bool mHostGenerationSeen{false};
  // Settings: producer PushRoleSettings (main), consumer the assembler in ProcessBlock. Three usable entries; a
  // failed push is counted and retried from OnIdle (mSettingsDirty).
  rackbridge::bridge::SettingsRing mSettingsRing;
  std::atomic<uint32_t> mMidiOverflow{0}, mSettingsPushFailures{0};   // mMidiOverflow: ProcessMidiMsg's full-ring count

  // Shared with the main-thread hops OnMain queues: a hop runs under `mutex` and skips its work once `alive`
  // is false; the destructor flips `alive` under the same mutex (ChordLab's pattern).
  struct Lifeline
  {
    std::mutex mutex;
    bool alive = true;
  };
  std::shared_ptr<Lifeline> mLifeline = std::make_shared<Lifeline>();
};
