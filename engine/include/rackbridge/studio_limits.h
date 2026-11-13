#pragma once
// M7 (design §4.2, §6.4): the studio's bounds, in a header the io-thread code can include (no allocation, no std::map).
namespace rackbridge {

inline constexpr int kMaxDevices = 4;
inline constexpr int kMaxModules = 16;
inline constexpr int kMaxPorts = 128;          // output ports of the whole studio: PortSet's width, the renderer's per-port arrays
inline constexpr int kMaxDeviceInputs = 24;    // input ports per device: an engine's input block
inline constexpr int kMaxDeviceChannel = 256;  // the largest 1-based device channel a module may name
inline constexpr int kMaxLabelChars = 24;      // a module label: 1-24 characters (UTF-8 code points)

}  // namespace rackbridge
