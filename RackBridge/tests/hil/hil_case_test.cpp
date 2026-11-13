// Tests of the hardware test host's pure part (hil_case.h). Built and run by run_rb_hil.sh build, under ASan and
// UBSan like tests/lease_book_test.cpp. No plug-in, bridge or device.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "hil_case.h"
#include "rackbridge/config.h"
#include "rackbridge/v01_shape.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>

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

// ---- Task 3: the case file and its timeline ----

namespace {
const char* kBase = R"({"name":"t","envelope":{"version":2,"role":"voice"},"duration_ms":1000,"timeline":[%s]})";
std::string withTimeline(const std::string& entries) {
  char buf[4096];
  std::snprintf(buf, sizeof buf, kBase, entries.c_str());
  return buf;
}
// The error parseCase gives, or "" when it accepts the text.
std::string refusal(const std::string& text) {
  std::string err;
  return parseCase(text, 44100, err) ? std::string() : err;
}
}  // namespace

TEST_CASE("parseCase: the plan's example") {
  const std::string text = R"({
    "name": "pitch-linear",
    "envelope": {"version": 2, "role": "voice", "voice": {"voices": 1, "mode": "mono",
                 "slots": [{"pitchPort": "es8.out1", "gatePort": "es5.gate1", "table": ""}]}},
    "params": {"2": 0, "4": 2},
    "transport": {"playing": false, "tempo": 120, "ppq": 0},
    "timeline": [
      {"t_ms": 100, "midi": [144, 60, 100]},
      {"t_ms": 400, "mark": "n60", "wait": true},
      {"t_ms": 500, "param": {"id": 3, "value": 50}},
      {"t_ms": 600, "transport": {"playing": true, "tempo": 120, "ppq": 0}},
      {"t_ms": 700, "state": {"version": 2, "role": "cv", "cv": {"slots": [{"port": "es8.out1", "range": "pm5", "slewMs": 0}]}}},
      {"t_ms": 900, "mark": "end"}
    ],
    "duration_ms": 1200, "checks": [], "scope": {}, "needs": ["ch1"]
  })";
  std::string err;
  const auto c = parseCase(text, 44100, err);
  REQUIRE_MESSAGE(c.has_value(), err);
  CHECK(c->name == "pitch-linear");
  CHECK(c->envelope["role"] == "voice");
  CHECK(c->params.size() == 2);
  CHECK(c->params.at(4) == 2);
  CHECK_FALSE(c->playing);
  CHECK(c->tempo == 120);
  CHECK(c->durationSamples == 52920);
  REQUIRE(c->timeline.size() == 6);
  const auto& t = c->timeline;
  CHECK(t[0].kind == Kind::NoteOn);
  CHECK(t[0].sample == 4410);
  CHECK(t[0].d1 == 60);
  CHECK(t[0].nbytes == 3);
  CHECK(t[1].kind == Kind::Mark);
  CHECK(t[1].label == "n60");
  CHECK(t[1].wait);
  CHECK(t[2].kind == Kind::Param);
  CHECK(t[2].paramId == 3);
  CHECK(t[2].norm == 50);   // the plain value until rb_hil converts it
  CHECK(t[2].plain == 50);
  CHECK(t[3].kind == Kind::Transport);
  CHECK(t[3].playing);
  CHECK(t[4].kind == Kind::State);
  CHECK(nlohmann::json::parse(t[4].payload)["role"] == "cv");
  CHECK_FALSE(t[5].wait);
  for (int i = 0; i < 6; ++i) CHECK(t[size_t(i)].index == i);
}

TEST_CASE("parseCase: defaults") {
  std::string err;
  const auto c = parseCase(R"({"name":"a-1","envelope":{"role":"cv"},"duration_ms":10})", 48000, err);
  REQUIRE_MESSAGE(c.has_value(), err);
  CHECK(c->timeline.empty());
  CHECK_FALSE(c->playing);
  CHECK(c->tempo == 120);
  CHECK(c->ppq == 0);
  CHECK(c->durationSamples == 480);
}

TEST_CASE("parseCase: the case-level rules") {
  CHECK(refusal("[]") != "");
  CHECK(refusal(R"({"name":"Bad Name","envelope":{"role":"cv"},"duration_ms":10})").find("name") != std::string::npos);
  CHECK(refusal(R"({"name":"","envelope":{"role":"cv"},"duration_ms":10})").find("name") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"version":2},"duration_ms":10})").find("role") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":[],"duration_ms":10})").find("envelope") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"params":{"13":1},"duration_ms":10})").find("params") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"params":{"x":1},"duration_ms":10})").find("params") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"params":{"2":"1"},"duration_ms":10})").find("params") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"}})").find("duration_ms") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"duration_ms":-1})").find("duration_ms") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"duration_ms":10,"timeline":{}})").find("timeline") != std::string::npos);
}

