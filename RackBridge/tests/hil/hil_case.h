#pragma once
// The hardware test host's pure part (no VST3 SDK, no CoreAudio): the state envelope, the case file and its
// timeline, the expected claims and the snapshot read-back. Tested in hil_case_test.cpp; used by rb_hil.mm.
// Plan: docs/plans/2026-10-28-hil-rig.md, Phase A.
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "nlohmann/json.hpp"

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
// (refused: signal and reason).
std::vector<Claim> expectedClaims(const std::string& payload, std::vector<Claim>& refused, std::string& err);
// One snapshots.log line: "<stamp> <json>" -> the JSON when its instance.label == label, else nullopt.
std::optional<nlohmann::json> snapshotLine(const std::string& line, const std::string& label);
// M4: the instance JSON's active role has a route that is on and reads an ES-8 input (route_commands.h inputsRead):
// the bridge restarts once with the duplex IOProc, after the microphone permission, before the case can be ready.
bool readsInputs(const std::string& payload);
struct Readiness { bool ready; std::string why; };
// hardware: running, no error, generation > 0, renderOrder known, no portErrors, every claim held by this instance
// for its signal; with `inputs` (readsInputs) also inputs.on, no microphone prompt up and no refusal notice. Self-test:
// the RACKBRIDGE_NO_DEVICE error, generation 0, no portErrors, the claims (`inputs` ignored: no device, no inputs).
Readiness readiness(const nlohmann::json& snap, const std::vector<Claim>& want, bool hardware, bool inputs = false);
// The snapshot's inputs.asking: this instance's microphone prompt is up (rb_hil pauses its timeouts meanwhile).
bool micAsking(const nlohmann::json& snap);
// The snapshot's inputs.notice: the microphone permission was refused ("" when none).
std::string micRefused(const nlohmann::json& snap);

}  // namespace rackbridge::hil
