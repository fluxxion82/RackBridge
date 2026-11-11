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
  kCtrlTagPicker        // M7: the port picker
};

using namespace iplug;
using namespace igraphics;

// RackBridge Input (M4 design §6, M7 design §9.2): an audio effect that applies a stored input trim to the audio Live
// hands it and outputs the calibrated volts / 10 (+1 V = 0.1). It reads the studio and the trims from the shared
// config.json and never opens a device, never talks to the bridge and never asks for the microphone (Live's audio track
// does the input). M7: the input is a port of the studio ("es9.in11"), saved in the state chunk (Decision 41); the
// "Input" parameter keeps meaning es8.in1..4.
// Threads (Decision 52): main (constructor, OnIdle, the editor), any host thread (SerializeState, UnserializeState: AU's
// SetState runs on the host's state thread), render (ProcessBlock, and OnParamChange in VST3 and AU). Every writer of the
// selection takes mStateMutex and publishes the processing snapshots through mCell; render reads the cell (no lock, no
// string) and OnParamChange stores the requested es8 index only (mRequestedEs8), which render applies at once while the
// port is an es8 input and the next writer folds into mInputPort.
class RackBridgeInput final : public Plugin
{
public:
  explicit RackBridgeInput(const InstanceInfo& info);
  ~RackBridgeInput() override;
  void ProcessBlock(sample** inputs, sample** outputs, int nFrames) override;   // render
  void OnIdle() override;                                                      // main
  void OnParamChange(int paramIdx) override;                                   // any thread, render included: no lock
  bool SerializeState(IByteChunk& chunk) const override;                       // any non-render thread
  int UnserializeState(const IByteChunk& chunk, int startPos) override;        // any non-render thread

private:
  // Main. Reads config.json when its modification time changed (or `force`) and the output devices CoreAudio lists
  // (skipped with RACKBRIDGE_NO_DEVICE) at every poll, then installs both and republishes under mStateMutex.
  void LoadConfig(bool force);
  // Under mStateMutex: the effective port's and the four es8 snapshots, published to render.
  void PublishLocked();
  // Main (the editor's picker): the state's port becomes `port`; an es8 port also moves the parameter (the host sees it).
  void PickPort(const std::string& port);

  // ---- every non-render writer, under mStateMutex (Decision 52) ----
  // `mutable`: SerializeState is const in iPlug2 and takes it too.
  mutable std::mutex mStateMutex;               // every non-render writer; guards mInputPort
  std::optional<std::string> mInputPort;        // under mStateMutex; nullopt: the parameter decides (v0.1, new)
  rackbridge::StudioConfig mConfig;             // under mStateMutex: the last config.json read (default: v0.1's studio)
  rackbridge::StudioTable mTable;               // under mStateMutex: StudioTable(mConfig.studio)
  std::vector<rackbridge::NamedDevice> mPresent;   // under mStateMutex: main's last device list (writers off main use it)
  uint64_t mSelectionVersion{0};                // under mStateMutex: moves at every publication (the editor refreshes)
  // ---- automation -> render, writers ----
  std::atomic<int8_t> mRequestedEs8{-1};        // OnParamChange's requested es8 index (0..3), lock-free
  // ---- writers -> render ----
  rackbridge::input::InputProcessingCell mCell;
  // ---- render ----
  rackbridge::input::RenderView mView;          // the last good copy of the cell (kept across a torn read)
  // ---- render -> main ----
  std::atomic<double> mPeakVolts{0.0};             // the largest |V| since main last took it (exchange)
  std::atomic<double> mLastVolts{0.0};             // the last block's mean
  std::atomic<uint32_t> mWarnBits{0};              // bit 0 channels differ, 1 clipped, 2 out of range; main takes them
  // ---- main ----
  // OnIdle against the AUv2's off-main disposal (RackBridge.mm's MainEntry pattern): a tick counts itself, then returns
  // at once when mRetired is set; the destructor sets it, then waits for the count (bounded).
  std::atomic<bool> mRetired{false};
  std::atomic<int> mIdleTicks{0};
  bool mNoDevice{false};
  std::string mConfigPath;
  long long mConfigStamp{-1};                      // the file's modification time last read (ns); -1: never read
  std::chrono::steady_clock::time_point mLastConfigPoll{}, mWarnUntil{}, mPeakUntil{};
  double mPeakShown{0.0};
  std::string mWarning;
  uint64_t mShownVersion{~uint64_t(0)};            // the selection the editor shows
};
