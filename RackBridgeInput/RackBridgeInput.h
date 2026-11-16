#pragma once

#include "IPlug_include_in_plug_hdr.h"

#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "input_effect_core.h"
#include "rackbridge/bridge/capture_ring.h"

const int kNumPresets = 1;

enum EParams
{
  kParamInput = 0,   // es8.in1..4 (0..3): the port while the state names none or an es8 input (automation's identity)
  kNumParams
};

enum ECtrlTags
{
  kCtrlTagVolts = 0,
  kCtrlTagMeter,
  kCtrlTagStatus,
  kCtrlTagWarning,
  kCtrlTagInputTabs,    // M7: the "Input" parameter's tabs, hidden while the port is another module's
  kCtrlTagFromPicker,   // M7: "Input: from the picker" in the tabs' place
  kCtrlTagPicker,       // M7: the port picker
  kCtrlTagDirect,       // M7 Task 19a: a direct port's line (why it plays 0 V, else the drift counts)
  kCtrlTagSource        // the status line's second row: where the samples come from ("direct from ES-8, ~16 ms")
};

using namespace iplug;
using namespace igraphics;

// RackBridge Input (M4 design §6, M7 design §9.2, §9.3): an audio effect that applies a stored input trim to the audio
// Live hands it and outputs the calibrated volts / 10 (+1 V = 0.1). It reads the studio and the trims from the shared
// config.json and never talks to the bridge. A port on Live's device never opens one (Live's audio track does the
// input); a port on another device is captured directly from it (design §9.3, Decision 55: the image's CaptureHub, one
// input-only IOProc per device, a ring each instance reads with its own drift controller): CV and gates whose high and
// low phases last at least 2 samples, ~N ms behind, 0 V in a bounce. The plug-in shows no microphone dialog of its own
// (the hub reads Live's authorization; macOS may prompt for Live). M7: the input is a port of the studio ("es9.in11"),
// saved in the state chunk (Decision 41); the "Input" parameter keeps meaning es8.in1..4.
// Threads (Decision 52): main (constructor, OnIdle, the editor), any host thread (SerializeState, UnserializeState: AU's
// SetState runs on the host's state thread), render (ProcessBlock, and OnParamChange in VST3 and AU). Every writer of the
// selection takes mStateMutex and publishes the processing snapshots through mCell; render reads the cell (no lock, no
// string) and OnParamChange stores the requested es8 index only (mRequestedEs8), which render applies at once while the
// port is an es8 input and the next writer folds into mInputPort. Direct capture (Task 19a): only main acquires a hub
// reference, and only after a real-time block played the direct port (mDemand, 19a-R1: nothing at construction, a
// state load, a scan or auval; released after kDirectUnused without one); a writer off main publishes a direct port
// without a ring (0 V, main acquires at its next tick);
// render enter()s mRenderPins before it reads the cell and leave()s after its last ring access, and a reference is
// released only once a publication without its ring is out and the pins drained.
class RackBridgeInput final : public Plugin
{
public:
  explicit RackBridgeInput(const InstanceInfo& info);
  ~RackBridgeInput() override;
  void ProcessBlock(sample** inputs, sample** outputs, int nFrames) override;   // render
  void OnIdle() override;                                                      // main
  void OnParamChange(int paramIdx) override;                                   // any thread, render included: no lock
  void OnReset() override;                                                     // any thread: one store
  bool SerializeState(IByteChunk& chunk) const override;                       // any non-render thread
  int UnserializeState(const IByteChunk& chunk, int startPos) override;        // any non-render thread

private:
  // Main. Reads config.json when its modification time changed (or `force`) and the output devices CoreAudio lists
  // (skipped with RACKBRIDGE_NO_DEVICE) at every poll, then installs both and republishes under mStateMutex.
  void LoadConfig(bool force);
  // Under mStateMutex: the effective port's and the four es8 snapshots, published to render. Task 19a: first the source
  // rule (mSource) and the hub reference's transition (reconcileDirect: main acquires before it publishes), then the
  // publication, then the old reference released once the render pins drained (else kept in mPendingRelease).
  void PublishLocked();
  // Under mStateMutex, after the publication: `uid`'s reference back to the hub once no render block can still read its
  // ring (waiting up to `wait`), else queued for OnIdle.
  void ReleaseLocked(const std::string& uid, std::chrono::milliseconds wait);
  // Main (the editor's picker): the state's port becomes `port`; an es8 port also moves the parameter (the host sees it);
  // when the saved state moved (pickStep), the host is told (MarkStateDirty), whatever the port.
  void PickPort(const std::string& port);
  // Main: tells the host the instance state changed (VST3 IComponentHandler2::setDirty; AUv2 the PresentPreset
  // notification), as RackBridge's MarkStateDirty.
  void MarkStateDirty();