TEST_CASE("parseCase: each timeline rule is refused with the entry index") {
  auto entryErr = [](const std::string& entries, int index) {
    const std::string e = refusal(withTimeline(entries));
    const bool named = e.find("entry " + std::to_string(index)) != std::string::npos;
    if (!named) MESSAGE("error was: " << e);
    return named;
  };
  CHECK(entryErr(R"({"t_ms":1,"mark":"a"},{"t_ms":0,"mark":"b"})", 1));               // decreasing
  CHECK(entryErr(R"({"t_ms":-1,"mark":"a"})", 0));                                    // negative
  CHECK(entryErr(R"({"t_ms":1001,"mark":"a"})", 0));                                  // past duration_ms
  CHECK(entryErr(R"({"mark":"a"})", 0));                                              // no t_ms
  CHECK(entryErr(R"({"t_ms":"1","mark":"a"})", 0));                                   // not a number
  CHECK(entryErr(R"({"t_ms":1})", 0));                                                // no kind
  CHECK(entryErr(R"({"t_ms":1,"mark":"a","midi":[144,60,1]})", 0));                   // two kinds
  CHECK(entryErr(R"({"t_ms":1,"midi":[144,60]})", 0));                                // short note on
  CHECK(entryErr(R"({"t_ms":1,"midi":[208]})", 0));                                   // one byte
  CHECK(entryErr(R"({"t_ms":1,"midi":[145,60,1]})", 0));                              // channel 1
  CHECK(entryErr(R"({"t_ms":1,"midi":[192,1]})", 0));                                 // program change
  CHECK(entryErr(R"({"t_ms":1,"midi":[144,128,1]})", 0));                             // data byte > 127
  CHECK(entryErr(R"({"t_ms":1,"param":{"id":13,"value":1}})", 0));                    // CC/bend go through midi
  CHECK(entryErr(R"({"t_ms":1,"param":{"id":3}})", 0));                               // no value
  CHECK(entryErr(R"({"t_ms":1,"state":{"version":2}})", 0));                          // state without a role
  CHECK(entryErr(R"({"t_ms":1,"state":[]})", 0));
  CHECK(entryErr(R"({"t_ms":1,"mark":"a b"})", 0));                                   // label characters
  CHECK(entryErr(R"({"t_ms":1,"mark":"a"},{"t_ms":2,"mark":"a"})", 1));               // duplicate label
  CHECK(entryErr(R"({"t_ms":1,"mark":"a","wait":1})", 0));                            // wait not a bool
  CHECK(entryErr(R"({"t_ms":1,"midi":[144,60,1],"wait":true})", 0));                  // wait on a non-mark
  CHECK(entryErr(R"({"t_ms":1,"transport":{"playing":"yes"}})", 0));
  CHECK(entryErr(R"({"t_ms":1,"transport":{"playing":true,"tempo":0}})", 0));
  CHECK(refusal(withTimeline(R"({"t_ms":1,"mark":"a"},{"t_ms":1,"mark":"b.c_D-9"},{"t_ms":1000,"mark":"z"})")) == "");
}

TEST_CASE("msToSample") {
  CHECK(msToSample(100, 44100) == 4410);
  CHECK(msToSample(0, 48000) == 0);
  CHECK(msToSample(1, 44100) == 44);   // 44.1 rounds to 44
  CHECK(msToSample(0.5, 44100) == 22); // 22.05
}

TEST_CASE("midiEntry: the VST3 mapping survives iPlug2's conversions") {
  for (int v = 1; v <= 127; ++v) {
    const uint8_t on[3] = {0x90, 60, uint8_t(v)};
    const Entry e = midiEntry(on, 3, 7);
    REQUIRE(e.kind == Kind::NoteOn);
    CHECK(e.sample == 7);
    const float vel = float(e.norm);                     // Event::noteOn.velocity is a float
    CHECK(int(vel * 127) == v);                          // MakeNoteOnMsg(pitch, velocity * 127, ...)
    CHECK(e.norm <= 1.0);
  }
  const uint8_t off0[3] = {0x90, 60, 0};
  CHECK(midiEntry(off0, 3, 0).kind == Kind::NoteOff);    // note on with velocity 0
  const uint8_t off[3] = {0x80, 61, 64};
  CHECK(midiEntry(off, 3, 0).kind == Kind::NoteOff);
  CHECK(midiEntry(off, 3, 0).d1 == 61);
  const uint8_t pp[3] = {0xA0, 60, 99};
  const Entry ppe = midiEntry(pp, 3, 0);
  CHECK(ppe.kind == Kind::PolyPressure);
  CHECK(int(float(ppe.norm) * 127.) == 99);
  for (int v = 0; v <= 127; ++v) {
    const uint8_t cc[3] = {0xB0, 64, uint8_t(v)};
    const Entry e = midiEntry(cc, 3, 0);
    REQUIRE(e.kind == Kind::Param);
    CHECK(e.paramId == 65538 + 64);
    CHECK(int(e.norm * 127.0) == v);                     // MakeControlChangeMsg: (int)(value * 127.0)
    const uint8_t at[2] = {0xD0, uint8_t(v)};
    const Entry a = midiEntry(at, 2, 0);
    CHECK(a.paramId == 65538 + 128);
    CHECK(int(a.norm * 127.) == v);                      // MakeChannelATMsg((int)(value * 127.), ...)
  }
  for (int b14 : {0, 1, 8191, 8192, 8193, 16383}) {
    const uint8_t bend[3] = {0xE0, uint8_t(b14 & 0x7F), uint8_t(b14 >> 7)};
    const Entry e = midiEntry(bend, 3, 0);
    CHECK(e.paramId == 65538 + 129);
    const int back = std::min(std::max(8192 + int((e.norm * 2. - 1.) * 8192.0), 0), 16383);   // MakePitchWheelMsg
    CHECK(back == b14);
  }
  CHECK(midiEntry(off, 3, 0).nbytes == 3);
}

// ---- Task 4: expected claims, snapshot lines, readiness ----

namespace {
// The shape of tests/RackBridgeUICoreTests/Fixtures/snapshot-running.json (schema 7, Task 16: the claims are in
// studio.ports by name), trimmed to what readiness reads, for instance 7 holding pitch1 on es8.out1 and gate1 on
// es5.gate1; another instance holds es8.out3; es8.out2 is free.
json runningSnapshot() {
  return json::parse(R"({
    "schema": 7, "instanceId": 7,
    "instance": {"role": "voice", "label": "hil-42", "labelFollowsTrack": false},
    "bridge": {"state": "running", "error": "", "warning": "", "device": "Clarett 8Pre", "sampleRate": 44100.0,
               "bufferFrames": 512, "generation": 3, "cycles": 1000, "renderOrder": "after-host", "late": 0,
               "lateAnchors": 0, "dropped": 0, "fenced": 0, "refused": 0, "rejected": 0, "pushFailures": 0,
               "overloads": 0, "rewinds": 0},
    "producer": {"activeVoices": 0, "overflow": 0, "settingsPushFailures": 0},
    "studio": {"ports": [
      {"name": "es8.out1", "label": "ES-8 out 1", "kind": "level", "owner": {"instanceId": 7, "label": "hil-42", "role": "voice", "signal": "pitch1"}, "reserved": null},
      {"name": "es8.out2", "label": "ES-8 out 2", "kind": "level", "owner": null, "reserved": null},
      {"name": "es8.out7", "label": "ES-8 out 7", "kind": "level", "owner": null, "reserved": "ES-5 data"},
      {"name": "es5.gate1", "label": "ES-5 gate 1", "kind": "gate", "owner": {"instanceId": 7, "label": "hil-42", "role": "voice", "signal": "gate1"}, "reserved": null},
      {"name": "es8.out3", "label": "ES-8 out 3", "kind": "level", "owner": {"instanceId": 2, "label": "Drums", "role": "cv", "signal": "cv1"}, "reserved": null},
      {"name": "es8.in1", "label": "ES-8 in 1", "kind": "input", "owner": null, "reserved": null}
    ]},
    "portErrors": {}, "hostBlockSize": 512, "hostSampleRate": 44100.0
  })");
}
const std::vector<Claim> kVoiceClaims = {{"pitch1", "es8.out1"}, {"gate1", "es5.gate1"}};
}  // namespace

