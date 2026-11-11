#pragma once

// The calibration commands' pure parts (M3 design §5 and §8): payload parsing, the refusal reasons, the run check
// every OnIdle makes, the epoch's rule at a role or port edit (design §13), the microphone decision, the curve for
// the snapshot and the sidecar's date. RackBridge.mm
// (main thread) calls them from HandleCommand, OnIdle and BuildSnapshot; tests/calibration_commands_test.cpp tests
// them with plain clang++ (tests/run_calibration_commands.sh, part of check.sh --plugin): the commands themselves
// arrive through OnMessage, which no automated host reaches (M2 errata, Task 16).
// Header-only; no bridge, iPlug2, Foundation or AVFoundation.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "nlohmann/json.hpp"
#include "rackbridge/config.h"
#include "rackbridge/ports.h"
#include "snapshot_json.h"

namespace rackbridge::plugin::cal {

// calibration.error codes the plug-in adds to the calibrator's own (abortReasonName: noSignal, unsteady,
// notTracking, drifting, overruns, inputLost, sinkFailed, tooFewNotes, unsupportedRate, driftReference, cancelled).
// The editor maps each to its text.
inline constexpr const char* kPermissionDenied = "permissionDenied";   // AVCaptureDevice denied or restricted
inline constexpr const char* kCaptureFailed = "captureFailed";         // InputCapture::start refused (errorDetail says why)
inline constexpr const char* kDeviceRestarted = "deviceRestarted";     // a new bridge generation began
inline constexpr const char* kBridgeStopped = "bridgeStopped";         // the bridge left Running (lost, stopped, error)
inline constexpr const char* kPortLost = "portLost";                   // the calibrated voice's own pitch port changed or its claim went
inline constexpr const char* kVoicesChanged = "voicesChanged";         // the voice count was raised, or another voice's port (or the velocity or mod port) changed
inline constexpr const char* kRoleChanged = "roleChanged";             // the instance is no longer a Voice (setRole, state load)
inline constexpr const char* kRenderedOffline = "renderedOffline";     // Live rendered offline (export, freeze): suspended
inline constexpr const char* kSuspended = "suspended";                 // deactivated, or bypassed (the AU's bypass deactivates)
inline constexpr const char* kTimelineLost = "timelineLost";           // M7: Live's timeline was lost (foreign engine): suspended
inline constexpr const char* kStateLoaded = "stateLoaded";             // a preset, an undo or the set loaded over the instance

inline constexpr size_t kMaxCurvePoints = 140;   // design §5: "points is at most 140 pairs"
inline constexpr int kMaxChannel = 256;          // an input channel number beyond any CoreAudio device's

// ---- payloads ----------------------------------------------------------------------------------------------

// An integer JSON number in [lo, hi] (lo >= 0); nullopt for anything else (2.5, true, "2"). RackBridge.mm's intIn.
inline std::optional<int> integerIn(const nlohmann::json& v, int lo, int hi)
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

// A finite JSON number; nullopt for anything else.
inline std::optional<double> finiteNumber(const nlohmann::json& j, const char* key)
{
  if (!j.contains(key) || !j[key].is_number())
    return std::nullopt;
  const double v = j[key].get<double>();
  return std::isfinite(v) ? std::optional<double>(v) : std::nullopt;
}

// openCalibration {voice: 1-4}
inline std::optional<int> parseOpen(const nlohmann::json& j, std::string& error)
{
  const std::optional<int> v = j.contains("voice") ? integerIn(j["voice"], 1, 4) : std::nullopt;
  if (!v)
    error = "openCalibration: \"voice\" must be an integer 1-4";
  return v;
}

struct ListenArgs
{
  std::string uid;
  int channel{1};   // 1-based
};

// setListenInput {deviceUID: non-empty string, channel: 1-256}
inline std::optional<ListenArgs> parseListen(const nlohmann::json& j, std::string& error)
{
  if (!j.contains("deviceUID") || !j["deviceUID"].is_string() || j["deviceUID"].get<std::string>().empty())
  {
    error = "setListenInput: \"deviceUID\" must be a non-empty string";
    return std::nullopt;
  }
  const std::optional<int> ch = j.contains("channel") ? integerIn(j["channel"], 1, kMaxChannel) : std::nullopt;
  if (!ch)
  {
    error = "setListenInput: \"channel\" must be an integer 1-256";
    return std::nullopt;
  }
  return ListenArgs{j["deviceUID"].get<std::string>(), *ch};
}

struct StartArgs
{
  std::string name;
  double a4{440.0};
  double lo{-4.0};
  double hi{7.5};
};

// startCalibration {name: string, a4, lo, hi: finite numbers}. The name rules (CalibrationLibrary::validName, not
// already listed) and the ranges (normaliseRequest: A4 415-466, ±9 V clamp, at least 2 V) are the plug-in's next
// checks: they need the library and the bridge.
inline std::optional<StartArgs> parseStart(const nlohmann::json& j, std::string& error)
{
  if (!j.contains("name") || !j["name"].is_string())
  {
    error = "startCalibration: \"name\" must be a string";
    return std::nullopt;
  }
  const std::optional<double> a4 = finiteNumber(j, "a4");
  const std::optional<double> lo = finiteNumber(j, "lo");
  const std::optional<double> hi = finiteNumber(j, "hi");
  if (!a4 || !lo || !hi)
  {
    error = "startCalibration: \"a4\", \"lo\" and \"hi\" must be finite numbers";
    return std::nullopt;
  }
  return StartArgs{j["name"].get<std::string>(), *a4, *lo, *hi};
}

struct SaveArgs
{
  bool use{false};
  std::optional<std::string> name;   // absent (or null): the name Start was given
};

// saveCalibration {use: boolean, name?: string or null}. A name replaces the one Start was given (a Save refused with
// "name in use", when an import or another instance took the name since Start, is retried under another); its rules
// (CalibrationLibrary::validName, not already listed) are the plug-in's next checks, as for startCalibration.
inline std::optional<SaveArgs> parseSave(const nlohmann::json& j, std::string& error)
{
  if (!j.contains("use") || !j["use"].is_boolean())
  {
    error = "saveCalibration: \"use\" must be a boolean";
    return std::nullopt;
  }
  SaveArgs a;
  a.use = j["use"].get<bool>();
  if (j.contains("name") && !j["name"].is_null())
  {
    if (!j["name"].is_string())
    {
      error = "saveCalibration: \"name\" must be a string or null";
      return std::nullopt;
    }
    a.name = j["name"].get<std::string>();
  }
  return a;
}

// selectCalibration {name: string or null}. Outer nullopt: refused; inner nullopt: nothing selected.
inline std::optional<std::optional<std::string>> parseSelect(const nlohmann::json& j, std::string& error)
{
  if (j.contains("name") && j["name"].is_null())
    return std::optional<std::string>{};
  if (!j.contains("name") || !j["name"].is_string())
  {
    error = "selectCalibration: \"name\" must be a string or null";
    return std::nullopt;
  }
  return std::optional<std::string>(j["name"].get<std::string>());
}

// ---- refusals ----------------------------------------------------------------------------------------------

// "voice 2 of 'Bass' is calibrating": the caption of a Voice row while another run holds the process (design §6).
// M4: the hold's voice 0 is an input trim run (route_commands.h): "'Bass' is trimming an input".
inline std::string holderText(int voice, const std::string& label)
{
  if (voice == 0)
    return "'" + label + "' is trimming an input";
  return "voice " + std::to_string(voice) + " of '" + label + "' is calibrating";
}

struct Hold
{
  uint32_t instanceId{0};
  int voice{0};
  std::string label;
};

// Bridge::tryBeginCalibration's refusal as text: the holder that has the measurement hold, or, when none was filled
// in (instance 0: this instance's slot is not live, e.g. retired by a stop), the slot's own reason.
inline std::string beginRefusal(const Hold& h)
{
  return h.instanceId == 0 ? std::string("no instance slot") : holderText(h.voice, h.label);
}

// What openCalibration checks, gathered by the plug-in on main.
struct OpenFacts
{
  bool noDevice{false};          // RACKBRIDGE_NO_DEVICE: auval and the smoke test never reach AVCaptureDevice
  uint32_t instanceId{0};
  bool voiceRole{false};
  int voices{1};
  int voice{1};
  bool bridgeRunning{false};
  bool active{true};             // activated and the bridge slot not suspended (no bypass, no offline render in force)
  bool pitchClaimed{false};      // Claimed("pitch<voice>") is an ES-8 output
  std::string pitchCv12;         // M7 Task 17a (design §10): that port's name when it is a Cv12 port (refused), else ""
  int sweepingVoice{0};          // this instance's accepted sweep (sweepActive): its voice; 0 otherwise
  std::optional<Hold> holder;    // Bridge::status().calibration
  // OnIdle has caught up: no ports pass pending (mPortsDirty) and the bridge's generation is the one it last handled.
  // Otherwise that pass (another voice's port edited, an AU state load) or the new generation's branch would end
  // the run it finds on its next tick (voicesChanged, deviceRestarted) right after Calibrate.
  bool settled{true};
};

// "" when openCalibration may go ahead, else the reason (HandleCommand prefixes "openCalibration: "). The checks
// in this order: the first that fails is the one shown.
inline std::string openRefusal(const OpenFacts& f)
{
  if (f.noDevice)
    return "device disabled";
  if (f.instanceId == 0)
    return "no instance slot";
  if (!f.voiceRole)
    return "the role is not Voice";
  if (f.voice < 1 || f.voice > f.voices)
    return "voice " + std::to_string(f.voice) + " is not active";
  if (!f.bridgeRunning)
    return "bridge stopped";
  if (!f.active)
    return "the instance is deactivated, bypassed or rendering offline";
  if (!f.pitchClaimed)
    return "set a pitch port first";
  if (!f.pitchCv12.empty())   // 12-bit, updated every 24 samples: no table can be measured or played on it
    return f.pitchCv12 + " is a 12-bit output: it cannot be calibrated";
  if (f.sweepingVoice != 0)
    return "voice " + std::to_string(f.sweepingVoice) + " is calibrating";
  // M4: this instance's own input trim run holds the process too (Bridge::tryBeginCalibration answers its holder yes,
  // so the hold must not be taken over).
  if (f.holder && (f.holder->instanceId != f.instanceId || f.holder->voice == 0))
    return holderText(f.holder->voice, f.holder->label);
  if (!f.settled)
    return "the ports are being updated; try again";
  return {};
}

// "" when the panel's input list has `a.uid` with at least `a.channel` channels, else the reason.
inline std::string listenRefusal(const std::vector<SnapshotData::Calibration::Input>& inputs, const ListenArgs& a)
{
  for (const auto& in : inputs)
    if (in.uid == a.uid)
      return a.channel <= int(in.channels.size())
                 ? std::string()
                 : "channel " + std::to_string(a.channel) + " is not an input of " + in.device;
  return "no input device \"" + a.uid + "\" (reopen the panel to list the inputs again)";
}

// The check OnIdle makes while a run holds the voice (design §8 "pitch port lost"): nullptr while the instance is
// still a Voice, the voice still active, its chosen pitch port still the one the run drives and still claimed;
// otherwise the abort code.
inline const char* runCheck(bool voiceRole, int voices, int voice, const std::optional<PortId>& chosen,
                            const std::optional<PortId>& claimed, PortId calibrated)
{
  if (!voiceRole)
    return kRoleChanged;
  if (voice > voices || chosen != calibrated || claimed != calibrated)
    return kPortLost;
  return nullptr;
}

// ---- the invalidation epoch at the edit (design §13) ----------------------------------------------------------

// The signals a calibration run depends on through the voices: pitch1-4, gate1-4, velocity, mod and (M5) aux1-4. The Clock
// role's clock, run and reset and the CV slots' cv1-8 are no voice's (a run spans the Voice role only, and a role
// change bumps on its own); the Output-trim Test claim is never a setPort signal.
inline bool voicePortSignal(const std::string& signal)
{
  if (signal == "velocity" || signal == "mod")
    return true;
  for (const std::string prefix : {"pitch", "gate", "aux"})
    if (signal.size() == prefix.size() + 1 && signal.compare(0, prefix.size(), prefix) == 0 && signal.back() >= '1' &&
        signal.back() < '1' + VoiceSettings::kMaxVoices)   // PortSlot's limit
      return true;
  return false;
}

// setRole's and setPort's bump (RackBridge.mm, main, under mStateMutex, before the value changes): the cause, or
// nullptr when nothing a run depends on changes. At the edit, not at the next ports pass: Voice -> Clock -> Voice,
// or a pitch port A -> B -> A, between two passes leaves the pass nothing to compare, but the epoch the run recorded
// has moved twice.
inline const char* roleEditCause(Role from, Role to)
{
  return from != to ? kRoleChanged : nullptr;
}
// `voice` is the calibrated voice (1-based; 0 with no run). The text names what changed: portLost only for that
// voice's own pitch port (fable round 2: "Voice 1's pitch port changed" would be wrong for voice 2's gate), else
// voicesChanged.
inline const char* portEditCause(const std::string& signal, const PortRef& from, const PortRef& to, int voice)
{
  if (!voicePortSignal(signal) || from == to)
    return nullptr;
  return signal == "pitch" + std::to_string(voice) ? kPortLost : kVoicesChanged;
}
// setVoice's bump (the same place and rule): the voice count is the one setVoice field that can make the calibrated
// voice inactive (runCheck's "Voices lowered below it"; wants.h claims pitch and gate for the first `voices` slots
// only). The mode cannot (Mono plays the note on every pair, voice_allocator.cpp), nor can legato, the velocity range
// or the mod source. Like a voice port, any change of the count bumps: Voices 2 -> 1 -> 2 between two passes leaves
// the pass nothing to compare. portLost only when the count falls below the calibrated voice `voice` (it goes
// inactive, its pitch claim goes); a raised count, or a lowered one that leaves it active, is voicesChanged: the
// other voices' claims moved, its own pitch port did not.
inline const char* voiceCountEditCause(int from, int to, int voice)
{
  if (from == to)
    return nullptr;
  return to < voice ? kPortLost : kVoicesChanged;
}

// Start's signal check, the editor's own (CalibrationPanelModel.canStart): the calibrator's listen state is steady, or
// clipping (which it reports only for a measured tone, design §8: the sweep is allowed and flagged).
inline bool listenAllowsStart(const std::string& listenState)
{
  return listenState == "steady" || listenState == "clipping";
}

// ---- the accepted sweep -------------------------------------------------------------------------------------

// What main knows of the panel's run (RackBridge::CalibrationSweeping gathers it).
struct SweepFacts
{
  bool calibrator{false};   // a listen started a calibrator (mCalibrator)
  bool held{false};         // the hold and the mute are the panel's (mCal.held)
  bool aborted{false};      // the run ended with a reason (mCal.aborted)
  bool result{false};       // OnCalibrationOver took the Result (mCal.outcome)
  bool accepted{false};     // startCalibration went through (mCal.name: set only there, cleared only by a close)
};

// A sweep main accepted and has not seen end, from Start's acceptance (the calibrator still reads listen until its
// worker finishes the listen window it is in) through the worker's end (its Result or its own abort reads in the
// calibrator before the hop to OnCalibrationOver runs). Cancel ends it, openCalibration refuses every voice, and
// setListenInput refuses (the run's name alone already does there).
inline bool sweepActive(const SweepFacts& f)
{
  return f.calibrator && f.held && !f.aborted && !f.result && f.accepted;
}

// The snapshot's phase: "aborted" for an ended run, "idle" without a calibrator, else the calibrator's
// (calPhaseName), except that an accepted sweep whose calibrator still reads listen reads "scout": the editor's Cancel
// and its Calibrate… captions follow the plug-in's checks from the acceptance on.
inline const char* shownPhase(bool aborted, const char* calibratorPhase, bool active)
{
  if (aborted)
    return "aborted";
  if (!calibratorPhase)
    return "idle";
  if (active && std::string(calibratorPhase) == "listen")
    return "scout";
  return calibratorPhase;
}

// ---- the microphone ------------------------------------------------------------------------------------------

enum class MicAction : uint8_t { Start, Ask, Refuse };

// AVAuthorizationStatus as its raw value (NotDetermined 0, Restricted 1, Denied 2, Authorized 3): Ask while not
// determined (requestAccessForMediaType:), Start when authorized, Refuse for denied, restricted or anything newer.
inline MicAction micAction(long status)
{
  switch (status)
  {
    case 0: return MicAction::Ask;
    case 3: return MicAction::Start;
    default: return MicAction::Refuse;
  }
}

// ---- curves and the sidecar --------------------------------------------------------------------------------

// Cents of `hz` against Linear 1 V/oct at `a4` (note 60 at 0 V): the calibrator's progress points use the same.
inline double linearCents(double volts, double hz, double a4)
{
  const double linear = a4 * std::pow(2.0, (60.0 + 12.0 * volts - 69.0) / 12.0);
  return 1200.0 * std::log2(hz / linear);
}

// At most `max` points, evenly spaced by index, the first and the last kept.
inline std::vector<std::pair<double, double>> thinPoints(const std::vector<std::pair<double, double>>& p, size_t max)
{
  if (p.size() <= max)
    return p;
  if (max == 0)
    return {};
  if (max == 1)
    return {p.back()};
  std::vector<std::pair<double, double>> out;
  out.reserve(max);
  const double step = double(p.size() - 1) / double(max - 1);
  for (size_t i = 0; i < max; ++i)
    out.push_back(p[size_t(std::lround(double(i) * step))]);
  return out;
}

// A sidecar's measurements (volts, hz) as the library curve: cents against Linear at its A4, thinned to 140.
inline std::vector<std::pair<double, double>> sidecarCurve(const std::vector<std::pair<double, double>>& voltsHz, double a4)
{
  std::vector<std::pair<double, double>> c;
  c.reserve(voltsHz.size());
  for (const auto& [volts, hz] : voltsHz)
    if (std::isfinite(volts) && std::isfinite(hz) && hz > 0.0)
      c.emplace_back(volts, linearCents(volts, hz, a4));
  return thinPoints(c, kMaxCurvePoints);
}

// "YYYY-MM-DDTHH:MM:SS" (CalibrationSidecar::date), from a local time.
inline std::string sidecarDate(const std::tm& local)
{
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &local);
  return buf;
}

// "es8.out3" for a sidecar's output 1..8; nullopt for 0 (unknown) or anything out of range.
inline std::optional<std::string> outputPortName(int outputPort)
{
  if (outputPort < 1 || outputPort > kEs8Outs)
    return std::nullopt;
  return "es8.out" + std::to_string(outputPort);
}

}  // namespace rackbridge::plugin::cal
