#pragma once
#include <cstdint>

namespace rackbridge {

// Enumerations the roles share between the config (JSON names in config.cpp), the producers and the editor.
enum class VoiceMode : uint8_t { Mono = 0, Poly = 1 };
enum class VelocityRange : uint8_t { V5 = 0, V8 = 1 };            // velocity CV 0..5 V or 0..8 V
enum class ModSource : uint8_t { ModWheel = 0, Aftertouch = 1 };   // CC1 or channel aftertouch
enum class CvRangeMode : uint8_t { Pm5 = 0, Zero5 = 1, Zero10 = 2, Pm10 = 3 };

}  // namespace rackbridge