TEST_CASE("expectedClaims: the role's signals in order, refusals apart") {
  std::vector<Claim> refused;
  std::string err;
  auto c = expectedClaims(R"({"version":2,"role":"voice","voice":{"voices":2,"mode":"poly","slots":[
      {"pitchPort":"es8.out1","gatePort":"es5.gate1","table":""},{"pitchPort":"es5.gate2","gatePort":"es5.gate1","table":""}],
      "velocityPort":"es8.out3","modPort":"es8.out4"}})", refused, err);
  REQUIRE(err.empty());
  REQUIRE(c.size() == 4);
  CHECK(c[0].signal == "pitch1");
  CHECK(c[0].port == "es8.out1");
  CHECK(c[1].signal == "gate1");
  CHECK(c[1].port == "es5.gate1");
  CHECK(c[2].signal == "velocity");
  CHECK(c[3].signal == "mod");
  REQUIRE(refused.size() == 2);   // pitch2 on an ES-5 gate, gate2 on gate1's port
  CHECK(refused[0].signal == "pitch2");
  CHECK(refused[0].port == "needs an ES-8 output");
  CHECK(refused[1].signal == "gate2");
  c = expectedClaims(R"({"role":"cv","cv":{"slots":[{"port":"es8.out1","range":"pm5","slewMs":0}]}})", refused, err);
  REQUIRE(c.size() == 1);
  CHECK(c[0].signal == "cv1");
  CHECK(refused.empty());
  c = expectedClaims(R"({"role":"clock","clock":{"clockPort":"es5.gate1","runPort":null,"resetPort":"es5.gate3"}})", refused, err);
  REQUIRE(c.size() == 2);
  CHECK(c[1].signal == "reset");
  CHECK(expectedClaims("not json", refused, err).empty());
  CHECK_FALSE(err.empty());
}

TEST_CASE("expectedClaims (M4): a Mixer's outputs, routes riding in the payload") {
  std::vector<Claim> refused;
  std::string err;
  const auto c = expectedClaims(R"({"version":2,"role":"mixer","mixer":{"outputs":[1,2],"routes":[
      {"id":1,"source":"es8.in1","dest":"mixer","index":1,"amount":1.0},
      {"id":2,"source":"es8.in1","dest":"mixer","index":2,"amount":0.0,"offset":3.0}]}})", refused, err);
  REQUIRE(err.empty());
  REQUIRE(c.size() == 2);
  CHECK(c[0].signal == "mix1");
  CHECK(c[0].port == "es8.out1");
  CHECK(c[1].signal == "mix2");
  CHECK(c[1].port == "es8.out2");
  CHECK(refused.empty());
}

TEST_CASE("expectedClaims, readsInputs (M7 Task 22): resolved against the case's studio") {
  std::vector<Claim> refused;
  std::string err;
  // The survey of output 7 runs on the case's studio without the ES-5 module (hil_host.remove_module): out 7 is claimed
  // there, and an ES-5 gate is not in that studio, while the migrated default studio has it.
  const std::string cv7 = R"({"role":"cv","cv":{"slots":[{"port":"es8.out7","range":"pm10","slewMs":0}]}})";
  rackbridge::Studio noEs5 = rackbridge::migratedStudio(rackbridge::LegacyKeys{});
  noEs5.modules.pop_back();
  REQUIRE(noEs5.modules.size() == 1);
  const rackbridge::StudioPortResolver withoutEs5(noEs5, rackbridge::defaultInstanceDevice(noEs5));
  auto c = expectedClaims(cv7, withoutEs5, refused, err);
  REQUIRE(c.size() == 1);
  CHECK(c[0].port == "es8.out7");
  CHECK(refused.empty());
  const std::string gate = R"({"role":"clock","clock":{"clockPort":"es5.gate1","runPort":null,"resetPort":null}})";
  CHECK(expectedClaims(gate, rackbridge::v01Ports(), refused, err).size() == 1);
  CHECK(refused.empty());
  CHECK(expectedClaims(gate, withoutEs5, refused, err).empty());
  REQUIRE(refused.size() == 1);
  CHECK(refused[0].signal == "clock");
  // Topology A (the timing case's studio): an ES-3 output resolves there and not on the migrated studio.
  std::ifstream f("../scripts/hil/fixtures/config-topology-a.json");
  REQUIRE(f.good());
  std::stringstream text;
  text << f.rdbuf();
  const auto cfg = rackbridge::studioConfigFromJson(text.str(), err);
  REQUIRE(cfg);
  REQUIRE(cfg->studioRefused.empty());
  const rackbridge::StudioPortResolver topo(cfg->studio, rackbridge::defaultInstanceDevice(cfg->studio));
  const std::string es3 = R"({"role":"cv","cv":{"slots":[{"port":"es3.out1","range":"pm10","slewMs":0}]}})";
  c = expectedClaims(es3, topo, refused, err);
  REQUIRE(c.size() == 1);
  CHECK(c[0].port == "es3.out1");
  CHECK(expectedClaims(es3, rackbridge::v01Ports(), refused, err).empty());
  CHECK(refused.size() == 1);
  // The old overloads are the migrated studio's.
  CHECK(expectedClaims(gate, refused, err).size() == 1);
  CHECK(expectedClaims(es3, refused, err).empty());
  // An input route reads es8.in1 on both studios; es3 has no inputs.
  const std::string loop = R"({"version":2,"role":"mixer","mixer":{"outputs":[1],"routes":[
      {"id":1,"source":"es8.in1","dest":"mixer","index":1,"amount":1.0}]}})";
  CHECK(readsInputs(loop, topo));
  CHECK(readsInputs(loop));
  CHECK(readsInputs(loop, withoutEs5));
}

