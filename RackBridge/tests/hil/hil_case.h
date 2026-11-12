#pragma once
// The hardware test host's pure part (no VST3 SDK, no CoreAudio): the state envelope, the case file and its
// timeline, the expected claims and the snapshot read-back. Tested in hil_case_test.cpp; used by rb_hil.mm.
// Plan: docs/plans/2026-10-28-hil-rig.md, Phase A.
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "nlohmann/json.hpp"
#include "rackbridge/studio.h"
#include "rackbridge/studio_table.h"

namespace rackbridge::hil {

// The plug-in's own parameters (RackBridge.mm constructor): Clock: Rate, Clock: Pulse width, Voice: Octave,
// Voice: Fine, Voice: Bend range, CV 1..8; plain values.
constexpr int kOwnParams = 13;
constexpr double kDefaults[kOwnParams] = {4, 5, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0};

// v2 envelope: u8 2, i32 len, payload, 13 doubles (plain values), i32 bypass 0 (vst3_smoke.cpp, envelope2).
std::vector<uint8_t> buildEnvelope(const std::string& payloadJson, const std::array<double, kOwnParams>& plain);
// Payload with "label" forced to `label` and "labelFollowsTrack" false; error if not an object or "role" missing.
std::optional<std::string> labelledPayload(const nlohmann::json& envelope, const std::string& label, std::string& err);

// ---- The case file (plan, Task 3) ----
// Keys rb_hil reads: name, envelope, params, transport, timeline, duration_ms; any other key is ignored.

enum class Kind { NoteOn, NoteOff, PolyPressure, Param, Transport, State, Mark };
struct Entry {
  Kind kind{Kind::Mark};
  int64_t sample{0};      // timeline sample
  int index{0};           // position in the case's timeline
  uint8_t status{0}, d1{0}, d2{0};   // the MIDI bytes as written (a CC, aftertouch or bend entry keeps them too)
  int paramId{0};         // Param: 0..12 own, 65538+ the wrapper's MIDI CC parameters
  double norm{0};         // Param/NoteOn/PolyPressure: normalised value (own parameters: the plain value until rb_hil converts it)
  bool playing{false};
  double tempo{120}, ppq{0};
  std::string payload, label;   // State: the instance JSON as written; Mark: its label
  bool wait{false};
  int nbytes{0};          // the MIDI entry's byte count, 0 for other entries
  double plain{0};        // Param from "param": the plain value as written
  double tMs{0};          // t_ms as written
};
struct Case {
  std::string name;
  nlohmann::json envelope;
  std::map<int, double> params;   // own parameter id -> plain value
  bool playing{false};
  double tempo{120}, ppq{0};
  std::vector<Entry> timeline;
  int64_t durationSamples{0};
  double durationMs{0};
};
// Validates every rule (each violation names the entry index in err) and converts times at `rate`.
std::optional<Case> parseCase(const std::string& text, double rate, std::string& err);
int64_t msToSample(double ms, double rate);              // llround(ms * rate / 1000)
// MIDI -> VST3: NoteOn (0x90, v>0; velocity (v+0.25)/127 clamped), NoteOff (0x80, or 0x90 v=0), PolyPressure;
// 0xB0 cc v -> Param{65538+cc, min(1,(v+0.5)/127)}; 0xD0 p -> Param{65538+128, min(1,(p+0.5)/127)};
// 0xE0 lsb msb -> Param{65538+129, ((msb<<7)|lsb)/16384.0}. The bytes are assumed valid (parseCase checks them).
Entry midiEntry(const uint8_t* bytes, int n, int64_t sample);
constexpr int kMidiCCParamStart = 65538;   // iPlug2 kMIDICCParamStartIdx (IPlugConstants.h)

// ---- Read-back (plan, Task 4) ----

struct Claim { std::string signal, port; };
// From the instance JSON, through instanceStateFromJson + plugin::wantedPorts(state, 0): ports and refusals
// (refused: signal and reason). M7 Task 22: resolved against the case's studio (`ports`: the resolver of the scratch
// config.json's studio for its instances' device, as the bridge builds it); without `ports`, the migrated default
// studio's (v01Ports: v0.1's names and ordinals).
std::vector<Claim> expectedClaims(const std::string& payload, const StudioPortResolver& ports, std::vector<Claim>& refused,
                                  std::string& err);
std::vector<Claim> expectedClaims(const std::string& payload, std::vector<Claim>& refused, std::string& err);
// One snapshots.log line: "<stamp> <json>" -> the JSON when its instance.label == label, else nullopt.
std::optional<nlohmann::json> snapshotLine(const std::string& line, const std::string& label);
// M4: the instance JSON's active role has a route that is on and reads an ES-8 input (route_commands.h inputsRead):
// the bridge restarts once with the duplex IOProc, after the microphone permission, before the case can be ready.
// M7 Task 22: through the case's studio's resolver (without one, the migrated default studio's).
bool readsInputs(const std::string& payload, const StudioPortResolver& ports);
bool readsInputs(const std::string& payload);
struct Readiness { bool ready; std::string why; };
// hardware: running, no error, generation > 0, renderOrder known, no portErrors, every claim held by this instance
// for its signal; with `inputs` (readsInputs) also inputs.on, no microphone prompt up and no refusal notice. Self-test:
// the RACKBRIDGE_NO_DEVICE error, generation 0, no portErrors, the claims (`inputs` ignored: no device, no inputs).
// M7 Task 15a: on a foreign timeline (bridge.foreign true) the hardware check accepts renderOrder "unknown" (a foreign
// engine reports no render order) and requires the instance's FrameLock locked instead: timeline.held false, else
// "timeline held: <timeline.reason>" (a snapshot without "timeline" is never ready); every other check stays.
Readiness readiness(const nlohmann::json& snap, const std::vector<Claim>& want, bool hardware, bool inputs = false);
// The prefix of readiness()'s reason for a held timeline: rb_hil's timing mode (--click-out) records a hold after ready
// (the evaluator classifies it) instead of faulting on it.
constexpr const char* kTimelineHeld = "timeline held: ";
// The snapshot's inputs.asking: this instance's microphone prompt is up (rb_hil pauses its timeouts meanwhile).
bool micAsking(const nlohmann::json& snap);
// The snapshot's inputs.notice: the microphone permission was refused ("" when none).
std::string micRefused(const nlohmann::json& snap);

// rb_hil's snapshot event: the instance's id (Task 15a fixes 2: the evaluator refuses snapshots of two instances), the bridge fields the orchestrator reads (M7 Task 15a: also foreign, commonDelayMs, deltaMs,
// liveBlocksHeld and the cut counters cuts and cutFenced), the ports this instance holds, the inputs (M4) and the
// snapshot's "timeline" (Task 15a: {} when absent).
nlohmann::json snapshotEvent(const nlohmann::json& snap, uint64_t tNs);
// M7 Task 15c (GD-3): the restart attempt that explains `snap`'s engine generation (bridge.restarts: the newest whose
// toGeneration is that generation, searched back only to the latest successful start; null when none reached it, e.g. a
// device-loss stop to generation 0).
nlohmann::json restartAttemptOf(const nlohmann::json& snap);
// "attempt 3: buffer, ES-8, buffer 128 -> 256; started", or "no attempt recorded".
std::string restartText(const nlohmann::json& snap);
// When the engine generation moved from `prev` to `snap`: {"ev": "restart", "t_ns", "observed": {"from", "to"} (the
// generations the snapshots show: one ordinary restart passes several, never counted), and the attempt's fields
// (attempt, cause, device, detail, fromGeneration, toGeneration, result; cause "no attempt recorded" and attempt 0 when
// none)}; null otherwise (or when either snapshot has no generation).
nlohmann::json restartEvent(const nlohmann::json& prev, const nlohmann::json& snap, uint64_t tNs);

// ---- M7 Task 15a: the native host as Live ----

// The device the host plays on as Live: the studio's liveDevice by UID ("Live's device '<name>' is not connected" when
// absent: never replaced by another of that name), else by the name rule with exactly one match ("Live's device '<name>'
// not found"); a record with neither UID nor name means module es8's device (defaultInstanceDevice), resolved the same
// way. The index into `present`, or -1 with `err`.
int liveDeviceIndex(const Studio& s, const std::vector<NamedDevice>& present, std::string& err);
// Where 1-based device channel `channel` lies in an IOProc's output buffers (`channelsPerBuffer`, interleaved): the buffer
// and the channel's index in it. False when no buffer carries it.
bool outputChannelSlot(const uint32_t* channelsPerBuffer, size_t buffers, int channel, int& buffer, int& index) noexcept;
inline bool outputChannelSlot(const std::vector<uint32_t>& channelsPerBuffer, int channel, int& buffer, int& index) {
  return outputChannelSlot(channelsPerBuffer.data(), channelsPerBuffer.size(), channel, buffer, index);
}
// M7 Task 15a fixes (Codex gate 12): the alignment measures Live against liveDevice.channel's stream; a click on another
// channel would carry another stream latency into every offset. "" when they agree (or no click), else why not.
std::string clickChannelError(int clickOut, const Studio& s);

// M7 Task 15a fixes (Codex gate 13): device settings rb_hil changed, each with the call that puts it back. restoreAll()
// runs them once, newest first, and returns "<what>: <error>" for each that failed (the rig must be left as found).
class SettingsRestore {
public:
  void add(std::string what, std::function<std::string()> restore) { items_.push_back({std::move(what), std::move(restore)}); }
  bool empty() const { return items_.empty(); }
  std::vector<std::string> restoreAll();

private:
  struct Item {
    std::string what;
    std::function<std::string()> restore;
  };
  std::vector<Item> items_;
};

// The host's click (Gate D's Part 1): zeros plus a kClickMs full-scale pulse (llround(rate x kClickMs / 1000) frames,
// 1.0; at most half a beat) at every quarter note of the host's transport while it plays, from the exact frame of the
// beat inside the block: beat n starts at the first frame at or after it, ceil((n - 1e-9 - ppq) x rate x 60 / tempo) with
// ppq the block's start (the same ppq the host hands the plug-in, and the clock generator's rule for a tick). A pulse
// continues across blocks; a stop cuts it. No allocation: the host's IOProc calls render().
// Task 15a fixes 10 (Gate D T1): 50 ms, not 1 ms. The pulse-count sweeps (12 s on 1200 points: 10 ms a point) lost
// every other 1 ms click; 50 ms is five points (hil_measure.HOST_CLICK_S). The jitter captures time the rising edge,
// which still starts on the beat's frame.
constexpr double kClickMs = 50;
class Click {
public:
  void prepare(double rate) noexcept;
  int pulseFrames() const noexcept { return pulse_; }
  void render(float* out, int frames, double ppq, double tempo, double rate, bool playing) noexcept;

private:
  int pulse_{2400};
  int remaining_{0};   // frames of a pulse still owed from the previous block
  bool haveBeat_{false};
  double lastBeat_{0};   // the last beat a pulse started at (while haveBeat_)
  double lastPpq_{0};
};

}  // namespace rackbridge::hil
