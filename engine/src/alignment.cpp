#include "rackbridge/alignment.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>

namespace rackbridge {

namespace {
bool usable(double rate) { return std::isfinite(rate) && rate > 0.0; }
double scalarOf(double s) { return std::isfinite(s) && s > 0.0 ? s : 1.0; }
int64_t framesToNanos(double frames, double rate) { return usable(rate) ? int64_t(std::llround(frames * 1e9 / rate)) : 0; }
}  // namespace

uint32_t streamLatencyFrames(const DeviceLatency& d, int channel) {
  for (const StreamLatency& s : d.streams)
    if (channel >= int(s.firstChannel) && channel < int(s.firstChannel + s.channels)) return s.latencyFrames;
  return d.streams.empty() ? 0 : d.streams.front().latencyFrames;
}

uint32_t flushLatencyFrames(const DeviceLatency& d, const std::vector<int>& channels) {
  uint32_t stream = channels.empty() ? streamLatencyFrames(d, 1) : 0;
  for (int ch : channels) stream = std::max(stream, streamLatencyFrames(d, ch));
  return d.deviceLatency + stream;
}

double deviceTrimAfterMeasurement(double currentTrimMs, double measuredOffsetMs, double commonDelayMs, double maxTrimMs) {
  const double t = std::isfinite(currentTrimMs) ? currentTrimMs : 0.0;
  if (!std::isfinite(measuredOffsetMs) || !std::isfinite(commonDelayMs)) return std::clamp(t, -maxTrimMs, maxTrimMs);
  return std::clamp(t + (commonDelayMs - measuredOffsetMs), -maxTrimMs, maxTrimMs);
}

int64_t jackLatencyNanos(const DeviceLatency& d, int channel) {
  return framesToNanos(double(d.deviceLatency) + double(streamLatencyFrames(d, channel)), d.rate);
}

int64_t horizonNanos(const DeviceLatency& d) {
  return framesToNanos(3.0 * double(d.bufferFrames) + double(d.safetyOffset), d.rate);
}

int64_t lateAnchorAllowanceNanos(const DeviceLatency& d) {
  if (!usable(d.rate)) return 0;
  return std::max<int64_t>(0, kLateAnchorAllowanceNanos - framesToNanos(double(d.bufferFrames), d.rate));
}

int64_t commonDelayNanos(const DeviceLatency& live, int liveChannel, const std::vector<ForeignEngine>& engines) {
  const int64_t jackLive = jackLatencyNanos(live, liveChannel);
  int64_t delay = 0;
  for (const ForeignEngine& e : engines)
    delay = std::max(delay, horizonNanos(e.latency) + lateAnchorAllowanceNanos(e.latency) - jackLive +
                                jackLatencyNanos(e.latency, e.referenceChannel));
  return delay;
}

int64_t alignmentDelta(int64_t jackLive, int64_t jackDev, int64_t commonDelay, double deviceTrimMs, double maxTrimMs) {
  const double trim = std::isfinite(deviceTrimMs) ? std::clamp(deviceTrimMs, -maxTrimMs, maxTrimMs) : 0.0;
  return jackLive - jackDev + commonDelay + int64_t(std::llround(trim * 1e6));
}

int64_t commandLeadNanos(int64_t commonDelay, int64_t jackLive, int64_t jackDev, double deviceTrimMs, double trimMs, double maxTrimMs) {
  const auto positive = [maxTrimMs](double ms) { return std::isfinite(ms) ? std::clamp(ms, 0.0, maxTrimMs) : 0.0; };
  return std::max<int64_t>(0, commonDelay) + std::max<int64_t>(0, jackLive - jackDev) +
         int64_t(std::llround((positive(deviceTrimMs) + positive(trimMs)) * 1e6));
}

int liveBlocksHeld(const DeviceLatency& dev, const DeviceLatency& live, int64_t commonDelay) {
  if (!usable(dev.rate) || !usable(live.rate) || live.bufferFrames == 0) return INT_MAX;
  const double block = double(live.bufferFrames) * scalarOf(live.rateScalar) / live.rate;
  // Phase D fixes (T13-1): Live's own output lead, from rendering a block to its last sample's output time.
  const double liveLead = (2.0 * double(live.bufferFrames) * scalarOf(live.rateScalar) + double(live.safetyOffset)) / live.rate;
  const double held = double(dev.bufferFrames) * scalarOf(dev.rateScalar) / dev.rate + double(commonDelay) / 1e9 + liveLead;
  const double n = std::ceil(held / block - 1e-9);   // an exact multiple is not one more block
  if (!(n < 1e9)) return INT_MAX;
  return 2 * std::max(1, int(n));
}

std::vector<std::string> latencyResiduals(const DeviceLatency& d, const std::string& referenceLabel, int referenceChannel,
                                          const std::vector<ResidualProbe>& modules) {
  std::vector<std::string> out;
  if (!usable(d.rate)) return out;
  const double ref = double(streamLatencyFrames(d, referenceChannel));
  for (const ResidualProbe& m : modules) {
    // The distinct latencies this module writes through, each with the first channel that carries it.
    std::vector<std::pair<uint32_t, int>> streams;
    for (int ch : m.channels) {
      if (ch < 1) continue;
      const uint32_t lat = streamLatencyFrames(d, ch);
      bool seen = false;
      for (const auto& s : streams) seen = seen || s.first == lat;
      if (!seen) streams.push_back({lat, ch});
    }
    for (const auto& [lat, ch] : streams) {
      const double ms = (double(lat) - ref) * 1000.0 / d.rate;
      if (std::fabs(ms) <= kResidualThresholdMs) continue;
      char buf[32];
      std::snprintf(buf, sizeof buf, "%+.1f", ms);
      const std::string where = streams.size() > 1 ? m.label + " (ch " + std::to_string(ch) + ")" : m.label;
      out.push_back(where + ": " + buf + " ms against " + referenceLabel);
    }
  }
  return out;
}

}  // namespace rackbridge