TEST_CASE("snapshotLine: this label's JSON only") {
  const std::string snap = runningSnapshot().dump();
  auto j = snapshotLine("2026-10-28T20:23:16.065-0700 " + snap, "hil-42");
  REQUIRE(j.has_value());
  CHECK((*j)["instanceId"] == 7);
  CHECK_FALSE(snapshotLine("2026-10-28T20:23:16.065-0700 " + snap, "hil-43").has_value());
  CHECK_FALSE(snapshotLine("2026-10-28T20:23:16.065-0700 dispose main=1 editorOpen=0", "hil-42").has_value());
  CHECK_FALSE(snapshotLine("2026-10-28T20:23:16.065-0700 editor {\"instance\":{\"label\":\"hil-42\"}}", "hil-42").has_value());
  CHECK_FALSE(snapshotLine("", "hil-42").has_value());
  CHECK_FALSE(snapshotLine("2026-10-28T20:23:16.065-0700 {\"instance\":{\"label\":\"hil-42\"", "hil-42").has_value());   // cut short
}

TEST_CASE("readiness: hardware") {
  json s = runningSnapshot();
  CHECK(readiness(s, kVoiceClaims, true).ready);
  CHECK_FALSE(readiness(s, kVoiceClaims, false).ready);   // a self-test snapshot carries the RACKBRIDGE_NO_DEVICE error
  {
    json t = s;
    t["studio"]["ports"][3]["owner"] = nullptr;   // gate1 missing
    const Readiness r = readiness(t, kVoiceClaims, true);
    CHECK_FALSE(r.ready);
    CHECK(r.why.find("gate1") != std::string::npos);
  }
  {
    json t = s;
    t["studio"]["ports"][0]["owner"]["instanceId"] = 2;   // a foreign owner
    const Readiness r = readiness(t, kVoiceClaims, true);
    CHECK_FALSE(r.ready);
    CHECK(r.why.find("pitch1") != std::string::npos);
  }
  {
    json t = s;
    t["studio"]["ports"][0]["owner"]["signal"] = "pitch2";
    CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
  }
  {
    json t = s;
    t["portErrors"] = json{{"table1", "no such table"}};
    const Readiness r = readiness(t, kVoiceClaims, true);
    CHECK_FALSE(r.ready);
    CHECK(r.why.find("table1") != std::string::npos);
  }
  {
    json t = s;
    t["bridge"]["state"] = "stopped";
    const Readiness r = readiness(t, kVoiceClaims, true);
    CHECK_FALSE(r.ready);
    CHECK(r.why.find("stopped") != std::string::npos);
  }
  {
    json t = s;
    t["bridge"]["error"] = "device lost";
    CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
  }
  {
    json t = s;
    t["bridge"]["generation"] = 0;
    CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
  }
  {
    json t = s;
    t["bridge"]["renderOrder"] = "unknown";
    CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
    t["bridge"]["renderOrder"] = "before-host";
    CHECK(readiness(t, kVoiceClaims, true).ready);
  }
  CHECK_FALSE(readiness(json::object(), kVoiceClaims, true).ready);
  CHECK(readiness(s, {}, true).ready);
}

TEST_CASE("readiness: self-test") {
  json s = runningSnapshot();
  s["bridge"]["state"] = "error";
  s["bridge"]["error"] = "device disabled by RACKBRIDGE_NO_DEVICE";
  s["bridge"]["generation"] = 0;
  s["bridge"]["renderOrder"] = "unknown";
  CHECK(readiness(s, kVoiceClaims, false).ready);
  CHECK_FALSE(readiness(s, kVoiceClaims, true).ready);
  json t = s;
  t["bridge"]["generation"] = 1;
  CHECK_FALSE(readiness(t, kVoiceClaims, false).ready);
  t = s;
  t["bridge"]["error"] = "";
  CHECK_FALSE(readiness(t, kVoiceClaims, false).ready);
  t = s;
  t["studio"]["ports"][0]["owner"] = nullptr;
  CHECK_FALSE(readiness(t, kVoiceClaims, false).ready);
}

TEST_CASE("readiness (Task 16, schema 7): the claims come from studio.ports by name; no studio is never ready") {
  json s = runningSnapshot();
  CHECK(readiness(s, kVoiceClaims, true).ready);
  // Another instance's claim is not ours.
  Readiness r = readiness(s, {{"cv1", "es8.out3"}}, true);
  CHECK_FALSE(r.ready);
  CHECK(r.why == "claim cv1 on es8.out3 not held");
  // A free port is not held either.
  CHECK(readiness(s, {{"pitch2", "es8.out2"}}, true).why == "claim pitch2 on es8.out2 not held");
  // The order of studio.ports does not matter: by name.
  std::swap(s["studio"]["ports"][0], s["studio"]["ports"][4]);
  CHECK(readiness(s, kVoiceClaims, true).ready);
  // Schema 6's top-level ports are no longer read.
  json t = runningSnapshot();
  t["ports"] = t["studio"]["ports"];
  t.erase("studio");
  r = readiness(t, kVoiceClaims, true);
  CHECK_FALSE(r.ready);
  CHECK(r.why == "no studio in the snapshot");
  // Nothing claimed and no studio: still not ready (the self-test too).
  CHECK(readiness(t, {}, true).why == "no studio in the snapshot");
}

