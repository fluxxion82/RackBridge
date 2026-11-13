#pragma once
// M7 Task 18 (design §11.1, Decision 40; Codex item 87): the Hardware page's Apply, `setStudio {studio, deviceTrimMs?,
// deviceBufferFrames?, outputTrims?}`, as a pure function of the current config, the draft's studio JSON and the
// devices present. Main thread or tests (allocates); no file system, no CoreAudio.
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "rackbridge/config.h"

namespace rackbridge {

// The config `current` becomes with the draft applied, or nullopt with `error` (nothing changes):
// - studioFromJson(studioText) (a reader error is the error; a missing "liveDevice" is module es8's device: the page's
//   "Same as <device>"; an explicit empty record is refused by studioError), then studioError(studio, present);
// - next.studio.nextDeviceId = deviceIdMark(studio, &current.studio) (a draft that lost the mark keeps the file's);
// - deviceTrimMs: absent keeps the current map minus the devices the new studio dropped; present replaces it (every key
//   a device id of the new studio, else "deviceTrimMs: no device 'dev7'"; every value finite, else "deviceTrimMs.dev1
//   is not a number"; clamped to +-StudioConfig::kMaxTrimMs);
// - deviceBufferFrames (Task 15b): the same rule (values within kMinDeviceBufferFrames..kMaxDeviceBufferFrames, else
//   "deviceBufferFrames.dev1 must be 16-4096 frames");
// - outputTrims: absent keeps the current map minus the ports the new studio no longer has as level or Cv12 outputs;
//   present replaces it (every key such an output, else "outputTrims: no output 'es3.out9'"; scale and offset finite,
//   else "outputTrims.es8.out1.scale is not a number"; clamped to kMinTrimScale..kMaxTrimScale and +-kMaxTrimOffsetFs;
//   identity entries dropped);
// - origin Explicit, version 3 or later, studioRefused and studioAsRead cleared (an applied studio is never refused:
//   Bridge::setConfig recomputes the refusal with studioEditRefusal, which keeps any refusal while studioAsRead is
//   set), the in-memory v2 view from the new studio (Decision 39).
// The trailing deviceBufferFrames parameter is beyond the plan's signature (Task 15b's carry to Task 18).
std::optional<StudioConfig> studioApplied(const StudioConfig& current, const std::string& studioText,
                                          const std::optional<std::map<std::string, double>>& deviceTrimMs,
                                          const std::optional<OutputTrims>& outputTrims,
                                          const std::vector<DeviceFacts>& present, std::string& error,
                                          const std::optional<std::map<std::string, uint32_t>>& deviceBufferFrames = std::nullopt);

// The setStudio payload's optional maps, from their JSON text (nullopt with `error` for a value of the wrong type):
// {"dev1": -0.3} ("deviceTrimMs.dev1 is not a number"), {"dev1": 128} ("deviceBufferFrames.dev1 is not an integer"),
// {"es8.out1": {"scale": 1.02, "offset": 0}} ("outputTrims.es8.out1.scale is not a number"; a missing key is the
// identity's). "<key> is not an object" for anything but an object. Keys and ranges are studioApplied's.
std::optional<std::map<std::string, double>> deviceTrimMsFromJson(const std::string& text, std::string& error);
std::optional<std::map<std::string, uint32_t>> deviceBufferFramesFromJson(const std::string& text, std::string& error);
std::optional<OutputTrims> outputTrimsFromJson(const std::string& text, std::string& error);

}  // namespace rackbridge
