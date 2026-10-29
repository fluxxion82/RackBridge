// Tests of the hardware test host's pure part (hil_case.h). Built and run by run_rb_hil.sh build, under ASan and
// UBSan like tests/lease_book_test.cpp. No plug-in, bridge or device.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "hil_case.h"
#include <cstring>

using namespace rackbridge::hil;
using json = nlohmann::json;

namespace {
int32_t i32At(const std::vector<uint8_t>& b, size_t at) {
  int32_t v = 0;
  std::memcpy(&v, b.data() + at, 4);
  return v;
}
double f64At(const std::vector<uint8_t>& b, size_t at) {
  double v = 0;
  std::memcpy(&v, b.data() + at, 8);
  return v;
}
}  // namespace

TEST_CASE("buildEnvelope: version, little-endian length, payload, 13 doubles, bypass word") {
  const std::string payload = "{\"role\":\"cv\"}";
  std::array<double, kOwnParams> plain{};
  for (int i = 0; i < kOwnParams; ++i) plain[size_t(i)] = kDefaults[i] + 0.5 * i;
  const auto b = buildEnvelope(payload, plain);
  REQUIRE(b.size() == 1 + 4 + payload.size() + 8 * kOwnParams + 4);
  CHECK(b[0] == 2);
  CHECK(b[1] == uint8_t(payload.size()));   // little-endian: the low byte first
  CHECK(b[2] == 0);
  CHECK(b[3] == 0);
  CHECK(b[4] == 0);
  CHECK(i32At(b, 1) == int32_t(payload.size()));
  CHECK(std::string(b.begin() + 5, b.begin() + 5 + long(payload.size())) == payload);
  for (int i = 0; i < kOwnParams; ++i) CHECK(f64At(b, 5 + payload.size() + 8 * size_t(i)) == plain[size_t(i)]);
  CHECK(i32At(b, b.size() - 4) == 0);
}

TEST_CASE("buildEnvelope: a long payload's length spans the bytes") {
  const std::string payload(300, 'x');
  const auto b = buildEnvelope(payload, {});
  CHECK(b[1] == 0x2C);   // 300 = 0x012C
  CHECK(b[2] == 0x01);
  CHECK(i32At(b, 1) == 300);
}

TEST_CASE("labelledPayload: forces the label, pins it, keeps the rest") {
  std::string err;
  const json env = json::parse(R"({"version":2,"role":"voice","label":"Keys","labelFollowsTrack":true,"voice":{"voices":1}})");
  const auto p = labelledPayload(env, "hil-42", err);
  REQUIRE(p.has_value());
  const json j = json::parse(*p);
  CHECK(j["label"] == "hil-42");
  CHECK(j["labelFollowsTrack"] == false);
  CHECK(j["role"] == "voice");
  CHECK(j["version"] == 2);
  CHECK(j["voice"]["voices"] == 1);
  const auto q = labelledPayload(json::parse(R"({"role":"cv"})"), "hil-1", err);
  REQUIRE(q.has_value());
  CHECK(json::parse(*q)["labelFollowsTrack"] == false);
}

TEST_CASE("labelledPayload: refuses a non-object and an object without a role") {
  std::string err;
  CHECK_FALSE(labelledPayload(json::array(), "hil-1", err).has_value());
  CHECK_FALSE(err.empty());
  err.clear();
  CHECK_FALSE(labelledPayload(json::object(), "hil-1", err).has_value());
  CHECK(err.find("role") != std::string::npos);
  CHECK_FALSE(labelledPayload(json("voice"), "hil-1", err).has_value());
}