TEST_CASE("readsInputs and readiness (M4): an input case waits for the microphone and inputs.on") {
  const std::string mixer = R"({"version":2,"role":"mixer","mixer":{"outputs":[1,2],"routes":[
      {"id":1,"source":"es8.in1","dest":"mixer","index":1,"mode":"calibrated","quantize":false,"on":true,
       "amount":1.0,"offset":0.0,"slewMs":0.0}]}})";
  CHECK(readsInputs(mixer));
  std::string off = mixer;
  off.replace(off.find("\"on\":true"), 9, "\"on\":false");
  CHECK_FALSE(readsInputs(off));   // a route that is off reads nothing
  CHECK_FALSE(readsInputs(R"({"role":"cv","cv":{"slots":[{"port":"es8.out1","range":"pm5","slewMs":0}]}})"));
  CHECK_FALSE(readsInputs("not json"));
  std::string far = mixer;   // review fix: an input the migrated studio does not have reads nothing
  far.replace(far.find("\"source\":\"es8.in1\""), 19, "\"source\":\"es9.in3\"");
  CHECK_FALSE(readsInputs(far));
  const std::string env = R"({"version":3,"role":"cv","cv":{"slots":[{"port":"es8.out1","range":"pm5","slewMs":0}],
      "routes":[{"id":1,"source":"env1","dest":"cvLevel","index":1,"mode":"calibrated","quantize":false,"on":true,
                 "amount":1.0,"offset":0.0,"slewMs":0.0}],
      "mod":{"env":[{"trigger":"input","inputPort":"es8.in2"}]}}})";
  CHECK(readsInputs(env));   // an Input envelope a route reads turns the inputs on, as in the plug-in

  json s = runningSnapshot();
  CHECK(readiness(s, kVoiceClaims, true).ready);
  CHECK_FALSE(readiness(s, kVoiceClaims, true, true).ready);   // no inputs object: not on
  s["inputs"] = json{{"allowed", true}, {"enabled", true}, {"on", false}, {"error", nullptr}, {"notice", nullptr},
                     {"asking", true}};
  CHECK(micAsking(s));
  Readiness r = readiness(s, kVoiceClaims, true, true);
  CHECK_FALSE(r.ready);
  CHECK(r.why.find("microphone") != std::string::npos);
  s["inputs"]["asking"] = false;
  r = readiness(s, kVoiceClaims, true, true);
  CHECK_FALSE(r.ready);
  CHECK(r.why.find("inputs.on") != std::string::npos);
  s["inputs"]["on"] = true;
  CHECK(readiness(s, kVoiceClaims, true, true).ready);
  s["inputs"]["notice"] = "Microphone access is off for this host";
  CHECK(micRefused(s) == "Microphone access is off for this host");
  CHECK_FALSE(readiness(s, kVoiceClaims, true, true).ready);
  // The self-test has no device and no inputs: `inputs` is ignored there.
  json t = runningSnapshot();
  t["bridge"]["state"] = "error";
  t["bridge"]["error"] = "device disabled by RACKBRIDGE_NO_DEVICE";
  t["bridge"]["generation"] = 0;
  CHECK(readiness(t, kVoiceClaims, false, true).ready);
}

// ---- Task 15a: the phase-D timing tooling's pure parts ----

namespace {
// A foreign engine's snapshot (schema 6 with Task 15a's keys): the engine on the ES-8, Live on the Clarett; the render
// order is unknown (a foreign engine has no cycle identity to compare), the instance's FrameLock is locked.
json foreignSnapshot() {
  json s = runningSnapshot();
  s["bridge"]["device"] = "ES-8";
  s["bridge"]["renderOrder"] = "unknown";
  s["bridge"]["foreign"] = true;
  s["bridge"]["commonDelayMs"] = 16.833;
  s["bridge"]["deltaMs"] = 17.5;
  s["bridge"]["liveBlocksHeld"] = 14;
  s["bridge"]["cuts"] = 0;
  s["bridge"]["cutFenced"] = 0;
  s["timeline"] = json::parse(R"({"held": false, "reason": "none", "locks": 1, "losses": 0, "maxBlocksPerCycle": 1,
      "lastLoss": "none", "lossesBy": {"noRecord": 0, "newTimeline": 0, "rewind": 0, "stale": 0, "dropout": 0, "mismatch": 0},
      "tap": {"before": 10, "after": 0}, "liveBreaks": 0, "liveGeneration": 3, "liveGaps": 0,
      "filter": {"liveReanchors": 0, "liveOutliers": 2, "deviceReanchors": 0, "deviceOutliers": 0, "liveLargeOutliers": 0,
                 "tapEarlyStarts": 0, "livePeriodPpm": -0.4, "liveLastRestart": "start"}})");
  return s;
}
}  // namespace

TEST_CASE("readiness (Task 15a): on a foreign timeline renderOrder unknown is accepted and the timeline must not be held") {
  json s = foreignSnapshot();
  CHECK(readiness(s, kVoiceClaims, true).ready);
  s["timeline"]["held"] = true;
  s["timeline"]["reason"] = "dropout";
  Readiness r = readiness(s, kVoiceClaims, true);
  CHECK_FALSE(r.ready);
  CHECK(r.why == "timeline held: dropout");
  json t = foreignSnapshot();
  t.erase("timeline");   // a foreign snapshot without the timeline (an older plug-in build) is never ready
  CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
  // Every other check stays.
  t = foreignSnapshot();
  t["bridge"]["generation"] = 0;
  CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
  t = foreignSnapshot();
  t["studio"]["ports"][3]["owner"] = nullptr;
  CHECK(readiness(t, kVoiceClaims, true).why.find("gate1") != std::string::npos);
  // Not foreign: the render order must still be known.
  t = foreignSnapshot();
  t["bridge"]["foreign"] = false;
  CHECK(readiness(t, kVoiceClaims, true).why == "bridge.renderOrder is unknown");
}

TEST_CASE("snapshotEvent (Task 15a): the timing fields, the cut counters and the timeline ride in the event") {
  const json ev = snapshotEvent(foreignSnapshot(), 1234);
  CHECK(ev["ev"] == "snapshot");
  CHECK(ev["t_ns"] == 1234);
  CHECK(ev["instanceId"] == 7);   // Task 15a fixes 2: the identity rides with every snapshot
  const json& b = ev["bridge"];
  CHECK(b["foreign"] == true);
  CHECK(b["commonDelayMs"] == 16.833);
  CHECK(b["deltaMs"] == 17.5);
  CHECK(b["liveBlocksHeld"] == 14);
  CHECK(b["cuts"] == 0);
  CHECK(b["cutFenced"] == 0);
  CHECK(b["pushFailures"] == 0);
  CHECK(b["late"] == 0);
  CHECK(b["dropped"] == 0);
  CHECK(ev["timeline"]["maxBlocksPerCycle"] == 1);
  CHECK(ev["timeline"]["lossesBy"]["dropout"] == 0);
  CHECK(ev["timeline"]["filter"]["liveOutliers"] == 2);
  CHECK(ev["timeline"]["filter"]["livePeriodPpm"] == -0.4);        // Gate D rerun: the tap filter's period and
  CHECK(ev["timeline"]["filter"]["liveLastRestart"] == "start");   // its newest line's rule ride with the timeline
  REQUIRE(ev["mine"].size() == 2);   // Task 16: from studio.ports by name; another instance's es8.out3 is not mine
  CHECK(ev["mine"][0]["port"] == "es8.out1");
  CHECK(ev["mine"][0]["signal"] == "pitch1");
  CHECK(ev["mine"][1]["port"] == "es5.gate1");
  CHECK(snapshotEvent(runningSnapshot(), 1)["timeline"] == json::object());   // absent: an empty object
}

