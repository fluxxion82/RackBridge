#include "rackbridge/input_trim.h"
#include <cmath>

namespace rackbridge {

const char* trimRefusalName(TrimRefusal r) {
  switch (r) {
    case TrimRefusal::None: return "";
    case TrimRefusal::Clipping: return "clipping";
    case TrimRefusal::Unstable: return "unstable";
    case TrimRefusal::NoSignal: return "noSignal";
    case TrimRefusal::CheckFailed: return "checkFailed";
    case TrimRefusal::InputLost: return "inputLost";
    case TrimRefusal::SinkFailed: return "sinkFailed";
    case TrimRefusal::Cancelled: return "cancelled";
  }
  return "";
}

void SampleStats::add(const SampleStats& o) {
  if (o.frames == 0) return;
  if (frames == 0) { *this = o; return; }
  frames += o.frames;
  sum += o.sum;
  min = o.min < min ? o.min : min;
  max = o.max > max ? o.max : max;
  clipped += o.clipped;
}

bool fitInputTrim(const TrimPoint* points, size_t n, InputTrimFit& fit) {
  if (points == nullptr || n < 2) return false;
  double sx = 0.0, sy = 0.0;
  for (size_t i = 0; i < n; ++i) {
    if (!std::isfinite(points[i].sample) || !std::isfinite(points[i].volts)) return false;
    sx += points[i].sample;
    sy += points[i].volts;
  }
  const double mx = sx / double(n), my = sy / double(n);
  double sxx = 0.0, sxy = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const double dx = points[i].sample - mx;
    sxx += dx * dx;
    sxy += dx * (points[i].volts - my);
  }
  if (!(sxx > 0.0)) return false;
  const double gain = sxy / sxx;
  const double offset = my - gain * mx;
  if (!std::isfinite(gain) || !std::isfinite(offset)) return false;
  if (gain < InputTrim::kMinTrimGain || gain > InputTrim::kMaxTrimGain || std::fabs(offset) > InputTrim::kMaxTrimOffset) return false;
  fit = InputTrimFit{gain, offset};
  return true;
}

double trimResidual(const InputTrimFit& fit, const TrimPoint& check) { return trimmedVolts(fit, check.sample) - check.volts; }

}  // namespace rackbridge
