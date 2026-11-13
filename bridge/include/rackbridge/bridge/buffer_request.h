#pragma once
// M7 Task 15b: setting a device's IO buffer size (kAudioDevicePropertyBufferFrameSize, a per-process HAL setting) before
// the bridge opens it, through one injectable helper: its logic (the range check, the set, the read-back and their five
// failure texts) is pure and tested (test_buffer_request.cpp); coreaudio_client.mm gives the HAL's BufferHal for a device
// (deviceBufferHal) and the bridge's fake one from its device record. Main thread (the bridge's start); never real time.
#include <cstdint>
#include <functional>
#include <string>

namespace rackbridge::bridge {

struct BufferHal {
  std::function<bool(uint32_t& lo, uint32_t& hi)> range;   // the sizes the device allows (kAudioDevicePropertyBufferFrameSizeRange)
  std::function<bool(uint32_t frames)> set;                // this process's buffer size
  std::function<bool(uint32_t& frames)> get;               // read back
};

// "" when the device reports `frames` after the setting; otherwise why not, each step's own text (nothing after a
// failed step is called): the range query fails; `frames` outside it; the setter fails; the read-back fails; it reads
// another size. deviceName: as the user knows it ("ES-8").
inline std::string requestBufferFrames(const BufferHal& hal, const std::string& deviceName, uint32_t frames) {
  const std::string dev = "'" + deviceName + "': ";
  const std::string n = std::to_string(frames);
  uint32_t lo = 0, hi = 0;
  if (!hal.range(lo, hi)) return dev + "cannot read its buffer range";
  if (frames < lo || frames > hi)
    return dev + "buffer " + n + " frames is outside its range " + std::to_string(lo) + "\xE2\x80\x93" + std::to_string(hi);
  if (!hal.set(frames)) return dev + "buffer " + n + " frames could not be set";
  uint32_t now = 0;
  if (!hal.get(now)) return dev + "cannot read its buffer back after setting " + n + " frames";
  if (now != frames) return dev + "buffer " + n + " frames did not take (it reports " + std::to_string(now) + ")";
  return {};
}

}  // namespace rackbridge::bridge