// M7 Task 15c (review fix 3, Codex round 1 on v9.14): every dotted path the timing evaluator requires of a snapshot
// (scripts/hil/hil_measure.py SNAPSHOT_REQUIRED, in its order; test_hil_timing.py parses this list and checks it against
// that tuple), so snapshotEvent can never drop one silently.
static const char* const kEvaluatorRequired[] = {
    "instanceId",
    "bridge.generation", "bridge.foreign", "bridge.commonDelayMs", "bridge.instances", "bridge.late", "bridge.dropped",
    "bridge.pushFailures", "bridge.cuts", "bridge.cutFenced",
    "bridge.cutRecord.eligibleCuts", "bridge.cutRecord.eligibleDiscards", "bridge.cutRecord.events",
    "bridge.cutRecord.failingCuts", "bridge.cutRecord.failingDiscards", "bridge.cutRecord.overBound",
    "bridge.cutRecord.unanchoredOther", "bridge.cutRecord.cutFenced", "bridge.cutRecord.rendererDropped",
    "bridge.cutRecord.mismatched", "bridge.cutRecord.rewindDropped", "bridge.cutRecord.undecidedCuts",
    "bridge.cutRecord.undecidedDiscards", "bridge.cutRecord.failingBy.invalidContinuous",
    "bridge.cutRecord.failingBy.invalidTimeout", "bridge.cutRecord.failingBy.continuousReanchor",
    "bridge.cutRecord.failingBy.pendingFull", "bridge.cutRecord.failingBy.unplaceable",
    "bridge.cutRecord.failingBy.overBound", "bridge.cutRecord.untrackedCuts", "bridge.cutRecord.untrackedDiscards",
    "timeline.held", "timeline.locks", "timeline.losses", "timeline.maxBlocksPerCycle", "timeline.liveBreaks",
    "timeline.liveGeneration", "timeline.lossesBy.noRecord", "timeline.lossesBy.newTimeline", "timeline.lossesBy.rewind",
    "timeline.lossesBy.stale", "timeline.lossesBy.dropout", "timeline.lossesBy.mismatch"};

TEST_CASE("snapshotEvent (Task 15c): the schema-7 foreign fixture's event carries every path the evaluator requires, typed") {
  // run_rb_hil.sh runs this test from RackBridge/.
  std::ifstream f("tests/RackBridgeUICoreTests/Fixtures/snapshot-foreign.json");
  REQUIRE(f.good());
  std::stringstream text;
  text << f.rdbuf();
  const json snap = json::parse(text.str());
  const json ev = snapshotEvent(snap, 42);
  for (const char* path : kEvaluatorRequired) {
    CAPTURE(path);
    const json* node = &ev;
    std::string key;
    std::stringstream parts(path);
    bool present = true;
    while (std::getline(parts, key, '.')) {
      if (!node->is_object() || !node->contains(key)) { present = false; break; }
      node = &(*node)[key];
    }
    REQUIRE(present);
    const std::string p = path;
    if (p == "timeline.held" || p == "bridge.foreign") CHECK(node->is_boolean());
    else if (p == "bridge.commonDelayMs") CHECK(node->is_number());
    else CHECK(node->is_number_unsigned());
  }
  // The fixture's one eligible event and its totals, and the readers' extra fields.
  CHECK(ev["bridge"]["cutRecord"]["eligibleCuts"] == 1);
  CHECK(ev["bridge"]["cutRecord"]["events"] == 1);
  CHECK(ev["bridge"]["cuts"] == 1);
  CHECK(ev["bridge"]["unanchored"] == 0);
  CHECK(ev["bridge"].contains("overloads"));
  CHECK(ev["bridge"].contains("badCycles"));
  CHECK(ev["bridge"]["restarts"].size() == 1);   // GD-3
}

TEST_CASE("restartEvent (Task 15c, GD-3): a generation change names the attempt that explains it, or says none was recorded") {
  json before = foreignSnapshot();
  before["bridge"]["generation"] = 2;
  before["bridge"]["restarts"] = json::array();
  json after = before;
  CHECK(restartEvent(before, after, 5).is_null());   // the same generation: no event
  after["bridge"]["generation"] = 5;                 // one ordinary restart: stop, barrier, start (2 -> 3 -> 4 -> 5)
  json ev = restartEvent(before, after, 9);
  CHECK(ev["ev"] == "restart");
  CHECK(ev["t_ns"] == 9);
  CHECK(ev["observed"]["from"] == 2);
  CHECK(ev["observed"]["to"] == 5);
  CHECK(ev["attempt"] == 0);
  CHECK(ev["cause"] == "no attempt recorded");
  CHECK(restartText(after) == "no attempt recorded");
  after["bridge"]["restarts"] = json::parse(R"([
    {"attempt": 3, "cause": "studio", "device": "ES-8", "detail": "studio epoch 1 -> 2", "fromGeneration": 0,
     "toGeneration": 2, "result": "started"},
    {"attempt": 4, "cause": "buffer", "device": "ES-8", "detail": "buffer 128 -> 256", "fromGeneration": 2,
     "toGeneration": 5, "result": "started"}])");
  ev = restartEvent(before, after, 9);
  CHECK(ev["attempt"] == 4);
  CHECK(ev["cause"] == "buffer");
  CHECK(ev["device"] == "ES-8");
  CHECK(ev["detail"] == "buffer 128 -> 256");
  CHECK(ev["fromGeneration"] == 2);
  CHECK(ev["toGeneration"] == 5);
  CHECK(ev["result"] == "started");
  CHECK(restartText(after) == "attempt 4: buffer, ES-8, buffer 128 -> 256; started");
  // Only an attempt at or after the latest successful start explains the generation (Codex confirmation of 4870de7 #2):
  // generation 2 after attempt 4 started generation 5 is no longer attempt 3's.
  after["bridge"]["generation"] = 2;
  CHECK(restartText(after) == "no attempt recorded");
  // Codex review of 43aee1c #5: a generation no attempt reached (a device-loss stop to 0) is never explained by an
  // unrelated older attempt.
  after["bridge"]["generation"] = 0;
  CHECK(restartText(after) == "no attempt recorded");
  // Codex confirmation of 4870de7 #2: an old refused attempt (to 0) superseded by a later successful start never explains
  // a later stop to 0; a refused attempt after the last start does.
  json superseded = after;
  superseded["bridge"]["restarts"] = json::parse(R"([
    {"attempt": 2, "cause": "restart audio", "device": "ES-8", "detail": "", "fromGeneration": 1, "toGeneration": 0,
     "result": "refused: device 'ES-8' not found"},
    {"attempt": 3, "cause": "start", "device": "ES-8", "detail": "", "fromGeneration": 0, "toGeneration": 2,
     "result": "started"}])");
  CHECK(restartText(superseded) == "no attempt recorded");
  superseded["bridge"]["restarts"].push_back(json::parse(R"({"attempt": 4, "cause": "buffer", "device": "ES-8",
     "detail": "buffer 128 -> 256", "fromGeneration": 2, "toGeneration": 0, "result": "refused: config: x"})"));
  CHECK(restartText(superseded) == "attempt 4: buffer, ES-8, buffer 128 -> 256; refused: config: x");
  ev = restartEvent(before, after, 9);
  CHECK(ev["attempt"] == 0);
  CHECK(ev["cause"] == "no attempt recorded");
  json noGen = after;
  noGen["bridge"].erase("generation");
  CHECK(restartEvent(before, noGen, 1).is_null());
}

