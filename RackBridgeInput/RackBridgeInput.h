#pragma once

#include "IPlug_include_in_plug_hdr.h"

#include <array>
#include <atomic>
#include <chrono>
#include <string>

#include "input_effect_core.h"

const int kNumPresets = 1;

enum EParams
{
  kParamInput = 0,   // which ES-8 input's trim to apply: 0..3 = ES-8 in 1..4 (Live picks the actual channel)
  kNumParams
};

enum ECtrlTags
{
  kCtrlTagVolts = 0,
  kCtrlTagMeter,
  kCtrlTagStatus,
  kCtrlTagWarning
};

using namespace iplug;
using namespace igraphics;

// RackBridge Input (M4 design §6): an audio effect that applies a stored ES-8 input trim to the audio Live hands it and
// outputs the calibrated volts / 10 (+1 V = 0.1). It reads the trims from the shared config.json and never opens a
// device, never talks to the bridge and never asks for the microphone (Live's audio track does the input).
// Threads: main (constructor, OnIdle, the editor), render (ProcessBlock). Main reads config.json (once at construction,
// then whenever its modification time changes, polled once a second), resolves the device's UID again at every poll,
// and publishes each input's gain and offset to the render thread, each pair in one atomic word (TrimCell); the render
// thread publishes the last blocks' meter and warning facts back.
class RackBridgeInput final : public Plugin
{
public:
  explicit RackBridgeInput(const InstanceInfo& info);
  ~RackBridgeInput() override;
  void ProcessBlock(sample** inputs, sample** outputs, int nFrames) override;   // render
  void OnIdle() override;                                                      // main

private:
  // Main. Reads config.json when its modification time changed (or `force`), then resolves the configured device's UID
  // again (a CoreAudio property read at every poll, skipped with RACKBRIDGE_NO_DEVICE) and, when the UID or the config
  // changed, picks each input's trim and publishes it (input_effect_core.h TrimChoice).
  void LoadConfig(bool force);

  // ---- main -> render ----
  std::array<rackbridge::input::TrimCell, 4> mTrims{};   // per ES-8 input, gain and offset in one word: a trim change
                                                         // lands whole at the next block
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
  rackbridge::input::TrimChoice mChoice;           // the config read, the device's UID, each input's pick
  std::chrono::steady_clock::time_point mLastConfigPoll{}, mWarnUntil{}, mPeakUntil{};
  double mPeakShown{0.0};
  std::string mWarning;
};
