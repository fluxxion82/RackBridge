#pragma once
// The hardware test host's pure part (no VST3 SDK, no CoreAudio): the state envelope, the case file and its
// timeline, the expected claims and the snapshot read-back. Tested in hil_case_test.cpp; used by rb_hil.mm.
// Plan: docs/plans/2026-10-28-hil-rig.md, Phase A.
#include <array>
#include <cstdint>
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

}  // namespace rackbridge::hil