TEST_CASE("liveDeviceIndex (Task 15a): the host plays on the studio's Live device, by UID, else the name rule") {
  rackbridge::Studio st;
  st.devices = {{"dev1", "es8-uid", "ES-8"}};
  st.modules.resize(1);
  st.modules[0].id = "es8";
  st.modules[0].device = "dev1";
  st.liveDevice = rackbridge::LiveDevice{"clarett-uid", "Clarett 8Pre", 1};
  const std::vector<rackbridge::NamedDevice> present = {{"es8-uid", "ES-8"}, {"clarett-uid", "Clarett 8Pre"}, {"other", "Clarett+ 4Pre"}};
  std::string err;
  CHECK(liveDeviceIndex(st, present, err) == 1);
  st.liveDevice.uid = "gone-uid";   // a UID is the identity: never replaced by another of that name
  CHECK(liveDeviceIndex(st, present, err) == -1);
  CHECK(err == "Live's device 'Clarett 8Pre' is not connected");
  st.liveDevice.uid = "";
  st.liveDevice.name = "clarett 8pre";   // exact (case-insensitive) beats the substring match of the other Clarett
  CHECK(liveDeviceIndex(st, present, err) == 1);
  st.liveDevice.name = "Clarett";        // two substring matches: not exactly one
  CHECK(liveDeviceIndex(st, present, err) == -1);
  CHECK(err == "Live's device 'Clarett' not found");
  st.liveDevice = rackbridge::LiveDevice{"", "", 1};   // an empty record: module es8's device
  CHECK(liveDeviceIndex(st, present, err) == 0);
  st.devices[0].uid = "";                               // a migrated record: its name rule
  CHECK(liveDeviceIndex(st, present, err) == 0);
}

TEST_CASE("outputChannelSlot (Task 15a): a 1-based device channel in the IOProc's buffers") {
  int buffer = -1, index = -1;
  CHECK(outputChannelSlot({2, 8, 2}, 1, buffer, index));
  CHECK(buffer == 0);
  CHECK(index == 0);
  CHECK(outputChannelSlot({2, 8, 2}, 3, buffer, index));
  CHECK(buffer == 1);
  CHECK(index == 0);
  CHECK(outputChannelSlot({2, 8, 2}, 12, buffer, index));
  CHECK(buffer == 2);
  CHECK(index == 1);
  CHECK_FALSE(outputChannelSlot({2, 8, 2}, 13, buffer, index));
  CHECK_FALSE(outputChannelSlot({2, 8, 2}, 0, buffer, index));
  CHECK_FALSE(outputChannelSlot({}, 1, buffer, index));
}

// Renders `frames` frames in blocks of `block` from ppq `ppq0` on, the transport advancing as rb_hil's does.
static std::vector<float> renderRun(Click& c, int frames, int block, double ppq0, double tempo, double rate) {
  std::vector<float> all;
  std::vector<float> out(size_t(block), 0.5f);
  double ppq = ppq0;
  for (int done = 0; done < frames; done += block) {
    c.render(out.data(), block, ppq, tempo, rate, true);
    all.insert(all.end(), out.begin(), out.end());
    ppq += block / rate * tempo / 60.0;
  }
  all.resize(size_t(frames));
  return all;
}

TEST_CASE("Click (Task 15a fixes 10): a 50 ms full-scale pulse at every quarter note, from the exact frame of the beat") {
  // Gate D T1: the scope's pulse-count sweeps (10 ms a point at 1 s/div) lost every other 1 ms click; a 50 ms click is
  // five points wide there, and its rising edge (what the jitter captures time) still starts on the beat's frame.
  const double rate = 48000, tempo = 120;   // 24000 frames per beat; the pulse 2400 frames
  CHECK(kClickMs == 50.0);
  Click c;
  c.prepare(rate);
  CHECK(c.pulseFrames() == 2400);
  // A block starting exactly on beat 0: the pulse from frame 0 (the clock fires at the first frame at or after the beat),
  // carried across ten 256-frame blocks.
  std::vector<float> run = renderRun(c, 4096, 256, 0.0, tempo, rate);
  for (int i = 0; i < 4096; ++i) CHECK(run[size_t(i)] == (i < 2400 ? 1.0f : 0.0f));
  // The beat inside a block: 1 - 100.25/24000 beats before beat 1 -> the first frame at or after it is frame 101.
  Click b;
  b.prepare(rate);
  run = renderRun(b, 4096, 256, 1.0 - 100.25 / 24000.0, tempo, rate);
  for (int i = 0; i < 4096; ++i) CHECK(run[size_t(i)] == (i >= 101 && i < 2501 ? 1.0f : 0.0f));
  // A pulse that starts near the block's end: 16 frames there, the rest in the blocks after it.
  Click l;
  l.prepare(rate);
  std::vector<float> out(256);
  l.render(out.data(), 256, 2.0 - 240.0 / 24000.0, tempo, rate, true);
  int high = 0;
  for (int i = 0; i < 256; ++i) high += out[size_t(i)] == 1.0f ? 1 : 0;
  CHECK(high == 16);
  CHECK(out[240] == 1.0f);
  l.render(out.data(), 256, 2.0 + 16.0 / 24000.0, tempo, rate, true);
  for (float v : out) CHECK(v == 1.0f);
  // Stopped: zeros, and a pulse in flight is cut.
  l.render(out.data(), 256, 0.0, tempo, rate, false);
  for (float v : out) CHECK(v == 0.0f);
  l.render(out.data(), 256, 3.0 - 300.0 / 24000.0, tempo, rate, true);   // no beat here: nothing owed from before
  for (float v : out) CHECK(v == 0.0f);
  // At 44.1 kHz the pulse is 2205 frames.
  Click d;
  d.prepare(44100);
  CHECK(d.pulseFrames() == 2205);
}

