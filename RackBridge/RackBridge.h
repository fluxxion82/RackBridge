#pragma once

#include "IPlug_include_in_plug_hdr.h"

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rackbridge/bridge/block_producer.h"
#include "rackbridge/bridge/bridge.h"
#include "rackbridge/bridge/calibration_library.h"
#include "rackbridge/bridge/suspension_gate.h"
#include "rackbridge/command.h"
#include "rackbridge/config.h"
#include "rackbridge/ports.h"
#include "snapshot_json.h"

using namespace iplug;

// The Clock role: Live's transport, tempo and position go to the bridge's clock generator, which drives the
// chosen ES-5 gates / ES-8 outputs on the io thread. Threads and the rules each method follows: RackBridge.mm.
class RackBridge final : public Plugin
{
public:
  explicit RackBridge(const InstanceInfo& info);
  ~RackBridge() override;

  void ProcessBlock(sample** inputs, sample** outputs, int nFrames) override;   // render
  void OnReset() override;                 // any thread (VST3: setupProcessing, setProcessing(false)): flags a config resend
  void OnActivate(bool active) override;   // main: host (de)activated us -> bridge suspension
  void ProcessMidiMsg(const IMidiMsg&) override {}   // render; AU only (PLUG_DOES_MIDI_IN): MIDI is accepted and dropped

  void* OpenWindow(void* pParent) override;
  void CloseWindow() override;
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
  using Ports = std::array<std::optional<rackbridge::PortId>, 3>;   // clock, run, reset
  // Version 1 (M1): two parameter doubles (rate, pulse width). Version 2: all kNumParams.
  static constexpr uint8_t kStateVersion = 2;
  // The parameter doubles a chunk of this version carries: 2 for version 1, kNumParams for 2, -1 for an unknown one.
  static int ParamsInChunk(uint8_t version);

  // Main thread. Dedupe the chosen ports (clock, run, reset), claim them in the registry, push ClockPorts.
  // false when the push failed (ring full): OnIdle retries.
  bool ApplyPorts();
  // Main thread. ClockPorts for mClaimed on this instance's control ring (flags 0 frees the clock). Nothing is
  // pushed while the device is stopped (generation 0): the io thread would drop it, and the next generation
  // re-sends. false only when the push failed.
  bool PushClockPorts();
  // Main thread. The Clock role with at least one of clock, run and reset claimed (mStateMutex for the role):
  // this instance wants a clock entry in the renderer, so OnIdle retries ClockPorts until clockRevision(id)
  // reports mClaimRevision, and the snapshot's bridge.clockActive says whether it does.
  bool ClockWanted() const;
  void PushSnapshot();                  // main (hops there otherwise): sends kMsgTagSnapshot when an editor is open
  rackbridge::plugin::SnapshotData BuildSnapshot();   // main: the instance, bridge status, config, registry and devices
  std::string SnapshotJson();           // main: snapshotJson(BuildSnapshot()) (snapshot_json.h)
  std::string HostTrackName() const;    // main; VST3: the channel name Live gives us, else ""
  // main: a kMsgTagCommand payload. Returns "" when it was a valid command, else why not (commandError).
  std::string HandleCommand(const std::string& json);
  void OnMain(std::function<void()> fn);         // runs fn on the main thread; dropped once the plug-in is gone

  // ---- shared between threads ----
  std::atomic<uint32_t> mInstanceId{0};   // 0 before attach, after a failed attach and once the destructor began
  std::atomic<int> mInFlight{0};          // ProcessBlocks inside the bridge path; the destructor waits for 0
  mutable std::mutex mStateMutex;         // guards mState, mLabelFollowsTrack and mPortErrors (main + the host's state threads)
  rackbridge::InstanceState mState;
  // The label follows the host's track name (VST3) while true; persisted next to mState in the state payload.
  // An explicit non-empty setLabel clears it, an empty setLabel sets it again.
  bool mLabelFollowsTrack{true};
  // {signal, reason}; recomputed by every ApplyPorts (which retries the claims), so an error lasts exactly as long
  // as the port stays unavailable. Failed ports stay in mState.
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
  Ports mClaimed{};                        // the ports this instance holds in the registry (sent with ClockPorts)
  // The revision every ClockPorts carries (Command::revision); clockRevision(id) reports it once the renderer
  // accepted one. Task 15 advances it on every lease grant. It starts at 1: the bridge reads 0 for "no entry" and
  // "no grant", so a refused or lost claim never reads as current by accident.
  uint32_t mClaimRevision{1};
  // The calibration library (names for the snapshot; tables for the Voice role). Each instance owns its own and
  // rescans it when the editor opens, so another instance's import shows up.
  rackbridge::bridge::CalibrationLibrary mCalibrations{rackbridge::bridge::CalibrationLibrary::defaultDir()};
  SteadyClock::time_point mLastPortsPush{};
  SteadyClock::time_point mLastSnapshotPush{};
  SteadyClock::time_point mLastStatusPoll{};
  SteadyClock::time_point mLastLog{};

  // ---- render thread only ----
  rackbridge::bridge::BlockProducer mProducer;   // the cycle offset and identity, the ClockConfig last sent (block_producer.h)

  // Shared with the main-thread hops OnMain queues: a hop runs under `mutex` and skips its work once `alive`
  // is false; the destructor flips `alive` under the same mutex (ChordLab's pattern).
  struct Lifeline
  {
    std::mutex mutex;
    bool alive = true;
  };
  std::shared_ptr<Lifeline> mLifeline = std::make_shared<Lifeline>();
};