  // ---- every non-render writer, under mStateMutex (Decision 52) ----
  // `mutable`: SerializeState is const in iPlug2 and takes it too.
  mutable std::mutex mStateMutex;               // every non-render writer; guards mInputPort
  std::optional<std::string> mInputPort;        // under mStateMutex; nullopt: the parameter decides (v0.1, new)
  // under mStateMutex: the last config.json read; before one reads (missing, broken or unreadable at the first load),
  // the first-run setup (Phase G: no input port), never v0.1's studio
  rackbridge::StudioConfig mConfig{rackbridge::firstRunConfig()};
  rackbridge::StudioTable mTable;               // under mStateMutex: effectTable(mConfig) (none when refused)
  std::vector<rackbridge::NamedDevice> mPresent;   // under mStateMutex: main's last device list (writers off main use it)
  uint64_t mSelectionVersion{0};                // under mStateMutex: moves at every publication (the editor refreshes)
  rackbridge::input::DirectHeld<rackbridge::bridge::CaptureRing> mHeld;   // under mStateMutex: the hub reference
  std::vector<std::string> mPendingRelease;     // under mStateMutex: references whose render drain timed out
  rackbridge::input::SourceChoice mSource;      // under mStateMutex: the effective port's source (the editor's)
  bool mReconcilePending{false};                // under mStateMutex: an off-main writer left a reference for main
  // 19a-R1: render's request for a direct port (request(): render, lock-free); demanded()/service() under mStateMutex.
  // No hub reference is acquired before a real-time block asked and OnIdle took it.
  rackbridge::input::DirectDemand mDemand;
  // ---- automation -> render, writers ----
  std::atomic<int8_t> mRequestedEs8{-1};        // OnParamChange's requested es8 index (0..3), lock-free
  // ---- writers -> render ----
  rackbridge::input::InputProcessingCell mCell;
  // ---- render ----
  rackbridge::input::RenderView mView;          // the last good copy of the cell (kept across a torn read)
  rackbridge::bridge::CaptureReader mReader;    // a direct port's position and drift controller (counters: main reads)
  std::array<double, rackbridge::bridge::kMaxReadBlock> mDirectScratch{};   // one host block of a direct port
  double mLastOut{0.0};                         // the last value emitted for a direct port (0 after a refusal)
  // ---- render <-> writers ----
  rackbridge::input::RenderPins mRenderPins;    // blocks that may touch a published ring
  // ---- render -> main ----
  std::atomic<double> mPeakVolts{0.0};             // the largest |V| since main last took it (exchange)
  std::atomic<double> mLastVolts{0.0};             // the last block's mean
  std::atomic<uint32_t> mWarnBits{0};              // bit 0 channels differ, 1 clipped, 2 out of range; main takes them
  std::atomic<uint32_t> mDirectBits{0};            // directBlock's and tornBlock's kDirect* bits; main takes them
  std::atomic<int> mLastFrames{0};                 // the latest real-time block's size (OnReset: 0)
  // ---- main ----
  // OnIdle against the AUv2's off-main disposal (RackBridge.mm's MainEntry pattern): a tick counts itself, then returns
  // at once when mRetired is set; the destructor sets it, then waits for the count (bounded).
  std::atomic<bool> mRetired{false};
  std::atomic<int> mIdleTicks{0};
  bool mNoDevice{false};
  std::string mConfigPath;
  long long mConfigStamp{-1};                      // the modification time of the config last taken (ns); -1: none
  std::chrono::steady_clock::time_point mLastConfigPoll{}, mWarnUntil{}, mPeakUntil{}, mOfflineUntil{}, mStalledUntil{};
  double mPeakShown{0.0};
  std::string mWarning;
  uint64_t mShownVersion{~uint64_t(0)};            // the selection the editor shows
  std::string mShownStatus;                        // its port and trim line (the source text follows it every tick)
};
