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
#include "rackbridge/bridge/suspension_gate.h"
#include "rackbridge/command.h"
#include "rackbridge/config.h"
#include "rackbridge/pitch.h"
#include "rackbridge/ports.h"
#include "calibration_commands.h"
#include "lease_book.h"
#include "snapshot_json.h"
#include "wants.h"

using namespace iplug;

// One instance plays one role. Clock: Live's transport, tempo and position go to the bridge's clock generator, which
// drives the chosen ES-5 gates / ES-8 outputs on the io thread. Voice: MIDI notes to pitch, gate, velocity and mod
// CV. CV: eight host parameters to levels. Threads and the rules each method follows: RackBridge.mm.
class RackBridge final : public Plugin
{
public:
  explicit RackBridge(const InstanceInfo& info);
  ~RackBridge() override;

  void ProcessBlock(sample** inputs, sample** outputs, int nFrames) override;   // render
  void OnReset() override;                 // any thread (VST3: setupProcessing, setProcessing(false)): flags a config resend
  void OnActivate(bool active) override;   // main: host (de)activated us -> bridge suspension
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
  std::optional<rackbridge::PortId>* PortSlot(const std::string& signal);
  void OnMain(std::function<void()> fn);         // runs fn on the main thread; dropped once the plug-in is gone
  // Main: the table's sidecar, read once and cached in mSidecars (cleared wherever mTables is); nullptr for an
  // imported table, a missing one or one whose sidecar does not parse.
  const rackbridge::CalibrationSidecar* SidecarOf(const std::string& name);

  // ---- shared between threads ----
  std::atomic<uint32_t> mInstanceId{0};   // 0 before attach, after a failed attach and once the destructor began
  std::atomic<int> mInFlight{0};          // ProcessBlocks inside the bridge path; the destructor waits for 0
  mutable std::mutex mStateMutex;         // guards mState, mLabelFollowsTrack, mPortErrors and mTest* (main + the host's state threads)
  rackbridge::InstanceState mState;
  // The label follows the host's track name (VST3 and AU) while true; persisted next to mState in the state payload.
  // An explicit non-empty setLabel clears it, an empty setLabel sets it again.
  bool mLabelFollowsTrack{true};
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
  std::atomic<int> mLastBlockFrames{0};   // render writes (relaxed) the last nFrames; the snapshot reads it
  std::atomic<int> mLastCycleOffset{0};   // render writes (relaxed) the last block's cycle offset; the snapshot reads it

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
  // (0 off), its volts, and whether the push is still owed. Under mStateMutex like mState: the AU's state thread
  // disarms it on a role change (UnserializeState).
  int mTestOut{0};
  double mTestVolts{0};
  bool mTestDirty{false};
  std::map<std::string, std::array<float, rackbridge::kTableNotes>> mTables;   // filled tables by name; cleared by import/delete/rescan
  std::map<std::string, std::string> mTableErrors;   // tables that failed to load, by name -> the error; cleared wherever mTables is
  rackbridge::plugin::Wants WantedPorts() const { return rackbridge::plugin::wantedPorts(mState, mTestOut); }   // under mStateMutex; pure (wants.h): the active role's (signal, port) wants and the refusals
  std::optional<rackbridge::PortId> Claimed(const std::string& signal) const;    // main: from mLease.claimed()
  bool PushRoleSettings();                      // main: builds RoleSettings from mState + mLease.claimed() + mTables, pushes it
  // main (OnIdle): the armed test level as a raw SetCv on the control ring, once the claimed test port is the armed
  // output and the lease is current for the wants captured with it; false only when the ring refused the push.
  bool PushTestLevel();

  // ---- render thread only ----
  rackbridge::bridge::BlockProducer mProducer;   // the cycle offset and identity, the ClockConfig last sent (block_producer.h)
  rackbridge::bridge::BlockAssembler mAssembler;   // the settings consumer, this block's MIDI, both role producers (block_assembler.h)

  // ---- rings between threads ----
  // MIDI: single producer ProcessMidiMsg, consumer ProcessBlock. VST3 calls ProcessMidiMsg inside process() on the
  // render thread; AU calls it from the host's MIDI thread (IPlugAU::DoMIDIEvent) and, on the render thread, for
  // every message in mMidiMsgsFromEditor, which stays empty because RackBridge never calls iPlug2's `SendMidiMsgFromUI`
  // or `SendMidiMsgsFromUI` (the reviewer greps for a call: `grep -rnE 'SendMidiMsgs?FromUI[[:space:]]*\(' RackBridge/`
  // prints nothing). A fixed ring instead of iPlug2's IMidiQueue (which allocates); a full ring counts.
  rackbridge::bridge::MidiRing mMidiRing;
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
