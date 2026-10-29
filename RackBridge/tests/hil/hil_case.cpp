#include "hil_case.h"
#include <cstring>

namespace rackbridge::hil {

using json = nlohmann::json;

std::vector<uint8_t> buildEnvelope(const std::string& payloadJson, const std::array<double, kOwnParams>& plain) {
  std::vector<uint8_t> out;
  out.reserve(1 + 4 + payloadJson.size() + sizeof(double) * kOwnParams + 4);
  out.push_back(2);
  const int32_t len = int32_t(payloadJson.size());
  uint8_t le[4];
  std::memcpy(le, &len, 4);   // the host's byte order: little-endian on every Mac the plug-in builds for
  out.insert(out.end(), le, le + 4);
  out.insert(out.end(), payloadJson.begin(), payloadJson.end());
  for (double v : plain) {
    uint8_t b[sizeof(double)];
    std::memcpy(b, &v, sizeof v);
    out.insert(out.end(), b, b + sizeof v);
  }
  const int32_t bypass = 0;
  std::memcpy(le, &bypass, 4);
  out.insert(out.end(), le, le + 4);
  return out;
}

std::optional<std::string> labelledPayload(const json& envelope, const std::string& label, std::string& err) {
  if (!envelope.is_object()) { err = "envelope is not an object"; return std::nullopt; }
  if (!envelope.contains("role")) { err = "envelope has no \"role\""; return std::nullopt; }
  json j = envelope;
  j["label"] = label;
  j["labelFollowsTrack"] = false;
  return j.dump();
}

}  // namespace rackbridge::hil