TEST_CASE("Click (Task 15a fixes 10): at a tempo whose beat is under two pulses the pulse is half a beat") {
  const double rate = 48000, tempo = 1500;   // 1920 frames per beat: the pulse 960 frames, every beat its own rise
  Click c;
  c.prepare(rate);
  const std::vector<float> run = renderRun(c, 6000, 64, 0.0, tempo, rate);
  for (int i = 0; i < 6000; ++i) CHECK(run[size_t(i)] == (i % 1920 < 960 ? 1.0f : 0.0f));
}

TEST_CASE("Click (Task 15a): over a run of blocks every beat gets exactly one pulse, as the clock generator places it") {
  const double rate = 44100, tempo = 133;   // a non-integer frames-per-beat (19894.7...)
  Click c;
  c.prepare(rate);
  std::vector<float> out(64);
  double ppq = 0.25;
  int64_t frame = 0;
  std::vector<int64_t> rises;
  float prev = 0;
  for (int b = 0; b < 4000; ++b) {
    c.render(out.data(), 64, ppq, tempo, rate, true);
    for (int i = 0; i < 64; ++i) {
      if (out[size_t(i)] == 1.0f && prev == 0.0f) rises.push_back(frame + i);
      prev = out[size_t(i)];
    }
    frame += 64;
    ppq += 64.0 / rate * tempo / 60.0;
  }
  REQUIRE(rises.size() >= 10);
  for (size_t k = 0; k < rises.size(); ++k) {
    // Beat n = k + 1 (beat 1 is the first at or after ppq 0.25): its first frame at or after the beat.
    const double n = double(k + 1);
    const int64_t want = int64_t(std::ceil((n - 1e-9 - 0.25) * 60.0 / tempo * rate));
    CHECK(rises[k] == want);
  }
}

TEST_CASE("config-topology-a.json (Task 15a): a v3 studio without v2 device keys that the engine reads and accepts") {
  // run_rb_hil.sh runs this test from RackBridge/.
  std::ifstream f("../scripts/hil/fixtures/config-topology-a.json");
  REQUIRE(f.good());
  std::stringstream text;
  text << f.rdbuf();
  const json j = json::parse(text.str());
  for (const char* v2 : {"deviceName", "es8OutDeviceChannels", "es8InDeviceChannels", "es5Enabled", "es8OutScale", "es8OutOffset"})
    CHECK_FALSE(j.contains(v2));
  std::string err;
  const auto c = rackbridge::studioConfigFromJson(text.str(), err);
  REQUIRE_MESSAGE(c.has_value(), err);
  CHECK(c->origin == rackbridge::StudioOrigin::Explicit);
  CHECK(rackbridge::studioError(c->studio).empty());
  CHECK(c->studio.liveDevice.name == "Clarett 8Pre");
  CHECK(c->studio.liveDevice.channel == 1);
  CHECK(c->deviceTrimMs.at("dev1") == 0.0);
  REQUIRE(rackbridge::findModule(c->studio, "es5"));
  CHECK(rackbridge::findModule(c->studio, "es5")->pair == 4);
  CHECK(rackbridge::findModule(c->studio, "es3")->outs.front() == 9);   // the ES-8's ADAT out
  // The host as Live resolves the Clarett by name, the engine module es8's device.
  const std::vector<rackbridge::NamedDevice> present = {{"u1", "ES-8"}, {"u2", "Clarett 8Pre"}};
  CHECK(liveDeviceIndex(c->studio, present, err) == 1);
}

TEST_CASE("clickChannelError (Task 15a fixes, Codex gate 12): the click is on Live's reference channel or the run refuses") {
  rackbridge::Studio st;
  st.liveDevice = rackbridge::LiveDevice{"", "Clarett 8Pre", 1};
  CHECK(clickChannelError(1, st).empty());
  CHECK(clickChannelError(0, st).empty());   // no click: nothing measured against it
  CHECK(clickChannelError(3, st) ==
        "--click-out 3 differs from liveDevice.channel 1, the channel the alignment measures Live against: set "
        "liveDevice.channel to 3 in the scratch config, or click on channel 1");
  st.liveDevice.channel = 3;
  CHECK(clickChannelError(3, st).empty());
}

TEST_CASE("SettingsRestore (Task 15a fixes, Codex gate 13): every change undone once, newest first, failures reported") {
  SettingsRestore r;
  CHECK(r.empty());
  std::vector<std::string> order;
  r.add("ES-8 rate", [&] { order.push_back("es8 rate"); return std::string(); });
  r.add("Clarett rate", [&] { order.push_back("clarett rate"); return std::string("'Clarett 8Pre' did not change to 44100 Hz"); });
  r.add("ES-8 buffer", [&] { order.push_back("es8 buffer"); return std::string(); });
  CHECK_FALSE(r.empty());
  const std::vector<std::string> failed = r.restoreAll();
  CHECK(order == std::vector<std::string>{"es8 buffer", "clarett rate", "es8 rate"});
  REQUIRE(failed.size() == 1);
  CHECK(failed[0] == "Clarett rate: 'Clarett 8Pre' did not change to 44100 Hz");
  CHECK(r.empty());
  CHECK(r.restoreAll().empty());   // once
  CHECK(order.size() == 3);
}
